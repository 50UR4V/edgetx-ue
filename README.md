# edgetx-ue — EdgeTX with the UltraEdge companion overlay

[![License: GPL v2](https://img.shields.io/badge/License-GPL%20v2-blue.svg)](LICENSE) [![Protocol: MIT](https://img.shields.io/badge/UE%20Protocol-MIT-yellow.svg)](https://github.com/50UR4V/ue-protocol)

This is [EdgeTX](https://github.com/EdgeTX/edgetx) plus the UltraEdge companion overlay. It lets the **UltraEdge**
Android app, connected over USB (or Bluetooth through an UltraEdge wireless module), edit supported model and radio settings, show telemetry and run Lua tools. The radio
runs the control loop and validates every setting it saves. Unplug the phone and the radio keeps flying exactly as
EdgeTX does. With the overlay compiled out, the build is byte-for-byte identical to upstream EdgeTX.

New here? Start at [ultraedge.app](https://ultraedge.app).

<p align="center"><img src="screenshots/UE_IMG3.jpeg" alt="Phone mounted on a RadioMaster Pocket running this firmware, showing a Lua telemetry screen" width="420"></p>

<table>
  <tr>
    <td width="50%"><img src="screenshots/UE_IMG4.jpeg" alt="Home dashboard — RSSI, battery, timer"><br><sub>Home dashboard: RSSI, battery, timer, model.</sub></td>
    <td width="50%"><img src="screenshots/UE_IMG2.jpeg" alt="Telemetry / OSD screen"><br><sub>Your radio's telemetry screens on the phone.</sub></td>
  </tr>
</table>

## Download
Get the `.bin` (or `.uf2` for H750 radios) for your radio from **[Releases](../../releases)** and follow `FLASHING.md` in that release.

- **v1.3.1** (Latest), for app 1.8.2: files for every radio in
  [`SUPPORTED-RADIOS.md`](SUPPORTED-RADIOS.md), plus the QX7 `-auxmod` file. Adds radio settings in the app, the AUX
  link on every radio with an AUX port, and a steadier start-up and shutdown.
- **v1.3.0**, for app 1.8.1: built on the EdgeTX main line; adds the radio's protection of a live model, start-up
  checks on the phone and Baylink pairing on the radio.
- **v1.2.2**, for app 1.7.1 and later: files for 56 EdgeTX radios (companion build on
  black-and-white radios, full build on colour radios). Wireless in the module bay (nano bay on the Pocket and Zorro, JR
  bay on the TX16S; on the QX7 with the model's Internal RF Off) and on AUX1 where the radio has it; a modified QX7 has
  its own `-auxmod` file ([manual](https://github.com/50UR4V/UltraEdge-app/blob/main/UserManual/16-wireless.md)).
- **v1.1.2.4**: full builds for Pocket, Zorro and QX7, if you want to keep the radio's own menus.

Tested in flight on RadioMaster Pocket, Zorro, TX16S and FrSky QX7 / QX7S (**not** the QX7 ACCESS). A community pilot
tested the FrSky X9D Plus and reported back.
Which to pick: [User Manual › Which version?](https://github.com/50UR4V/UltraEdge-app/blob/main/UserManual/README.md#which-version).


## Get the app
- **UltraEdge for EdgeTX RC Radios** (Google Play): https://play.google.com/store/apps/details?id=com.ultraedge.companion
- **iPhone:** in development; [sponsor the testing](https://github.com/sponsors/50UR4V) to get it to the App Store (planned February 2027, tentative).
- Manual, downloads (sound packs, Lua scripts) and support: https://github.com/50UR4V/UltraEdge-app
- UE Protocol (the open radio↔phone link): https://github.com/50UR4V/ue-protocol

Report problems in [UltraEdge-app issues](https://github.com/50UR4V/UltraEdge-app/issues). Include the radio's
Version page lines (FW, VERS, GIT#, DATE) and the app's diagnostics log.

## Build it yourself
The [UltraEdge firmware builder](https://github.com/50UR4V/ultraedge-firmware-builder) builds the release for your radio from a form on GitHub, free, with
nothing to install. [`BUILD-HOWTO.md`](BUILD-HOWTO.md) covers building by hand: GitHub Codespaces (in the browser) and
a local build (macOS Arm toolchain or the EdgeTX Docker image).

## Relationship to upstream EdgeTX
This fork tracks a pinned EdgeTX commit and adds one overlay: the `radio/src/thirdparty/ultraedge/` module plus
small `#if defined(USB_COMPANION)` hooks into audio, telemetry and USB. From v1.3.0 the base is the EdgeTX main line;
`EXPORT.txt` at the top of the tree names the exact source. We plan to keep rebasing onto EdgeTX and to
offer the hooks upstream.

## License
EdgeTX is licensed **GPL-2.0-only**. This fork is a derivative work under the same terms; the overlay files carry
`SPDX-License-Identifier: GPL-2.0-only`. The shared protocol codec (`protocol.h`/`protocol.cpp`) is MIT, which is
GPL-2.0 compatible. The complete corresponding source is in this repository; each release names its source tag. The
UltraEdge app is proprietary and separate from this firmware. See [`LICENSE`](LICENSE).

FrSky, RadioMaster, ExpressLRS and other product names are trademarks of their respective owners.
