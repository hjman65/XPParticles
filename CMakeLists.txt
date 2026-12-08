cmake_minimum_required(VERSION 3.21)
project(XPParticles VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

# --- X-Plane SDK (downloaded at configure time)
include(FetchContent)
FetchContent_Declare(xpsdk
    URL https://developer.x-plane.com/wp-content/plugins/code-sample-generation/sdk_zip_files/XPSDK420.zip
    URL_HASH SHA256=42aeb0d525f2a7f8fd55541c071319f08967b6ec216edde197c75034ef6bcf5a
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(xpsdk)
set(XPSDK_DIR ${xpsdk_SOURCE_DIR})

add_library(XPParticles MODULE
    src/main.cpp
    src/gl_loader.cpp
    src/log.cpp
    src/renderer.cpp
    src/settings.cpp
    src/sim_state.cpp)

target_include_directories(XPParticles PRIVATE ${XPSDK_DIR}/CHeaders/XPLM)

# Only X-Plane 12.0+ APIs (XPLM400), so the plugin loads in any X-Plane 12.
target_compile_definitions(XPParticles PRIVATE
    XPLM200=1 XPLM210=1 XPLM300=1 XPLM301=1 XPLM302=1 XPLM303=1 XPLM400=1)

if(WIN32)
    set(XPP_PLATFORM_DIR win_x64)
    target_compile_definitions(XPParticles PRIVATE IBM=1 WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(XPParticles PRIVATE ${XPSDK_DIR}/Libraries/Win/XPLM_64.lib)
    if(MSVC)
        # Static runtime: no Visual C++ redistributable needed on the user's PC.
        set_property(TARGET XPParticles PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
        target_compile_options(XPParticles PRIVATE /W4 /permissive-)
    endif()
elseif(APPLE)
    message(FATAL_ERROR "macOS is not supported: X-Plane does not allow plugin 3D drawing under Metal.")
else()
    set(XPP_PLATFORM_DIR lin_x64)
    target_compile_definitions(XPParticles PRIVATE LIN=1)
    target_compile_options(XPParticles PRIVATE -fvisibility=hidden -Wall -Wextra)
    target_link_libraries(XPParticles PRIVATE ${CMAKE_DL_LIBS})
    # XPLM symbols are resolved by X-Plane at load time.
    target_link_options(XPParticles PRIVATE -static-libstdc++ -static-libgcc)
endif()

# Output in X-Plane's "fat plugin" layout: build/XPParticles/<platform>/XPParticles.xpl
# ($<0:> stops multi-config generators from adding a Release/ subfolder.)
set(XPP_OUT ${CMAKE_BINARY_DIR}/XPParticles)
set_target_properties(XPParticles PROPERTIES
    PREFIX ""
    SUFFIX ".xpl"
    OUTPUT_NAME XPParticles
    LIBRARY_OUTPUT_DIRECTORY ${XPP_OUT}/${XPP_PLATFORM_DIR}$<0:>
    RUNTIME_OUTPUT_DIRECTORY ${XPP_OUT}/${XPP_PLATFORM_DIR}$<0:>)

add_custom_command(TARGET XPParticles POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/config/XPParticles.ini ${XPP_OUT}/XPParticles.ini)
