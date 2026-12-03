# Build profiles

A profile is a named set of build options. Profiles change nothing in the default firmware of any radio:
they are additional presets in `CMakePresets.json`, for radios that are short of flash or RAM, or that are
used without the on-radio menus.

| Profile | Options | For |
|---|---|---|
| (default) | everything on | the firmware as released |
| `lite` | `LUA=NO LUA_MIXER=NO MULTIMODULE=NO DSMP=NO HELI=NO GHOST=NO` | small radios flown with simple models: the full menus, no scripts |
| `headless` | `lite` + `GUI=NO` | a radio with no screen, or one configured entirely from outside |

```bash
cmake --preset x7-lite
cmake --build build/x7-lite --target firmware
```

Presets exist for `x7`, `x7access`, `x9dp`, `x9dp2019` and `pocket`, as `<radio>-lite` and
`<radio>-headless`. A profile is two lines to add for another radio: a preset that inherits the radio and
`profile-lite` or `profile-headless`.

## What each switch is worth

FrSky QX7 (`-DPCB=X7`, 512 KB of flash, 128 KB of RAM), each option switched off on its own
(`tools/build-options.sh "-DPCB=X7"`):

| Option off | Flash | Saved | Static RAM saved |
|---|---|---|---|
| (default build) | 521,136 | | |
| `LUA` (and `LUA_MIXER`) | 369,912 | 151,224 | 11,644 |
| `MULTIMODULE` and `DSMP` | 492,508 | 28,628 | 312 |
| `MULTIMODULE` | 496,464 | 24,672 | 284 |
| `CROSSFIRE` | 514,168 | 6,968 | 116 |
| `AUDIO` | 515,440 | 5,696 | 1,696 |
| `GVARS` | 516,380 | 4,756 | 4 |
| `FLIGHT_MODES` | 517,440 | 3,696 | 0 |
| `LUA_MIXER` only | 517,504 | 3,632 | 0 |
| `GHOST` | 517,976 | 3,160 | 4 |
| `HELI` | 519,344 | 1,792 | 8 |
| `PPM` | 520,248 | 888 | 12 |
| `SBUS` | 520,504 | 632 | 4 |
| **`lite` profile** | **338,532** | **182,604** | 11,968 |
| **`headless` profile** | **238,796** | **282,340** | 12,600 |

Flash is what the options return. Static RAM barely moves except for Lua, because the model is held in
arrays sized for the largest model whatever is built.

## Without a GUI

`GUI=NO` needs `LUA=NO` (the Lua API draws on the LCD). What the radio does with nothing to show it on is in
`radio/src/gui/none/nogui.cpp`:

- start-up checks: the RF stays off until the throttle is idle and the switches are in place; the other
  checks are announced and passed;
- notices: a sound by urgency, and the error LED for warnings;
- shutdown with the model still powered: a long press of the power switch is the confirmation;
- USB mode "ask": joystick.

Such a radio is set up from outside: by editing the model files on the SD card, or through a configurator
over a link.

## Keeping profiles working

`tools/build-options.sh` builds every option off on its own, the `lite` set and `GUI=NO`, and runs in CI
(`.github/workflows/build_options.yml`). The `e2e-radio` tests run the firmware with `LUA=NO` and with
`GUI=NO`.
