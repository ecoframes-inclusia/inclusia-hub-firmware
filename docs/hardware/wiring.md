# Wiring: laptop → P4 hub → 2 × S31

Pins come from `docs/hardware/waveshare-p4.md` and `docs/hardware/s31-coreboard.md` (schematics in
`reference/`). The firmware takes them from the `board` components (menuconfig, "Board: … pins").
**Check every pin against the silkscreen with a meter at H0 before powering the link.**

## ⚠ USB cable from the laptop to the P4 (read first)
The P4's USB 2.0 High-Speed port reaches **only the Type-A sockets** of the Waveshare kit, through
the FSUSB42 switch. Jumper **H3** selects the path:
- H3 open, or on pins 2–3: the P4 connects directly to Type-A "port 1". This is **device** mode, the
  one we need.
- H3 on pins 1–2: the P4 connects to the on-board hub (host mode).

The Type-C sockets are the CH343P serial console and USB-Serial/JTAG. They are not the sound card.

So the laptop connects with a **USB-A to USB-A cable**. The kit's Type-A 5 V appears to be always
on (not verified), and a normal A–A cable would join two 5 V supplies. **Use an A–A cable with the
VBUS (red) wire cut**, and label it. The study gives the same warning for the S31 (p.4). Power the
P4 from its own Type-C.

## Audio + control between P4 and each S31 (6 wires per board)

| Signal | P4 GPIO (40-pin header) | S31 GPIO (J2) | Direction | Notes |
|---|---|---|---|---|
| **S31 #1 (board A: INT + EL)** | | | | |
| I2S BCLK | 20 (pin 14) | 38 (J2-22) | P4 → S31 | 1.536 MHz |
| I2S WS | 21 (pin 12) | 39 (J2-21) | P4 → S31 | 48 kHz |
| I2S DATA | 22 (pin 11) | 40 (J2-19) | P4 → S31 | L = INT, R = EL |
| UART | 23 TX (pin 8) | 44 RX (J2-18) | P4 → S31 | 921600 8N1 |
| UART | 5 RX (pin 15) | 43 TX (J2-17) | S31 → P4 | |
| GND | GND | GND (J2-33/34) | | common ground |
| **S31 #2 (board B: AD + KIDS)** | | | | |
| I2S BCLK | 2 (pin 22) | 38 (J2-22) | P4 → S31 | |
| I2S WS | 3 (pin 20) | 39 (J2-21) | P4 → S31 | |
| I2S DATA | 4 (pin 17) | 40 (J2-19) | P4 → S31 | L = AD, R = KIDS |
| UART | 32 TX (pin 25) | 44 RX (J2-18) | P4 → S31 | 2.2 kΩ pull-up on the P4 board; leave J9 empty |
| UART | 33 RX (pin 30) | 43 TX (J2-17) | S31 → P4 | |
| GND | GND | GND | | |

Both S31 boards use the same pins, so they run the same firmware; only the role differs
(`-Variant role_b`, or set by the P4 over the link).

**Why not the study's GPIO35–39 on the S31:** GPIO36 is a strapping pin. It sets the flash voltage at
reset and has a 10 kΩ pull-up in the module. GPIO37 selects the JTAG source. If the P4 held either
one low while an S31 reset, the S31 could fail to boot. GPIO38/39/40/43/44 have no strapping function.

## Link format
- **I2S:** Philips standard, 48 kHz, stereo, **16-bit slots** (BCLK = 32 × fs = 1.536 MHz). The P4
  is master on its APLL, and both buses share that clock. The S31 is slave. 32-bit slots would need
  the APLL as the S31 slave source clock (derived from the driver code), so we avoid them.
- **UART:** 921600 baud, 8N1, 3.3 V, `link_proto` (docs/link-protocol.md).
- **Cable:** ribbon of at most 20 cm, with ground wires between signal wires (study p.19). Optionally
  add 33–100 Ω series resistors at the driving end of BCLK/WS/DATA.

## Display (7″ panel on the kit)
- **Video, touch, backlight:** the flat DSI ribbon from the kit, from the display to the P4's **MIPI-DSI
  connector J3**. It carries 2 video lanes, 3.3 V, and the I2C bus (GPIO7/8) for the GT9271 touch controller
  and the backlight (I2C 0x45). There are no other signal wires: touch has no INT/RST line.
- **Display power:** the kit's 2-pin cable, 5 V and GND (P4 header pin 1 or 3 = 5 V, pin 5 = GND).
  ⚠ **Not confirmed from the schematic:** check the polarity against the Waveshare wiki and the panel
  silkscreen before powering.
- **Firmware:** the default setting is for the 7″ 7-DSI-TOUCH-A (`panel7a`). The 7inch DSI LCD (H) uses `panel7h` with
  `panel7h888`, the setting that showed the pages on the development prototype. The 10.1″ panel (`-Variant panel10`) is a
  setting in the code that has not run on a panel. The [README](../../README.md#the-hubs-screen) lists every panel.

## Power
- P4: its own USB-C supply on **H1 "Type-C UART"** (the display raises consumption, study p.24).
- Each S31: its **USB-to-UART** USB-C port. This gives power, flashing and logs, and the S31's
  USB-Serial/JTAG port stays free. Use a powered USB hub or a 5 V supply, with **ground common with the P4**.
- **Power all three boards together** (one hub or one switch). Never leave one board powered alone with the
  link wires attached: its outputs would back-power the other board through the pin protection diodes.

## Receiver for tests (optional third S31: fw-s31-monitor)
Connect it to a spare P4 UART, or read its console directly (docs/monitor.md).
