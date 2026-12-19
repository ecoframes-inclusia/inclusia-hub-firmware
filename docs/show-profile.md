# Show profile format (`show_profile`)

A show profile holds everything that changes from one screening or venue to the next. The P4 keeps
profiles as INI text files on its microSD card: the live one is `/sdcard/profile.ini`, the library
`/sdcard/profiles/*.ini` (the whole card layout, agreed with sdstore, is in [storage.md "Card
layout"](storage.md#card-layout)). The operator loads one on the touchscreen, and the P4 pushes it to
the two S31 transmitters over the control link (`docs/link-protocol.md`). Parser, validator and writer are in `common/components/show_profile`
(pure C, host-tested). This file is the contract "show-profile-format"; it changes
by addition only.

## Syntax

- UTF-8 text. A UTF-8 byte-order mark is accepted, as are LF or CRLF line endings.
- `[section]` headers; `key = value` lines. Whitespace around keys and values is trimmed.
- Comment lines start with `;` or `#`. There are **no inline comments**, so `name = Hall #1` is a
  valid name.
- A value wrapped in double quotes keeps its leading and trailing spaces: `name = "  Hall 1 "`.
- Keys, section names and booleans are case-insensitive. Booleans: `true/false`, `yes/no`,
  `on/off`, `1/0`.
- Integers are decimal, or hexadecimal with `0x` (useful for `broadcast_id`).
- Unknown sections and keys are **ignored with a warning** (counted in `show_parse_result_t.warnings`),
  so newer files still load on older firmware.
- Parsing stops at the first error and reports the **line number** and a message. Errors across
  fields (duplicates, missing names) are reported with line 0.
- Language codes written in another form (`gre`, `el`, `pt-BR`) are rewritten to ISO 639-3 and
  **reported** (`show_parse_result_t.lang_normalised` and `.notes`, added 2026-10-24): see
  [Language codes](#language-codes-iso-639-3-2026-10-24).

## Sections and keys

### Applies: what a change interrupts

Every key below has an **Applies** entry: what happens on air when its value changes in the live
profile (a reload, or a command from a front end). p4-ctl's on-air guard (SETUP / ON AIR / SHOW,
`docs/control-api.md`) decides from it what needs a confirmation on air; this column only says what
a change interrupts. The entries are the worst case the hub must plan for; a part that learns to
apply a key more gently (e.g. an S31 that updates metadata without a restart) asks profile to
update its entry.

| Applies | What a change does |
|---|---|
| `live` | Takes effect at once; listeners hear nothing of it (screen text, the settings lock). |
| `audio` | Takes effect at once in the P4's audio path. The S31s are not touched, so the broadcasts keep running and listeners stay connected, but they hear the change: a route change (`usb_channel`, `mix_with`) crossfades over 20 ms (ADR-0009); a new `extra_delay_ms` makes the sound jump by the difference. The line out's `[line_out]` keys (added 2026-11-04) are `audio` too: only the hall's speakers hear it (a source change dips them 10 ms down and 10 ms up, no click; a level change is the DAC's own ramp); in show mode they change only between films, see [The hall's line out](#the-halls-line-out-2026-11-04). |
| `bcast` | Restarts that broadcast on its S31 (a new SET_BROADCAST): its listeners lose sound for a few seconds and their receivers may have to find it again. A change of `board`/`slot` stops it on the old slot and starts it on the new one. |
| `all` | Restarts every enabled broadcast (the value is part of every SET_BROADCAST). |
| `mcast` | Restarts the smartphone streams (Wi-Fi multicast); smartphones re-join. Today the hub applies `[multicast]` only when it starts (`hub_ctl.h`, `hub_ctl_reload_profile`), until p4-mcast's live reload lands. |
| `build` | Says which USB card (firmware build) the file was written for. A hub refuses a profile for the other card, so the value never changes on a running hub (`input_channels`, see [The USB card](#the-usb-card)). |
| `card` | Routes for the other USB card (`[routes.<n>ch]`). A running hub never plays them: its card is fixed for the boot, and it uses them only when it starts with that card. Listeners hear nothing of a change (added 2026-09-29, see [One microSD card for both ports](#one-microsd-card-for-both-ports)). |
| `phone` | Only that smartphone-only stream (`[phone.N]`, added 2026-10-05, ADR-0019); no Auracast broadcast and no other stream is touched. A `name`, `lang` or `program_info` change re-announces it (a new SDP version over SAP, p4-mcast's live names): smartphones playing it play on and show the new text, and the smartphones' stream lists update (U16). `enabled` starts or stops that stream: smartphones playing a stopped stream lose it. See [Smartphone-only streams](#smartphone-only-streams-adr-0019). |
| `encode` | Which smartphone streams the hub encodes itself and at what Opus bitrate (`[multicast] hub_encode_max` and `quality`, added 2026-10-06, ADR-0025). Set **between films**, under the film audio plan's show-mode rule (no film playing or armed within 10 s, USB quiet; ADR-0025 point 1). No Auracast broadcast is touched and no smartphone re-joins: a bitrate change takes effect at the next 20 ms frame without a click; a stream that moves between the hub's and the laptop's encoder (ADR-0023) keeps its group and announcement but may lose sound for a moment during the hand-over. See [The film audio plan](#the-film-audio-plan-adr-0025). |
| `announce` | **Nothing anyone hears** (added 2026-10-30, ADR-0036 S2: `role`, `original_lang`). The smartphone streams concerned are announced again (a new SDP version over SAP, as a `name` change under `phone`): smartphones playing them play on and show the new value, the smartphones' lists update. No Auracast broadcast is touched (Auracast does not carry these values), and no stream starts, stops or re-joins. In show mode the film plan sets them between films, as the names (U16). See [Roles and the original language](#roles-and-the-original-language-adr-0036-s2-2026-10-30). |
| `sync` | Moves the moment everything the audience hears is played (`presentation_ms`, ADR-0015). At once in the P4's audio path (the Auracast feed and the local output jump by the difference, as `audio`) and in the smartphones' announcement (every smartphone re-times: a jump, or a short gap); from 0 or to 0 it switches every path between the presentation time and today's behaviour. The laptop's audio lead follows only when the show runner starts again, so until then the sound is off the picture by the difference: set it between screenings (added 2026-09-30, see [Presentation time](#presentation-time-adr-0015)). |

### `[show]`

| Key | Default | Range | Applies | Meaning |
|---|---|---|---|---|
| `name` | *(empty)* | ≤ 63 bytes | `live` | Shown on the P4 screen and in logs |
| `extra_delay_ms` | 0 | 0..500; 0 while `presentation_ms` is set | `audio` | Extra delay on the Auracast feed (to line up with the Wi-Fi stream or the hall PA). In this release it has no effect: the hub plays the Auracast feed without it. See [Presentation time](#presentation-time-adr-0015) |
| `tx_power_dbm` | 0 | −30..20 | `all` | BIS transmit power for both S31 boards; set per hall so coverage stays inside the room |
| `mode` | `normal` | `normal`, `show` | `live` | `show` locks settings on the P4 and the S31s |
| `input_channels` | 4 | 2..16 (2..8 before 2026-10-06); on a hub, its card's count (4, 8, or 16 with the 16-channel card) | `build` | The USB card the profile was written for, as the number of channels the laptop sends: 4 = the default hub build (four mono versions), 8 = the 8-channel build (four stereo pairs, ADR-0009, or eight mono versions), 16 = the 16-channel card (sixteen mono versions, ADR-0020; added 2026-10-06). A file without the key is a 4-channel profile. A hub refuses a profile for the other card, unless the file also has a `[routes.<n>ch]` section for that card: see [The USB card](#the-usb-card). |
| `presentation_ms` | 0 (off) | 0, or 100..2000; empty = 0 | `sync` | The presentation time T (ADR-0015, added 2026-09-30): how long after the sound leaves the laptop everything the audience hears is played (smartphones, Auracast, the kit's local output). 0 or no key = off: every path plays as it does without this key. See [Presentation time](#presentation-time-adr-0015) |
| `ui_lang` | *(empty)* | empty, or a language code of at most 11 characters | `live` | The touchscreen's language (added 2026-10-06, ADR-0022 point 4): ISO 639-3 as the Show Player's festival language (`ell`, `eng`), or ISO 639-1 (`el`), optionally with a region or script (`pt-BR`, `es-419`, `zh_Hant`). Empty or no key = the firmware's built-in language (`CONFIG_HUB_UI_LANG`). See [Touchscreen language](#touchscreen-language-ui_lang-adr-0022) |
| `auracast_layout` | `A` | `A` or `S` (case-insensitive; empty = `A`); `B` is reserved (refused) | `all` | How each S31 board arranges its four slots (added 2026-10-29, ADR-0036 point 5). `A`: every broadcast is one mono slot, as before. `S`: a board that carries a stereo broadcast (`stereo = 1`) sends it on slots 0 (left) and 1 (right), its mono copy on slot 2 and one mono broadcast on slot 3; a board without one is as under `A`. The firmware sends `A` until the layout round (ADR-0036 S3). See [Stereo versions](#stereo-versions-adr-0036-2026-10-29) |
| `original_lang` | *(empty)* = unknown | empty, or ISO 639-3 stored lowercase; ISO 639-2/B (`gre`), ISO 639-1 (`el`) and a BCP 47 region are rewritten and reported, as `lang` | `announce` | The language the **film was made in** (added 2026-10-30, ADR-0036 S2), e.g. `eng` for an English film shown with a Greek dub. Smartphones use it with each version's `role` (`a=x-orig-lang`). See [Roles and the original language](#roles-and-the-original-language-adr-0036-s2-2026-10-30) |

### `[broadcast.1]` … `[broadcast.4]`

A section that is **present is enabled** unless it contains `enabled = false`.

| Key | Default (blank) | Rule | Applies | Meaning |
|---|---|---|---|---|
| `enabled` | true if the section exists | bool | `bcast` | |
| `name` | — | 4..32 UTF-8 bytes, unique | `bcast` | Auracast **Broadcast Name** in the receivers' list. Latin letters are advised: small receiver screens may not render Greek |
| `lang` | — | 3 letters (ISO 639-3), stored lowercase; ISO 639-2/B (`gre`), ISO 639-1 (`el`) and a BCP 47 region (`pt-BR`) are rewritten to ISO 639-3 and reported (2026-10-24) | `bcast` | Language metadata (Auracast's Language LTV), e.g. `eng`, `ell`. See [Language codes](#language-codes-iso-639-3-2026-10-24) |
| `program_info` | *(empty)* | ≤ 63 bytes (the S31 sends ≤ 40: longer is refused by the S31, SET_BROADCAST result 2, and the broadcast stays unnamed) | `bcast` | Program_Info metadata, e.g. `Ακουστική περιγραφή` |
| `preset` | `24_2_1` | BAP broadcast preset | `bcast` | `8_1/2`, `16_1/2`, `24_1/2`, `32_1/2`, `441_1/2`, `48_1..6`, each with `_1` (standard) or `_2` (high reliability) |
| `rtn` | 0 | 0..15 | `bcast` | Retransmissions; 0 = the preset's value |
| `board` | A,A,B,B | `A`/`B` | `bcast` | Which S31 sends it |
| `slot` | 0,1,0,1 | 0..3 (0/1 before 2026-10-24); 4..5 reserved | `bcast` | Which of that board's broadcasts (TDM slot of its bus): two on the stereo I2S buses, four with the TDM buses (Option A). See [Four slots per board](#four-slots-per-board-option-a-2026-10-24) |
| `usb_channel` | 0,1,2,3 | < `input_channels`, unique | `audio` | USB channel (0-based) that feeds this broadcast |
| `mix_with` | *(empty)* | empty, or < `input_channels` and ≠ `usb_channel`, unique | `audio` | Second USB channel (0-based): the broadcast carries the mono mix `(usb_channel + mix_with) / 2` (−6 dB) of the two. Empty = mono from `usb_channel` alone. See [Routing](#routing-one-channel-or-a-stereo-pair). |
| `stereo` | 0 | `0`/`1` (any boolean); with `1` the route must be a pair: `usb_channel` even (USB 1, 3, ... 15) and `mix_with = usb_channel + 1` | `phone` under `auracast_layout = A`, `all` under `S` | The version is **stereo** (added 2026-10-29, ADR-0036): left `usb_channel`, right `mix_with`, kept apart for every stereo destination (its smartphone stream, the line out, and on Auracast under layout `S`); every mono destination plays the mix. 0 = mono, as before. See [Stereo versions](#stereo-versions-adr-0036-2026-10-29) |
| `role` | *(empty)* = `unknown` | `original`, `dub`, `ad`, `hoh`, `kids`, `easy`, `commentary`, `spoken` or `unknown` (case-insensitive, stored lowercase); empty = `unknown` | `announce` | **What the version is** (added 2026-10-30, ADR-0036 S2): the film's own sound, a dub, audio description (the film mix with the describer), clear dialogue for the hard of hearing, ... Sent on its smartphone stream (`a=x-role`); the Auracast broadcast does not carry it. See [Roles and the original language](#roles-and-the-original-language-adr-0036-s2-2026-10-30) |
| `encrypted` | false | bool | `bcast` | Public screenings stay unencrypted (study p.12) |
| `broadcast_code` | *(empty)* | 4..16 bytes if encrypted | `bcast` | Broadcast Code |
| `broadcast_id` | 0 | 0 or 24-bit | `bcast` | 0 = the transmitter keeps its own stable random id |

Enabled broadcasts must not share a `board`+`slot`, a USB channel (a `usb_channel` or a `mix_with`
of one is the `usb_channel` or `mix_with` of none of the others), a `name`, or a non-zero
`broadcast_id`. Disabled broadcasts are not cross-checked. The enabled smartphone-only streams below share
the name and USB channel rules with them. Since slots are unique per board, a board carries at most
four broadcasts (slots 0..3); whether the hub's build sends slots 2-3 is `show_profile_check_slots()`.

### `[phone.1]` … `[phone.12]` (optional, added 2026-10-05, ADR-0019; 5..12 added 2026-10-06)

Up to twelve **smartphone-only streams** (four until 2026-10-06): versions sent to smartphones (Wi-Fi multicast
and direct copies) but not on Auracast. A section that is **present is enabled** unless it contains
`enabled = false`, as for broadcasts. A file without these sections has no smartphone-only streams, and a
hub then behaves exactly as before. See [Smartphone-only streams](#smartphone-only-streams-adr-0019) and
[Sixteen versions](#sixteen-versions-adr-0020).

| Key | Default (blank) | Rule | Applies | Meaning |
|---|---|---|---|---|
| `enabled` | true if the section exists | bool | `phone` | |
| `name` | — | 4..32 UTF-8 bytes, unique across the enabled broadcasts and smartphone streams | `phone` | The stream's name in the smartphones' list (the SDP session name, as a broadcast's smartphone stream) |
| `lang` | — | as `[broadcast.N] lang`: ISO 639-3, other forms rewritten and reported (2026-10-24) | `phone` | Language, e.g. `ell`, `fra` |
| `program_info` | *(empty)* | ≤ 63 bytes | `phone` | Shown on smartphones under the name, e.g. `Καθαροί διάλογοι` |
| `usb_channel` | 4..15 for smartphone stream 1..12 (USB 5..16) | < `input_channels`, unique across broadcasts and smartphone streams | `audio` | USB channel (0-based) that feeds this stream |
| `mix_with` | *(empty)* | empty, or < `input_channels` and ≠ `usb_channel`, unique as `usb_channel` | `audio` | As in `[broadcast.N]`: the mono mix `(usb_channel + mix_with) / 2`; empty = mono |
| `stereo` | 0 | as in `[broadcast.N]`: with `1` the route must be a pair | `phone` | The stream is stereo (added 2026-10-29, ADR-0036): one Opus stereo stream (`sprop-stereo=1`, multicast.md "Stereo streams"); 0 = mono. See [Stereo versions](#stereo-versions-adr-0036-2026-10-29) |
| `role` | *(empty)* = `unknown` | as in `[broadcast.N]` | `announce` | What the version is (added 2026-10-30, ADR-0036 S2), e.g. `hoh` for a clear-dialogue version, `spoken` for spoken subtitles. A section with only a `role` is written back (the stream is "in use"). See [Roles and the original language](#roles-and-the-original-language-adr-0036-s2-2026-10-30) |

There is no `preset`, `rtn`, `board`, `slot`, `encrypted`, `broadcast_code` or `broadcast_id`: such
keys in a `[phone.N]` section are unknown keys (ignored with a warning). The stream's multicast group
is `group.pN` in `[multicast]`.

### `[routes.4ch]` or `[routes.8ch]` (optional, added 2026-09-29)

The routes for the other USB card, so one file works on both ([One microSD card for both
ports](#one-microsd-card-for-both-ports)). `<n>` is that card's channel count (2..16, 2..8 before
2026-10-06; 4, 8 or 16 on a hub: `[routes.16ch]` for the 16-channel card) and must differ from
`[show] input_channels`; a file has at most one such section. It starts from that card's default
layout (the table in [Routing](#routing-one-channel-or-a-stereo-pair)), so an empty section means "the
default routes on that card".

| Key | Default | Rule | Applies | Meaning |
|---|---|---|---|---|
| `usb_channel.1` … `usb_channel.4` | that card's default layout | < `<n>`, unique | `card` | Broadcast N's `usb_channel` on that card. Without `mix_with.N` next to it, broadcast N is mono there |
| `mix_with.1` … `mix_with.4` | that card's default layout | empty, or < `<n>` and ≠ `usb_channel.N`, unique | `card` | Broadcast N's `mix_with` on that card; empty = mono |
| `usb_channel.p1` … `usb_channel.p12` | 4..15 (USB 5..16, mono) | < `<n>`, unique | `card` | Phone stream N's `usb_channel` on that card (added 2026-10-05; p5..p12 2026-10-06). Without `mix_with.pN` next to it, smartphone stream N is mono there |
| `mix_with.p1` … `mix_with.p12` | *(empty)* | empty, or < `<n>` and ≠ `usb_channel.pN`, unique | `card` | Smartphone stream N's `mix_with` on that card; empty = mono |
| `line_out.usb_channel` | `[line_out]`'s | empty, or < `<n>` | `card` | The line out's `usb_channel` on that card (added 2026-11-04). Without `line_out.usb_channel_r` next to it, the line out plays that one channel on both sides there. See [The hall's line out](#the-halls-line-out-2026-11-04) |
| `line_out.usb_channel_r` | `[line_out]`'s | empty, or < `<n>` and ≠ the left channel there | `card` | The line out's `usb_channel_r` on that card (added 2026-11-04); empty = the left channel on both sides |

The rules of `usb_channel` and `mix_with` apply against `<n>` channels, for the enabled broadcasts
and smartphone streams (which are the same on both cards). Everything else in the file is shared by both
cards. A smartphone stream's default route (USB 5..16) exists only on a card with that many channels: on
the 4-channel card an enabled smartphone stream needs its own `usb_channel.pN` (a channel no enabled
broadcast reads), and on the 8-channel card smartphone streams 5..12 (default USB 9..16) do, or the file
is refused.

`stereo` (2026-10-29) has no key here: it belongs to the version and is the same on both cards. So the
route of a stereo version on the other card must be a pair too (`usb_channel.N` even and `mix_with.N`
= `usb_channel.N + 1`), or the file is refused (`routes.4ch: broadcast.1 stereo: USB 1 is not a pair
(use USB 1+2)`); an empty section's default routes are pairs only on the 8-channel card.

### `[multicast]`

| Key | Default | Applies | Meaning |
|---|---|---|---|
| `enabled` | false | `mcast` | Opus/RTP multicast from the P4 over Ethernet (study p.24) |
| `group.1` … `group.4` | `239.255.10.1:5004` … `239.255.10.4:5010` | `mcast` | Group for broadcast 1..4; must be multicast (224.0.0.0/4), and must be distinct when enabled |
| `group.p1` … `group.p12` | `239.255.10.5:5012` … `239.255.10.16:5034` (smartphone stream N: `239.255.10.(4+N):(5010+2N)`) | `mcast` | Group for smartphone stream 1..12 (added 2026-10-05; p5..p12 2026-10-06); when multicast is enabled, an enabled smartphone stream's group must be multicast and distinct from `group.1..4` and from the other enabled smartphone streams' groups. Written only for the smartphone streams in use |
| `sap` | true | `mcast` | Announce the streams with SAP on 239.255.255.255:9875 |
| `double_send` | true | `mcast` | Send each RTP packet twice, 20 ms apart |
| `hub_encode_max` | 0 (the build default) | 0..8; empty = 0 | `encode` | How many smartphone streams the hub encodes itself (added 2026-10-06, ADR-0023/ADR-0025): the first ones sent, in stream order (the enabled broadcasts 1..4, then the smartphone-only streams 5..16); the Show Player's laptop encodes the rest. 0 = the firmware's `CONFIG_HUB_MCAST_HUB_ENCODE_MAX` (4). Written only when not 0. See [The film audio plan](#the-film-audio-plan-adr-0025) |
| `quality` | `auto` | `auto`, `64`, `96` or `128`; empty = `auto` | `encode` | Opus bitrate of the smartphone streams in kbit/s (added 2026-10-06, ADR-0025 point 5). `auto` = ADR-0025's table by the number of hub-encoded streams (128 for 1..4, 96 for 5..6, 64 for 7..8) and 128 for the laptop's; a number forces that bitrate for every smartphone stream. Written only when not `auto` |

### `[line_out]` (optional, added 2026-11-04)

What the hub's **analog line out** (the PCM5122 DAC's RCA outputs, the hall's speakers) plays. A file
without the section plays stream 1 at the build's level, as before. See [The hall's line
out](#the-halls-line-out-2026-11-04).

| Key | Default | Range | Applies | Meaning |
|---|---|---|---|---|
| `source` | `stream` | `stream`, `usb` or `off` (case-insensitive); empty = `stream` | `audio` | What the line out plays: a hub stream, USB channels, or silence |
| `stream` | 1 | 1..16; empty = 1 | `audio` | With `stream`: the hub stream (1..4 the broadcasts, 5..16 the smartphone-only streams) with its route and mix, as before |
| `usb_channel` | *(empty)* | empty, or 0 .. `input_channels` - 1; needed with `usb` | `audio` | With `usb`: the left channel, 0-based as `usb_channel` everywhere (0 = USB 1) |
| `usb_channel_r` | *(empty)* | empty, or 0 .. `input_channels` - 1 and ≠ `usb_channel` | `audio` | With `usb`: the right channel; empty = `usb_channel` on both sides |
| `mono` | 0 | boolean | `audio` | With `usb` and `usb_channel_r`: both sides play the mix (L + R) / 2 (ADR-0036 rule 3), for a mono PA. Without `usb_channel_r` accepted, no effect |
| `level_db` | *(empty)* = the build's level (-6) | -60..0, whole dB; empty = the build's | `audio` | The output level below the DAC's full scale (2.1 V RMS) |

## Routing: one channel or a stereo pair

Every Auracast broadcast is mono (until ADR-0036's layout `S`: [Stereo
versions](#stereo-versions-adr-0036-2026-10-29), where `stereo = 1` keeps such a pair apart). Each
broadcast takes either **one USB channel** (`usb_channel` alone) or **a stereo pair mixed to mono**
(`usb_channel` plus `mix_with`), decided in ADR-0009:

- The mix is `(a + b) / 2`, a fixed −6 dB. It never clips; sound that is the same in both channels
  (centred dialogue) keeps its level, wide uncorrelated sound (music, ambience) comes out 3 dB lower.
  media matches the versions' loudness on this mono mix, not on the stereo signal.
- A mono sum cancels anything out of phase between L and R (the surround part of a Dolby Surround
  Lt/Rt track); dialogue is not affected. A mono version made by media from a 5.1 master is better
  than the router's sum when there is one.
- Channels are **0-based in the file** and 1-based on the screen: "USB 3+4" is `usb_channel = 2`
  with `mix_with = 3`. The order of the two does not matter.
- The P4 router does the mix (`router_map_from_profile()`); the S31s never see `usb_channel` or
  `mix_with`. Both are `audio` keys: a route change crossfades over 20 ms and the broadcasts keep
  running (on air only after a confirmation, never in SHOW mode: ADR-0009, p4-ctl).
- `show_profile_serialize()` writes `mix_with` only for a broadcast that mixes, so a mono profile
  is exactly what it was before this key existed. Firmware older than this key reads a profile with
  a mix, but ignores `mix_with` with a warning and plays `usb_channel` alone.
- In C, `show_broadcast_t.mix` (false = mono) and `.mix_with` (ignored while `mix` is false): a
  zero-filled broadcast is mono.

The hub has two USB builds (ADR-0009): **4 channels** (the default: four mono versions on USB 1..4)
and **8 channels** (four stereo pairs in 7.1 order). The default layout for each is
`show_profile_default_ch(p, venue, usb_audio_channels())`:

| Broadcast | 4-channel build | 8-channel build (7.1 names) |
|---|---|---|
| 1 INT | USB 1: `usb_channel = 0` | USB 1+2 (FL, FR): `usb_channel = 0`, `mix_with = 1` |
| 2 EL | USB 2: `usb_channel = 1` | USB 3+4 (FC, LFE): `usb_channel = 2`, `mix_with = 3` |
| 3 AD | USB 3: `usb_channel = 2` | USB 5+6 (BL, BR): `usb_channel = 4`, `mix_with = 5` |
| 4 KIDS | USB 4: `usb_channel = 3` | USB 7+8 (SL, SR): `usb_channel = 6`, `mix_with = 7` |

Any other combination is allowed as long as no USB channel feeds two enabled broadcasts, e.g. on the
8-channel build a mono AD track on USB 5 alone (`usb_channel = 4`, no `mix_with`). An example for the
8-channel build with Greek text is `tools/ui_sim/profiles/festival_8ch.ini`.

The 16-channel card (ADR-0020, added 2026-10-06) is mono: its default layout is the 4-channel one,
broadcast N on USB N, and its smartphone streams on USB 5..16 (`show_profile_default_ch(p, venue, 16)` =
`show_profile_default_mono16(p, venue)`, [Sixteen versions](#sixteen-versions-adr-0020)). Only the
8-channel card has the stereo-pair layout; any other count is mono on USB 1..4.

## The USB card

A USB channel number means different things on the two cards: on the 8-channel card USB 1 and 2 are
the two halves of INT's stereo pair, while on the 4-channel card they are INT and EL. A 4-channel
profile on the 8-channel card would play INT's halves as INT and EL. So a profile says which card it
was written for, and a hub refuses a profile for the other card (decided on
2026-09-26):

- `[show] input_channels` is the channel count of that card: 4 or 8, or 16 for the 16-channel card
  (2026-10-06). A file without the key is a 4-channel profile, as is every file written before the
  8-channel build.
- A hub takes a profile only when `input_channels` equals its card's channel count
  (`usb_audio_channels()`). Otherwise it refuses the profile with this message (or the same with 8
  and 4 swapped):

  `profile for the 4-channel USB card; this Inclusia has the 8-channel card`

  "Inclusia" is the box's name on screens (our naming of 2026-10-04, U15); firmware built
  before 2026-10-04 writes "this hub has" instead, so a tool that reads the message keys on
  "profile for the" and " has the", never on the word in between. The message is at most 76
  characters (72 for one-digit counts), short enough for the touchscreen's reload result after
  `profile.ini: `.

  At boot the hub then starts with its built-in default for its card (`show_profile_default_ch()`);
  a reload or an apply keeps the live profile (`INVALID`, [control-api.md](control-api.md) "The
  other USB card"). The rule is equality: a hub also refuses values from 2 to 8 other than its
  own card's count.
- In C, `show_profile_check_card(p, usb_audio_channels(), err, len)` checks this after parsing and
  writes that message; `hub_api_card_check()` and tools/api_sim have the same rule and text. Callers
  never overwrite `input_channels` with the card's count: that loads a 4-channel profile silently
  on the 8-channel card.
- Since 2026-09-29 a file may also carry the routes for the other card (`[routes.<n>ch]`, next
  section). The hub then calls `show_profile_for_card(p, usb_audio_channels(), err, len)` instead:
  the same check and message for a file without routes for this card, and for a file with them, the
  profile for this card (below).
- `show_profile_parse()` and `show_profile_validate()` do not know the card: they check a file
  against its own `input_channels` (every USB channel it reads must be below it), and the
  `[routes.<n>ch]` routes against `<n>`. The card check is a separate step.
- To move a profile to the other card, change `input_channels` and the routes together (the layout
  table above), or keep it and add a `[routes.<n>ch]` section for the other card.

### One microSD card for both ports

The `usbauto` build (ADR-0011) has both cards in one image, and
**the port decides the card**: the laptop on USB-A port 1 gets the 8-channel card, the laptop on H2
the 4-channel card. The card is fixed for a boot (before any laptop has talked the hub starts as the
8-channel card and restarts once into the 4-channel card if the laptop then talks on H2). A profile
written for one card only is refused on the other, and the hub then plays its built-in default for
that card, with the default names instead of the screening's.

**What the operator does (decided by profile, 2026-09-29): one `profile.ini` for both cards.**

1. Write the profile as usual for one card: `[show] input_channels` and the routes in
   `[broadcast.N]`. For the usbauto build write it for the 8-channel card (port 1, the card the hub
   starts with).
2. Add a section for the other card: `[routes.4ch]` in an 8-channel profile, `[routes.8ch]` in a
   4-channel one. An **empty section means that card's default layout**, which is what the show
   runner sends (`show.ps1 -Channels 4`: USB 1..4 = INT, EL, AD, KIDS; 8 channels: the stereo pairs
   USB 1+2 ... 7+8). Write `usb_channel.N` / `mix_with.N` only where the laptop's layout on that card
   differs.
3. Everything else (names, languages, Program_Info, presets, boards and slots, power, delay,
   multicast) is written once and is the same on both ports.

The hub takes the routes of the card it has, at boot and on every reload or apply
(`show_profile_for_card()`), so the same `profile.ini`, and every library file in `profiles/` written
this way, works with the laptop on either port. A complete example is
`tools/ui_sim/profiles/festival_usbauto.ini`; the [both-cards example](#both-cards-example) shows the
section the code writes.

**Nothing changes on air.** The card is fixed for the boot, so the hub picks the routes once when it
loads the file, and a reload or apply on a running hub uses the same card: a change of the other
card's routes is never heard (Applies `card`). A laptop that turns up late on H2 restarts the hub
before anything has played (ADR-0011), and the restarted hub loads the 4-channel routes from the
same file.

The alternatives, and why not:

- **Two files** (one per card): they drift apart (a name or preset fixed in one only), the library
  doubles, and the hub would need a rule for which file to load at boot and which one
  `profile_apply` copies to `profile.ini`.
- **The hub adapts the routes itself** (`input_channels` matched to the card): USB channel numbers
  mean different things on the two cards, and only the operator (with the show runner's files) knows
  which channel carries which version. The hub never guesses: a file without a section for its card
  is still refused, as decided on 2026-09-26.

Compatibility: firmware and tools older than this section ignore it with a warning (an unknown
section) and treat the file as a profile for `input_channels` only, as before. The operator app
(`app-operator`) keeps the section since op-app/placeholder (merged 2026-09-29; its profile editor says
"Works on both cards"), so such a file can be saved from the app too.

In C: `show_profile_t.other` (`show_other_card_t`: `input_channels`, 0 = no section, and one
`show_route_t` per broadcast with the `usb_channel`/`mix`/`mix_with` fields of `show_broadcast_t`).
`show_profile_for_card(p, card, err, len)`: for the file's own card nothing changes; for the card of
`p->other` it swaps `input_channels` and every broadcast's route with `p->other`, so the result is a
normal profile for this card that still holds the other card's routes (it passes
`show_profile_check_card()` and `show_profile_validate()`, and `show_profile_serialize()` still
writes a file for both cards); otherwise it returns false with `show_profile_check_card()`'s message.
`show_profile_set_other_card(p, n)` adds the default routes for an `n`-channel card (0 removes them).
Zero-filled `other` means a profile for one card, and `show_profile_serialize()` writes the section
only when it is set, so a one-card profile is exactly what it was before.

## Presentation time (ADR-0015)

ADR-0015 (accepted on 2026-09-30):
one presentation time T for every listener. The paths after the laptop differ a lot (the kit's local
speaker about 0.04 s, Auracast about 0.10-0.12 s, a smartphone about 0.3 s with the screen on and 0.5-0.7 s
locked), so no single laptop lead fits them all. With T set, each path holds itself to T, and the
laptop shows the picture about T later than it sends the sound.

- **The key:** `[show] presentation_ms` is T in milliseconds, counted from the moment the sound
  leaves the laptop (the hub's USB input) to the moment it is played: by the smartphone's speaker or
  headphones, by the Auracast receivers, and by the kit's local output. One value per hall, set after
  measurement (ADR-0015 "Measurement plan"); start at 800 (bench's sync test of 2026-10-01,
  measurements/sync-2026-10-01.md: with 500 a locked smartphone played about 300 ms late, because its
  screen-off Wi-Fi margin of about 600 ms plus its 100 ms output exceed T; a larger T costs only start
  latency, the laptop delays the picture by the same T). It is the same on both USB cards.
- **Off (the default):** 0, an empty value or no key. A profile without T behaves exactly as before
  ADR-0015: no delay line, no announcement, the smartphones' fixed 150 ms and automatic delay, and the
  laptop lead measured per hall as today (`show.ps1 -AudioLeadMs`). This is the backup of ADR-0015
  point 7 (as ADR-0014 point 7). In C, `show_profile_t.presentation_ms` is at the end of the struct,
  so a zero-filled profile is off.
- **Range when on: 100..2000 ms.**
  - Minimum 100: the hub can only add delay, and below about 100 ms not even Auracast (0.10-0.12 s)
    could be on time; a smaller value is a mistake (for example a lead written in seconds).
  - Maximum 2000: the worst locked smartphone ADR-0015 estimates is about 1.3 s, and 2000 leaves room for
    a hall that measures worse. More would cost: the P4's delay line needs about 192 KB of PSRAM per
    500 ms (768 KB at 2000), every start and language switch is T slower, and the show runner holds
    the picture back by about T.
  - Anything else refuses the profile: `show.presentation_ms: 0 (off) or an integer 100..2000`
    (while parsing, with the line), `show.presentation_ms: 0 (off) or 100..2000` (validation).
- **Who uses it** (each part on its own branch, once this addition is merged):
  - p4-audio: the delay line. The Auracast feed and the local output are delayed by T minus that
    path's own latency, so they play at T. A path slower than T cannot be held to it and plays as
    early as it can. The S31s are unchanged: their presentation delay stays 40 ms
    ([link-protocol.md](link-protocol.md)), and the extra delay sits on the P4 before I2S.
  - p4-mcast: announces T to the smartphones in the SDP (for example `a=x-presentation:<ms>`, an addition
    to the multicast-wire-format contract), only while T is on; the listener app then plays every
    packet at T (ADR-0015 point 3), for direct copies and multicast alike.
  - p4-core (hub_app) hands T from the loaded profile to both at start; p4-ctl carries it in the
    control API and on a reload or apply (Applies `sync`).
  - media: the show runner takes T from the profile and plays the sound ahead of the picture by T
    minus the display's own lag (ADR-0015 point 4).
  - release: T and the laptop lead per hall in the screening checklist; hall loudspeakers fed from
    elsewhere must be delayed by the same amount.
- **`extra_delay_ms` stays as it is** (0..500, Applies `audio`): the manual extra delay on the
  Auracast feed from before ADR-0015, which chose a new key rather than widening this one. In this release it **has no effect**:
  it changes nothing anyone hears. With T on, the hub derives the Auracast delay
  from T, and `extra_delay_ms` on top would move Auracast off T, so a profile with `presentation_ms`
  set must have `extra_delay_ms = 0`, else it is refused (line 0, any key order):

  `show.extra_delay_ms 40: must be 0 when presentation_ms is set`

  With T off, `extra_delay_ms` keeps its meaning.
- **Writing:** `show_profile_serialize()` writes `presentation_ms` in `[show]` right after
  `input_channels`, and only when T is on, so a profile without T is exactly what it was before
  (the [presentation time example](#presentation-time-example) below).
- **Compatibility:** firmware and tools older than this key ignore it with a warning (an unknown
  key) and play as before, that is, with T off. The operator app (`app-operator`) keeps the key only
  once it has been ported there; until then, save a file with T from a text editor, not from the
  app's profile editor.

## Smartphone-only streams (ADR-0019)

ADR-0019 (accepted on 2026-10-05,
U17): up to eight versions per film, four on Auracast and up to four more on smartphones only. The four
Auracast broadcasts stay as they are (`SHOW_MAX_BROADCASTS` is 4; a fifth needs a third S31 board);
the profile gets up to four smartphone-only streams next to them, `[phone.1]` … `[phone.4]`
(`SHOW_MAX_PHONE_STREAMS` 4). Decided by profile (2026-10-05), the details below.

- **What a smartphone-only stream is:** a version the hub encodes and announces for smartphones (Wi-Fi
  multicast with SAP, and direct copies, ADR-0014) exactly as it does a broadcast's smartphone stream, but
  that no S31 sends. So it has a name, a language, a program info and a USB route, and none of the
  Auracast keys (preset, board, slot, code, id). The operator (or the Show Player's film plan)
  chooses which four versions also go to Auracast (headsets and hearing aids): those are the
  `[broadcast.N]` sections.
- **Numbering:** the hub's streams are numbered 1..8: broadcasts 1..4, then smartphone streams 1..4 as
  streams 5..8 (the order of the smartphones' list, the router feeds and the default multicast plan);
  since 2026-10-06 up to 16, smartphone streams 5..12 as streams 9..16 ([Sixteen
  versions](#sixteen-versions-adr-0020)). In
  the file, smartphone stream N is `[phone.N]`, its group `group.pN` and its other-card route
  `usb_channel.pN` / `mix_with.pN`: the `p` keeps a smartphone stream's keys apart from a broadcast's in
  the sections both use.
- **Default: none.** A file without `[phone.N]` sections, every file written before 2026-10-05, and a
  zero-filled `show_profile_t.phone` have no smartphone-only streams: the hub encodes and announces the
  four broadcasts' smartphone streams only, as before. Every default (`show_profile_default()`,
  `_default_ch()`, `_default_mono8()`) has none enabled.
- **Rules across broadcasts and smartphone streams** (`show_profile_validate()`, line 0): an enabled smartphone
  stream needs a `name` (4..32 bytes) and a `lang`. No two enabled broadcasts or smartphone streams share
  a name:
  `broadcast.2 and phone.1 have the same name`, `phone.1 and phone.3 have the same name`.
  No USB channel feeds two of them, through `usb_channel` or `mix_with`:
  `broadcast.4 and phone.1 both use USB channel 3`, `phone.1 and phone.2 both use USB channel 5`.
  Every channel is below `input_channels`:
  `phone.1.usb_channel 4: must be below input_channels (4)`.
  With `[multicast] enabled`, an enabled smartphone stream's `group.pN` must be a multicast group distinct
  from `group.1..4` and from the other enabled smartphone streams' groups:
  `multicast.group.2 and group.p1 are identical`.
  Disabled smartphone streams are not cross-checked. At least one broadcast must still be enabled: a
  profile of smartphone streams alone is refused with `no broadcast is enabled`, as before.
- **What a change interrupts** (Applies): `name`, `lang`, `program_info` and `enabled` are `phone`:
  only that stream is re-announced (or started or stopped); no Auracast broadcast restarts and no
  other stream is touched, which is what U16 needs when the names follow each film between films.
  `usb_channel` and `mix_with` are `audio` (the router crossfades, as for a broadcast), `group.pN` is
  `mcast`, and the other card's routes are `card`.
- **Mono 8-channel layout** (ADR-0019 point 3, `prepare_film -Layout mono8`, the Show Player's live
  output): eight mono versions, one per USB channel. `show_profile_default_mono8(p, venue)`:

  | Stream | USB | In the file |
  |---|---|---|
  | broadcast 1..4 (INT, EL, AD, KIDS) | USB 1..4 | `usb_channel = 0..3`, as the 4-channel build |
  | smartphone stream 1..4 | USB 5..8 | `[phone.N]` without `usb_channel` (blank: 4..7), disabled until named |

  Its broadcasts are those of the 4-channel default, so the file it writes is the
  [full example](#full-example-the-studys-default-layout-show_profile_defaultp-cinema) with
  `input_channels = 8`; the film plan or the operator enables the smartphone streams that carry a version
  (a name and a language, and `enabled`). A smartphone stream's blank `usb_channel` is that layout's: on
  the stereo-pair 8-channel layout (`show_profile_default_ch(p, venue, 8)`) every channel is taken by
  the four broadcasts, so smartphone streams need the mono layout or channels the broadcasts leave free
  (a broadcast on one channel of a pair, for example). The 4-channel card has no room for them while
  four broadcasts are enabled.
- **On the other card** (`[routes.<n>ch]`): `usb_channel.pN` / `mix_with.pN`, with the blank route
  USB 5..8 mono. `show_profile_for_card()` swaps the smartphone streams' routes with the broadcasts' and
  `show_profile_set_other_card()` gives them the blank routes.
- **Writing:** `show_profile_serialize()` writes a `[phone.N]` section, after `[broadcast.4]`, only
  for a smartphone stream **in use** (`show_profile_phone_in_use()`: enabled, or with a name, lang or
  program info), with its `group.pN` line after `group.4` in `[multicast]` and its `usb_channel.pN`
  (`mix_with.pN`) lines after the broadcasts' in `[routes.<n>ch]`. A profile without smartphone streams is
  exactly what it was before (the [smartphone streams example](#smartphone-streams-example) below). A
  disabled smartphone stream with neither name, lang nor program info is not written, and reads back
  blank.
- **Compatibility:** firmware and tools older than this addition ignore the `[phone.N]` sections
  (unknown sections) and the `group.pN`, `usb_channel.pN` and `mix_with.pN` keys (unknown keys) with a
  warning, and send the four broadcasts as before. The operator app (`app-operator`), the Show Player's
  Dart port and tools/api_sim keep them only once ported; until then, save such a file from a text
  editor. The hub sends smartphone-only streams only once p4-audio (router feeds) and p4-mcast (up to eight
  streams) have landed; the encoder budget for eight streams is measured on the kit first (ADR-0019
  Consequences), and no show uses smartphone-only streams before the bench's test with our
  go-ahead.
- **In C:** `show_profile_t.phone[SHOW_MAX_PHONE_STREAMS_ALL]` (12 since 2026-10-06; `show_phone_stream_t`: `enabled`, `name`,
  `lang`, `program_info`, `usb_channel`, `mix`, `mix_with`, `group`) and `show_profile_t.other_phone`
  (one `show_route_t` per smartphone stream, used while `other.input_channels` is set), both at the end of
  the struct, so every caller written before still compiles and a zero-filled profile has no smartphone
  streams. A zero-filled `group` (0.0.0.0:0) means the default `group.pN`, as the hub already treats
  a zeroed broadcast group. Consumers written before 2026-10-06 loop to `SHOW_MAX_PHONE_STREAMS` (4).

## Sixteen versions (ADR-0020)

Added 2026-10-06: with the 16-channel card the smartphones list all 16 versions when a film
has them (ADR-0020 point 5, ADR-0025
Consequences). The four Auracast broadcasts stay as they are; the profile holds up to **twelve
smartphone-only streams**, `[phone.1]` … `[phone.12]`: 4 broadcasts + 12 smartphone-only = 16 streams. Decided
by profile (2026-10-06):

- **Keys:** `[phone.5]` … `[phone.12]` have exactly the keys and rules of `[phone.1..4]`; their groups
  are `group.p5` … `group.p12` (default `239.255.10.9:5020` … `239.255.10.16:5034`, so stream S of the
  hub, 1..16, is on `239.255.10.S`), their other-card routes `usb_channel.p5` … `usb_channel.p12` /
  `mix_with.p5` … `mix_with.p12`. Numbers have one or two digits and no leading zero (`[phone.012]`,
  `[phone.13]` and `group.p13` are unknown and ignored with a warning).
- **USB channels up to 16:** every `usb_channel` and `mix_with` (broadcasts, smartphone streams, other-card
  routes) is 0..15, `[show] input_channels` 2..16, `[routes.<n>ch]` up to `[routes.16ch]`. The
  validation is unchanged: every channel below `input_channels`, none read twice. A blank smartphone stream
  N reads USB 4+N (`usb_channel = N + 3`): USB 9..16 for smartphone streams 5..12, which exist only on the
  16-channel card, so on the 8-channel card an enabled smartphone stream 5..12 needs a channel below 8
  that nothing else reads, or the file is refused:
  `phone.5.usb_channel 8: must be below input_channels (8)`.
- **The 16-channel default** (`show_profile_default_mono16(p, venue)`, the same as
  `show_profile_default_ch(p, venue, 16)`): the 4-channel default's broadcasts on USB 1..4 and the
  twelve blank smartphone streams on USB 5..16, none enabled; serialised it is the
  [full example](#full-example-the-studys-default-layout-show_profile_defaultp-cinema) with
  `input_channels = 16` (1153 bytes). The film plan or the operator names and enables the smartphone
  streams a film needs. A complete example with sixteen versions and Greek text is
  `tools/ui_sim/profiles/festival_mono16.ini`.
- **Which streams the hub sends** is the film audio plan's business, not the profile's
  ([next section](#the-film-audio-plan-adr-0025)): the profile names what each USB channel carries,
  the Show Player's plan says per film which of them are on. ADR-0025's Decision 2: streams outside
  the plan are paused.
- **In C** (additions only, so every consumer written before still compiles and behaves as before):
  - `SHOW_MAX_PHONE_STREAMS` **stays 4**: it now means "the smartphone streams `[phone.1..4]` that every
    consumer written before 2026-10-06 handles" (hub streams 5..8, the router's four smartphone feeds,
    the control API's four smartphone objects, `NP_DIRECT_MAX_STREAMS` 8). Such a consumer loops to it
    and sees smartphone streams 1..4 exactly as before; smartphone streams 5..12 are invisible to it (not
    encoded, not listed, not in the control API) until it is ported.
  - `SHOW_MAX_PHONE_STREAMS_ALL` (12) is what the profile holds: `show_profile_t.phone[]` and
    `.other_phone[]` have 12 entries (resized in place; the fields before them are where they were),
    and a consumer that handles all of them loops to it. `SHOW_MAX_STREAMS` (16) =
    `SHOW_MAX_BROADCASTS` + `SHOW_MAX_PHONE_STREAMS_ALL`.
  - `SHOW_INPUT_CH_MAX` is 16 (it was 8; no consumer outside show_profile used it).
  - `show_profile_phone_in_use(p, i)` takes i = 0..11; the default groups, the blank routes,
    `show_profile_for_card()`, `show_profile_set_other_card()`, validation and the writer cover all
    twelve.
  - `show_profile_t` is about 0.9 KB larger (twelve smartphone streams instead of four). On the hub the
    one copy on a task stack is `hub_app_start_sequence()`'s (main task, 6144 bytes, about 2 KB
    never used at worst on the bench, 2026-10-06); p4-core makes it static as the others are.
- **Compatibility:** firmware and tools written before this addition read `[phone.5..12]` as unknown
  sections and `group.p5..p12` / `usb_channel.p5..p12` / `mix_with.p5..p12` as unknown keys (a
  warning each), and refuse a profile with `input_channels` above 8 (`show.input_channels: integer
  2..8`) or a USB channel above 7. Error texts with the old ranges change: `integer 0..7` is now
  `integer 0..15`, `a card of 2..8 channels` is `a card of 2..16 channels`; the ports (op-app's
  profile.js, the Show Player's Dart port, tools/api_sim) follow.

## The film audio plan (ADR-0025)

ADR-0025 (accepted on
2026-10-06, U22): the Show Player sends one film audio plan per film (control API, p4-ctl), the hub
encodes and announces only the plan, and the smartphone streams' quality follows how many the hub encodes
itself; the laptop encodes the rest (ADR-0023, plan B). The plan itself (which versions a film has,
and where each goes) travels in the control API, not in the profile. The profile holds the two
settings per hall that the plan works within, in `[multicast]` (Applies `encode`):

- **`hub_encode_max` = 0..8:** how many smartphone streams the hub encodes itself (p4-mcast's rule "the
  hub encodes first"): the first K streams sent, in stream order (the enabled broadcasts 1..4 by
  number, then the smartphone-only streams 5..16 in the plan), the laptop the rest. **0 (the default, or
  an empty value) = the firmware's build default** `CONFIG_HUB_MCAST_HUB_ENCODE_MAX` (4 today; 8
  after the bench, ADR-0025). 8 is the most: the bench of 2026-10-06 measured 9-10 streams on the
  hub, about 8 with 250 direct copies. Without the laptop encoder (ADR-0023 point 4) the hub still
  encodes only what it can. Otherwise refused (while parsing, then in validation):
  `multicast.hub_encode_max: integer 0..8 (0 = the build default)`, `multicast.hub_encode_max: 0..8`.
- **`quality` = `auto` | `64` | `96` | `128`:** the Opus bitrate of the smartphone streams, kbit/s.
  **`auto` (the default, or an empty value)** is ADR-0025's table by the number of smartphone streams the
  hub encodes (`show_profile_auto_kbps()`):

  | Smartphone streams the hub encodes | Opus bitrate (hub) | Laptop-encoded streams |
  |---|---|---|
  | 0-4 | 128 kbit/s | 128 kbit/s |
  | 5-6 | 96 kbit/s | 128 kbit/s |
  | 7-8 | 64 kbit/s | 128 kbit/s |

  A number **forces** that bitrate for every smartphone stream, the hub's and the laptop's (for a hall
  whose Wi-Fi has little airtime, or for a listening test). p4-mcast's airtime guard (ADR-0025
  point 5) still applies to it: it may lower the bitrate, never raise it, and the operator sees why.
  `show_profile_mcast_kbps(p, hub_encoded, laptop_encoded)` gives the bitrate before the guard.
  Otherwise refused: `multicast.quality: auto, 64, 96 or 128 (kbit/s)` (parsing and validation).
  Complexity (2) and the frame size (20 ms) stay the firmware's.
- **What a change interrupts** (`encode`): no Auracast broadcast and no smartphone stream restarts; the
  bitrate changes at the next frame, without a click (Opus changes bitrate per frame). A stream that
  moves between the hub and the laptop keeps its group, SSRC and announcement but may lose sound for
  a moment. The keys follow the film plan's show-mode rule (between films; no film playing or armed
  within 10 s, USB quiet), as the names do (U16).
- **Both are checked whether multicast is enabled or not** (they also describe the laptop's share),
  and are the same on both USB cards.
- **Writing:** `show_profile_serialize()` writes `hub_encode_max` and `quality` at the end of
  `[multicast]`, after `double_send`, and only when they are not the default (0, `auto`), so a
  profile without them is exactly what it was before (the [film plan example](#film-plan-example)).
- **In C:** `show_profile_t.mcast_hub_encode_max` (0 = the build default, else 1..8,
  `SHOW_HUB_ENCODE_MAX`) and `show_profile_t.mcast_quality_kbps` (0 = `SHOW_MCAST_QUALITY_AUTO`, else
  64, 96 or 128), at the end of the struct (not in `show_multicast_t`, whose layout stays), so a
  zero-filled profile is "the build default, auto".
- **Who uses them** (each part on its own branch, once this addition is merged): p4-mcast (the
  number of hub encoders, the bitrate steps, the airtime guard; hub_ctl passes `hub_encode_max` to
  `net_mcast_set_laptop()`), p4-ctl (the control API's profile and status objects, Applies `encode`
  in `hub_api_profile_impact()`), player (the plan editor and the laptop encoder's bitrate), op-app
  and screen (show "N streams - B kbit/s"), hubctl (pass-through).
- **Compatibility:** firmware and tools older than these keys ignore them with a warning (unknown
  keys): the hub then encodes its build default at its build bitrate, as before.

## Touchscreen language (`ui_lang`, ADR-0022)

ADR-0022 point 4: every screen's own
texts come from translation packs, and the festival picks its language. `[show] ui_lang` (added
2026-10-06, screen's request) is that language for the Inclusia touchscreen:

- **Value:** ISO 639-3 as the Show Player's festival language (`ell`, `eng`, `por`), ISO 639-1 (`el`),
  or either with a region or script: 2 or 3 letters, then groups of `-` or `_` and 1..8 letters or
  digits (`pt-BR`, `es-419`, `zh_Hant`), at most 11 characters. The language part is stored
  lowercase, a region or script as written (`PT-br` reads `pt-br`). The touchscreen matches it to its
  packs (`ui_lang_find()`); a language without a pack shows the built-in one.
- **Empty or no key** = the firmware's built-in language (`CONFIG_HUB_UI_LANG`), as before.
- Otherwise refused, at its line or in validation:
  `show.ui_lang: a language code such as ell, el or pt-BR (up to 11 characters)`.
- **Applies `live`:** the touchscreen switches its texts at once; listeners hear nothing of it.
- **Writing:** after `input_channels` (and `presentation_ms`), only when set.
- **In C:** `show_profile_t.ui_lang[SHOW_UI_LANG_MAX]` (12 bytes with the NUL), at the end of the
  struct; empty (zero-filled) = the built-in language. hub_ui reads it under `#ifdef
  SHOW_UI_LANG_MAX` (screen/translation-packs).
- **Compatibility:** older firmware and tools ignore it with a warning (an unknown key).

## Four slots per board (Option A, 2026-10-24)

Our Auracast layout Option A (2026-10-22; on the dev kit since 2026-10-24): each S31 sends
**four languages** (two BIGs of two BISes), fed by one TDM bus of four slots from the P4
(p4-audio/s31tdm, s31-audio/tdm-show). Decided by profile on 2026-10-24 (p4-audio's request):

- **`slot` is 0..3 on each board** (0..1 before). A widening: every older profile stays valid and
  means what it meant. Slot *s* of board A is slot *s* of TDM bus A (router's
  `router_map_from_profile_slots()`); which BIG and BIS a slot becomes is the S31's (s31-audio).
- **At most four broadcasts per board:** enabled broadcasts still never share a `board`+`slot`, so a
  board carries slots 0..3 at most. With `SHOW_MAX_BROADCASTS` 4, all four broadcasts may be on one
  board: the dev kit's one S31 is `board = A`, slots 0..3 (example below,
  `show_profile_onto_one_board()`). More than four broadcasts (two S31s × 4) is a later round of its
  own.
- **Slots 4 and 5 are reserved** for Option B (up to six BISes per board at 24 kHz, later). Today they
  are refused at their line: `broadcast.N.slot: integer 0..3`.
- **Which slots the hub sends** depends on its P4 build: two per bus on the stereo I2S builds, four
  on the TDM builds (`audio_hub_bus_slots()`). The parser and `show_profile_validate()` do not know the
  build and accept 0..3 everywhere; the hub checks a loaded profile with
  `show_profile_check_slots(p, audio_hub_bus_slots(), err, len)` after `show_profile_for_card()` and
  refuses it with, e.g., `broadcast.3: board A slot 2, but this Inclusia sends slots 0..1 per board`
  (p4-core, p4-ctl). `bus_slots` 0 counts as 2 (a caller without the TDM build).
- **Applies `bcast`,** as before: a slot change stops the broadcast on its old slot and starts it on
  the new one.
- **The default layout is unchanged** (A0, A1, B0, B1), so the default profile needs two boards.
  `show_profile_onto_one_board(p, 'A')` moves broadcast *i* to board A slot *i - 1*; a hub with one
  S31 on a TDM build can use it for its built-in default (p4-audio's one-board fold then goes).
- **Compatibility:** older firmware and tools refuse a slot above 1 (`broadcast.N.slot: 0 or 1`), so
  a four-slot profile loads only on a hub with this addition. The link's SET_BROADCAST `slot` is a u8
  (`docs/link-protocol.md`, p4-link documents 0..3).

## Language codes (ISO 639-3, 2026-10-24)

Auracast's Language LTV is **three lowercase ISO 639-3 letters** in every subgroup, and receivers with a
language preference pick by it; a wrong code (`gre`) silently breaks that matching (our research
`s31-auracast-20261024/transmitter-best-practices.md` M3). Film files and tools write other forms: MKV
uses ISO 639-2 bibliographic codes (`gre`) or BCP 47 (`el`, `pt-BR`), Android ISO 639-1. So
`[broadcast.N] lang` and `[phone.N] lang` accept (case-insensitive) and store ISO 639-3:

- **3 letters:** ISO 639-3 (the same as ISO 639-2/T for the large languages), kept as before. The
  twenty **ISO 639-2/B** codes become their ISO 639-3 code: `alb` sqi, `arm` hye, `baq` eus, `bur`
  mya, `chi` zho, `cze` ces, `dut` nld, `fre` fra, `geo` kat, `ger` deu, `gre` ell, `ice` isl, `mac`
  mkd, `mao` mri, `may` msa, `per` fas, `rum` ron, `slo` slk, `tib` bod, `wel` cym. Any other three
  letters are kept as written (there is no full ISO 639-3 table in the firmware).
- **2 letters:** every **ISO 639-1** code becomes its ISO 639-3 code (`en` eng, `el` ell, `de` deu,
  `fr` fra, `nl` nld, `zh` zho, `cs` ces, `ro` ron, `sk` slk, `fa` fas, `hy` hye, `ka` kat, `sq` sqi,
  `eu` eus, `is` isl, `mk` mkd, `ms` msa, `my` mya, `cy` cym, `bo` bod, `mi` mri, `es` spa, `it` ita,
  `pt` por, `ru` rus, `uk` ukr, `ar` ara, `tr` tur, `bg` bul, `sr` srp, `hr` hrv, `he` heb, ... all
  183), plus the withdrawn codes old Java and Android still write: `iw` heb, `in` ind, `ji` yid, `mo`
  ron, `sh` hbs. Another two letters (`xx`) is an error.
- **A BCP 47 tag:** a 2- or 3-letter language as above followed by `-` or `_` and region, script or
  variant subtags (`pt-BR`, `zh-Hant`, `es-419`, `sr_Latn_RS`; 15 characters at most): the subtags are
  dropped (`por`). The LTV cannot tell Brazilian from European Portuguese; the name and Program_Info
  say it (`Cinema PT-BR`).
- **Anything else** is refused at its line: `broadcast.N.lang: 3-letter ISO 639-3 code (or 639-2/B
  gre, 639-1 el)` (`smartphone.N.lang: ...` for a smartphone stream). Empty stays empty (a disabled stream).
- **The operator sees it:** each rewrite counts in `show_parse_result_t.lang_normalised`, and
  `show_parse_result_t.notes` lists them, e.g. `broadcast.2.lang gre -> ell; smartphone.1.lang pt-BR ->
  por` (up to 127 bytes, ending in `...` when more did not fit; empty when nothing was rewritten). A
  load still succeeds; front ends show the notes with the load's result (touchscreen reload result,
  operator app, Show Player). Only changes of form are reported: `ELL` stored as `ell` is not.
- **Writing:** `show_profile_serialize()` writes the stored ISO 639-3 code, so a file the hub writes
  back is normalised.
- **In C:** `show_lang_to_639_3(code, len, out)` applies the same rules for a caller that sets `lang`
  from elsewhere (the hub API's JSON, film tags): `SHOW_LANG_KEPT`, `SHOW_LANG_NORMALISED` or
  `SHOW_LANG_BAD`. `show_profile_validate()` is unchanged (3 lowercase letters), so a hand-built `gre`
  still validates; callers normalise first. `[show] ui_lang` is not touched (the touchscreen matches
  ISO 639-1 and regions itself).
- **Compatibility:** older firmware refuses `el` and `pt-BR` (an error at the line) and keeps `gre` as
  written; files written by this version load everywhere.

## Stereo versions (ADR-0036, 2026-10-29)

ADR-0036 (phase S1, the contracts): a version whose film track is
stereo goes out in stereo when there is room, smartphones first (S2) and Auracast later in the layout round
(S3), and mono stays available everywhere. The profile's part, decided by profile on 2026-10-29: the key
`stereo` in `[broadcast.N]` and `[phone.N]`, the key `[show] auracast_layout` with the layout `S`, and
the mono copy's name. The control API's part (the film plan's `stereo` / `usb_channel_r`, `info.stereo`,
`channels`, `air_stereo`) is in [control-api.md "Stereo"](control-api.md#stereo-the-hubs-id-and-the-line-out-adr-0036),
the smartphones' part in [multicast.md "Stereo streams"](multicast.md#stereo-streams-contract-addition-2026-10-28-adr-0036).

**Additions only:** a file without these keys, every file written before, and a zero-filled
`show_profile_t` are mono and layout `A`, and `show_profile_serialize()` writes the keys only when set,
so such a profile is written exactly as before.

### How a pair is written

A stereo version is **a pair of adjacent USB channels starting on an odd one** (ADR-0036 point 2:
USB 1+2, 3+4, ... 15+16): left on the odd channel, right on the even one. The file names the pair as
it names a mix since ADR-0009, and adds `stereo = 1`:

```
; USB 3+4: left USB 3 (0-based 2, even), right USB 4 (usb_channel + 1), kept apart
usb_channel = 2
mix_with = 3
stereo = 1
```

(Comments stay on lines of their own: there are no inline comments.)

- **The pair is the mix's two channels**, so every mono destination plays the mix `(L + R) / 2`
  (−6 dB, ADR-0036 rule 3) with nothing new to read: the speaker, a mono Auracast slot, the mono copy,
  one DAC output, the hub's fallback encoder, and every reader older than this key (it ignores
  `stereo` with a warning and plays the mix). The control API's `usb_channel_r` is `mix_with`.
- **`stereo = 0`** or no key: mono, as before (a mix stays a mix).
- **Anything else is refused, never played as mono in silence** (`show_profile_validate()`, line 0),
  for an enabled broadcast or smartphone stream with `stereo = 1`: no `mix_with`, a pair that starts on an
  even USB channel (USB 2+3), right before left (USB 4+3), or channels that are not adjacent. The
  message says what it found and what to write, on the screen's 1-based numbers and the file's 0-based
  values:
  `broadcast.2 stereo: USB 4+3 is not a pair; use usb_channel = 2, mix_with = 3 (USB 3+4)`,
  `phone.1 stereo: USB 6+7 is not a pair; use usb_channel = 4, mix_with = 5 (USB 5+6)`,
  `broadcast.1 stereo: USB 1 is not a pair; use usb_channel = 0, mix_with = 1 (USB 1+2)`.
  The suggestion is the pair that holds `usb_channel`. A value other than a boolean is refused at its
  line: `broadcast.1.stereo: 0 (mono) or 1 (stereo)`. Disabled versions are not checked.
- **The other card** (`[routes.<n>ch]`): `stereo` is the version's, the same on both cards, so its
  route there must be a pair as well:
  `routes.4ch: broadcast.1 stereo: USB 1 is not a pair (use USB 1+2)`. `show_profile_set_other_card()` gives the default routes, pairs only on the 8-channel card; a
  caller moves a stereo version's route on another card (or sets it mono), as it does for smartphone streams.
- **The other rules are unchanged:** both channels below `input_channels`, neither read by another
  enabled version.
- **What the operator hears where (S1, today):** nothing changes. Until the stereo code (S2 smartphones, S3
  Auracast) every path plays the mix; a hub reports in `info.stereo` what it can send.

### The Auracast layout `S`

Auracast stereo is **two BIS, front left and front right, in one BIG**, plus a standard-quality mono
copy for single hearing aids, one earbud and receivers that take standard quality only (ADR-0036
points 5-6). On one S31 board's four TDM slots, `[show] auracast_layout = S` arranges a board that
carries a stereo broadcast as **one stereo language with its mono copy, plus one mono language**:

| Slot | Under `S`, a board with a stereo broadcast | C |
|---|---|---|
| 0 | the stereo broadcast's left channel (FL); its `slot` is 0 | `SHOW_LAYOUT_S_SLOT_LEFT` |
| 1 | its right channel (FR) | `SHOW_LAYOUT_S_SLOT_RIGHT` |
| 2 | its mono copy: (L + R) at −6 dB, rule 3 (below) | `SHOW_LAYOUT_S_SLOT_MONO_COPY` |
| 3 | one other broadcast, mono | `SHOW_LAYOUT_S_SLOT_MONO` |

- **Per board:** a board without a stereo broadcast is as under `A` (up to four mono broadcasts on
  slots 0..3). With two S31 boards up to two languages are stereo on Auracast (control API
  `info.stereo.broadcasts`).
- **Under `A` (the default)** `stereo = 1` on a broadcast makes only its smartphone stream (and the line out)
  stereo: on Auracast it stays one mono slot carrying the mix, wherever its `slot` is. This is the S2
  phase's use (smartphones first). `show_profile_bcast_air_stereo(p, i)` is true only for an enabled stereo
  broadcast under `S`.
- **The rules under `S`** (`show_profile_validate()`, line 0), for each board with a stereo broadcast:
  - it is on slot 0: `broadcast.1 stereo (layout S): slot must be 0 (left 0, right 1, mono copy 2)`;
  - at most one per board: `broadcast.1 and broadcast.2: layout S takes one stereo broadcast per board`;
  - no other enabled broadcast on slots 1 or 2 of that board:
    `broadcast.2: board A slot 2 is broadcast.1's (layout S: stereo on slots 0..2)`;
  - the mono copy's name (below) is unique among the enabled broadcasts, smartphone streams and the other
    mono copy: `broadcast.1's mono copy has the name of phone.1`,
    `broadcast.1's mono copy has the name of broadcast.2`,
    `broadcast.1 and broadcast.3: their mono copies have the same name`.
- **The hub's build:** a stereo broadcast under `S` needs slots 0..2, so a P4 build with two slots per
  bus refuses the profile in `show_profile_check_slots()`:
  `broadcast.1 stereo needs slots 0..2; this Inclusia sends slots 0..1 per board`.
- **`B` is reserved** for Option B (24 kHz, six BIS per board, our layout A/B round) and refused
  like any other value: `show.auracast_layout: A or S (B is reserved)`.
- **Defined now, sent later:** the firmware sends layout `A` until the layout round (ADR-0036 S3: link,
  s31-bcast, s31-app, p4-link, two S31 boards); until then a stereo broadcast under `S` goes out as the
  mono mix on its slot 0 and slots 1-2 stay empty. Which BIG each slot becomes is the S31's (s31-bcast);
  how the link carries the pair is the link contract's.

### The mono copy

The stereo broadcast keeps its own name and texts; its mono copy is derived, never written in the file
(ADR-0036 point 6):

| Field | The mono copy's | Example | C |
|---|---|---|---|
| Broadcast Name | the name + ` mono`, the name cut on a UTF-8 boundary (trailing spaces dropped) so the whole is at most 32 bytes | `Cinema EL` → `Cinema EL mono` | `show_mono_copy_name()` |
| Program_Info | the program info + ` - mono`, cut the same way to at most 40 bytes (what the S31 sends); an empty program info gives `mono` | `Ελληνικά` → `Ελληνικά - mono` | `show_mono_copy_info()`, `SHOW_MONO_COPY_INFO_MAX` 41 |
| preset | standard quality: the version's own preset when it is 16 or 24 kHz, else `24_2_` with the version's reliability digit | `48_2_2` → `24_2_2`, `24_2_1` → `24_2_1` | `show_mono_copy_preset()` |
| lang, rtn, encrypted, broadcast_code | the version's | | |
| broadcast_id | automatic (the transmitter's own stable random id) | | |
| sound | (L + R) at −6 dB, ADR-0036 rule 3 (the router's one function) | | |

The word **mono** is the same in every language pack. The touchscreen, the operator web page and the
admin app show the pair as one language with a "stereo + mono copy" mark (ADR-0036 point 6); the smartphones
have their Mono switch instead of a copy.

### What a change interrupts (Applies)

- **`[phone.N] stereo`: `phone`.** The stream is re-announced (its SDP's `sprop-stereo`, a new version);
  smartphones play on without a rejoin (ADR-0036 point 4).
- **`[broadcast.N] stereo`: `phone` under layout `A`** (only its smartphone stream is re-announced, as
  above; Auracast keeps the mix); **`all` under `S`** (its board's BIGs change: every headphone listener
  of that board reconnects, ADR-0036 point 5). The worst case; a hub that knows its boards may report
  only the broadcasts of that board.
- **`[show] auracast_layout`: `all`** (the boards with a stereo broadcast change their BIGs; a board
  without one is not touched).
- **Between films only.** ADR-0036 points 4-5: a version never changes between mono and stereo during a
  film; on Auracast the Show Player asks the operator to confirm once per film. In show mode the control
  API's plan rule takes `stereo` between films once hub_api compares the key (S2).

### Writing, C, compatibility

- **Writing:** `show_profile_serialize()` writes `stereo = 1` after `mix_with` (only for a stereo
  version, disabled or not) and `auracast_layout = S` after `ui_lang` (only under `S`). The [stereo
  example](#stereo-example-adr-0036-2026-10-29) below; a complete example with Greek text is
  `tools/ui_sim/profiles/festival_stereo.ini`.
- **In C** (at the end of each struct, zero-filled = mono and layout `A`; read them under
  `#ifdef SHOW_HAS_STEREO`): `show_broadcast_t.stereo`, `show_phone_stream_t.stereo`,
  `show_profile_t.auracast_layout` (`SHOW_AURACAST_LAYOUT_A` 0, `SHOW_AURACAST_LAYOUT_S` 1);
  `show_stereo_pair_ok(usb_channel, mix, mix_with)` (the pair rule, as `hub_api_version_right()`),
  `show_profile_bcast_air_stereo(p, i)`, the slots `SHOW_LAYOUT_S_SLOT_*`, and the mono copy's
  `show_mono_copy_name()`, `show_mono_copy_info()`, `show_mono_copy_preset()`.
  `show_profile_for_card()` swaps routes as before; a stereo version's swapped-in route is a pair.
- **Who reads the keys** (each on its own branch, after this contract is merged): p4-audio (the router:
  an output pair instead of a mix, the router contract), p4-mcast and p4-enc (stereo smartphone streams,
  S2), p4-ctl (the control API's `stereo` / `usb_channel_r` from the profile, the Applies above in
  `hub_api_profile_impact()`, api_sim), screen, op-app (the "stereo" mark; profile.js), player (writes
  `stereo = 1` and the pair from the film plan, and `auracast_layout = S` in the layout round), and in
  S3 p4-link, s31-bcast, s31-app (the layout `S`).
- **Compatibility:** firmware and tools older than these keys ignore `stereo` and `auracast_layout`
  with a warning (unknown keys) and play every pair as its mono mix: the same sound as the mono
  destinations of a newer hub.

## Roles and the original language (ADR-0036 S2, 2026-10-30)

The film plan says **what each version is** and **which language the film was made in**, so the smartphones
can tell an audio description mix from a dub, pair an AD mix with its AD text, and show "original" next
to the film's own sound (an audio description may come as a subtitle file, as audio, or both). Two keys, both
optional, both about labels only: **nothing anyone hears changes with them.** The control API reports
them ([control-api.md "Each version's role and the film's original
language"](control-api.md#each-versions-role-and-the-films-original-language)); the smartphones get them in
each stream's SDP (`a=x-role`, `a=x-orig-lang`, [multicast.md](multicast.md)).

```
[show]
original_lang = eng

[broadcast.3]
name = Cinema AD
lang = ell
role = ad
```

- **`role`** in `[broadcast.N]` and `[phone.N]`, one of:

  | Value | The version is | C (`show_role_t`) |
  |---|---|---|
  | `unknown` | not said (also empty, or no key) | `SHOW_ROLE_UNKNOWN` 0 |
  | `original` | the film's own sound | `SHOW_ROLE_ORIGINAL` 1 |
  | `dub` | dubbed into another language | `SHOW_ROLE_DUB` 2 |
  | `ad` | audio description: the film mix with the describer | `SHOW_ROLE_AD` 3 |
  | `hoh` | clear dialogue, for the hard of hearing | `SHOW_ROLE_HOH` 4 |
  | `kids` | the children's version | `SHOW_ROLE_KIDS` 5 |
  | `easy` | easy to understand | `SHOW_ROLE_EASY` 6 |
  | `commentary` | a commentary | `SHOW_ROLE_COMMENTARY` 7 |
  | `spoken` | spoken subtitles over the film mix (ADR-0026 point 3) | `SHOW_ROLE_SPOKEN` 8 |

  The words are media's `tracks_rules.json` `audio_roles` and the Show Player's; the numbers are
  `hub_api_role_t`'s and net_proto's `np_role_t`'s. The list grows only by addition (a reader that
  meets a later value reads it as `unknown`). Case-insensitive, written lowercase. A role on a disabled
  version is kept and written; a `[phone.N]` with only a `role` counts as in use
  (`show_profile_phone_in_use()`), so it is written back too.
- **`original_lang`** in `[show]`: the film's original language, ISO 639-3 (`eng`, `ell`), or empty =
  unknown. Other forms are rewritten as for `lang` ([Language codes](#language-codes-iso-639-3-2026-10-24))
  and reported in `show_parse_result_t.notes`, e.g. `show.original_lang el -> ell`. It is the film's,
  not a version's: a version whose `lang` equals it and whose role is `original` is the film's own sound.
- **Nothing is cross-checked**: any number of versions may share a role (two dubs), a version may have
  no role, and `original_lang` need not be the `lang` of any version (a Greek-only screening of a French
  film). The keys never refuse a profile that is otherwise valid.
- **Errors** (the line of the key):
  `broadcast.1.role: original, dub, ad, hoh, kids, easy, commentary, spoken or unknown` (the same
  text for `phone.N`; `SHOW_ROLE_RULE`, as `HUB_API_ROLE_RULE`), and
  `show.original_lang: empty or a 3-letter ISO 639-3 code (or 639-2/B gre, 639-1 el)`.
  `show_profile_validate()` (line 0) checks a hand-built profile: every version's role below
  `SHOW_ROLES`, enabled or not, and `show.original_lang: empty or 3 lowercase letters (ISO 639-3)`.
- **Applies: `announce`** (both keys): no sound changes and no stream starts, stops or re-joins; the
  version's smartphone stream (`role`) or every smartphone stream (`original_lang`) is announced again with the
  new value. The Auracast broadcasts are not touched: Auracast has no field for them. In show mode the
  film plan sets them between films, as the names (U16).
- **Writing:** `show_profile_serialize()` writes `role = <value>` after `stereo` (after `mix_with` /
  `usb_channel` for a mono version; the last line of a `[phone.N]`) only for a role other than
  `unknown`, and `original_lang = <code>` after `auracast_layout` (last in `[show]`) only when known: a
  profile without them is written exactly as before. The [roles
  example](#roles-example-adr-0036-s2-2026-10-30) below; a complete example with a Greek dub, AD,
  clear dialogue and spoken subtitles is `tools/ui_sim/profiles/festival_roles.ini`.
- **In C** (at the end of each struct, zero-filled = unknown; read them under `#ifdef SHOW_HAS_ROLE`):
  `uint8_t role` in `show_broadcast_t` and `show_phone_stream_t` (`show_role_t`),
  `char original_lang[SHOW_LANG_MAX]` in `show_profile_t`; `show_role_name(role)` (`"?"` outside),
  `show_role_parse(s, len)` (empty = `SHOW_ROLE_UNKNOWN`, another word -1), `SHOW_ROLE_RULE`.
  `show_profile_for_card()` and `show_profile_onto_one_board()` leave them as they are (they belong to
  the version, not its route or slot).
- **Who reads the keys** (each on its own branch, after this contract is merged): p4-ctl
  (`hub_ctl_get_roles()` fills `hub_api_roles_t` from them under `#ifdef SHOW_HAS_ROLE`, the `announce`
  class in `hub_api_profile_impact()`, api_sim's `sim_profile`), p4-mcast (`a=x-role`, `a=x-orig-lang`),
  player (writes them from the film plan), op-app and screen (show them, if they choose).
- **Compatibility:** firmware and tools older than these keys ignore `role` and `original_lang` with a
  warning (unknown keys), and report every version `unknown`.

## The hall's line out (2026-11-04)

Our hall layout (2026-11-04): the **hall's speakers play their own stereo pair**, usually
USB 1+2 (the version planned for the hall), on the hub's analog line out (the PCM5122 DAC, variant
`dac5122`), while Auracast and the smartphones carry the other channels, e.g. USB 3..6 on the four broadcasts.
Before this the line out always played the build's stream 1, so the hall could not have a pair of its
own. How the hub does it and what it costs: p4-audio-dac5122.md section
9.

```
[show]
input_channels = 8

[broadcast.1]
usb_channel = 2

[line_out]
source = usb
usb_channel = 0
usb_channel_r = 1
level_db = -6
```

- **Sources:** `source = usb` plays USB channels **as they come**, before any route, gain or mix: a pair
  (`usb_channel` left, `usb_channel_r` right, any two channels, either way round), one channel on both
  sides (`usb_channel_r` empty), or a pair's mono mix on both sides (`mono = 1`, (L + R) / 2 at -6 dB,
  ADR-0036 rule 3, for a mono PA). `source = stream` plays a hub stream 1..16 with its route and mix, as
  before (stream 1 = broadcast 1). `source = off`: silence.
- **Independent of the versions:** the line out may read a channel no broadcast or smartphone stream reads
  (our USB 1+2 above) or one a version also reads; it is not counted in the USB channel
  uniqueness rule of the broadcasts and smartphone streams. The hub encodes and sends nothing more for it.
- **No section = today's behaviour** (decision 1, 2026-11-04): stream 1 at the build's level, so
  every older profile plays as before; the Show Player writes `source = usb` with the hall version's
  pair explicitly, film by film.
- **The level is in the profile** (decision 3): `level_db`, one value per hall, kept over restarts
  with the profile (no flash writes of its own); empty = the build's level
  (`CONFIG_AUDIO_HUB_LINE_OUT_LEVEL_DB`, -6 dB). A live level and mute (a Show Player slider) can be a
  later addition with the same `audio_hub_set_line_out()`.
- **Errors** (the key's line while parsing): `line_out.source: stream, usb or off`,
  `line_out.stream: 1..16`, `line_out.usb_channel: empty or an integer 0..15`,
  `line_out.mono: true or false`, `line_out.level_db: -60..0`. Line 0 across keys, from
  `show_profile_validate()`: `line_out: source usb needs usb_channel`;
  `line_out.usb_channel: USB 1..8 on this 8-channel profile` (the value 0-based, the text 1-based, as
  the routes' messages; the same for `line_out.usb_channel_r`);
  `line_out.usb_channel_r: empty, or another channel than usb_channel`. The channel rules apply only
  with `source = usb`: with `stream` or `off` the channels and `mono` are not used (and not written).
- **The other card** (`[routes.<n>ch]`, Applies `card`): `line_out.usb_channel` and
  `line_out.usb_channel_r` give the line out's channels on that card, else `[line_out]`'s are used there
  too; checked against that card as the routes are
  (`routes.4ch: line_out.usb_channel: USB 1..4 on this 4-channel profile`). As for a broadcast's `usb_channel.N` without `mix_with.N`, a
  `line_out.usb_channel` without `line_out.usb_channel_r` is one channel on both sides there.
  `show_profile_for_card()` swaps them in with the routes. A hub whose card lacks a channel the line out
  reads plays silence there as a last resort; p4-ctl's apply refuses such a profile first
  (`line_out: USB 9 is not on this Inclusia's 8-channel card`).
- **Applies: `audio`** for every key: the P4 changes the line out at the next block; the S31s, the
  broadcasts and the smartphone streams are not touched, and only the hall's speakers hear the change: a
  source change dips them 10 ms down and 10 ms up (no click), a level change is the DAC's own volume
  ramp. On air outside show mode p4-ctl's guard asks for a confirmation, as for any `audio` key.
- **Show mode: the film's audio plan** (decision 2, 2026-11-04): in show mode the hall's source
  may change **between films only**, with the names and the film's plan, under the plan rule (ADR-0025
  point 1: no film playing or armed within 10 s, USB quiet), **never during a film**. p4-ctl's on-air
  guard counts every `[line_out]` key (`source`, `stream`, `usb_channel`, `usb_channel_r`, `mono`, and
  `level_db`, which the Show Player writes with the hall row) as part of the film's plan
  (`hub_api_profile_plan_only()`) and refuses it while a film plays. The `[routes.<n>ch]` keys stay
  `card` (a running hub never plays them).
- **Writing:** `show_profile_serialize()` writes `[line_out]` last in the file (after `[multicast]`), only
  when it is not the default (`show_line_out_is_default()`): `source` always; `stream` with `source =
  stream` and a stream other than 1; with `source = usb` `usb_channel`, `usb_channel_r` when set and
  `mono = 1` when set; `level_db` when set. A profile without it is written exactly as before.
  `line_out.usb_channel` / `line_out.usb_channel_r` are written at the end of `[routes.<n>ch]` with
  `source = usb`, only when the file set them. The [line out
  example](#line-out-example-2026-11-04) below; a complete example with our layout is
  `tools/ui_sim/profiles/festival_hall_pair.ini`.
- **In C** (read it under `#ifdef SHOW_HAS_LINE_OUT`): `show_line_out_t line_out` at the end of
  `show_profile_t`: `uint8_t source` (`SHOW_LINE_SRC_STREAM` 0, `_USB` 1, `_OFF` 2: the numbers of
  `audio_hub_line_src_t`), `uint8_t stream` (1..16; 0 = 1), `int8_t usb_channel` and `usb_channel_r`
  (`SHOW_LINE_NONE` -1 = not set / the left channel on both sides: `audio_hub_line_set_t`'s -1),
  `bool mono`, `bool level_set` (false = the build's level) with `int8_t level_db` (-60..0), and the
  other card's `int8_t other_usb_channel` / `other_usb_channel_r` (`SHOW_LINE_SAME` -2 =
  `[line_out]`'s). `show_profile_blank()` sets the defaults (stream 1, the channels -1, the other card's
  -2); **a zero-filled `line_out` is the default too** (source stream, stream 0 = 1, the build's level;
  the channels are not used with a stream), so a caller that memsets a profile and fills the older
  fields still plays and writes it as before. `show_line_src_name()` gives `"stream"`, `"usb"`, `"off"`
  (`"?"` outside) for status texts and JSON. So p4-ctl hands the section to `audio_hub_set_line_out()`
  field by field: `source`, `stream` (0 -> 1), `usb_l = usb_channel`, `usb_r = usb_channel_r`, `mono`,
  `level_db` = `level_set ? level_db : AUDIO_HUB_LINE_LEVEL_DEFAULT`, `muted` `AUDIO_HUB_LINE_KEEP`.
- **Who reads the keys** (each on its own branch, after this contract and `contract/audio-hub-line-source`
  are merged): p4-ctl (applies `[line_out]` with `audio_hub_set_line_out()` at boot, reload and apply; the
  `audio` impact and the plan rule above; the card check; `status.profile.line_out`; api_sim), the Show
  Player (writes `[line_out]` from the film plan's hall row between films), hubctl's console (the JSON).
- **Compatibility:** firmware and tools older than the section ignore it with a warning per key (an
  unknown section) and play stream 1, as before.

## Full example (the study's default layout, `show_profile_default(p, "Cinema")`)

```ini
; Auracast Cinema show profile (docs/show-profile.md)

[show]
name = Cinema
extra_delay_ms = 0
tx_power_dbm = 0
mode = normal
input_channels = 4

[broadcast.1]
enabled = true
name = Cinema INT
lang = eng
program_info = International
preset = 24_2_1
rtn = 0
board = A
slot = 0
usb_channel = 0
encrypted = false
broadcast_code =
broadcast_id = 0

[broadcast.2]
enabled = true
name = Cinema EL
lang = ell
program_info = Ελληνικά
preset = 24_2_1
rtn = 0
board = A
slot = 1
usb_channel = 1
encrypted = false
broadcast_code =
broadcast_id = 0

[broadcast.3]
enabled = true
name = Cinema AD
lang = ell
program_info = Ακουστική περιγραφή
preset = 24_2_1
rtn = 0
board = B
slot = 0
usb_channel = 2
encrypted = false
broadcast_code =
broadcast_id = 0

[broadcast.4]
enabled = true
name = Cinema KIDS
lang = ell
program_info = Παιδική εκδοχή
preset = 24_2_1
rtn = 0
board = B
slot = 1
usb_channel = 3
encrypted = false
broadcast_code =
broadcast_id = 0

[multicast]
enabled = false
group.1 = 239.255.10.1:5004
group.2 = 239.255.10.2:5006
group.3 = 239.255.10.3:5008
group.4 = 239.255.10.4:5010
sap = true
double_send = true
```

This is exactly what `show_profile_serialize()` writes. A hand-written file can leave out any key
that keeps its default.

## 8-channel example (`show_profile_default_ch(p, "Cinema", 8)`)

The same layout on the 8-channel build: each broadcast is the mono mix of one stereo pair.

```ini
; Auracast Cinema show profile (docs/show-profile.md)

[show]
name = Cinema
extra_delay_ms = 0
tx_power_dbm = 0
mode = normal
input_channels = 8

[broadcast.1]
enabled = true
name = Cinema INT
lang = eng
program_info = International
preset = 24_2_1
rtn = 0
board = A
slot = 0
usb_channel = 0
mix_with = 1
encrypted = false
broadcast_code =
broadcast_id = 0

[broadcast.2]
enabled = true
name = Cinema EL
lang = ell
program_info = Ελληνικά
preset = 24_2_1
rtn = 0
board = A
slot = 1
usb_channel = 2
mix_with = 3
encrypted = false
broadcast_code =
broadcast_id = 0

[broadcast.3]
enabled = true
name = Cinema AD
lang = ell
program_info = Ακουστική περιγραφή
preset = 24_2_1
rtn = 0
board = B
slot = 0
usb_channel = 4
mix_with = 5
encrypted = false
broadcast_code =
broadcast_id = 0

[broadcast.4]
enabled = true
name = Cinema KIDS
lang = ell
program_info = Παιδική εκδοχή
preset = 24_2_1
rtn = 0
board = B
slot = 1
usb_channel = 6
mix_with = 7
encrypted = false
broadcast_code =
broadcast_id = 0

[multicast]
enabled = false
group.1 = 239.255.10.1:5004
group.2 = 239.255.10.2:5006
group.3 = 239.255.10.3:5008
group.4 = 239.255.10.4:5010
sap = true
double_send = true
```

## Both-cards example

`show_profile_set_other_card(p, 4)` on the 8-channel example above: `show_profile_serialize()` writes
the same file with this section between `[broadcast.4]` and `[multicast]` (1290 bytes in all). The
section alone, or an empty `[routes.4ch]`, means the same to the hub.

```ini
[routes.4ch]
usb_channel.1 = 0
usb_channel.2 = 1
usb_channel.3 = 2
usb_channel.4 = 3
```

## Presentation time example

`show_profile_default(p, "Cinema")` with `presentation_ms = 500`: the `[show]` section
`show_profile_serialize()` writes (the rest is the full example above, 1174 bytes in all). A
hand-written file only needs the one line `presentation_ms = 500` in `[show]`.

```ini
[show]
name = Cinema
extra_delay_ms = 0
tx_power_dbm = 0
mode = normal
input_channels = 4
presentation_ms = 500
```

## Smartphone streams example

`show_profile_default_mono8(p, "Cinema")` with smartphone stream 1 named and enabled (a hard-of-hearing
version on USB 5) and multicast enabled: `show_profile_serialize()` writes the full example above with
`input_channels = 8`, `enabled = true` in `[multicast]`, and these two sections at its end (1300 bytes
in all). A hand-written file needs only the `[phone.1]` lines with `name` and `lang`.

```ini
[phone.1]
enabled = true
name = Cinema CLEAR
lang = ell
program_info = Καθαροί διάλογοι
usb_channel = 4

[multicast]
enabled = true
group.1 = 239.255.10.1:5004
group.2 = 239.255.10.2:5006
group.3 = 239.255.10.3:5008
group.4 = 239.255.10.4:5010
group.p1 = 239.255.10.5:5012
sap = true
double_send = true
```

A complete example with four smartphone streams and Greek text is
`tools/ui_sim/profiles/festival_mono8.ini`.

## Film plan example

`show_profile_default_mono16(p, "Cinema")` with `ui_lang = ell`, smartphone stream 12 named and enabled
(a Brazilian Portuguese version on USB 16), multicast enabled and `hub_encode_max = 8`:
`show_profile_serialize()` writes the full example above with `input_channels = 16` and
`ui_lang = ell` in `[show]`, and these two sections at its end (1327 bytes in all). `quality` is
`auto`, so it is not written.

```ini
[phone.12]
enabled = true
name = Cinema PT-BR
lang = por
program_info = Português do Brasil
usb_channel = 15

[multicast]
enabled = true
group.1 = 239.255.10.1:5004
group.2 = 239.255.10.2:5006
group.3 = 239.255.10.3:5008
group.4 = 239.255.10.4:5010
group.p12 = 239.255.10.16:5034
sap = true
double_send = true
hub_encode_max = 8
```

A complete example with sixteen versions is `tools/ui_sim/profiles/festival_mono16.ini`.

## One-board example (Option A, 2026-10-24)

`show_profile_default(p, "Cinema")` after `show_profile_onto_one_board(p, 'A')`: the dev kit's one S31
sends all four broadcasts on TDM bus A, slots 0..3. Broadcasts 1 and 2 are written as in the full
example; broadcasts 3 and 4 are these sections (the file is 1152 bytes, as the default).

```ini
[broadcast.3]
enabled = true
name = Cinema AD
lang = ell
program_info = Ακουστική περιγραφή
preset = 24_2_1
rtn = 0
board = A
slot = 2
usb_channel = 2
encrypted = false
broadcast_code =
broadcast_id = 0

[broadcast.4]
enabled = true
name = Cinema KIDS
lang = ell
program_info = Παιδική εκδοχή
preset = 24_2_1
rtn = 0
board = A
slot = 3
usb_channel = 3
encrypted = false
broadcast_code =
broadcast_id = 0
```

A complete one-board example on the 16-channel card (four Auracast languages, twelve smartphone streams
off) is `tools/ui_sim/profiles/kit_one_s31.ini`.

## Stereo example (ADR-0036, 2026-10-29)

`show_profile_default_mono16(p, "Cinema")` with `auracast_layout = S`, INT in stereo on USB 1+2 (board A
slots 0-2: left, right, the mono copy "Cinema INT mono"), EL moved to board A slot 3 on USB 3, AD and
KIDS (board B, as under layout A) on USB 4 and 5: `show_profile_serialize()` writes these sections
first, then `[broadcast.3]` and `[broadcast.4]` with `usb_channel = 3` and `4`, and `[multicast]` as
in the full example (1197 bytes in all).

```ini
; Auracast Cinema show profile (docs/show-profile.md)

[show]
name = Cinema
extra_delay_ms = 0
tx_power_dbm = 0
mode = normal
input_channels = 16
auracast_layout = S

[broadcast.1]
enabled = true
name = Cinema INT
lang = eng
program_info = International
preset = 24_2_1
rtn = 0
board = A
slot = 0
usb_channel = 0
mix_with = 1
stereo = 1
encrypted = false
broadcast_code =
broadcast_id = 0

[broadcast.2]
enabled = true
name = Cinema EL
lang = ell
program_info = Ελληνικά
preset = 24_2_1
rtn = 0
board = A
slot = 3
usb_channel = 2
encrypted = false
broadcast_code =
broadcast_id = 0
```

A complete example with a stereo broadcast, a stereo smartphone stream and Greek text is
`tools/ui_sim/profiles/festival_stereo.ini`.

## Roles example (ADR-0036 S2, 2026-10-30)

`show_profile_default(p, "Cinema")` for a film made in English: `original_lang = eng`, INT the film's
own sound (`original`), EL a Greek dub (`dub`), AD the audio description (`ad`), KIDS the children's
version (`kids`): `show_profile_serialize()` writes these sections first, then `[broadcast.2]` to
`[broadcast.4]` as in the full example with `role = dub`, `role = ad` and `role = kids` after their
`usb_channel`, and `[multicast]` as in the full example (1221 bytes in all).

```ini
; Auracast Cinema show profile (docs/show-profile.md)

[show]
name = Cinema
extra_delay_ms = 0
tx_power_dbm = 0
mode = normal
input_channels = 4
original_lang = eng

[broadcast.1]
enabled = true
name = Cinema INT
lang = eng
program_info = International
preset = 24_2_1
rtn = 0
board = A
slot = 0
usb_channel = 0
role = original
encrypted = false
broadcast_code =
broadcast_id = 0
```

A complete example (sixteen-channel card, four broadcasts and three smartphone streams, each with a role) is
`tools/ui_sim/profiles/festival_roles.ini`.

## Line out example (2026-11-04)

`show_profile_default_mono8(p, "Cinema")` with the hall's pair: the line out plays USB 1+2 at -6 dB
(`source = usb`, `usb_channel = 0`, `usb_channel_r = 1`, `level_db = -6`). `show_profile_serialize()`
writes the file as for the mono 8-channel layout and this section last (the broadcasts' routes are the
operator's; our layout moves them to USB 3..6, as `festival_hall_pair.ini`):

```ini
[line_out]
source = usb
usb_channel = 0
usb_channel_r = 1
level_db = -6
```

The host tests check the ten examples above against `show_profile_serialize()`, and parse every
profile in `tools/ui_sim/profiles/`.

## API summary

```c
void show_profile_blank(show_profile_t *p);                       // parse starting point
void show_profile_default(show_profile_t *p, const char *venue);  // study layout above
void show_profile_default_ch(show_profile_t *p, const char *venue, uint8_t input_channels);  // 8: stereo pairs
void show_profile_default_mono8(show_profile_t *p, const char *venue);  // 8 mono: broadcasts USB 1..4, phone streams USB 5..8 (off)
void show_profile_default_mono16(show_profile_t *p, const char *venue); // 16 mono: broadcasts USB 1..4, phone streams USB 5..16 (off)
bool show_profile_phone_in_use(const show_profile_t *p, int i);       // phone stream i (0..11) is written ([phone.i+1])
uint8_t show_profile_auto_kbps(unsigned hub_encoded);                 // ADR-0025's table: 128 / 96 / 64
uint8_t show_profile_mcast_kbps(const show_profile_t *p, unsigned hub_encoded, bool laptop_encoded);  // [multicast] quality
bool show_profile_parse(const char *text, size_t len, show_profile_t *out, show_parse_result_t *res);
bool show_profile_validate(const show_profile_t *p, char *err, size_t err_len);
bool show_profile_check_card(const show_profile_t *p, uint8_t card_channels, char *err, size_t err_len);  // input_channels == the hub's card
bool show_profile_for_card(show_profile_t *p, uint8_t card_channels, char *err, size_t err_len);  // the hub's card check: takes [routes.<n>ch] for it
bool show_profile_set_other_card(show_profile_t *p, uint8_t card_channels);  // default routes for another card (0 = none)
bool show_profile_check_slots(const show_profile_t *p, uint8_t bus_slots, char *err, size_t err_len);  // slots < the build's (2026-10-24)
bool show_profile_onto_one_board(show_profile_t *p, char board);  // broadcast i on board slot i-1 (2026-10-24)
show_lang_result_t show_lang_to_639_3(const char *code, size_t len, char out[SHOW_LANG_MAX]);  // gre/el/pt-BR -> ell/ell/por (2026-10-24)
bool show_stereo_pair_ok(uint8_t usb_channel, bool mix, uint8_t mix_with);  // USB 1+2 ... 15+16 (2026-10-29)
bool show_profile_bcast_air_stereo(const show_profile_t *p, int i);  // stereo on Auracast: layout S (2026-10-29)
void show_mono_copy_name(const char *name, char out[SHOW_BCAST_NAME_MAX]);            // "Cinema EL mono" (2026-10-29)
void show_mono_copy_info(const char *program_info, char out[SHOW_MONO_COPY_INFO_MAX]); // "<text> - mono", <= 40 bytes
void show_mono_copy_preset(const char *preset, char out[SHOW_PRESET_MAX]);             // 16/24 kHz kept, else 24_2_<q>
const char *show_role_name(int role);                // "original", "ad", ...; "?" outside (2026-10-30)
int  show_role_parse(const char *s, size_t len);     // empty = SHOW_ROLE_UNKNOWN, another word -1 (2026-10-30)
const char *show_line_src_name(int source);          // "stream", "usb", "off"; "?" outside (2026-11-04)
bool show_line_out_is_default(const show_line_out_t *lo);  // stream 1 at the build's level: no [line_out] written
int  show_profile_serialize(const show_profile_t *p, char *out, size_t cap);  // -1 if too small
bool show_preset_valid(const char *preset);
bool show_utf8_valid(const char *s, size_t len);
```

`show_parse_result_t` gained two fields at its end on 2026-10-24: `unsigned lang_normalised` (language
codes rewritten) and `char notes[128]` (what was rewritten; see
[Language codes](#language-codes-iso-639-3-2026-10-24)). Both are zero/empty for a file without such
codes, and `message` stays empty on success. `SHOW_SLOT_MAX` (4) is the number of slots a board may
use; `SHOW_SLOT_RESERVED_MAX` (6) marks Option B's reserved 4..5.

Stereo (2026-10-29): `SHOW_HAS_STEREO`, `bool stereo` at the end of `show_broadcast_t` and
`show_phone_stream_t`, `uint8_t auracast_layout` at the end of `show_profile_t`
(`SHOW_AURACAST_LAYOUT_A` / `_S`), `SHOW_LAYOUT_S_SLOT_LEFT` / `_RIGHT` / `_MONO_COPY` / `_MONO` (0..3),
`SHOW_MONO_COPY_INFO_MAX` (41); see [Stereo versions](#stereo-versions-adr-0036-2026-10-29). The keys add
at most 11 bytes per version (`stereo = 1`) and 20 (`auracast_layout = S`).

Roles (2026-10-30): `SHOW_HAS_ROLE`, `uint8_t role` at the end of `show_broadcast_t` and
`show_phone_stream_t` (`show_role_t`, `SHOW_ROLE_UNKNOWN` 0 ... `SHOW_ROLE_SPOKEN` 8, `SHOW_ROLES` 9),
`char original_lang[SHOW_LANG_MAX]` at the end of `show_profile_t`, `SHOW_ROLE_RULE`; see [Roles and the
original language](#roles-and-the-original-language-adr-0036-s2-2026-10-30). The keys add at most 18
bytes per version (`role = commentary`) and 20 (`original_lang = eng`): the largest profile below with
a role on all sixteen versions and `original_lang` is 5068 bytes (host test), under hub_storage's 8 KB.

Line out (2026-11-04): `SHOW_HAS_LINE_OUT`, `show_line_out_t line_out` at the end of `show_profile_t`,
`SHOW_LINE_SRC_STREAM` / `_USB` / `_OFF` (`SHOW_LINE_SRCS` 3), `SHOW_LINE_STREAM_MAX` (16), `SHOW_LINE_NONE`
(-1), `SHOW_LINE_SAME` (-2), `SHOW_LINE_LEVEL_MIN_DB` / `_MAX_DB` (-60 / 0); see [The hall's line
out](#the-halls-line-out-2026-11-04). The section adds at most 85 bytes and the two `[routes.<n>ch]` keys
52: the largest profile above with them is 5205 bytes (host test).

The canonical default profile is 1152 bytes (1204 with the four `mix_with` lines of the 8-channel
default, 1290 with a `[routes.4ch]` section; a `[routes.<n>ch]` section adds at most 146 bytes for the
broadcasts' routes, the `presentation_ms` line at most 23). Smartphone-only streams add about 150 bytes
each with long texts (section, `group.pN` and `usb_channel.pN` lines): a profile with every text at
its longest, encrypted broadcasts, both cards, T on and four smartphone streams in use is 2611 bytes (host
test). With twelve smartphone streams in use (2026-10-06), mixes on both cards, `ui_lang` and the film
plan's keys the largest profile is 4760 bytes (host test): **a 4 KB buffer is no longer enough**;
size buffers by hub_storage's file limit, `HUB_STORAGE_PROFILE_MAX_BYTES` (8 KB), as the hub's
writer already does. Nothing allocates.

The presentation time is a field, not a function: `show_profile_t.presentation_ms` (0 = off, else
`SHOW_PRESENTATION_MIN_MS`..`SHOW_PRESENTATION_MAX_MS`, 100..2000; added 2026-09-30).
