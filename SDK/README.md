# X-Plane SDK goes here

This folder is where the X-Plane SDK must live for the build to work. The SDK
itself is **not** committed to this repo (it has its own license and is large),
so you download it and unzip it here.

## Steps

1. Download the SDK from the X-Plane Developer site:
   <https://developer.x-plane.com/sdk/plugin-sdk-downloads/>
   (Get the latest version — X-Plane 12 plugins use the XPLM400 feature set.)

2. Unzip it so that this directory ends up looking like:

   ```
   SDK/
     CHeaders/
       XPLM/        <- XPLMDataAccess.h, XPLMProcessing.h, ...
       Widgets/
       XPLM/...
     Libraries/
       Win/         <- XPLM_64.lib, XPWidgets_64.lib
       Mac/         <- XPLM.framework, XPWidgets.framework
       (Linux needs no import library)
   ```

3. Build from the repo root:

   ```
   cmake -B build -S .
   cmake --build build
   ```

   The plugin is written to `build/ECMWFWeather/64/<platform>.xpl`.

> This starter was last verified against X-Plane SDK **4.4.0** (XPLM420-capable;
> the build defaults to the XPLM400 feature set for broad XP12 compatibility).
