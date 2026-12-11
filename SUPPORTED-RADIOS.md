# Supported radios

**UltraEdge is made for any EdgeTX radio.** The firmware is EdgeTX with the UltraEdge companion overlay built in, so
it builds for every radio EdgeTX supports. This page lists every radio with a ready-made build.

Firmware [**v1.3.1**](https://github.com/50UR4V/edgetx-ue/releases/latest) has a file for every radio below (app
**1.8.2**, Google Play). It is built on the EdgeTX main line; EdgeTX converts each model the first time it loads it and
keeps a `.bak` copy. Back up your SD card before you flash. Tested in flight on RadioMaster Pocket, Zorro, TX16S and
FrSky QX7. A community pilot tested the FrSky X9D Plus and reported back. The previous firmware, [v1.3.0](https://github.com/50UR4V/edgetx-ue/releases/tag/v1.3.0), is on the same
base; [v1.2.2](https://github.com/50UR4V/edgetx-ue/releases/tag/v1.2.2) is built on EdgeTX 3.0-dev.
Want another language or build option? Build your own file with the [firmware builder](https://github.com/50UR4V/ultraedge-firmware-builder).

**Wireless** (UltraEdge wireless module, Bluetooth): the module sits in the radio's module bay, or on a serial port
inside the radio (AUX1), which keeps the bay free for an RF module. The **Wireless** column below says what each file
supports; see the [manual](https://github.com/50UR4V/UltraEdge-app/blob/main/UserManual/16-wireless.md). Since v1.3.1
every radio with an AUX port has the AUX link in its file, dormant until you set AUX1 to UltraEdge. On radios marked
**wireless mod**, a module soldered to the Bluetooth module's UART becomes AUX1 (no Bluetooth trainer): build that file
with the [firmware builder](https://github.com/50UR4V/ultraedge-firmware-builder) ("Wireless mod"). The QX7's is
ready-made (`-auxmod` file). Other radios with a module bay get the bay link later.

## Build key

**Build** says which firmware you get:
- **Companion**: the radio's own model and radio-settings menus are removed and live in the app. The radio still
  flies, shows its main view and lets you pick a model. Used on every black-and-white screen radio, because those
  radios have 512 KB–1 MB of flash and the full menus plus UltraEdge don't fit on most of them.
- **Full**: all of EdgeTX's own menus stay, and the app works alongside them. Used on every colour-screen radio.
- `.uf2` radios (H750 chip) flash a `.uf2` file instead of a `.bin`.

## Radios

**56 radios with a ready-made build.** The FrSky ETHOS radios have no EdgeTX target (see the notes).

| Radio | MCU · flash | Screen | Build | Wireless |
|---|---|---|---|---|
| BETAFPV LiteRadio 3 Pro | STM32 F205xE · 512 KB | 128×64 mono | Companion (.bin) | Later |
| Fatfish F16 | STM32 F429xI · 2 MB | Colour | Full (.bin) | AUX1 (port in the radio) |
| FlySky Elysium EL18 | STM32 F429xI · 2 MB | Colour | Full (.bin) | Later |
| FlySky Nirvana NV14 | STM32 F429xI · 2 MB | Colour | Full (.bin) | Later |
| FlySky Noble NB4+ | STM32 F429xI · 2 MB | Colour | Full (.bin) | Later |
| FlySky PA01 | STM32 H750xB · 8 MB QSPI | Colour | Full (.uf2) | Later |
| FlySky Paladin PL18 | STM32 F429xI · 2 MB | Colour | Full (.bin) | Later |
| FlySky Paladin PL18EV | STM32 F429xI · 2 MB | Colour | Full (.bin) | Later |
| FlySky Paladin PL18U | STM32 F429xI · 2 MB | Colour | Full (.bin) | Later |
| FlySky ST16 | STM32 H750xB · 8 MB QSPI | Colour | Full (.uf2) | Later |
| FrSky Horus X10 / X10S | STM32 F429xI · 2 MB | Colour | Full (.bin) | AUX1 (port in the radio) |
| FrSky Horus X10 / X10S Express | STM32 F429xI · 2 MB | Colour | Full (.bin) | Self-build: wireless mod (AUXMOD), a module on the Bluetooth UART as AUX1, no Bluetooth trainer |
| FrSky Horus X12S | STM32 F429xI · 2 MB | Colour | Full (.bin) | AUX1 (port in the radio) |
| FrSky Tandem X18 / X18S / X18SE | — | Colour | None (runs FrSky ETHOS only) | — |
| FrSky Tandem X20 / X20S / X20 HD (Horus X20 family) | — | Colour | None (runs FrSky ETHOS only) | — |
| FrSky Twin X14 / X14S / X14RS | — | Colour | None (runs FrSky ETHOS only) | — |
| FrSky Twin X-Lite / X-Lite S / X-Lite RII | — | Colour | None (runs FrSky ETHOS only) | — |
| FrSky Taranis Q X7 / Q X7S | STM32 F205xE · 512 KB | 128×64 mono | Companion (.bin) | Bay link (JR bay) with the model's Internal RF Off; a modified QX7 (`-auxmod` file): AUX1 too |
| FrSky Taranis Q X7 ACCESS | STM32 F407xE · 512 KB | 128×64 mono | Companion (.bin) | Self-build: wireless mod (AUXMOD), a module on the Bluetooth UART as AUX1, no Bluetooth trainer |
| FrSky Taranis X-Lite | STM32 F205xE · 512 KB | 128×64 mono | Companion (.bin) | Self-build: wireless mod (AUXMOD), a module on the Bluetooth UART as AUX1, no Bluetooth trainer |
| FrSky Taranis X-Lite S / Pro | STM32 F205xE · 512 KB | 128×64 mono | Companion (.bin) | Self-build: wireless mod (AUXMOD), a module on the Bluetooth UART as AUX1, no Bluetooth trainer |
| FrSky Taranis X9 Lite | STM32 F205xE · 512 KB | 128×64 mono | Companion (.bin) | Later |
| FrSky Taranis X9 Lite S | STM32 F205xE · 512 KB | 128×64 mono | Companion (.bin) | Self-build: wireless mod (AUXMOD), a module on the Bluetooth UART as AUX1, no Bluetooth trainer |
| FrSky Taranis X9D | STM32 F205xE · 512 KB | 212×64 mono | Companion (.bin) | AUX1 = the battery-bay serial port (RS-232 levels: needs an inverter) |
| FrSky Taranis X9D Plus | STM32 F205xE · 512 KB | 212×64 mono | Companion (.bin) | AUX1 = the battery-bay serial port (RS-232 levels: needs an inverter) |
| FrSky Taranis X9D Plus 2019 | STM32 F407xE · 512 KB | 212×64 mono | Companion (.bin) | Self-build: wireless mod (AUXMOD), a module on the Bluetooth UART as AUX1, no Bluetooth trainer |
| FrSky Taranis X9E | STM32 F407xE · 512 KB | 212×64 mono | Companion (.bin) | AUX1 (port in the radio) |
| HelloRadioSky V12 | STM32 H750xB · 8 MB QSPI | Colour | Full (.uf2) | AUX1 (3-pin header) |
| HelloRadioSky V14 | STM32 F407xG · 1 MB | 128×64 mono | Companion (.bin) | AUX1 (port in the radio) |
| HelloRadioSky V14 LCD | STM32 F407xG · 1 MB | 128×64 mono | Companion (.bin) | AUX1 (port in the radio) |
| HelloRadioSky V16 | STM32 F429xI · 2 MB | Colour | Full (.bin) | AUX1 (port in the radio) |
| iFlight Commando 14 | STM32 H750xB · 8 MB QSPI | Colour | Full (.uf2) | Later |
| iFlight Commando 8 | STM32 F407xE · 512 KB | 128×64 mono | Companion (.bin) | Later |
| Jumper Bumblebee | STM32 F407xG · 1 MB | 128×64 mono | Companion (.bin) | AUX1 (port in the radio) |
| Jumper T-Lite (v1) | STM32 F205xE · 512 KB | 128×64 mono | Companion (.bin) | Later |
| Jumper T-Pro (v1) | STM32 F205xE · 512 KB | 128×64 mono | Companion (.bin) | Later |
| Jumper T-Pro S | STM32 F407xG · 1 MB | 128×64 mono | Companion (.bin) | Later |
| Jumper T-Pro V2 | STM32 F407xE · 512 KB | 128×64 mono | Companion (.bin) | Later |
| Jumper T12 / T12 Pro | STM32 F205xE · 512 KB | 128×64 mono | Companion (.bin) | Later |
| Jumper T12 MAX | STM32 F407xG · 1 MB | 128×64 mono | Companion (.bin) | Later |
| Jumper T14 | STM32 F407xG · 1 MB | 128×64 mono | Companion (.bin) | Later |
| Jumper T15 | STM32 F429xI · 2 MB | Colour | Full (.bin) | AUX1 (port in the radio) |
| Jumper T15 Pro | STM32 H750xB · 8 MB QSPI | Colour | Full (.uf2) | Later |
| Jumper T16 | STM32 F429xI · 2 MB | Colour | Full (.bin) | AUX1 (port in the radio) |
| Jumper T18 | STM32 F429xI · 2 MB | Colour | Full (.bin) | AUX1 (port in the radio) |
| Jumper T20 | STM32 F407xE · 512 KB | 128×64 mono | Companion (.bin) | Later |
| Jumper T20 V2 | STM32 F407xG · 1 MB | 128×64 mono | Companion (.bin) | Later |
| Jumper T22 | STM32 H750xB · 8 MB QSPI | Colour | Full (.uf2) | Later |
| RadioMaster Boxer | STM32 F407xG · 1 MB | 128×64 mono | Companion (.bin) | AUX1 (port in the radio) |
| RadioMaster GX12 | STM32 F407xG · 1 MB | 128×64 mono | Companion (.bin) | AUX1 (port in the radio) |
| RadioMaster GX15 | STM32 H750xB · 8 MB QSPI | Colour | Full (.uf2) | AUX1 (port in the radio) |
| RadioMaster MT12 | STM32 F407xG · 1 MB | 128×64 mono | Companion (.bin) | AUX1 (port in the radio) |
| RadioMaster Pocket | STM32 F407xE · 512 KB | 128×64 mono | Companion (.bin) | Bay link (nano bay) + AUX1 |
| RadioMaster T8 Pro / T8 Lite | STM32 F205xE · 512 KB | 128×64 mono | Companion (.bin) | Later |
| RadioMaster TX12 | STM32 F205xE · 512 KB | 128×64 mono | Companion (.bin) | Later |
| RadioMaster TX12 MKII | STM32 F407xE · 512 KB | 128×64 mono | Companion (.bin) | AUX1 (port in the radio) |
| RadioMaster TX15 | STM32 H750xB · 8 MB QSPI | Colour | Full (.uf2) | AUX1 (port in the radio) |
| RadioMaster TX16S / TX16S MKII | STM32 F429xI · 2 MB | Colour | Full (.bin) | Bay link (JR bay) + AUX1 |
| RadioMaster TX16S MK3 | STM32 H750xB · 8 MB QSPI | Colour | Full (.uf2) | AUX1 (port in the radio) |
| RadioMaster Zorro | STM32 F407xE · 512 KB | 128×64 mono | Companion (.bin) | Bay link (nano bay) + AUX1 |

Notes:
- **FrSky Q X7 vs Q X7 ACCESS are different radios** (STM32F205 vs STM32F407). Flash the file for your model.
- **FrSky ETHOS radios** (Tandem X18 and X20 families, Twin X14 and X-Lite) have no EdgeTX target, so there is no
  UltraEdge build for them. The older Horus X10 / X10S / X12S do run EdgeTX and are listed above.
- **Wireless "Later":** the bay link reaches other radios with a module bay in a later release. Radios whose spare
  serial port needs new pin settings get the wireless mod one at a time, as pilots confirm the pads.
- **X9D / X9D Plus (2014):** their AUX1 is the battery-bay serial port, at RS-232 levels; a module needs an inverter
  between them.
- RadioMaster TX16S and TX16S MKII use the same firmware. The TX16S MK3 is a different radio with its own `.uf2`.
- Radios that EdgeTX added after v1.2.2's base (`90bbce17`) aren't built yet. v1.3.x is on the EdgeTX main line;
  new radios are added after testing.


## Check your radio after flashing

A bench check of about 20 minutes before your first flight.

**Before you start:** back up your SD card and your current firmware. Bench-test only, **props off**. On a
Companion build the radio's own menus are gone; to get them back, flash stock EdgeTX again.

1. **Flash** the file for your radio from the firmware release (EdgeTX Buddy, or the bootloader). Flashing guide:
   `FLASHING.md` on the release.
2. **Version page:** the radio shows `ultraedge-<your radio>` and `UE 1.2.2` (`UE 1.3.0` on the beta). On a Companion build, open any menu:
   the "settings are in the UltraEdge app" screen shows the same version, git and date.
3. **Connect the app:** plug the phone in by USB and open UltraEdge. It connects and shows live channels.
4. **Edit and save a model:** change something small (a mix weight or a model name), save, and check it on the
   radio. Then change it back.
5. **Telemetry:** with a receiver bound, the app's telemetry screen shows live values (RSSI, voltage).
6. **Calibration:** run the app's calibration wizard (System › Hardware › Calibration). Sticks and pots read correctly after.

**Something wrong?** Open a GitHub issue at **[50UR4V/UltraEdge-app](https://github.com/50UR4V/UltraEdge-app/issues)**
titled `Problem: <radio name>`. Paste:
- the full contents of the `.txt` file that sits next to the firmware you flashed (it holds FW, VERS, GIT#, DATE and
  the SHA-256),
- which of steps 1–6 passed, and anything that didn't,
- your app version (System › About and licences) and phone model.
