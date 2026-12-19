# P4 ↔ S31 control link (`link_proto`)

The ESP32-P4 hub controls each ESP32-S31 transmitter over its own UART. The link carries
**settings, start/stop commands, status and events only**. Audio travels separately over I2S. The
code is in `common/components/link_proto` (pure C, host-tested). Both firmwares use the same code,
so they can't drift apart.

## Physical layer

| Item | Value |
|---|---|
| UART | 921600 baud, 8N1, no flow control |
| Wiring (per S31) | P4 TX → S31 RX, P4 RX ← S31 TX, common GND (see `docs/hardware/wiring.md`) |
| Direction | Full duplex; the P4 is the **master** and the S31 is the **slave** |

After opening the UART (boot, or re-init after a UART error), a sender **should emit one `0x00`
byte**. That flushes any partial frame on the other side, so the first real frame isn't lost.

## Framing

```
raw frame  = header (5) | payload (0..240) | CRC-16 (2, little-endian)
wire frame = COBS(raw frame) | 0x00
```

- **COBS** (Consistent Overhead Byte Stuffing) removes every `0x00` from the frame, so `0x00`
  always and only marks a frame boundary. The receiver resyncs at every `0x00`. Worst-case overhead
  is 1 byte per 254, and the largest wire frame is `LINK_MAX_ENCODED` = 249 bytes.
- **CRC-16/CCITT-FALSE** covers header+payload: poly `0x1021`, init `0xFFFF`, no reflection,
  xorout `0`. The check value for `"123456789"` is `0x29B1`.
- Empty frames (consecutive `0x00`) are legal padding and are ignored.

### Header

| Offset | Field | Type | Meaning |
|---|---|---|---|
| 0 | `proto_ver` | u8 | `LINK_PROTO_VERSION` = **1** |
| 1 | `type` | u8 | message type (table below) |
| 2 | `seq` | u8 | sender's sequence number; increments per new frame and wraps. Retransmissions reuse the seq. |
| 3 | `flags` | u8 | bit0 `ACK_REQUESTED`, bit1 `RESPONSE`; other bits 0 |
| 4 | `payload_len` | u8 | 0..240; must match the actual frame length |

### Receiver rules

| Condition | Counter | Frame delivered? |
|---|---|---|
| Malformed COBS | `err_cobs` | no |
| Decoded frame < 7 bytes | `err_short` | no |
| CRC mismatch | `err_crc` | no |
| `payload_len` ≠ actual length, or > 240 | `err_length` | no |
| More than 249 bytes before a `0x00` | `err_overflow` | no (bytes are dropped until the next `0x00`) |
| `proto_ver` ≠ 1 | `err_version` | only if `type` is HELLO or HELLO_ACK, so the version mismatch can be shown to the operator |
| Otherwise | `frames_ok` | yes |

All integers are **little-endian** and packed byte by byte. Strings are fixed-size, NUL-padded
UTF-8 fields; the receiver always NUL-terminates them. A sender must not split a UTF-8 character when
it truncates: validate lengths first, as `show_profile` does.

**Compatibility rule.** A decoder accepts payloads *longer* than it expects and ignores the extra
bytes. New fields may only be **appended** to a message. Any other change bumps `proto_ver`.

## Messages

| Type | Name | Direction | Payload bytes | ACK? |
|---|---|---|---|---|
| `0x01` | HELLO | P4 → S31 | 29 | answered with HELLO_ACK |
| `0x02` | HELLO_ACK | S31 → P4 | 39 | — |
| `0x03` | PING | P4 → S31 | 4 | answered with PONG |
| `0x04` | PONG | S31 → P4 (either) | 4 | — |
| `0x10` | SET_BROADCAST | P4 → S31 | 139 | yes |
| `0x11` | START | P4 → S31 | 1 | yes |
| `0x12` | STOP | P4 → S31 | 1 | yes |
| `0x13` | SET_MODE | P4 → S31 | 1 | yes |
| `0x14` | SET_INPUT | P4 → S31 | 1 | yes |
| `0x15` | SET_CHAN_MAP | P4 → S31 | 6 | yes |
| `0x20` | STATUS | S31 → P4 | 45 + 10·slots + 11·health | no (sent at 1 Hz, and in answer to GET_STATUS) |
| `0x21` | GET_STATUS | P4 → S31 | 0 | answered with STATUS |
| `0x22` | MONITOR_REPORT | S31 monitor → P4 | 57 | no (every 10 s, one per known broadcast) |
| `0x30` | EVENT | S31 → P4 | 72 | no |
| `0x40`–`0x4F` | *reserved* | — | — | reserved for firmware update over UART (`esp-serial-flasher` does not support the S31 yet) |
| `0x50` | PANEL_REQUEST | panel → hub | 3..240 | answered with PANEL_ANSWER ([panel link](#the-panel-link-adr-0041)) |
| `0x51` | PANEL_ANSWER | hub → panel | 5..240 | — |
| `0x52` | PANEL_LEVELS | hub → panel | 18 + 2·streams + 2·inputs | no (10 Hz) |
| `0x7E` | ACK | either | 3 | — |

All acknowledged requests are **idempotent**: SET_BROADCAST sets a slot, START/STOP set a state. If an
ACK is lost and the request is retransmitted, the receiver may simply apply it again.

**Free type ranges** for later additions: `0x05`–`0x0F`, `0x16`–`0x1F`, `0x23`–`0x2F`, `0x31`–`0x3F`
(`0x40`–`0x4F` stay reserved for the S31 firmware update over the link, `0x50`–`0x5F` for the
panel link, of which `0x53`–`0x5F` are free). A receiver answers an
acknowledged request of a type it does not know with ACK `1` (unsupported), so a P4 can always tell
an older S31 apart.

**Appended fields and older peers.** Since 2026-10-24 (contract `link-wire-protocol`, chain additions)
STATUS and EVENT carry fields appended after their first layout. A decoder that gets the shorter,
older payload accepts it and reads every appended field as zero (`EVENT.slot_mask` 0 = the whole
board, `STATUS.chan_map` all zero = not reported, `STATUS.health_count` 0 = no level figures).

### HELLO (0x01) — 29 bytes

| Off | Field | Type |
|---|---|---|
| 0 | proto_ver | u8 |
| 1 | fw_version | char[24] |
| 25 | git_hash | u32 (first 8 hex digits of the commit) |

### HELLO_ACK (0x02) — 39 bytes

| Off | Field | Type | Notes |
|---|---|---|---|
| 0 | proto_ver | u8 | |
| 1 | board_role | u8 | 0 = A (INT+EL), 1 = B (AD+KIDS), 2 = MONITOR (`fw-s31-monitor`, slot_count 0), 3 = HUB (the hub answering the panel, slot_count 0, bd_addr zero; added 2026-11-03) |
| 2 | slot_count | u8 | broadcasts this board can send (2) |
| 3 | chip_rev_major | u8 | |
| 4 | chip_rev_minor | u8 | |
| 5 | bd_addr | u8[6] | Bluetooth address used for the broadcasts |
| 11 | fw_version | char[24] | |
| 35 | git_hash | u32 | |

### PING / PONG (0x03 / 0x04) — 4 bytes

| Off | Field | Type |
|---|---|---|
| 0 | t_ms | u32 — sender's clock; PONG echoes it unchanged, so the master can measure round-trip time |

### SET_BROADCAST (0x10) — 139 bytes

| Off | Field | Type | Notes |
|---|---|---|---|
| 0 | slot | u8 | 0 or 1 |
| 1 | enabled | u8 | |
| 2 | preset | char[8] | BAP preset, e.g. `24_2_1` |
| 10 | rtn | u8 | 0 = preset default |
| 11 | presentation_delay_us | u32 | 40000 (the value every Auracast receiver supports) |
| 15 | broadcast_id | u32 | low 24 bits; 0 = keep the S31's stored stable id |
| 19 | encrypted | u8 | |
| 20 | broadcast_code | u8[16] | zero-padded |
| 36 | name | char[33] | Broadcast Name, 4..32 UTF-8 bytes |
| 69 | lang | char[4] | ISO 639-3, e.g. `ell` |
| 73 | program_info | char[64] | UTF-8 |
| 137 | tx_power_dbm | i8 | |
| 138 | i2s_channel | u8 | 0 = left, 1 = right slot of this board's I2S bus; with a TDM input 0..3 = the TDM slot (below) |

`i2s_channel` with a TDM input (ADR-0021 bus A, `fw-s31-tx` variant `tdmin`, since 2026-10-24):
0..3 = the TDM slot that feeds this broadcast slot (0 and 1 keep their meaning: slot 0 = left, slot 1
= right). Several broadcast slots may take the same TDM slot. A value the board's input does not have
(2 or 3 with the stereo I2S input, 4 and above with TDM) answers ACK `2` (bad args).

### START / STOP (0x11 / 0x12) — 1 byte

| Off | Field | Type |
|---|---|---|
| 0 | slot_mask | u8 (bit n = slot n) |

### SET_MODE (0x13) — 1 byte

`mode`: 0 = normal, 1 = show (locked: the S31 rejects SET_BROADCAST with ACK `LOCKED`; START/STOP
are still accepted).

Since 2026-10-05 (U16, names between films): in show mode the S31 takes a SET_BROADCAST that changes
only `name`, `lang` and/or `program_info` of a slot (ACK 0, applied on air); any other difference
(broadcast_id, encrypted, broadcast_code, preset, tx_power_dbm) still answers 4 LOCKED, and an
identical re-send answers 0. (Rules in `fw-s31-tx/components/tx_app/tx_rules.h`.)

### SET_INPUT (0x14) — 1 byte

`source`: 0 = I2S from the P4, 1 = synthetic test tone, 2 = silence.

### SET_CHAN_MAP (0x15) — 6 bytes

Board-wide: the Bluetooth LE **data channel map** the S31 lets its controller use for the periodic
advertising and the BIGs of all its broadcasts (HCI LE Set Host Channel Classification). The P4 makes
one map for the venue (2.4 GHz Wi-Fi access points and lamps near the seats, research
`s31-auracast-20261024/channels-coexistence.md` section 5) and sends the **same map to every S31**.
Primary advertising always stays on channels 37/38/39 and is not affected.

| Off | Field | Type | Notes |
|---|---|---|---|
| 0 | chan_map | u8[5] | bit *i* (byte *i*/8, bit *i*%8, LSB first) = data channel *i* (0..36) may be used; bits 37..39 must be 0. All 37 = `ff ff ff ff 1f` = the controller default |
| 5 | flags | u8 | bit0 `NEXT_START`: keep the map until the board next starts; other bits 0 (a receiver ignores bits it does not know) |

Rules (S31):

- **At least 15 channels** (`LINK_CHAN_MAP_MIN_USED`) and no bit above 36, or ACK `2` (bad args)
  and nothing changes. The P4 aims for 22 or more (fewer channels = more collisions between our own
  boards); 15 is the floor of the research note and of EN 300 328's hop-count rule.
- `NEXT_START` clear (**apply now**): with no slot starting or on air, the map goes to the
  controller at once, ACK `0`. With a slot starting or on air and a map **different** from the one
  in use: ACK `3` (busy), nothing changes (the controller would otherwise change the map of running
  BIGs, which receivers are not yet proven to follow). The same map as the one in use: ACK `0`.
- `NEXT_START` set: the map is kept as **pending**, ACK `0`, even on air. It goes to the controller
  when the board next starts its broadcasts from idle (START while no slot is starting or on air),
  **before** advertising, periodic advertising and the BIGs start. A restart of one broadcast while
  another stays on air does not apply it. A later SET_CHAN_MAP replaces a pending map; a pending map
  equal to the map in use is dropped.
- If the controller refuses the map: ACK `3` (busy) for "apply now" (the previous map stays); for a
  pending map the broadcasts start with the previous map. Either way `STATUS.chan_map_hci` holds the
  HCI status and the S31 sends EVENT `CHAN_MAP_FAILED`.
- The map lives in **RAM only** (no flash write, rule 10): after an S31 reset the controller default
  (all 37) is in use again. The P4 sends its map in the start-up sequence and again whenever
  `STATUS.chan_map` differs from it (with `NEXT_START` while the board is on air).
- Show mode does not change these rules: SET_CHAN_MAP never changes the map of a running broadcast.
- A board without channel-map support (`fw-s31-monitor`, an older `fw-s31-tx`) answers ACK `1`.
- Idempotent like every request: a retransmission applies the same map again.

### STATUS (0x20) — 45 + 10 × slot_count + 11 × health_count bytes

| Off | Field | Type | Notes |
|---|---|---|---|
| 0 | uptime_ms | u32 | |
| 4 | input_state | u8 | 0 no I2S clock, 1 locking, 2 locked |
| 5 | slot_count | u8 | 0..4 |
| 6 + 10·i | slot[i].state | u8 | 0 idle, 1 starting, 2 on air, 3 error |
| 7 + 10·i | slot[i].error_code | u8 | |
| 8 + 10·i | slot[i].sdu_sent | u32 | |
| 12 + 10·i | slot[i].sdu_late | u32 | SDUs that missed their ISO interval |
| B = 6 + 10·slot_count | ring_level_us | u32 | audio buffered before the encoder |
| B+4 | drift_mppm | i32 | measured clock offset, milli-ppm; + = the P4's I2S clock runs faster than the S31's |
| B+8 | slips | u32 | samples dropped by drift correction |
| B+12 | inserts | u32 | samples inserted by drift correction |
| B+16 | cpu_enc_pct | u8 | load of the LC3 (SIMD) core |
| B+17 | cpu_other_pct | u8 | load of the other core |
| B+18 | heap_internal_free | u32 | bytes |
| B+22 | tx_power_dbm | i8 | |
| B+23 | i2s_overruns | u32 | |
| B+27 | resets | u16 | software resets since power-on (from RTC memory) |
| C = B+29 | chan_map | u8[5] | data channel map **in use** (layout as SET_CHAN_MAP); all zero = not reported (older firmware) |
| C+5 | chan_map_flags | u8 | bit0 `PENDING`: a map from SET_CHAN_MAP waits for the next start |
| C+6 | chan_map_hci | u8 | HCI status of the last map given to the controller (0 = success, or none given since boot) |
| C+7 | level_window_ms | u16 | length of the window the level figures below cover (e.g. 1000) |
| C+9 | health_count | u8 | 0..6 health entries follow; 0 = not reported |
| D = C+10+11·k | health[k].source | u8 | input channel that feeds broadcast slot *k*: TDM slot 0..3 or I2S channel 0..1; 255 = not fed |
| D+1 | health[k].input_state | u8 | lock state of that input, as `input_state` (0 no clock, 1 locking, 2 locked) |
| D+2 | health[k].rms_dbfs_x10 | i16 | RMS level over the window in 0.1 dBFS; −1200 = digital silence (the floor) |
| D+4 | health[k].peak_dbfs_x10 | i16 | largest sample of the window in 0.1 dBFS; −1200 = digital silence |
| D+6 | health[k].flags | u8 | bit0 `SILENT` (RMS under −60 dBFS for the whole window), bit1 `DIGITAL_ZERO` (only exact zeros in the window), bit2 `CLIPPED` (a full-scale sample in the window), bit3 `NOT_FED` (no encoder: the slot sends the silence frame) |
| D+7 | health[k].clips | u32 | full-scale samples since the input started |

`health[k]` describes **broadcast slot k** (the index of `slot[]` and of SET_BROADCAST) as seen at
the input that feeds it, so the P4 can show a level meter and "silent" / "clipping" per broadcast.
`health_count` may exceed `slot_count`: a board carrying 6 broadcasts (layout option B, 24 kHz 2 × 3)
reports 6 health entries while `slot[]` stays at most 4. Slots that share one input channel report
the same figures. The S31 fills these from `tx_audio_get_tdm_stats()` (TDM input) or its I2S meter;
a board without level figures sends `health_count` 0. The largest STATUS (4 slots, 6 health entries)
is 151 bytes.

### MONITOR_REPORT (0x22) — 57 bytes

Sent by `fw-s31-monitor` (optional receiver board, see monitor.md) every 10 s, one
frame per broadcast in its table. The monitor syncs to one broadcast at a time and rotates, so
the counters describe the **most recent monitoring window** of that broadcast (`window_ms`).
Lost-SDU rate = `lost / recv`. Unacknowledged; the P4 may ignore it.

| Off | Field | Type | Notes |
|---|---|---|---|
| 0 | broadcast_id | u32 | low 24 bits |
| 4 | name | char[33] | Broadcast_Name (UTF-8, NUL-padded) |
| 37 | rssi_dbm | i8 | smoothed RSSI, 127 = unknown |
| 38 | window_ms | u32 | length of the counted window; 0 = never synced |
| 42 | recv | u32 | SDUs received, all BIS of the broadcast |
| 46 | lost | u32 | SDUs the controller flagged lost |
| 50 | err | u32 | SDUs flagged possibly erroneous |
| 54 | sync_losses | u16 | PA/BIG sync losses since boot |
| 56 | bis_count | u8 | BIS synced in the window |

### EVENT (0x30) — 72 bytes

| Off | Field | Type |
|---|---|---|
| 0 | level | u8 — 0 debug, 1 info, 2 warn, 3 error |
| 1 | code | u16 — table below (`link_event_code_t`) |
| 3 | text | char[64] — for the log and the operator, in English |
| 67 | slot_mask | u8 — broadcast slots concerned (bit n = slot n); 0 = the whole board (appended 2026-10-24) |
| 68 | value | i32 — a number that goes with the code (table), 0 if none (appended 2026-10-24) |

Event codes. The S31 sends each on the change it names (not repeatedly); `ENCODER_LATE` at most once
per 10 s per slot. The P4 shows warn/error events to the operator and keeps them in its log; it never
changes the show because of one (study p.36: the S31 handles its own recovery).

| Code | Name | Level | slot_mask | value | Sent when |
|---|---|---|---|---|---|
| `0x0000` | NONE | any | — | — | free text only (older firmware, debug) |
| `0x0101` | INPUT_LOST | warn | 0, or the slots of that input | ms since the last good input | the audio input (I2S/TDM clock or data from the P4) stopped; the slots send the silence frame |
| `0x0102` | INPUT_BACK | info | as INPUT_LOST | ms the input was missing | the input is locked again and the slots carry it |
| `0x0201` | ENCODER_LATE | warn | the slot(s) | SDUs late since the last ENCODER_LATE | the encoder missed ISO intervals (`STATUS.slot[].sdu_late` grew) |
| `0x0301` | BIG_RESTART | warn | the slots of that BIG | reason: 1 relabel fallback, 2 controller error, 3 settings change, 4 stall | the S31 stopped and started one BIG again (receivers rejoin) |
| `0x0302` | BIG_START_FAILED | error | the slots of that BIG | `esp_err_t` or HCI status | a BIG did not start; the S31 retries |
| `0x0401` | CHAN_MAP_APPLIED | info | 0 | channels used (15..37) | a SET_CHAN_MAP map went to the controller (now or at the next start) |
| `0x0402` | CHAN_MAP_FAILED | error | 0 | HCI status | the controller refused a SET_CHAN_MAP map; the previous one stays |
| `0x0501` | IMAGE_CONFIRMED | info | 0 | `git_hash` of the image | a new firmware image passed its checks after its first boot and was marked valid |
| `0x0502` | IMAGE_ROLLED_BACK | error | 0 | `git_hash` of the rejected image (0 = unknown) | a new image failed its checks and the bootloader went back to the previous one |

Codes `0x8000`–`0xFFFF` are free for one firmware's own debug events (the P4 logs them with their
text and does nothing else). New shared codes are added to this table first (contract rule).

### ACK (0x7E) — 3 bytes, sent with flag `RESPONSE`

| Off | Field | Type |
|---|---|---|
| 0 | acked_seq | u8 |
| 1 | acked_type | u8 |
| 2 | result | u8 — 0 ok, 1 unsupported, 2 bad args, 3 busy, 4 locked (show mode) |

## The panel link (ADR-0041)

Added 2026-11-03 for ADR-0041: the touchscreen on its own P4 (`fw-p4-panel`), wired
to the hub by two signal wires and two grounds. The framing, CRC, receiver rules and compatibility rule above apply
unchanged; `proto_ver` stays 1. The link is **point to point, so messages carry no address** (`link_proto` has no address
field and needs none). The S31 links never carry these types.

| Item | Value |
|---|---|
| UART | hub UART3 (TX GPIO6, RX GPIO36, provisional until T1), panel TX GPIO20, RX GPIO21 |
| Speed | target 2 Mbaud, floor 921600, 8N1, no flow control; set at build time on both sides (no negotiation), chosen by bench test T2 |
| Roles | the panel starts everything: it sends the hello, the heartbeat and every request. The hub only answers and pushes meters |

### What travels

| Message | Direction | When | Wire bytes (largest) |
|---|---|---|---|
| HELLO (`0x01`, the layout above) | panel → hub | every 1 s until a HELLO_ACK came; again after the link went down | 38 |
| HELLO_ACK (`0x02`, `board_role` 3 HUB) | hub → panel | on every HELLO, also one with a foreign `proto_ver` | 48 |
| PING / PONG (`0x03` / `0x04`) | panel → hub / hub → panel | every 1 s (`LINK_HEARTBEAT_MS`, the panel is the session master) | 13 each |
| PANEL_REQUEST | panel → hub | a read or a tap | 249 |
| PANEL_ANSWER | hub → panel | one frame at a time | 249 |
| PANEL_LEVELS | hub → panel | 10 Hz (`LINK_PANEL_LEVELS_MS`) while the hub has heard the panel | 91 |

HELLO and HELLO_ACK are the existing messages, not new ones: they are the only two types the receiver rules deliver with a
foreign `proto_ver`, so a version mismatch between hub and panel can be shown. Firmware versions come with them; hub id and
features come from `GET /api/v1/info`. None of the panel's messages uses `ACK_REQUESTED` and the hub ignores any other
type: the panel retries reads itself and never retries an action, so an action cannot run twice.

### PANEL_REQUEST (0x50) — 3..240 bytes

| Off | Field | Type | Notes |
|---|---|---|---|
| 0 | id | u16 | the panel's counter, new for every request and retry; the answer carries it |
| 2 | line | char[1..238] | one control API request line as on the laptop cable (hubctl.md): `GET /api/v1/status`, `POST /api/v1/action/...`. No NUL, no newline; its length comes from `payload_len` |

A longer line cannot be sent on this link: the panel reports it as an error without sending. The hub unpacks into a
NUL-terminated copy (`link_panel_request_t.line`), which is what `console_api_answer_to()` parses in place.

### PANEL_ANSWER (0x51) — 5..240 bytes, sent with flag `RESPONSE`

| Off | Field | Type | Notes |
|---|---|---|---|
| 0 | id | u16 | the request's id |
| 2 | piece | u16 | 0, 1, 2, ... within this answer |
| 4 | flags | u8 | bit0 `LAST`: the answer is complete after this piece; other bits 0 |
| 5 | data | u8[0..235] | the next bytes of console_api's answer line `{"status":N,"body":...}`, no newline. A piece may end inside a UTF-8 character: the panel joins all pieces before it parses. A `LAST` piece may be empty (a log answer does not know its end before it comes) |

Rules:

- The panel keeps pieces of the id it waits for, in order. Another id, or a gap in `piece`, drops that answer; a read is
  sent again with a new id. An action is **not** sent again: it shows "hub not answering".
- The hub answers one request at a time. A PANEL_REQUEST that arrives while an answer is going out **replaces** it: no more
  pieces of the old id, and no `LAST` for it. A request read while another waits replaces the waiting one.
- Suggested panel timeouts: an action 1 s, a read 2 s (a 31 KB status takes 356 ms at 921600, plus building it).

### PANEL_LEVELS (0x52) — 18 + 2 × stream_count + 2 × input_count bytes

| Off | Field | Type | Notes |
|---|---|---|---|
| 0 | change | u32 | the control API's change counter (contract p4-ctl): when it moves, or every 5 s, the panel reads `GET /api/v1/status`. 0 until the hub has one |
| 4 | pending_id | u32 | `status.pending.id`; 0 = nothing pending. A hub confirmation appears on the panel within 100 ms |
| 8 | stream_count | u8 | 0..16 (`LINK_PANEL_MAX_STREAMS`): hub streams 1..16, the four broadcasts then the smartphone streams |
| 9 | input_count | u8 | 0..16 (`LINK_PANEL_MAX_INPUTS`): USB channels |
| 10 | stream_clip | u16 | bit i = stream i+1's clip light (`clipping` in the status) |
| 12 | stream_silent | u16 | bit i = stream i+1's `silent` |
| 14 | input_clip | u16 | bit i = USB channel i+1's clip light |
| 16 | input_silent | u16 | bit i = USB channel i+1's `silent` |
| 18 + 2·i | stream[i].rms, .peak | u8, u8 | level codes of `rms_dbfs` and `peak_dbfs` |
| 18 + 2·stream_count + 2·k | input[k].rms, .peak | u8, u8 | level codes |

A **level code** is `(dBFS + 60) x 2`: 0 = -60 dBFS or below, 120 = 0 dBFS, in 0.5 dB steps; 255 (`LINK_PANEL_LEVEL_NONE`) =
no meter, e.g. a stream that is off. `link_panel_level_from_x10()` makes one from 0.1 dBFS. Code x 5 is `hub_ui`'s meter
value (0..`UI_METER_MAX` 600). The panel computes hold and fall itself; exact figures and numbers on screen come from the
status. The largest LEVELS (16 + 16) is 82 bytes, 91 on the wire, about 910 B/s. A decoder rejects counts above 16 or a
payload too short for its counts; fields may be appended after the level arrays.

### Wire rules

From ADR-0041 point 5. The numbers are starting values until bench test T3.

- **The hub drives GPIO6 only after it has heard the panel:** it installs the UART with no TX pin, connects GPIO6 on the
  first valid frame, and after `LINK_PANEL_SILENCE_MS` (2000 ms) without a valid frame makes GPIO6 an input again and stops
  LEVELS. Only a frame that passed COBS, CRC and length counts as heard; a foreign `proto_ver` HELLO is answered with
  HELLO_ACK and starts nothing else.
- **The panel** drives its TX as soon as its firmware runs: at most one HELLO and one PING a second (51 bytes) until it hears the hub.
- **Nothing on the hub waits for the panel.** One task at priority 2 on core 1, which sends one frame at a time and checks
  before each whether LEVELS is due. Without flow control the UART always drains, so a dead panel cannot hold a send.
- **Ceiling for noise and floods.** Over `LINK_PANEL_BAD_FRAMES_MAX` (20) bad frames (`err_cobs + err_crc + err_short +
  err_length + err_overflow`) or `LINK_PANEL_RX_BYTES_MAX` (4096) received bytes in one second, the hub turns its RX
  interrupts off for `LINK_PANEL_RX_OFF_MS` (1000 ms), then flushes and goes on. The byte limit is needed because a line of
  zero bytes is legal padding and counts as no error. `uart_disable_rx_intr()` is not enough: it leaves `UART_INTR_BRK_DET`
  and `UART_INTR_RXFIFO_OVF` on, so use `uart_disable_intr_mask()` with those two and `RXFIFO_FULL | RXFIFO_TOUT`.

### Timing and traffic

Frame overhead is 9 bytes (header 5, CRC 2, COBS 1, delimiter 1); a PANEL_ANSWER adds 5, so 14 bytes per 235 of data, 6 %.

| What | Wire bytes | At 2 Mbaud | At 921600 |
|---|---|---|---|
| Largest frame, the longest LEVELS waits behind it | 249 | 1.25 ms | 2.70 ms |
| LEVELS, largest | 91 | 0.46 ms | 0.99 ms |
| Status in a show, 13 KB (56 pieces) | 13,784 | 69 ms | 150 ms |
| Largest status, 31 KB (132 pieces; `hub_console.c`, 2026-11-02) | 32,848 | 164 ms | 356 ms |

These are computed, not measured. LEVELS waits one frame only if the hub has no more than one frame queued: see the TX note below.

### UARTs on each side

**The hub does not use `link_uart`** (`hub_panel`, part p4-link). It uses `link_encode()`, `link_rx_feed()` and the
pack / unpack functions directly on the ESP-IDF driver, because `link_uart`:

- connects the TX pin in `link_uart_start()` and sends a delimiter at once, and its session then sends PING every second (master) or
  PONG (slave), which breaks the first wire rule;
- runs `on_frame` in its own task with the link's mutex held: a 31 KB answer there stops the session and blocks every other send, and
  a second task to avoid that costs another TCB in internal RAM;
- writes with `uart_write_bytes()`, which waits for ring space, and has a fixed 3 s link timeout, while the hub needs neither its
  retransmission nor the 249-byte frame it keeps for it.

How `hub_panel` should use the driver:

| Item | Choice | Why |
|---|---|---|
| Install | inside the task, on core 1 | the driver's interrupt follows the core that calls `uart_driver_install()` |
| Rings | `uart_driver_install(UART_NUM_3, 256, 0, 0, NULL, 0)` | RX holds a largest request and a PING with the 128-byte FIFO's help. No TX ring: 0 bytes, and LEVELS waits behind one frame, not behind 640 bytes of ring and FIFO |
| TX | `uart_tx_chars()` (FIFO only, never waits) in a loop with `vTaskDelay(1)` | no TX interrupt at all; at most 128 KB/s, so 13 KB takes about 110 ms at 2 Mbaud and full speed at 921600. `uart_write_bytes()` also works without a ring, with one interrupt and one task wake per FIFO refill |
| RX threshold | `uart_set_rx_full_threshold(UART_NUM_3, 32)` | the default 120 leaves 8 bytes before the FIFO overflows: 40 us at 2 Mbaud. 32 leaves 96 bytes, 480 us |
| Stack | `xTaskCreatePinnedToCoreWithCaps(..., MALLOC_CAP_SPIRAM \| MALLOC_CAP_8BIT)`, 8192 B as `hub_console` | allowed: `CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM=y` on the hub. **Nothing on this task may touch flash:** `spi_flash_disable_interrupts_caches_and_other_cpu()` asserts on a PSRAM stack and the hub would reboot. Today `hub_ctl_do()` has no flash call (no NVS or partition writes in `fw-p4-hub`; profiles go to the microSD card); a new action that adds one must hand it to another task |
| Decoder, buffers | `link_rx_t`, line, answer buffer, snapshot in PSRAM | only this task touches them |

**The driver's rings and state cannot go to PSRAM.** It allocates them with `MALLOC_CAP_DEFAULT`, which on the P4 tries internal
RAM first, and it has no option for this. Internal RAM for `hub_panel`, by reading (estimate, log the heap before and
after to measure): about 1.9 KB: `rx_data_buf` 512, RX ring 256 + its control block about 100, five semaphores about 420,
`uart_obj_t` about 200, interrupt and pattern queue about 80, TCB about 360. A 512-byte TX ring would make it 2.5 KB.

**The panel uses `link_uart`** with the options below, as session master. It has no audio, so RAM is not tight there, but it
takes up to 200 KB/s while LVGL draws:

| Field of `link_uart_cfg_t` | Panel | Meaning (all added at the end 2026-11-03; 0 = what every link had before) |
|---|---|---|
| `baud` | 2000000 or 921600 (T2) | existing field |
| `rx_ring` | 4096 (20 ms at 2 Mbaud) | driver RX ring, above 128 bytes; 0 = 1024. Internal RAM on any board |
| `tx_ring` | 0 | driver TX ring, above 128 bytes; 0 = 1024; `LINK_UART_NO_TX_RING` = none (each send waits for the FIFO). Internal RAM on any board |
| `rx_full_thresh` | 64 (320 us at 2 Mbaud) | 1..127; 0 = the driver's 120 |
| `stack_bytes` | 0 | link task stack; 0 = 4096 |
| `stack_in_psram` | false | stack in PSRAM where the image allows it, else in internal RAM. The callbacks must then never touch flash |
| `priority` | above LVGL's | existing field: while LVGL holds the link task off for 20 ms the ring is full and an answer is lost |

The S31 links set none of the new fields and behave as before. The driver's interrupt follows the core that calls
`link_uart_start()`, as it always did; `cfg.core` places only the task.

## Session (`link_session.h`)

Pure logic with injected time. It runs the same way on both chips and in the tests.

```
               any valid frame                     3000 ms without a valid frame
   ┌──────┐  ─────────────────────▶  ┌────┐  ──────────────────────────────────▶  ┌──────┐
   │ DOWN │                          │ UP │                                       │ DOWN │
   └──────┘  ◀─────────────────────  └────┘  ◀──────────────────────────────────  └──────┘
```

- **Heartbeat:** the master sends PING every 1000 ms whatever the link state, so a recovery is
  noticed. Both roles answer PING with PONG. So each side receives something about every second.
- **Link down** after 3000 ms without a valid frame (`LINK_ACT_LINK_DOWN`, reported once). **Up**
  again on the next valid frame. A foreign `proto_ver` never brings the link up; it raises
  `LINK_ACT_VERSION_MISMATCH` instead.
- **Acknowledged requests:** one outstanding request at a time. With no matching ACK (same
  `seq` and `type`) within 200 ms, it is retransmitted unchanged. After 3 retransmissions (4 sends)
  and one more timeout, it fails (`LINK_ACT_ACK_FAILED`). The P4 shows the failure and retries at
  the next configuration push.
- **Losing the link never changes behaviour** (study p.36). The S31 keeps broadcasting with its last
  settings, and the P4 keeps the I2S clocks running and shows a warning. Neither side stops or resets
  anything because the link dropped.

### Start-up sequence (P4 side)

1. Send `0x00`, then HELLO.
2. On HELLO_ACK: check `proto_ver`, record role, slots, `bd_addr` and firmware version (shown on the
   screen).
3. SET_CHAN_MAP (the venue's map; `NEXT_START` set if STATUS shows the board on air; ACK `1` from an
   older S31 is not an error), SET_MODE, SET_INPUT, then SET_BROADCAST for each slot. Each waits for
   its ACK.
4. START (slot mask). From then on, STATUS arrives every second.
5. After a link-down/up cycle, repeat from step 1. Every step is idempotent, so an S31 that never
   stopped just keeps broadcasting.

## Timing budget

At 921600 baud, one byte takes ~10.9 µs. The largest frame (SET_BROADCAST, ~148 bytes on the wire)
takes ~1.6 ms. STATUS at 1 Hz is ~80 bytes/s for 2 slots and at most ~160 bytes/s (4 slots, 6
health entries). Link traffic is negligible, and it runs in
a normal-priority task that never touches the audio path. The panel link has its own figures:
[Timing and traffic](#timing-and-traffic).
