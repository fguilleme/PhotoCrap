if(NOT DEFINED DEPLOY_ROOT OR NOT IS_DIRECTORY "${DEPLOY_ROOT}")
    message(FATAL_ERROR "DEPLOY_ROOT must point to the installed PhotoCrap tree")
endif()
if(NOT DEFINED DEPLOY_PLATFORM)
    message(FATAL_ERROR "DEPLOY_PLATFORM must be Linux, Windows or macOS")
endif()

function(require_deployed_file description)
    set(matches "")
    foreach(pattern IN LISTS ARGN)
        file(GLOB_RECURSE found LIST_DIRECTORIES false "${DEPLOY_ROOT}/${pattern}")
        list(APPEND matches ${found})
    endforeach()
    if(NOT matches)
        message(FATAL_ERROR "Standalone package is missing ${description} in ${DEPLOY_ROOT}")
    endif()
    list(GET matches 0 first_match)
    file(RELATIVE_PATH relative_match "${DEPLOY_ROOT}" "${first_match}")
    message(STATUS "Found ${description}: ${relative_match}")
endfunction()

file(GLOB_RECURSE graphs LIST_DIRECTORIES false "${DEPLOY_ROOT}/*.onnx")
foreach(path IN LISTS graphs)
    if(path MATCHES "/models/(rawdenoise-nind|denoise-nafnet)/")
        message(FATAL_ERROR "Unexpected bundled denoise model: ${path}")
    endif()
endforeach()

if(DEPLOY_PLATFORM STREQUAL "macOS")
    require_deployed_file("the application executable" "PhotoCrap.app/Contents/MacOS/PhotoCrap")
    require_deployed_file("the MCP server" "PhotoCrap.app/Contents/MacOS/photocrap-mcp")
    require_deployed_file("the application icon" "PhotoCrap.app/Contents/Resources/PhotoCrap.icns")
    require_deployed_file("Qt Core" "PhotoCrap.app/Contents/Frameworks/QtCore.framework/*/QtCore")
    require_deployed_file("ONNX Runtime" "PhotoCrap.app/Contents/Frameworks/libonnxruntime.*.dylib")
    require_deployed_file("the Cocoa platform plugin" "PhotoCrap.app/Contents/PlugIns/platforms/libqcocoa.dylib")
    require_deployed_file("the Quick Look preview extension" "PhotoCrap.app/Contents/PlugIns/PhotoCrapPreview.appex/Contents/MacOS/PhotoCrapPreview")
    require_deployed_file("the Finder thumbnail extension" "PhotoCrap.app/Contents/PlugIns/PhotoCrapThumbnail.appex/Contents/MacOS/PhotoCrapThumbnail")
    set(PHOTOCRAP_MACOS_APP "${DEPLOY_ROOT}/PhotoCrap.app")
    set(PHOTOCRAP_VERIFY_MACOS_ARCHITECTURES TRUE)
    include("${CMAKE_CURRENT_LIST_DIR}/MacBundleArchitecture.cmake")
    execute_process(
        COMMAND /usr/bin/codesign --verify --deep --strict --verbose=2
                "${DEPLOY_ROOT}/PhotoCrap.app"
        RESULT_VARIABLE codesign_result
        ERROR_VARIABLE codesign_error
    )
    if(NOT codesign_result EQUAL 0)
        message(FATAL_ERROR "The macOS application signature is invalid: ${codesign_error}")
    endif()
    message(STATUS "The macOS application signature is valid")
elseif(DEPLOY_PLATFORM STREQUAL "Windows")
    require_deployed_file("the application executable" "*/PhotoCrap.exe" "PhotoCrap.exe")
    require_deployed_file("the MCP server" "*/photocrap-mcp.exe" "photocrap-mcp.exe")
    require_deployed_file("the Explorer thumbnail provider" "bin/PhotoCrapThumbnail.dll")
    require_deployed_file("Qt Core" "*/Qt6Core.dll" "Qt6Core.dll")
    require_deployed_file("ONNX Runtime" "*/onnxruntime.dll" "onnxruntime.dll")
    require_deployed_file("the Windows platform plugin" "*/qwindows.dll" "qwindows.dll")
elseif(DEPLOY_PLATFORM STREQUAL "Linux")
    require_deployed_file("the application executable" "*/PhotoCrap" "PhotoCrap")
    require_deployed_file("the MCP server" "*/photocrap-mcp" "photocrap-mcp")
    require_deployed_file("Qt Core" "*/libQt6Core.so*")
    require_deployed_file("ONNX Runtime" "*/libonnxruntime.so.1")
    require_deployed_file("the XCB platform plugin" "*/libqxcb.so")
else()
    message(FATAL_ERROR "Unsupported DEPLOY_PLATFORM: ${DEPLOY_PLATFORM}")
endif()

require_deployed_file("the QtQuick QML module" "qml/QtQuick/qmldir"
                      "PhotoCrap.app/Contents/Resources/qml/QtQuick/qmldir")
require_deployed_file("the Qt Quick Controls QML module" "qml/QtQuick/Controls/qmldir"
                      "PhotoCrap.app/Contents/Resources/qml/QtQuick/Controls/qmldir")
file(GLOB_RECURSE mcp_helpers LIST_DIRECTORIES false
    "${DEPLOY_ROOT}/photocrap-mcp" "${DEPLOY_ROOT}/photocrap-mcp.exe"
    "${DEPLOY_ROOT}/bin/photocrap-mcp" "${DEPLOY_ROOT}/bin/photocrap-mcp.exe"
    "${DEPLOY_ROOT}/PhotoCrap.app/Contents/MacOS/photocrap-mcp")
foreach(helper IN LISTS mcp_helpers)
    execute_process(COMMAND "${CMAKE_COMMAND}" -E env "QT_QPA_PLATFORM=nonexistent"
        "QT_PLUGIN_PATH=" "DYLD_LIBRARY_PATH=" "${helper}" --version
        RESULT_VARIABLE mcp_result OUTPUT_VARIABLE mcp_version ERROR_VARIABLE mcp_error)
    if(NOT mcp_result EQUAL 0 OR NOT mcp_version MATCHES "^PhotoCrap MCP [0-9]+\\.[0-9]+\\.[0-9]+")
        message(FATAL_ERROR "The deployed MCP server does not run: ${mcp_error}")
    endif()
endforeach()
message(STATUS "PhotoCrap deployment contains Qt runtime libraries, plugins and QML modules")
