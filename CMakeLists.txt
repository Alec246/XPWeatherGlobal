cmake_minimum_required(VERSION 3.16)
project(ECMWFWeather C)

# -----------------------------------------------------------------------------
# ECMWF Live Weather - X-Plane 12 plugin build
#
# Produces a "fat" plugin laid out the way X-Plane expects:
#
#   ECMWFWeather/
#     64/
#       win.xpl   (Windows)
#       mac.xpl   (macOS)
#       lin.xpl   (Linux)
#
# Copy the resulting ECMWFWeather/ folder into
#   <X-Plane 12>/Resources/plugins/
# and place the tools/wxfetch sidecar under ECMWFWeather/tools/ (see README).
#
# You must download the X-Plane SDK and unzip it into ./SDK so that
# ./SDK/CHeaders and ./SDK/Libraries exist. See SDK/README.md.
# -----------------------------------------------------------------------------

set(CMAKE_C_STANDARD 11)

set(XPSDK_DIR "${CMAKE_SOURCE_DIR}/SDK" CACHE PATH "Path to the X-Plane SDK")

if(NOT EXISTS "${XPSDK_DIR}/CHeaders")
    message(FATAL_ERROR
        "X-Plane SDK headers not found at ${XPSDK_DIR}/CHeaders. "
        "Download the SDK and unzip it into ./SDK (see SDK/README.md).")
endif()

set(PLUGIN_NAME ECMWFWeather)

add_library(${PLUGIN_NAME} MODULE
    src/plugin.c
    src/wxgrid.c
    src/weather_apply.c
    src/downloader.c
    src/gui.c
    src/mapwin.c)

target_include_directories(${PLUGIN_NAME} PRIVATE
    "${XPSDK_DIR}/CHeaders/XPLM"
    "${XPSDK_DIR}/CHeaders/Widgets")

# SDK feature levels. XPLM420 unlocks the weather-set API (X-Plane 12.1.0+),
# which is required for injection. The plugin still builds below it but reports
# the API as unavailable at runtime.
target_compile_definitions(${PLUGIN_NAME} PRIVATE
    XPLM200=1 XPLM210=1 XPLM300=1 XPLM301=1 XPLM303=1
    XPLM400=1 XPLM410=1 XPLM420=1)

# Exactly one of APL / IBM / LIN must be 1; the others 0.
if(WIN32)
    target_compile_definitions(${PLUGIN_NAME} PRIVATE APL=0 IBM=1 LIN=0)
    set(XP_PLATFORM_DIR "64")
    set(XP_PLATFORM_NAME "win")
    target_link_libraries(${PLUGIN_NAME}
        "${XPSDK_DIR}/Libraries/Win/XPLM_64.lib"
        "${XPSDK_DIR}/Libraries/Win/XPWidgets_64.lib")
elseif(APPLE)
    target_compile_definitions(${PLUGIN_NAME} PRIVATE APL=1 IBM=0 LIN=0)
    set(XP_PLATFORM_DIR "64")
    set(XP_PLATFORM_NAME "mac")
    set(CMAKE_OSX_ARCHITECTURES "x86_64;arm64") # universal binary for XP12
    find_library(XPLM_FRAMEWORK XPLM "${XPSDK_DIR}/Libraries/Mac")
    find_library(XPWIDGETS_FRAMEWORK XPWidgets "${XPSDK_DIR}/Libraries/Mac")
    target_link_libraries(${PLUGIN_NAME} ${XPLM_FRAMEWORK} ${XPWIDGETS_FRAMEWORK})
    find_package(Threads REQUIRED)
    target_link_libraries(${PLUGIN_NAME} Threads::Threads)
    # Plugins must allow symbols to be resolved at load time.
    target_link_options(${PLUGIN_NAME} PRIVATE
        -Wl,-flat_namespace -Wl,-undefined,dynamic_lookup)
else() # Linux
    target_compile_definitions(${PLUGIN_NAME} PRIVATE APL=0 IBM=0 LIN=1)
    set(XP_PLATFORM_DIR "64")
    set(XP_PLATFORM_NAME "lin")
    target_compile_options(${PLUGIN_NAME} PRIVATE -fPIC -fvisibility=hidden)
    find_package(Threads REQUIRED)
    target_link_libraries(${PLUGIN_NAME} Threads::Threads)
    # On Linux the XPLM symbols are resolved by X-Plane at load time, so we do
    # NOT link against the SDK's stub .so (that would add a runtime DT_NEEDED
    # that X-Plane can't satisfy). GNU ld allows undefined symbols in a shared
    # object by default, which is exactly what we want.
endif()

# Name and place the output as <plugin>/64/<platform>.xpl.
set_target_properties(${PLUGIN_NAME} PROPERTIES
    PREFIX ""
    OUTPUT_NAME "${XP_PLATFORM_NAME}"
    SUFFIX ".xpl"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/${PLUGIN_NAME}/${XP_PLATFORM_DIR}"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/${PLUGIN_NAME}/${XP_PLATFORM_DIR}")
