#!/bin/bash
# Run from the repository root, after Qt deployment and architecture thinning.
set -euo pipefail

sign_app() {
    local app=$1 contents="$1/Contents" item
    shift
    # Seal nested code first. Signing with --deep would also lose the separate
    # sandbox entitlements of the two Quick Look extensions.
    find "$contents" -depth \( -type f \( -name '*.dylib' -o -name '*.so' \) \
        -o -type d -name '*.framework' \) -print0 > "$work/code"
    while IFS= read -r -d '' item; do
        codesign --force --options runtime "$@" "$item"
    done < "$work/code"
    codesign --force --options runtime "$@" "$contents/MacOS/photocrap-mcp"
    for item in PhotoCrapPreview PhotoCrapThumbnail; do
        codesign --force --options runtime "$@" \
            --entitlements packaging/macos/QuickLook.entitlements "$contents/PlugIns/$item.appex"
    done
    codesign --force --options runtime "$@" "$app"
}

notarize() {
    local upload=$1 target=$2 id status result="$work/submission.json"
    local auth=(--key "$work/AuthKey.p8" --key-id "$APPLE_API_KEY_ID" --issuer "$APPLE_API_ISSUER_ID")
    local rc=0
    echo "Submitting $(basename "$upload") for notarization"
    xcrun notarytool submit "$upload" "${auth[@]}" --wait --timeout 30m \
        --output-format json > "$result" || rc=$?
    id=$(jq -r '.id // empty' "$result")
    status=$(jq -r '.status // empty' "$result")
    echo "Notarization ${id:-without submission ID}: ${status:-no status} (exit $rc)"
    if [[ $rc != 0 || -z "$id" || "$status" != Accepted ]]; then
        if [[ -n "$id" ]]; then
            xcrun notarytool log "$id" "${auth[@]}" || true
        fi
        return 1
    fi
    xcrun stapler staple "$target"
    xcrun stapler validate "$target"
}

cleanup() {
    if [[ -f "$keychain" ]]; then
        security list-keychains -d user -s ${original[@]+"${original[@]}"} || echo "::warning::Could not restore the keychain search list"
    fi
    security delete-keychain "$keychain" >/dev/null 2>&1 || true
    rm -rf "$work"
}

main() {
    : "${APPLE_CERTIFICATE_BASE64:?}" "${APPLE_CERTIFICATE_PASSWORD:?}" "${APPLE_TEAM_ID:?}"
    : "${APPLE_API_KEY_BASE64:?}" "${APPLE_API_KEY_ID:?}" "${APPLE_API_ISSUER_ID:?}"
    local app arch version dmg password identity requirement entry
    # Keep the original search list available to the EXIT trap after main returns.
    original=()
    umask 077
    work=$(mktemp -d "${RUNNER_TEMP:?}/photocrap-sign.XXXXXXXX")
    keychain="$work/signing.keychain-db"
    trap cleanup EXIT
    trap 'exit 1' INT TERM HUP

    printf '%s' "$APPLE_CERTIFICATE_BASE64" | base64 -D > "$work/cert.p12"
    printf '%s' "$APPLE_API_KEY_BASE64" | base64 -D > "$work/AuthKey.p8"
    unset APPLE_CERTIFICATE_BASE64 APPLE_API_KEY_BASE64
    password=$(openssl rand -hex 32)
    # codesign still consults the user's search list when --keychain is set.
    security list-keychains -d user | sed -E 's/^[[:space:]]*"//;s/"$//' > "$work/search-list"
    while IFS= read -r entry; do
        original+=("$entry")
    done < "$work/search-list"
    security create-keychain -p "$password" "$keychain"
    security list-keychains -d user -s "$keychain" ${original[@]+"${original[@]}"}
    security set-keychain-settings -lut 5400 "$keychain"
    security unlock-keychain -p "$password" "$keychain"
    security import "$work/cert.p12" -k "$keychain" -f pkcs12 \
        -P "$APPLE_CERTIFICATE_PASSWORD" -T /usr/bin/codesign
    unset APPLE_CERTIFICATE_PASSWORD
    rm "$work/cert.p12"
    security set-key-partition-list -S apple-tool:,apple: -s -k "$password" "$keychain" >/dev/null
    identity=$(security find-identity -v -p codesigning "$keychain" | \
        awk -v team="$APPLE_TEAM_ID" '/"Developer ID Application: / && index($0, "(" team ")\"") {print $2}')
    if [[ ! "$identity" =~ ^[0-9A-Fa-f]{40}$ ]]; then
        echo "::error::Expected exactly one valid Developer ID Application identity for APPLE_TEAM_ID"
        exit 1
    fi

    # Keep the credentials private, but make the mounted volume readable.
    umask 022
    app="$work/image/PhotoCrap.app"
    mkdir "$work/image"
    ditto dist/PhotoCrap.app "$app"
    arch=$(lipo -archs "$app/Contents/MacOS/PhotoCrap")
    [[ "$arch" == "$(uname -m)" && ( "$arch" == arm64 || "$arch" == x86_64 ) ]]
    version=$(plutil -extract CFBundleShortVersionString raw -o - "$app/Contents/Info.plist")
    [[ -n "$version" && "$version" != */* ]]
    dmg="PhotoCrap-$version-Darwin-$arch.dmg"

    echo "Signing PhotoCrap $version ($arch) with Developer ID"
    sign_app "$app" --sign "$identity" --keychain "$keychain" --timestamp
    # Hardened executables can only load our bundled Qt libraries when their
    # Team IDs agree. Require the exact certificate used for this release.
    requirement="certificate leaf = H\"$identity\""
    xargs -0 codesign --verify --strict -R="$requirement" < "$work/code"
    codesign --verify --deep --strict --verbose=2 -R="$requirement" \
        "$app" "$app/Contents/MacOS/photocrap-mcp" "$app"/Contents/PlugIns/*.appex
    ditto -c -k --keepParent "$app" "$work/PhotoCrap.zip"
    notarize "$work/PhotoCrap.zip" "$app"

    ln -s /Applications "$work/image/Applications"
    hdiutil create -volname PhotoCrap -srcfolder "$work/image" -format UDZO "$work/$dmg"
    codesign --force --sign "$identity" --keychain "$keychain" --timestamp "$work/$dmg"
    codesign --verify --strict -R="$requirement" "$work/$dmg"
    notarize "$work/$dmg" "$work/$dmg"
    mkdir -p packages
    mv "$work/$dmg" packages/
}

if [[ "${BASH_SOURCE[0]}" == "$0" ]]; then
    main
fi
