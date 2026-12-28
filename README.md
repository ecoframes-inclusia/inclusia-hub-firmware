<p align="center"><img src="images/inclusia-hub-cover.jpg" alt="Inclusia Hub, cinema accessibility, one screening for everyone. A black box with a touch screen showing live sound levels for 16 channels and four upright antennas. Six icons on the right: smartphone, headphones, hearing, subtitles, audio description and braille." width="100%"></p>

# Inclusia Hub: open firmware

[![Checks](https://github.com/ecoframes-inclusia/inclusia-hub-firmware/actions/workflows/checks.yml/badge.svg)](https://github.com/ecoframes-inclusia/inclusia-hub-firmware/actions/workflows/checks.yml)

**The open-source firmware of the Inclusia Hub, a modular audio-routing and wireless broadcast hub that makes a single cinema screening accessible at the same time to blind, Deaf, neurodivergent, multilingual and older audiences. The film plays once; every person hears the version they need on their own smartphone, Auracast™-ready earbuds or hearing aids, at their own volume and in sync with the picture.**

By [EcoFrames non-profit organisation](https://ecoframes.gr), Greece. The boards and the case are in our hardware repository,
[inclusia-hub-hardware](https://github.com/ecoframes-inclusia/inclusia-hub-hardware), and on our
[EasyEDA Spark 2027 project page](https://oshwlab.com/info765/project_vvfmarmk).

**Website:** [inclusia.ecoframes.gr](https://inclusia.ecoframes.gr/): the whole project, the boards and this firmware, in your browser.

> ## WARNING: project under development, release candidate v1.0.0-rc.1
> - This firmware runs today on the Inclusia Hub development prototype. The Inclusia Hub boards it is meant for are
>   **release candidates (v1.0.0-rc.1; the HALL Board and the P4 Card v1.0.0-rc.2, the Motherboard v1.0.0-rc.3)**, and their support in this
>   firmware is under development. A setting for the version of the HALL Board is planned.
>   Interfaces, settings and documents can still change.
> - **Not certified:** we make no claim of Bluetooth® qualification or Auracast™ certification, and there is no radio,
>   EMC or safety approval. If you put this firmware in a product, that work is yours.
> - **Control over the network needs a PIN that you set** on the microSD card; until then the network can only read.
>   Nothing is encrypted. Read [SECURITY.md](SECURITY.md) before you connect the Hub to a network.
> - It comes **without any warranty** (see the [licence](LICENSE)).

## At a Glance

- **What it does:** turns low-cost ESP32 chips into a cinema access system. The hub (ESP32-P4) is the laptop's USB sound
  card and routes every version of the film; ESP32-S31 radios send named Bluetooth® LE Audio broadcasts for
  Auracast™-ready earbuds, hearing aids and speakers; the smartphone streams leave over Ethernet to the venue's Wi-Fi.
- **Who it serves:** blind and low-vision, Deaf and hard-of-hearing, Deafblind, neurodivergent, multilingual and older
  audience members, all in the same screening.
- **Designed for:** 16 USB audio channels (24-bit, 48 kHz), 8 named Bluetooth® LE Audio broadcasts from four ESP32-S31
  radios, and up to 16 smartphone streams.
- **Measured on the Inclusia Hub development prototype:** 16 smartphone streams and 4 broadcast versions from a single
  ESP32-S31 radio at the same time, through a 30-minute film with 0 frames late or dropped; the broadcast 12 to 21 ms
  after the hall loudspeaker; the delay of the smartphone streams changed by 0.26 ms over a 2-hour film.
  See [Measured on the prototype](#measured-on-the-prototype).
- **Open source:** this firmware under Apache-2.0; the hardware under CERN-OHL-S-2.0 in
  [inclusia-hub-hardware](https://github.com/ecoframes-inclusia/inclusia-hub-hardware).
- **Follow the project:** [YouTube @inclusiahub](https://www.youtube.com/@inclusiahub), with captions and audio description.

## One Film, Every Person's Version

Accessible screenings are rare, and they usually serve one group at a time. With the Inclusia Hub the film plays
**once** for the whole hall. Every person sits wherever they want with friends and family, picks the version they need,
and listens at their own volume, in sync with the picture:

- **Blind and low-vision people:** audio description in their own headphones or over the hall speakers.
- **Deafblind people:** subtitles and description text, line by line, on a refreshable braille display, through the
  listener app and the smartphone's screen reader.
- **Deaf and hard-of-hearing people:** subtitles on the big screen or on the smartphone, personal volume, and broadcasts
  designed for Auracast™-ready hearing aids and cochlear-implant sound processors.
- **People who speak another language, children and families:** the original sound next to dubbed versions, and
  children's and plain-language versions.
- **Neurodivergent people and people with sensory sensitivity:** personal volume in headphones, so the hall itself can
  stay quieter.

This repository holds the firmware of that system. The Show Player Windows software (on the laptop that plays the film)
is a separate project: [ecoframes-show-player](https://github.com/ecoframes-inclusia/ecoframes-show-player) (MIT, alpha 0.57.8). The EcoFrames Listen Android app (on the
audience's smartphones) is a separate project too: [ecoframes-listen](https://github.com/ecoframes-inclusia/ecoframes-listen) (MIT, alpha 1.0.0).

![Audience members with headphones: headphones handed out before the film; two people with headphones on before the film starts; applause in the hall](images/people-strip.jpg)

> “I was incredibly moved … It brought me to tears.”
>
> — **Nikos Zoiopoulos**, director of the film *Mato*, after its accessible screening at the 12th Peloponnisos
> International Documentary Film Festival. Translated from Greek.

## How a Screening Runs

1. **The show profile:** an INI file on the hub's microSD card says which film version goes to which broadcast,
   smartphone stream and hall output, and what each broadcast is called ([show-profile.md](docs/show-profile.md)).
2. **The laptop plays the film:** the Show Player sends up to 16 channels of 24-bit, 48 kHz audio over USB. The hub is
   a USB Audio Class 2 sound card (used with Windows, no driver to install) and the master clock.
3. **The hub routes every version:** a live matrix sends any USB channel to any broadcast, smartphone stream or hall
   output, and the touch screen shows the level of every channel.
4. **Earbuds and hearing aids:** each ESP32-S31 sends two named Bluetooth® LE Audio broadcasts, one version each by
   default, with LC3 at 24 kHz, a setting every Auracast™-ready receiver must support. There is no pairing and no limit
   on the number of listeners.
5. **Smartphones:** the hub, or a second ESP32-P4 for up to 16 streams, encodes Opus and sends RTP multicast over
   Ethernet to the venue's Wi-Fi, announced with SAP and with the subtitle timing ([multicast.md](docs/multicast.md)).
   The hub can act as the network's IGMP querier, so the Wi-Fi keeps forwarding the streams. The smartphones report
   their reception back to the hub.
6. **During the film:** show mode locks the settings, and a change that would interrupt the listeners needs a
   confirmation ([control-api.md](docs/control-api.md)). If the sound from the laptop stops, the hub keeps feeding the
   transmitters with silence; a transmitter that loses its link to the hub keeps broadcasting.

## System Architecture

![Block diagram of the Inclusia Hub. In: a laptop running the Show Player sends the film and 16 audio tracks over USB to the Motherboard; the cinema sound system sends 3 XLR inputs, at mic or line level, to the Audio IN Card; two 12–24 V DC inputs feed the Power Board, which powers the Motherboard with 5 V and 12 V rails. Inside the Hub, the Motherboard with its central ESP32-P4 runs the live routing matrix, any input to any output, and controls the 7 card slots; it works both ways with the P4 Card screen variant (slot S3, 8-inch touch screen) and the P4 Card encoder variant (slot S4, two ESP32-P4, Opus). Out: the S31 Cards send Bluetooth LE Audio to earbuds, hearing aids and implants; Ethernet sends Opus audio and subtitles through the venue's 5 GHz Wi-Fi access point to smartphones, with no internal Wi-Fi radio; the Audio OUT Card sends 8 XLR outputs to the cinema sound processor, a mixer or amplifiers; the HALL Board works both ways with the house lights, the projector and the fire alarm through DMX512, RS-232, relays and a fire-alarm input.](images/inclusia-hub-block-diagram.png)

*Block diagram of the Inclusia Hub, from our hardware repository: what comes in, the boards inside, and what goes out to
every person and the hall. Green: audio in. Blue: audio and data out. Amber: hall and booth control. Red: power.*

How the firmware parts talk to each other:

```
Laptop (Show Player) --USB audio, 4 / 8 / 16 channels--> ESP32-P4 hub --I2S or TDM + UART--> ESP32-S31 transmitters --> LE Audio broadcasts
                                                           |   \--SPI--> second ESP32-P4: encodes the smartphone streams (optional)
                                                           |   \--UART-> third ESP32-P4: touch screen panel (optional)
                                                           \--Ethernet--> Opus/RTP multicast --> venue Wi-Fi --> smartphones
```

### Where Each Firmware Runs

| Firmware | What it does | Development prototype (today) | Inclusia Hub (release candidate boards) |
|---|---|---|---|
| `fw-p4-hub/` | the hub: USB sound card, audio router, links to the transmitters, control API, touch screen, smartphone streams | Waveshare ESP32-P4-Module-DEV-KIT | Motherboard (ESP32-P4) |
| `fw-s31-tx/` | the transmitter: audio in, drift correction, LC3, named broadcasts (up to 4 film versions per radio, in 2 broadcasts) | Espressif ESP32-S31 boards | S31 Card (two radios per card) |
| `fw-p4-enc/` | the encoder: up to 16 Opus streams for smartphones | a second ESP32-P4 board | P4 Card, encoder variant |
| `fw-p4-panel/`, `fw-p4-panelwire/` | the touch screen on its own ESP32-P4, and a wire test for its link | a third ESP32-P4 board | P4 Card, screen variant |
| `fw-s31-monitor/` | a receiver that counts the lost packets of each broadcast | an ESP32-S31 board | a test tool, outside the Hub |

The rest of this repository:

| Folder | What |
|---|---|
| `common/components/` | shared components, mostly plain C with tests that run on a PC |
| `tests/host/` | the PC tests |
| `docs/` | the interfaces: [start here](docs/README.md) |
| `tools/` | [build.py](tools/build.py) (firmware), [test_host.py](tools/test_host.py) (PC tests), `versions.lock` (the toolchain) |

### The Software Around It

![Software, drawn by the apps' own test programs and the firmware's PC preview with invented films, not photographs: the Show Player Windows software on a laptop (the Show layout with a film playing, the playlist and live levels of the film's versions), the hub's screen (the Overview page with live levels for all 16 USB channels), and the EcoFrames Listen Android app on three smartphones (start, the Greek audio description playing, subtitles)](images/software.jpg)

*Drawn by the programs' own test tools with invented films, not photographs. The three screens are separate examples
with example numbers.*

- **Show Player Windows software (laptop):** plays the film, sends its 16 sound versions over USB and shows the picture in step with the
  sound. A separate project: [ecoframes-show-player](https://github.com/ecoframes-inclusia/ecoframes-show-player) (MIT, alpha 0.57.8).
- **The hub's screen and control API (this firmware):** live levels of every channel, the state of every broadcast and
  stream, and control over HTTP with JSON or the USB serial cable ([control-api.md](docs/control-api.md)). The hub's own
  web page is a placeholder in this repository; every function is reachable through the control API.
- **EcoFrames Listen Android app:** the listener app; joins the venue's Wi-Fi, works with screen readers and braille
  displays, and lets each person fine-tune the sound timing. A separate project: [ecoframes-listen](https://github.com/ecoframes-inclusia/ecoframes-listen) (MIT, alpha 1.0.0).

### The Hub's Screen

![The hub's screen, Overview page, drawn by the firmware's PC preview with example content: the status line All good: 16 languages playing, 46 phones listening; boxes for the broadcasts, 4 of 4 on air, the smartphones, the sound output and the film playing, A Boat Called Tuesday; level meters for all 16 USB channels, one version on each: the English original and fifteen dubbed versions, in Greek, Spanish, French, German, Italian, Portuguese, Dutch, Bulgarian, Romanian, Turkish, Ukrainian, Arabic, Polish, Albanian and Swedish, the first four also on the Auracast broadcasts; the tabs Overview, Auracast, Phones, Film, System and Setup; and the Start broadcasts and Stop broadcasts buttons.](images/hub-screen-overview.png)

![Four more pages of the hub's screen, each with a title and a short caption, drawn by the firmware's PC preview with example content. 1. The Auracast page: Board A and Board B, both ready, each sending two broadcasts with a level meter and its USB source. 2. Phones: one smartphone listening, Wi-Fi airtime 46 % and the encoder card running, above a table of the four streams sent to smartphones. 3. Setup: the channel router, which USB channel feeds each of the four broadcasts. 4. In Greek: the same Overview page in Greek.](images/hub-screen-pages.png)

*The hub's screen, drawn on a PC by the firmware's preview (`tools/ui_sim`) from the same screen code, at 1280 × 720,
with example content and example numbers. The Overview page shows an invented film in 16 versions and 16 languages, one
on each USB channel; in this example four of them go to the Auracast broadcasts and to smartphones, and twelve to
smartphones only. The Auracast, Phones and Setup pages show an invented film in four versions. The pictures are not
photographs of a hub.*

On the development prototype the screen runs on its own ESP32-P4 board (`fw-p4-panel`), which gets live data from the
hub over a UART link; the hub board itself runs without a screen during a show. The screens are drawn at 1280 × 720.

| Panel | In this firmware |
|---|---|
| Waveshare 7inch DSI LCD (H), 1280 × 720 | runs on the development prototype, on the separate ESP32-P4 board: pages, touch and live data from the hub (November 2026) |
| Waveshare 7-DSI-TOUCH-A, 720 × 1280 | a setting in the code (`panel7a`); it has not shown the pages on a panel |
| Waveshare 10.1-DSI-TOUCH-A, 800 × 1280 | a setting in the code (`panel10`); it has not run on a panel |
| Waveshare 8-DSI-TOUCH-A, the screen of the case in [inclusia-hub-hardware](https://github.com/ecoframes-inclusia/inclusia-hub-hardware) | no setting |

## Synchronisation and Latency

Over a two-hour film, a clock mismatch of 20 to 50 ppm adds up to 140 to 360 ms: easy to see on the lips. The firmware
handles every clock boundary:

- **Laptop → hub (USB):** asynchronous feedback makes the laptop follow the hub's clock.
- **Hub → transmitters (I²S or TDM):** the hub clocks the audio buses to the ESP32-S31 boards.
- **Transmitters → listeners:** each ESP32-S31 measures the drift between the hub's clock and its own, and slips or
  inserts one sample at a time.
- **Hub → smartphones:** the listener app plays each packet at the shared presentation time and corrects its own clock
  drift.

**One presentation time.** The show profile sets one presentation time T for every listener (100 to 2000 ms; our
screenings used 800 ms). The hub delays the broadcast feed by T minus the broadcast path's own latency (a set estimate,
125.5 ms built in, which the operator can replace with a measured value); the smartphones play at T minus their own
output latency; and the Show Player shows the picture T later than it sends the sound.

## Radio Architecture

- **Separate named broadcasts:** by default each ESP32-S31 sends 2 broadcasts with one version each, such as
  "Cinema EL" and "Cinema AD", so that each version has its own name in the receiver's list. One broadcast with several
  versions is a build option.
- **For hearing aids:** LC3 at 24 kHz mono is the setting every Auracast™-ready receiver, hearing aids included, must
  support, and it keeps the 2.4 GHz airtime low in a full hall.
- **No Wi-Fi radio in the box:** the hub firmware never switches on the Wi-Fi chip of its board. The smartphone streams
  leave over wired Ethernet to the venue's 5 GHz access point, which leaves the 2.4 GHz band to the broadcasts.

*Bluetooth® and Auracast™ are trademarks of Bluetooth SIG, Inc. This open-source project is not qualified or licensed by
the Bluetooth SIG.*

## Measured on the Prototype

On the Inclusia Hub development prototype with this firmware. Each line names its record in our test report
[INC-HUB-TR-001](https://github.com/ecoframes-inclusia/inclusia-hub-hardware/blob/main/docs/INC-HUB-TR-001_r1.1_EN.pdf)
(in the hardware repository), which gives the method and the full result.

| What | Result | Record |
|---|---|---|
| Smartphone streams and broadcast versions at once | 16 smartphone streams and 4 broadcast versions from one ESP32-S31 radio, through a 30-minute film: 0 frames late or dropped, 0 underruns | HUB-TC-186 |
| Longest clean run | 150 minutes of film: 0 seconds behind real time, 0 audio bus underruns | HUB-TC-120 |
| 24-bit USB audio | 57,793,704 samples compared, 0 wrong: bit-exact from the laptop's file to the hub's router | HUB-TC-106 |
| Timing against the hall loudspeaker, T = 800 ms | LE Audio broadcast to a speaker: 12 to 21 ms after the hall. LE Audio headset on a smartphone, with the app's Sound timing set to Earlier −40: 17 to 19 ms after the hall. One microphone; distances not recorded | HUB-TC-175 |
| Delay of the smartphone streams over a 2-hour film | changed by −0.26 ms | HUB-TC-168 |
| A smartphone stream through a Wi-Fi access point | 36,000 of 36,000 packets in 720 s, 0 lost, with the hub's IGMP querier on | HUB-TC-169 |
| A transmitter back on air after a restart | 1.61 to 1.95 s, measured at the board | HUB-TC-189 |

The report lists failures as well as passes: for example, the ESP32-S31 board of the development prototype had 5 Bluetooth controller
errors after 0.5 to 8.9 hours of running, each followed by a restart (HUB-TC-155).

## Field Test: 12th Peloponnisos International Documentary Film Festival

![Photos from the 12th Peloponnisos International Documentary Film Festival: a full hall of about 250 people; audience members putting on headphones to choose their own sound; the screen and antennas of the development prototype on the balcony above the hall; and the projection booth with the Show Player Windows software on a laptop next to the projector and mixer](images/festival-field-test.jpg)

Lab tests prove timing; a full hall is the real test. In November 2026 the Inclusia Hub development prototype (with this
firmware, the Show Player Windows software and the EcoFrames Listen Android app) ran live at the **12th Peloponnisos International Documentary
Film Festival**: **137 films**, **up to 250 people** in the hall (the festival's figures), with Greek dubbing and audio
description prepared locally. The problems the daily show logs recorded were analysed, and the fixes went into new
Show Player versions between festival days; the records are in the test report (HUB-FLD-001 to HUB-FLD-006).

## How We Check It

- **On a PC:** the plain-C parts (router, drift control, link protocol, show profile, smartphone-stream protocol and
  more) have unit tests that run on a PC ([below](#run-the-tests-on-a-pc)).
- **On the bench:** every measurement on the development prototype goes into the test report with its method and result.
- **With AI assistance, said openly:** EcoFrames is a small non-profit organisation. The design, testing, analysis and
  documentation of the Inclusia Hub were carried out with the help of generative AI models (Anthropic Claude; Google
  Gemini for some reviews), working as design, test, review and documentation assistants under the direction of
  Kyriakos Liarakos, who decided every design choice and takes responsibility for the content. Bench measurements were
  made on the Inclusia Hub development prototype; each record says how. Every change had to pass the PC tests and the
  firmware builds before it joined the code.

| Role | Who |
|---|---|
| Authors (creator) | Inclusia Hub design team (AI-assisted, see the statement above) |
| Reviewers | Sophia Papachristou, independent review (AI-assisted, see the statement above) |
| Approved by | Kyriakos Liarakos (project owner) |
| Legal owner | EcoFrames non-profit organisation (Greece) |

## Run the Tests on a PC

You need CMake 3.20 or newer, Ninja, a C compiler (GCC or Clang; on Windows for example w64devkit) and Python 3.10.

```
python tools/test_host.py
```

## Build the Firmware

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

Boards of the Inclusia Hub development prototype: Waveshare ESP32-P4-Module-DEV-KIT and Espressif ESP32-S31 boards. Wiring:
[docs/hardware/wiring.md](docs/hardware/wiring.md). Check every pin before you power the boards.

## USB Identifiers

The USB sound card uses Espressif's vendor ID 0x303A with the product IDs 0x8201 to 0x8206. They are for development
only and are not registered for this project. **Use your own IDs in anything you give to others**
(`CONFIG_HUB_USB_VID`, `CONFIG_HUB_USB_PID`).

## How to Join

- **Follow the project** on YouTube: [@inclusiahub](https://www.youtube.com/@inclusiahub), with captions and audio
  description.
- **Build, repair or adapt it:** the firmware is here, the boards and the case in
  [inclusia-hub-hardware](https://github.com/ecoframes-inclusia/inclusia-hub-hardware).
- **Tell us what your audience needs:** festivals, cinema clubs, schools and organisations of disabled people are
  welcome to open an issue in this repository or write to info@ecoframes.gr.

## Licences

| What | Licence |
|---|---|
| Firmware, tests and tools | Apache-2.0 |
| Documents and images | CC BY-SA 4.0 |
| Hardware (in [inclusia-hub-hardware](https://github.com/ecoframes-inclusia/inclusia-hub-hardware)) | CERN-OHL-S-2.0 |

Some files come from other projects and keep their own licences: [NOTICE](NOTICE) and [REUSE.toml](REUSE.toml) list
them. A few components that the build downloads (`esp_audio_codec`, `esp_asrc`, `esp_audio_effects`) may be used
**only on Espressif chips**; they are not in this repository.

Keep this line with every copy: **"Based on Inclusia Hub by EcoFrames non-profit organisation,
https://github.com/ecoframes-inclusia"**. The names and the logo are not covered by the licences:
[TRADEMARKS.md](TRADEMARKS.md).

## Contact

[CONTRIBUTING.md](CONTRIBUTING.md), [SECURITY.md](SECURITY.md), [CITATION.cff](CITATION.cff), info@ecoframes.gr.

Bluetooth® and Auracast™ are trademarks of Bluetooth SIG, Inc. This open-source project is not qualified or licensed by the
Bluetooth SIG. Espressif and ESP32 are trademarks of Espressif Systems.

*EcoFrames is a non-profit organisation in Greece that runs an environmental, solar-powered cinema festival. Inclusia is
our answer to one simple question: how can every person share the same film, together?*
