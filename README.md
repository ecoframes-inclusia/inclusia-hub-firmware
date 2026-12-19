# Inclusia Hub: firmware

The firmware of **Inclusia Hub**, a multilingual film-screening system by EcoFrames non-profit organisation. A cinema shows one
film; every viewer can choose the version they need (the original mix, a dub, audio description, a version for children).
Designed for Auracast™-ready receivers such as headsets, earbuds, hearing aids and cochlear implants, and for
smartphones on the venue's Wi-Fi. Used so far with smartphones over Wi-Fi and one Auracast speaker.

> ## Project under development: release candidate, not yet delivered
> - This firmware runs on development boards. The Inclusia Hub boards it is meant for are **release candidates, not yet
>   delivered**. Interfaces, settings and documents can still change.
> - It is **not certified**: no Bluetooth qualification, no Auracast licence, no radio, EMC or safety approval. If you
>   put it in a product, that work is yours.
> - **Control over the network needs a PIN that you set** on the microSD card; until then the network can only read.
>   Nothing is encrypted. Read [SECURITY.md](SECURITY.md) before you connect the hub to a network.
> - It comes without any warranty (see the [licence](LICENSE)).

```
Laptop (film player) --USB audio, 4 / 8 / 16 channels--> ESP32-P4 hub --I2S or TDM + UART--> ESP32-S31 boards --> Auracast broadcasts
                                                           |   \--SPI--> second ESP32-P4: encodes the smartphone streams (optional)
                                                           |   \--UART-> third ESP32-P4: touchscreen panel (optional)
                                                           \--Ethernet--> Opus/RTP multicast --> venue Wi-Fi --> smartphones
```

## What is here
| Folder | What |
|---|---|
| `fw-p4-hub/` | the hub (ESP32-P4): USB sound card, audio router, links to the transmitters, control API, touchscreen, smartphone streams |
| `fw-s31-tx/` | the transmitter (ESP32-S31): audio in, drift correction, LC3, named Auracast broadcasts (up to four film versions per board, in two broadcasts) |
| `fw-s31-monitor/` | a receiver (ESP32-S31) that counts lost packets of each broadcast |
| `fw-p4-enc/` | the encoder (a second ESP32-P4): up to 16 Opus streams for smartphones |
| `fw-p4-panel/`, `fw-p4-panelwire/` | the touchscreen on its own ESP32-P4, and a wire test for its link |
| `common/components/` | shared components, mostly plain C with tests that run on a PC |
| `tests/host/` | the PC tests |
| `docs/` | the interfaces: [start here](docs/README.md) |
| `tools/` | [build.py](tools/build.py) (firmware), [test_host.py](tools/test_host.py) (PC tests), `versions.lock` (the toolchain) |

Not here: the apps for smartphones, operators and the film player. The hub's own web page is therefore a placeholder; every
function is reachable through the [control API](docs/control-api.md).

## Run the tests on a PC
You need CMake 3.20 or newer, Ninja, a C compiler (GCC or Clang; on Windows for example w64devkit) and Python 3.10.

```
python tools/test_host.py
```

## Build the firmware
1. Install [ESP-IDF](https://docs.espressif.com/projects/esp-idf/en/latest/) at the commit in `tools/versions.lock`. It
   is a development version, because the ESP32-S31 and the Bluetooth fixes need it; this firmware is built for that commit.
2. In a terminal where ESP-IDF is active (`export.sh` or `export.ps1`):

```
python tools/build.py fw-s31-tx build
python tools/build.py fw-s31-tx -v role_b build            # the second transmitter
python tools/build.py fw-p4-hub build
python tools/build.py fw-p4-hub -v mcast,rev_lt_v3 build   # smartphone streams, for an ESP32-P4 older than revision 3
python tools/build.py fw-p4-hub -p COM5 flash monitor
```

`-v` adds settings files: `sdkconfig.variant.<name>` in the project's folder; the first lines of each say what it is for.
Many of them are for bench tests only and say so. The first build downloads components from the ESP Component Registry.

Boards used in development: Waveshare ESP32-P4-Module-DEV-KIT and Espressif ESP32-S31 boards. Wiring:
[docs/hardware/wiring.md](docs/hardware/wiring.md). Check every pin before you power the boards.

## USB identifiers
The USB sound card uses Espressif's vendor ID 0x303A with the product IDs 0x8201 to 0x8206. They are for development
only and are not registered for this project. **Use your own IDs in anything you give to others**
(`CONFIG_HUB_USB_VID`, `CONFIG_HUB_USB_PID`).

## Licences
Firmware, tests and tools: Apache-2.0. Documents: CC BY-SA 4.0. Some files come from other projects and keep their own
licences: [NOTICE](NOTICE) and [REUSE.toml](REUSE.toml) list them. A few components that the build downloads
(`esp_audio_codec`, `esp_asrc`, `esp_audio_effects`) may be used **only on Espressif chips**; they are not in this repository.

Keep this line with every copy: **"Based on Inclusia Hub by EcoFrames non-profit organisation,
https://github.com/ecoframes-inclusia"**. The names and the logo are not covered by the licences: [TRADEMARKS.md](TRADEMARKS.md).

## Contact
[CONTRIBUTING.md](CONTRIBUTING.md), [SECURITY.md](SECURITY.md), [CITATION.cff](CITATION.cff), info@ecoframes.gr.

Bluetooth® and Auracast™ are trademarks of Bluetooth SIG, Inc. This open-source project is not qualified or licensed by the
Bluetooth SIG. Espressif and ESP32 are trademarks of Espressif Systems.
