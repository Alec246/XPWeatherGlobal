cmake_minimum_required(VERSION 3.16)
project(HelloXPlane C)

# -----------------------------------------------------------------------------
# HelloXPlane - X-Plane 12 plugin build
#
# Produces a "fat" plugin laid out the way X-Plane expects:
#
#   HelloXPlane/
#     64/
#       win.xpl   (Windows)
#       mac.xpl   (macOS)
#       lin.xpl   (Linux)
#
# Copy the resulting HelloXPlane/ folder into
#   <X-Plane 12>/Resources/plugins/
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

# The plugin is a shared library, but with the platform-specific name X-Plane
# loads (win/mac/lin .xpl).
add_library(HelloXPlane MODULE src/plugin.c)

target_include_directories(HelloXPlane PRIVATE
    "${XPSDK_DIR}/CHeaders/XPLM"
    "${XPSDK_DIR}/CHeaders/Widgets")

# Declare which SDK feature levels we use. XPLM400 = X-Plane 12-era APIs.
target_compile_definitions(HelloXPlane PRIVATE
    XPLM200=1 XPLM210=1 XPLM300=1 XPLM301=1 XPLM303=1 XPLM400=1)

# Exactly one of APL / IBM / LIN must be 1; the others 0.
if(WIN32)
    target_compile_definitions(HelloXPlane PRIVATE APL=0 IBM=1 LIN=0)
    set(XP_PLATFORM_DIR "64")
    set(XP_PLATFORM_NAME "win")
    target_link_libraries(HelloXPlane
        "${XPSDK_DIR}/Libraries/Win/XPLM_64.lib"
        "${XPSDK_DIR}/Libraries/Win/XPWidgets_64.lib")
elseif(APPLE)
    target_compile_definitions(HelloXPlane PRIVATE APL=1 IBM=0 LIN=0)
    set(XP_PLATFORM_DIR "64")
    set(XP_PLATFORM_NAME "mac")
    set(CMAKE_OSX_ARCHITECTURES "x86_64;arm64") # universal binary for XP12
    find_library(XPLM_FRAMEWORK XPLM "${XPSDK_DIR}/Libraries/Mac")
    find_library(XPWIDGETS_FRAMEWORK XPWidgets "${XPSDK_DIR}/Libraries/Mac")
    target_link_libraries(HelloXPlane ${XPLM_FRAMEWORK} ${XPWIDGETS_FRAMEWORK})
    # Plugins must allow symbols to be resolved at load time.
    target_link_options(HelloXPlane PRIVATE
        -Wl,-flat_namespace -Wl,-undefined,dynamic_lookup)
else() # Linux
    target_compile_definitions(HelloXPlane PRIVATE APL=0 IBM=0 LIN=1)
    set(XP_PLATFORM_DIR "64")
    set(XP_PLATFORM_NAME "lin")
    target_compile_options(HelloXPlane PRIVATE -fPIC -fvisibility=hidden)
    # On Linux the XPLM symbols are resolved by X-Plane at load time, so we do
    # NOT link against the SDK's stub .so (that would add a runtime DT_NEEDED
    # that X-Plane can't satisfy). GNU ld allows undefined symbols in a shared
    # object by default, which is exactly what we want.
endif()

# Name and place the output as <plugin>/64/<platform>.xpl.
set_target_properties(HelloXPlane PROPERTIES
    PREFIX ""
    OUTPUT_NAME "${XP_PLATFORM_NAME}"
    SUFFIX ".xpl"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/HelloXPlane/${XP_PLATFORM_DIR}"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/HelloXPlane/${XP_PLATFORM_DIR}")
