cmake_minimum_required(VERSION 3.21)
project(XPParticles VERSION 0.8.16 LANGUAGES CXX)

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
if(WIN32)
    set(XPP_PLATFORM_DIR win_x64)
    set(XPP_CORE_SUFFIX ".dll")
elseif(APPLE)
    message(FATAL_ERROR "macOS is not supported: X-Plane does not allow plugin 3D drawing under Metal.")
else()
    set(XPP_PLATFORM_DIR lin_x64)
    set(XPP_CORE_SUFFIX ".so")
endif()

# Output in X-Plane's "fat plugin" layout: build/XPParticles/<platform>/
# ($<0:> stops multi-config generators from adding a Release/ subfolder.)
set(XPP_OUT ${CMAKE_BINARY_DIR}/XPParticles)

# Settings shared by both plugin binaries.
function(xpp_plugin_target target output_name suffix)
    target_include_directories(${target} PRIVATE ${XPSDK_DIR}/CHeaders/XPLM)
    # Only X-Plane 12.0+ APIs (XPLM400), so the plugin loads in any X-Plane 12.
    target_compile_definitions(${target} PRIVATE
        XPLM200=1 XPLM210=1 XPLM300=1 XPLM301=1 XPLM302=1 XPLM303=1 XPLM400=1)
    if(WIN32)
        target_compile_definitions(${target} PRIVATE IBM=1 WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
        target_link_libraries(${target} PRIVATE ${XPSDK_DIR}/Libraries/Win/XPLM_64.lib)
        if(MSVC)
            # Static runtime: no Visual C++ redistributable needed on the user's PC.
            set_property(TARGET ${target} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
            target_compile_options(${target} PRIVATE /W4 /permissive-)
        endif()
    else()
        target_compile_definitions(${target} PRIVATE LIN=1)
        target_compile_options(${target} PRIVATE -fvisibility=hidden -Wall -Wextra)
        target_link_libraries(${target} PRIVATE ${CMAKE_DL_LIBS})
        # XPLM symbols are resolved by X-Plane at load time.
        target_link_options(${target} PRIVATE -static-libstdc++ -static-libgcc)
    endif()
    set_target_properties(${target} PROPERTIES
        PREFIX ""
        SUFFIX ${suffix}
        OUTPUT_NAME ${output_name}
        LIBRARY_OUTPUT_DIRECTORY ${XPP_OUT}/${XPP_PLATFORM_DIR}$<0:>
        RUNTIME_OUTPUT_DIRECTORY ${XPP_OUT}/${XPP_PLATFORM_DIR}$<0:>)
endfunction()

# The real plugin. Loaded by the loader below from a temporary copy, so a new
# build can replace it while X-Plane runs (Plugins > XPParticles > Reload plugin).
add_library(XPParticlesCore MODULE
    src/main.cpp
    src/gl_loader.cpp
    src/log.cpp
    src/renderer.cpp
    src/settings.cpp
    src/sim_state.cpp
    src/snow_haze.cpp
    src/weather_test.cpp
    src/survey.cpp
    src/particle_rain.cpp
    src/aircraft_lights.cpp
    src/updater.cpp)
xpp_plugin_target(XPParticlesCore XPParticles_core ${XPP_CORE_SUFFIX})
target_compile_definitions(XPParticlesCore PRIVATE XPP_VERSION="${PROJECT_VERSION}")
if(WIN32)
    target_link_libraries(XPParticlesCore PRIVATE winhttp)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(XPParticlesCore PRIVATE Threads::Threads)
endif()

# What X-Plane loads: a small loader that forwards to the core.
add_library(XPParticles MODULE src/loader.cpp)
xpp_plugin_target(XPParticles XPParticles ".xpl")
add_dependencies(XPParticles XPParticlesCore)

add_custom_command(TARGET XPParticles POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/config/XPParticles.ini ${XPP_OUT}/XPParticles.ini)
