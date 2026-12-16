# Signing and notarizing macOS releases

Both Apple Silicon and Intel releases use one Developer ID Application identity
and one App Store Connect team API key. The [workflow](../../.github/workflows/build.yml)
checks for missing credentials before starting the build matrix on `v*` tags.
Branches and pull requests continue to produce ad hoc test builds without Apple credentials.

## Set up the repository

1. Create a [Developer ID Application certificate](https://developer.apple.com/help/account/certificates/create-developer-id-certificates).
   In Keychain Access, export the certificate **with its private key** as a password-protected
   `.p12` file. A `.cer` file alone does not include the private key.
2. In [App Store Connect](https://appstoreconnect.apple.com/access/integrations/api),
   open **Users and Access → Integrations → App Store Connect API**. Create a dedicated
   team key for notarization under the same team. Download its private `.p8` file and
   record the Key ID and Issuer ID.
3. Restrict changes to `v*` tags to release maintainers. Review the tagged code and keep
   private files outside the repository. Add these six [Actions secrets](https://github.com/fguilleme/PhotoCrap/settings/secrets/actions).

| Secret | Value |
| --- | --- |
| `APPLE_CERTIFICATE_BASE64` | Base64-encoded `.p12` file |
| `APPLE_CERTIFICATE_PASSWORD` | Password chosen when exporting the identity |
| `APPLE_TEAM_ID` | Team ID in parentheses in the certificate name |
| `APPLE_API_KEY_BASE64` | Base64-encoded private `.p8` file |
| `APPLE_API_KEY_ID` | App Store Connect Key ID |
| `APPLE_API_ISSUER_ID` | Team Issuer ID |

With GitHub CLI on macOS, adjust the two paths below. The last four commands
prompt for values so they stay out of shell history.

```sh
repo=fguilleme/PhotoCrap
base64 -i "$HOME/Keys/DeveloperID.p12" | gh secret set APPLE_CERTIFICATE_BASE64 --repo "$repo"
base64 -i "$HOME/Keys/AuthKey.p8" | gh secret set APPLE_API_KEY_BASE64 --repo "$repo"
gh secret set APPLE_CERTIFICATE_PASSWORD --repo "$repo"
gh secret set APPLE_TEAM_ID --repo "$repo"
gh secret set APPLE_API_KEY_ID --repo "$repo"
gh secret set APPLE_API_ISSUER_ID --repo "$repo"
```

## Release checks

After Qt deployment and architecture thinning, the [release script](../../packaging/macos/sign-release.sh)
uses a temporary keychain. It signs libraries, frameworks, the MCP helper, both
Quick Look extensions and the app with Hardened Runtime and secure timestamps.
It submits the app to Apple in a temporary ZIP, staples the accepted ticket to the
app and validates it. It then builds, signs, notarizes and staples the disk image.

Each submission has a 30-minute timeout. A failure on either architecture blocks
publication. Check the submission ID and Apple log in the failed job. If credentials
were incorrect, fix them and rerun the failed jobs for that tag.

Before publication, CI checks the signatures, tickets and Gatekeeper assessments
of both the DMG and the mounted app. It verifies the architecture, runs
`photocrap-mcp --version` and generates SHA-256 checksums for the final files.
