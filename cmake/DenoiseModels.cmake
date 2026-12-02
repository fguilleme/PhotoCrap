# The upstream .dtmodel downloads are ZIPs. Use the reader from our pinned zlib.
set(minizip "${photocrap_zlib_SOURCE_DIR}/contrib/minizip")
add_library(photocrap_model_zip STATIC "${minizip}/unzip.c" "${minizip}/ioapi.c")
if(WIN32)
    target_sources(photocrap_model_zip PRIVATE "${minizip}/iowin32.c")
endif()
set_target_properties(photocrap_model_zip PROPERTIES AUTOMOC OFF AUTOUIC OFF POSITION_INDEPENDENT_CODE ON)
target_include_directories(photocrap_model_zip SYSTEM PUBLIC "${minizip}")
target_link_libraries(photocrap_model_zip PRIVATE photocrap_raw_zlib)
target_link_libraries(photocrap_core PRIVATE photocrap_model_zip)
if(BUILD_TESTING)
    target_compile_definitions(photocrap_core PRIVATE PHOTOCRAP_DENOISE_TEST_FIXTURES)
endif()

# An incremental macOS build can still contain the copied resources from 0.30.1.
# Remove only those former build outputs before CMake installs the whole bundle.
if(APPLE)
    add_custom_command(TARGET PhotoCrap POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E rm -rf
            "$<TARGET_BUNDLE_DIR:PhotoCrap>/Contents/Resources/models/rawdenoise-nind"
            "$<TARGET_BUNDLE_DIR:PhotoCrap>/Contents/Resources/models/denoise-nafnet"
        VERBATIM)
endif()
