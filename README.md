# HelloXPlane — X-Plane 12 SDK starter plugin

A minimal, heavily-commented X-Plane 12 plugin you can read top to bottom to
learn the SDK, then extend. It touches the core APIs every plugin uses.

## What it does

When loaded into X-Plane it:

- Adds a **HelloXPlane → Toggle logging** item under the Plugins menu.
- Reads two datarefs (`sim/time/total_running_time_sec`, `sim/time/paused`).
- Runs a **flight loop** once per second; when logging is on it writes the
  current sim time to `Log.txt`.
- Logs the aircraft-loaded message as an example of message handling.

## The SDK in one screen

An X-Plane plugin is a native shared library (`.xpl`) that exports five C entry
points. X-Plane calls them over the plugin's lifetime:

| Entry point             | When it's called                        | Use it for                          |
|-------------------------|-----------------------------------------|-------------------------------------|
| `XPluginStart`          | Once, at load                           | name/sig/desc, one-time setup, menus |
| `XPluginEnable`         | Each time the plugin is enabled         | resolve datarefs, start flight loops |
| `XPluginDisable`        | Each time it's disabled                 | stop periodic work                   |
| `XPluginStop`           | Once, at unload                         | release everything                   |
| `XPluginReceiveMessage` | On sim/plugin messages                  | react to events (plane loaded, etc.) |

The functionality is split across **XPLM modules** (headers in
`SDK/CHeaders/XPLM/`). The most common ones:

- **XPLMDataAccess** — read/write the sim's state via *datarefs* (typed,
  string-named values). The backbone of most plugins.
- **XPLMProcessing** — *flight loops*: callbacks scheduled on the sim clock.
- **XPLMDisplay** — drawing and window/input handling.
- **XPLMGraphics** — OpenGL state, coordinate transforms, texture binding.
- **XPLMMenus** — add menus and items.
- **XPLMUtilities** — `XPLMDebugString` (Log.txt), commands, paths, sim version.
- **XPLMCamera**, **XPLMNavigation**, **XPLMScenery**, **XPLMPlugin**, plus the
  **Widgets** UI toolkit.

X-Plane 12-era modules worth knowing (all present in SDK 4.4.0):

- **XPLMInstance** — efficient instanced drawing of `.obj` models (register
  once, X-Plane draws them; replaces per-frame manual OpenGL drawing).
- **XPLMMap** — add your own layers to X-Plane's maps with icons/labels.
- **XPLMSound** — play in-memory audio buffers through X-Plane's FMOD system.
- **XPLMWeather** — read the X-Plane 12 enhanced weather system.

Two compile-time choices matter:

- **Platform macro** — exactly one of `APL` / `IBM` / `LIN` is `1`.
- **Feature macros** — `XPLM200`/`210`/`300`/`301`/`303`/`400`/`410`/`420` opt
  into newer API levels. `XPLM400` covers all of X-Plane 12; `XPLM410`/`420`
  add features from later XP12.1+ point releases (this SDK, 4.4.0, ships them).
  This starter builds at `XPLM400` for broad XP12 compatibility — bump the
  macros in `CMakeLists.txt` if you need newer calls.

## Build

You need the X-Plane SDK in `./SDK` first — see [`SDK/README.md`](SDK/README.md).

```sh
cmake -B build -S .
cmake --build build
```

Output: `build/HelloXPlane/64/<platform>.xpl`. Copy the `HelloXPlane/` folder
into `<X-Plane 12>/Resources/plugins/` and launch the sim. Watch `Log.txt` for
the `HelloXPlane:` lines.

> Verified: this builds cleanly against X-Plane SDK **4.4.0** and produces a
> valid Linux `.xpl` that exports the five `XPlugin*` entry points with the
> XPLM symbols left undefined (X-Plane resolves them at load).

## Layout

```
.
├── CMakeLists.txt      cross-platform build (win/mac/lin fat plugin)
├── src/plugin.c        the plugin — start here
├── SDK/                download the X-Plane SDK into here (gitignored)
└── README.md
```

## Next steps to learn more

- Register your own **command** (`XPLMCreateCommand` + handler) and bind it.
- Publish a **custom dataref** other plugins/aircraft can read.
- Draw a **window** with `XPLMCreateWindowEx` (XPLM300+).
- Explore **XPLMNavigation** to query the nav database.
- Draw a 3-D model with **XPLMInstance** instead of manual OpenGL.
