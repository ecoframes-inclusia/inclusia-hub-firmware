# Control API (`hub_ctl`, v1)

The hub has **one control API**. Every front end changes the hub only through it, so the operating
rules (what is allowed in SETUP, ON AIR and SHOW mode, what needs a confirmation) live in one place:
`fw-p4-hub/components/hub_ctl`. This file is the contract **"hub-control-api"**
(files: `hub_ctl.h`, `common/components/hub_api/`, this file, `tools/api_sim/`), within
ADR-0006 (laptop cable first, LAN later with a PIN) and
ADR-0009 (stereo-to-mono mixes, routes that change on
air, the 8-channel USB build) and ADR-0011 (one build that picks
its USB card by the port the laptop uses) and ADR-0012 (the
venue details the hub reports: [Venue details](#venue-details)) and
ADR-0013 (the admin smartphone app: the control open to the LAN
without a PIN when a build option is on: [Open to the LAN](#open-to-the-lan-adr-0013)) and
ADR-0014 (direct copies to each smartphone: the smartphones
listening, [Smartphones listening](#smartphones-listening-adr-0014)) and
ADR-0015 (one presentation time for every listener:
[Presentation time](#presentation-time-adr-0015)) and
ADR-0017 (the Show Player reports what it plays:
[Now playing](#now-playing-adr-0017)) and
ADR-0019 (up to four smartphone-only streams next to the
four broadcasts: [Smartphone-only streams](#smartphone-only-streams-adr-0019)) and
ADR-0023 (plan B: the laptop encodes smartphone
streams) and ADR-0025 (one film audio plan,
quality by the number of streams): [Film audio plan](#film-audio-plan-and-laptop-encoded-streams-adr-0023-adr-0025) and
ADR-0026 (captions on smartphones): [Captions on
smartphones](#captions-on-smartphones-adr-0026) and ADR-0034 (the smartphones
report their reception to the hub; the REPORT is p4-mcast's, multicast.md): [Listeners](#listeners-the-smartphones-reports-adr-0034);
since 2026-10-24 the Auracast chain's measured latency, the Bluetooth channel map and each transmitter's slots:
[The Auracast chain](#the-auracast-chain-path-latency-channel-map-transmitter-health); since 2026-10-26 the hub's
fixed address chosen from the apps and a restart: [The hub's address and restart](#the-hubs-address-and-restart);
since 2026-10-28 ADR-0036 (stereo versions when there is room), the hub's id and
its analog line out: [Stereo, the hub's id and the line out](#stereo-the-hubs-id-and-the-line-out-adr-0036).

| Front end | Part | How it reaches `hub_ctl` |
|---|---|---|
| Touchscreen | screen, p4-core | C calls: `hub_ui_ops_t`, whose entries are hub_app's one-line adapters to `hub_ctl` |
| Laptop cable (first remote path, ADR-0006) | hubctl | the P4's USB-serial console: one request per line, one JSON line back ([Laptop cable](#laptop-cable)) |
| LAN (the admin smartphone app, ADR-0013) | p4-web | HTTP on the P4's Ethernet ([HTTP](#http)): without a PIN when a build option is on ([Open to the LAN](#open-to-the-lan-adr-0013)), else with the PIN |
| Operator web app | op-app | HTTP: served by the hub (p4-web) or by `hubctl serve` on the laptop |
| PC mock | p4-ctl | `tools/api_sim/api_sim.py`: the same HTTP API with a simulated hub ([api_sim](#api_sim-and-the-contract-test)) |

**State (2026-10-01): v1 with additions.** The HTTP and console requests below are what p4-web and
hubctl implement (both answer them on main); `api_sim` implements all of it. On the hub,
the C side of the rules (states, guards, routes, the routing check, the profile library, the PIN, the
hub confirmation, the journal) is `hub_ctl`: one call, `hub_ctl_do()`, per action ([C API](#c-api));
the [implementation table](#implementation-state) says what else waits for which part.

## Conventions

- **Numbers follow the profile file** ([show-profile.md](show-profile.md)): broadcasts are numbered
  **1..4**, the N of `[broadcast.N]`; **USB channels are 0-based**, as `usb_channel`. Screens add 1 to
  channels ("USB 3+4" is channels 2 and 3). The C API numbers broadcasts 0..3 (profile order).
  Smartphone-only streams (ADR-0019) are numbered **1..4**, the N of `[phone.N]`; the hub's own stream
  numbers (the smartphones' list, the multicast plan) are 1..8: broadcasts 1..4, smartphone streams 1..4 as 5..8
  (`stream` in [`status.phone_streams`](#smartphone-only-streams-adr-0019)).
- A **route** is what one broadcast plays: `ch` = a USB channel, or -1 for silence; `ch2` = the second
  channel of a mono mix `(ch + ch2) / 2` (-6 dB, ADR-0009), or -1 for none.
- Levels are dBFS (floats, one decimal); -120 is digital silence. Times are integers in `_ms`.
- **The hub only writes JSON.** Its inputs are `key=value` fields (HTTP form bodies, console lines)
  and INI text (profiles); it never parses JSON.
- Clients ignore fields they do not know (v1 grows by addition, see [Change rules](#change-rules)).

## States

The hub is always in exactly one of three states; `status.state` reports it.

| State | `state` | When |
|---|---|---|
| **SETUP** | `setup` | Show mode off, and not on air. |
| **ON AIR** | `on_air` | Show mode off, and on air: START was asked (the hub asks for START itself at boot, so it starts ON AIR) or an S31 reports a broadcast starting or on air. A board that lost its link counts with its last report: it keeps broadcasting (study p.36). |
| **SHOW** | `show` | Show mode on (`[show] mode = show` in the live profile), on air or not. |

STOP (and nothing else) takes the hub from ON AIR to SETUP. Show mode locks the settings on the P4 and
the S31s for the length of a screening (study p.37).

## Guards

Every change goes through this table, whoever asks. **confirm** = allowed once the operator
confirmed it: the touchscreen asks with its own dialog or a 2 s hold and then calls `hub_ctl` with
`confirmed = true`; a remote client asks in its own dialog and sends `confirm=1`. Without it the hub
answers `CONFIRM_REQUIRED` with the text to show (`confirm_text`). **hub** = a remote request waits for
a tap on the touchscreen ([Hub confirmation](#hub-confirmation)); the touchscreen itself uses its 2 s
hold.

| Action | SETUP | ON AIR | SHOW |
|---|---|---|---|
| `start` | yes | yes (nothing changes) | refused |
| `stop` | yes (nothing changes) | confirm | confirm |
| `show_mode on=1` | yes | yes | yes (nothing changes) |
| `show_mode on=0` | yes (nothing changes) | yes (nothing changes) | hub |
| `routing_test on=1` | yes | confirm | refused |
| `routing_test on=0` | yes | yes | yes |
| `monitor` | yes | yes | refused (`channel=-1`, off, stays allowed) |
| `monitor_volume` | yes | yes | yes (the speaker never touches a broadcast) |
| `route`, `route_reset`, `suggestion_apply` | yes | confirm | refused |
| `suggestion_dismiss` | yes | yes | yes |
| `reload_profile`, `profile_apply` | yes | confirm, if the change is heard ([Profiles](#profiles)) | names and the film's audio plan only, between films: confirm, if heard; else refused ([Names between films](#names-between-films-in-show-mode-u16)) |
| `profile_save` | yes | yes | between films: yes; else refused ([Names between films](#names-between-films-in-show-mode-u16)) |
| `profile_delete` | yes | yes | refused |
| `now_playing` (the player's report, [Now playing](#now-playing-adr-0017)) | yes | yes | yes (show mode locks the sound, not this) |
| `auracast_latency` ([The Auracast chain](#the-auracast-paths-latency-auracast_latency), 2026-10-24) | yes | confirm, if heard (T on and the latency changes) | refused |
| `chan_map` ([The Auracast chain](#the-bluetooth-channel-map-chan_map), 2026-10-24) | yes | yes (the transmitters take it at their next start) | refused |
| `hub_address` ([The hub's address](#the-change-hub_address), 2026-10-26) | yes, between films | yes, between films (it counts from the next start) | refused |
| `restart` ([Restart](#restart), 2026-10-26) | yes, between films | confirm, between films | refused |
| `pending_answer` ([The panel](#the-panel-its-answer-the-change-counter-and-its-reads-adr-0041), 2026-11-03) | touchscreen only | touchscreen only | touchscreen only |
| reads (status, profiles, log) | yes | yes | yes |

"Refused" answers `SHOW_MODE`. The rules are the touchscreen's (docs/ui.md "Show mode": in show mode
only viewing, STOP and leaving show mode remain), now enforced by the hub for every front end; since
2026-10-05 (U16) with one exception, the names between films below.
A feature that this build does not have answers `NOT_SUPPORTED` in every state (e.g. `monitor`
without `CONFIG_HUB_MONITOR_OUT`). "Between films" (2026-10-26, `hub_address` and `restart`): refused with
`FILM_PLAYING` while a film plays, by the rules 2 and 3 of the names in show mode below (`hub_api_film_check()`).

### Names between films in show mode (U16)

Added 2026-10-05: our U16 (the broadcast names follow each film, between films only) covers show
mode, since the festival keeps show mode on all evening (our decision of 2026-10-05). In SHOW, a
`reload_profile` or `profile_apply` is taken only when all three rules hold, checked in this order, and
then it is confirmed as on air (`CONFIRM_REQUIRED` when heard, `confirm=1`):

1. **Names only** (`rule` `names_only`): the file, with the live profile's names, languages and program
   info put back, changes nothing the hub plays or shows: every Applies class but `card` (the show's
   name, `extra_delay_ms`, `presentation_ms`, `tx_power_dbm`, routes, presets, boards, codes, which
   broadcasts and smartphone-only streams are enabled, the multicast keys and groups). What may differ:
   `name`, `lang` and `program_info` of `[broadcast.N]` and `[phone.N]`; the other card's routes and the
   keys of a broadcast or smartphone stream that is off before and after, which nothing hears; and `[show]
   mode`, which is **not taken** in show mode: the hub stays in show mode whatever the file says (a file
   saved before show mode was entered says `normal`; only `show_mode on=0` leaves it).
   (`hub_api_profile_names_only()`: `hub_api_profile_impact()` is 0 once the texts and the mode are put
   back.)
   **Since 2026-10-06 also the film's audio plan** (ADR-0025, [The plan rule](#the-plan-rule-in-show-mode)):
   which smartphone-only streams are on (`[phone.N] enabled`) with the route of a stream that starts or
   stops, `[multicast] hub_encode_max` and `quality`, and `[show] ui_lang` with the names
   (`hub_api_profile_plan_only()`). The refusal's `rule` keeps its value `names_only`.
2. **No film** (`rule` `film`): the Show Player's last report ([Now playing](#now-playing-adr-0017);
   stale or not, it counts by its last state) is none, `off`, `stopped`, `holding`, or `armed` with at
   least 10 s to its timed start. `playing`, `paused`, `blackout`, and `armed` under 10 s (or late) refuse.
3. **No sound** (`rule` `sound`): the USB input has carried no sound for at least 2 s: no stream, or
   every USB channel's held peak below -60 dBFS (`status.usb.inputs[].hold_dbfs`), sampled by the hub
   twice a second (`HUB_API_SHOW_QUIET_MS`, `HUB_API_SHOW_SOUND_DBFS`).

`profile_save` (a library file, nothing that plays) is taken in SHOW under rules 2 and 3, so a player
can save a film's names and then apply them; `profile_delete` stays refused. Any other refusal in show
mode is as before.

A refusal answers `SHOW_MODE` with `rule` (added 2026-10-05; only for these three requests in show mode)
and a message that names the rule (`hub_api_show_names_text()`):

| `rule` | `message` |
|---|---|
| `names_only` | `Show mode is on: only names, languages and program info can change; leave show mode first.` (unchanged since 2026-10-06, when the film's audio plan joined the names) |
| `film` | `Show mode is on: names change only between films, and a film plays or starts within 10 s.` |
| `sound` | `Show mode is on: names change only between films, and the USB input carries sound.` |

Taken in show mode (added 2026-10-06): the `CONFIRM_REQUIRED` and the `ok` answer of a `reload_profile`
or `profile_apply` in SHOW also carry `rule`, the rule that let it through: `names` (only names,
languages, program info, `ui_lang`) or `plan` (the film's audio plan changes too). Never outside show
mode, never for `profile_save`.

**The S31s in show mode (until s31-app's change lands):** an S31 in show mode refuses every changed
`SET_BROADCAST` (`LOCKED`; only an identical re-send is accepted). So today a broadcast renamed in SHOW is
live on the hub (status, touchscreen, smartphones) but its push ends `rejected` on the boards that send it, and
Auracast receivers keep the old name until show mode is left and the profile is applied again. Smartphone-only
streams (and the broadcasts' smartphone streams) are not affected: no S31 is involved. s31-app is asked to
accept a SET_BROADCAST that changes only the name, language and program info while locked (restarting
only that slot; preset, board, rtn, code and id stay locked); a front end shows a `rejected` push as it
does today. The kit has no S31 boards yet (2026-10-05), so no show depends on it before then.

### Hub confirmation

ADR-0006: leaving show mode and a remote update need a confirmation on the hub itself. When such a
request comes from the laptop cable or the LAN:

1. The hub answers HTTP 202 `{"ok": true, "pending": {"id": 7, "action": "show_mode", "what": "Leave
   show mode", "expires_ms": 60000}}`: accepted, **not done yet**.
2. The touchscreen shows who asks and what, with **Confirm** and **Decline**; `status.pending` shows
   the same while it waits.
3. After a tap, or 60 s without one, `status.pending` becomes `null` and `status.pending_result` is
   `{"id": 7, "result": "confirmed" | "declined" | "expired"}`. A confirmed request is then carried
   out as if the touchscreen had asked.

One request waits at a time; another one that needs a hub confirmation meanwhile gets `BUSY`. Every
step is journaled. Remote updates are not part of v1 (p4-ota); they will use the same flow.

On the hub (2026-09-27): `hub_ctl_do()` answers `HUB_API_OK` with `pending_id` (the transport sends
202 and `pending`), `hub_ctl_get_status()` reports `pending` (with `who`, e.g. `cable hubctl`) and
`pending_result`, hub_ctl's control task lets it expire after 60 s, and the touchscreen answers with
`hub_ctl_answer_pending(id, confirm)`. The dialog itself is screen's; until it exists every such
request expires. The touchscreen on its own P4 (ADR-0041) answers with the action `pending_answer`, which only the
touchscreen may send ([The panel](#the-panel-its-answer-the-change-counter-and-its-reads-adr-0041)).

On-air confirmations of the other actions (route changes above all) are given **in the front end
that asks**: op-app's own dialog is enough (decision of the project, 2026-09-26, for
ADR-0009's "a confirmation on the hub").

## Routing

What each broadcast plays (ADR-0009). The router in the P4 feeds each of the four broadcasts
(board A/B, slot 0/1) from one USB channel, the mono mix of two, or silence.

- **The profile's routes** are `usb_channel` and `mix_with` of each `[broadcast.N]`
  ([show-profile.md](show-profile.md), "Routing"). They apply at boot, and at every reload or apply.
- **Live routes.** The operator can change one broadcast's route at any time outside show mode
  (`route`; on air after a confirmation). Decision of the project (2026-09-26): any USB channel
  of this build, any pair of two different channels, or silence; two broadcasts may play the same
  channel for a while (swapping two versions on a 4-channel card needs that), and the
  [routing check](#routing-check) points it out. A route change crossfades over 20 ms and never
  touches the S31s: the broadcasts keep running and listeners stay connected.
- Live routes are **not saved** to the card: a reload, a profile apply or a restart brings back the
  profile's routes. `route_reset` goes back to them without a reload. `status.broadcasts[].route` is
  what plays; `route_live` says it differs from the profile.
- **Routing test** (study p.23): while it is on, every broadcast plays its identification beeps
  (1..4) instead of its route; route changes made meanwhile take effect when it ends.
- **The confirmation text** for an on-air change names the broadcast and the new route, e.g.
  `Cinema EL will carry USB 3+4 (mono mix).`, `Cinema KIDS will be silent.`
- **8 channels.** The hub has a 4-channel USB sound card (the default build) or an 8-channel one
  (four stereo pairs in 7.1 order, ADR-0009); `info.usb_channels` and `status.usb.channels` say
  which. **16 channels** (added 2026-10-07, ADR-0020): the 16-channel 24-bit card (`Inclusia Hub
  16ch`, sixteen mono versions) reports 16, the channels the hub routes (audio_hub's
  `audio_hub_input_channels()`, 16 on its wide path while the USB driver hands it USB 1..8 as before);
  its profile has `input_channels = 16`. Channels at or above that count are refused (`BAD_ARG`). The card is fixed for a boot, also
  in the build that picks it by port ([The USB card and its port](#the-usb-card-and-its-port)).

### The USB card and its port

ADR-0011: the `usbauto` build offers the **8-channel card on USB-A port 1** (High Speed) and the
**4-channel card on H2** (Full Speed), and the port the laptop talks on decides the card for the rest
of the boot. The single-card builds have one card on one port (the default and `usb8` on USB-A port 1,
`usbh2fs` on H2). These fields say which, in `info` and in `status.usb` (`usb_port`/`port` and
`usb_card_decided`/`card_decided` added 2026-09-29):

| `info` | `status.usb` | Meaning | On the hub |
|---|---|---|---|
| `usb_card` | `card` | the card's USB product name, what the laptop shows (`Inclusia Hub 8ch`, `Inclusia Hub 4ch`, `Inclusia Hub 4ch H2`; kits flashed before 2026-10-04 report the old names, `Auracast Hub ...`: [the card's name](#the-cards-name)) | `usb_audio_product()` |
| `usb_port` | `port` | the connector of that card: `USB-A port 1` or `H2` | `usb_audio_port()` |
| `usb_card_decided` | `card_decided` | `true` once a laptop has talked to the card; the card is then fixed until RESET, also after an unplug. `false` only in the `usbauto` build before any laptop talked: the hub then runs as the 8-channel card on USB-A port 1, **provisionally**, and keeps offering both ports in turn; a laptop that talks on H2 makes it restart once into the 4-channel card (before anything played). No stream runs meanwhile (`usb.state` is `idle`). Always `true` in the other builds. | `usb_audio_card_decided()` |

`usb_channels`, `usb_card` and `usb_port` never change within a boot; `usb_card_decided` only goes
from `false` to `true`. A front end may show "waiting for a laptop (USB-A port 1 or H2)" while it is
`false`.

#### The card's name

2026-10-04 (the decision U15, p4-usb/card-name): the cards are named `Inclusia Hub 4ch` (USB
ID 303A:8201), `Inclusia Hub 8ch` (8202), `Inclusia Hub 8ch W` (8204) and `Inclusia Hub 4ch H2`
(8205). Kits flashed before 2026-10-04 report the old Auracast Hub names (`Auracast Hub 4ch`,
`Auracast Hub 8ch`, `Auracast Hub 8ch W`, `Auracast Hub 4ch H2`) with the same USB IDs and layouts.
The field `usb_card` and its meaning do not change (still `usb_audio_product()`, what the laptop
shows): a front end shows the name as sent, accepts both names and decides nothing from it
(`usb_channels` and `usb_port` say which card). `contract_test.py` accepts both; api_sim reports the
new name unless it is started with `--old-card-name`.

### Routing check

The hub compares the routing with the USB audio itself (router_check, p4-audio): stereo pairs,
silent channels, identical channels. Differences become **findings**, at most one per broadcast, each
with a suggested route when the audio points to exactly one. **Nothing changes a route by itself**
(decision of the project, 2026-09-26): the operator applies a suggestion (`suggestion_apply`,
the same guards as `route`) or dismisses it (`suggestion_dismiss`). A dismissal holds while the
finding and the routing stay the same; when either changes, the finding shows again. Evidence builds
up over about a minute of programme (1 s windows); while the routing test runs or a broadcast is
silenced, that broadcast has no finding.

| `kind` | Meaning | Suggestion |
|---|---|---|
| `SILENT` | its source is silent while other channels play | none: the operator chooses |
| `DUPLICATE` | it carries the same audio as broadcast `other` | usually none |
| `PAIR_UNMIXED` | it plays one half of a stereo pair whose other half no broadcast plays | the pair, mixed |
| `PAIR_SPLIT` | it and broadcast `other` play the two halves of one stereo pair | the pair, mixed |
| `MIX_HALF_SILENT` | it mixes a silent channel with a playing one: 6 dB too quiet | the playing channel alone |
| `MIX_ANTIPHASE` | it mixes two neighbours in anti-phase: the mix cancels | one channel alone |
| `MIX_NOT_PAIR` | it mixes two neighbours that do not sound like one pair (two versions?) | usually none |

`router_check.h` has the exact rules. The hub also writes each finding as one English sentence
(`text`), built as: what it plays and why it looks wrong, then `Suggested: <route>.` or
`Choose a source.`, e.g. `Cinema INT plays USB 1, one half of the stereo pair USB 1+2. Suggested:
USB 1+2 (mono mix).` Front ends may phrase their own from the fields.

### Clip lights and meters

Every USB input and every broadcast has a meter (`rms_dbfs`, `peak_dbfs`, `hold_dbfs`), a clip
counter (`clips`), a **clip light** (`clipping`: a full-scale sample in the last 2 s) and a silence
flag (`silent`). A broadcast's meter is what it carries after routing and mixing (audio_hub's output
meters), and its clip light also lights when a channel it plays clipped.

## Local listening

The P4's own speaker (monitor_out, monitor-out.md; ADR-0009 point 4) plays one
source at a time:

- **a broadcast as it is sent** (`monitor broadcast=N`): what its Auracast listeners hear, i.e. its
  route, the -6 dB mono mix of a pair, crossfades and routing-test beeps. After a profile reload the
  same broadcast (the same N) plays on from its new board and slot; if the new profile disables it,
  the speaker goes off. A route change needs nothing: the speaker follows the broadcast.
- **a raw USB channel** (`monitor channel=C`): on the 8-channel card one half of a stereo pair.
- **off** (`channel=-1` or `broadcast=-1`).

Choosing a source is refused in show mode, like on the touchscreen; turning it off and the volume
(`monitor_volume`, 0..100) are allowed in every state. `status.monitor` reports what plays.

## Profiles

- **The live profile** is the one the hub runs. At boot it comes from `/sdcard/profile.ini`, else the
  built-in default for this USB build. `status.profile` shows it (without broadcast codes).
- **The library** is `/sdcard/profiles/*.ini` (names `[A-Za-z0-9_-]{1,32}.ini`, not `profile.ini`).
  `profile_save` and `profile_delete` change files only; `profile_apply name=x.ini` copies a library
  file to `/sdcard/profile.ini` and makes it live; `reload_profile` reads `/sdcard/profile.ini` again.
- **Every file is checked** with the hub's own parser; a bad one is refused with the message and line
  of `show_profile` (`INVALID`, `line`), and the live profile stays as it was. The hub refuses files
  larger than **8192 bytes** (saving, reading, applying: `INVALID`, `line` 0, `larger than 8192
  bytes`). A missing file (also `profile.ini` for `reload_profile`) is `NOT_FOUND`.
- **Where the live profile came from** (`status.profile_source`, `live_source` of `GET /profiles`):
  `profile.ini`, the library file of the last `profile_apply`, or `default`. The hub does not record
  which library file `profile.ini` was copied from, so after a restart it is `profile.ini` again.
- The library is sdstore's (`hub_storage_profile_*`, [storage.md](storage.md) "Profile library");
  `hub_ctl` adds the guards, the USB card check and the journal, and maps sdstore's errors as
  storage.md's table.
- **The other USB card** (decision of the project, 2026-09-26): `[show] input_channels` says
  which card a profile was written for (4 = quad mono versions, 8 = four stereo pairs; a file without
  the key is a 4-channel profile). A profile for the other card is refused: `profile for the
  4-channel USB card; this Inclusia has the 8-channel card` (our naming of 2026-10-04, U15;
  firmware built before it says `profile for the 4-channel USB card; this hub has the 8-channel
  card`; front ends show the message as sent and decide nothing from its words). On the 8-channel
  card a 4-channel profile would play the halves of stereo pairs as if they were versions.
- **One file for both cards** (added 2026-09-29; show-profile.md "One microSD card for both ports"):
  a file with a `[routes.<n>ch]` section for this hub's card (`<n>` = its channel count) is taken with
  those routes (`show_profile_for_card()`), for `reload_profile`, `profile_apply` and at boot; a file
  for the other card without such a section is still refused with the message above. The other card's
  routes are never heard on a running hub (Applies `card`): a change only there needs no confirmation.
  `status.profile` shows the profile as this card plays it (`input_channels` = this card, the routes
  of its section); `GET /profiles/<name>` returns the file as written.
- **Four slots a board** (added 2026-10-24; show-profile.md, our Option A): a profile may put a
  broadcast on `slot` 0..3 of a board, and `lang` may be written as ISO 639-2/B (`gre`), ISO 639-1 (`el`)
  or a BCP 47 tag (`pt-BR`): the parser stores ISO 639-3 (`ell`, `por`). A hub sends only the slots its
  build has on each bus (2 with the stereo I2S buses, 4 with the TDM buses): `reload_profile` and
  `profile_apply` refuse a profile with an enabled broadcast on another slot with `INVALID` (`line` 0),
  e.g. `cinema.ini: broadcast.3: board A slot 2, but this Inclusia sends slots 0..1 per board`
  (`show_profile_check_slots()`); `profile_save` keeps such a file in the library (a profile for another
  build).
- **What an apply interrupts** follows the Applies column of [show-profile.md](show-profile.md): the
  hub compares the live and the new profile key by key.

  | Changed keys (Applies) | What the hub does | On air |
  |---|---|---|
  | only `live` (names shown on the screen, `mode`) | takes the new profile | no confirmation |
  | `audio` (`usb_channel`, `mix_with`, `extra_delay_ms`; `[line_out]`'s keys, added 2026-11-04) | new routes in the router (20 ms crossfade); S31s untouched; `[line_out]`: only the hall's speakers ([The hall's own pair](#the-halls-own-pair-the-profiles-line_out-2026-11-04)) | confirm |
  | `bcast` / `all` | pushes the profile to the S31s: the broadcasts concerned restart | confirm |
  | `mcast` | multicast keeps the groups it started with until the next restart (p4-mcast's live reload) | confirm |
  | `sync` (`presentation_ms`, added 2026-10-01) | moves the presentation time T at once: the Auracast feed and the local output jump by the difference, the smartphones re-time ([Presentation time](#presentation-time-adr-0015)) | confirm |
  | only `card` (the other card's `[routes.<n>ch]`) | takes the new profile; nothing is heard | no confirmation |
  | `phone` (`enabled`, `name`, `lang`, `program_info` of a `[phone.N]`, added 2026-10-05) | re-announces only those smartphone-only streams (started or stopped for `enabled`); no S31 push, no broadcast restarts ([Smartphone-only streams](#smartphone-only-streams-adr-0019)) | confirm |
  | `encode` (`[multicast] hub_encode_max`, `quality`, added 2026-10-06 with show-profile.md's Applies `encode`) | the smartphone streams take the new K and bitrate with the next frame; a stream that moves between the hub's and the laptop's encoder may lose sound for a moment; no S31 push, no restarts ([Film audio plan](#the-plan-rule-in-show-mode)) | confirm |

  `CONFIRM_REQUIRED` then carries `impact` (e.g. `["audio", "bcast"]`), `restarts` (the broadcasts
  that restart) and a `confirm_text` such as `Applying restarts Cinema INT and Cinema EL: their
  listeners lose sound for a few seconds.` The names in `impact` are `live`, `audio`, `bcast`,
  `all`, `mcast`, `sync` (added 2026-10-01), `phone` (added 2026-10-05) and `encode` (added 2026-10-06), in that order on the hub;
  clients must not rely on the order (api_sim sorts them) and ignore names they do not know. With
  `phone` in `impact`, the answer (`CONFIRM_REQUIRED`, and the `ok` of the confirmed apply) also
  carries `phone_changes`: the smartphone-only streams (1..4) that change, after `restarts`; absent when
  no smartphone-only stream changes.
- A **push** to the S31s is followed in `status.apply` per board: `waiting` (no link: sent when it
  reconnects), `sending`, `done`, `rejected` (the S31 refused a setting).
- **When an apply is done, with or without S31 boards** (written down 2026-10-05 for the Show Player;
  our kit has no S31 yet): the `ok` answer means the new profile **is live**: `status.profile`,
  `status.broadcasts`, `status.phone_streams`, the routes and the smartphone streams' names follow it at
  once, whether or not a board is connected. Only the S31s may lag, and only for `bcast` / `all` (and
  show mode), which answer `apply` = a push id; every other change answers `apply: null` (nothing to
  send to the S31s). A client that needs the S31s to have it follows `status.apply` with that id:
  - finished when `finished_ms` > 0 (every board `done` or `rejected`; `rejected`: show the board's
    `last_event`);
  - a board in `waiting` has no link (its `transmitters[]` entry is `offline` with `link_up` false):
    the hub sends it the live profile when its link comes back, whatever was applied meanwhile, so
    **do not wait for it**: the apply is done as far as the hub can do it once no board is `sending`.
    With no S31 board at all, both stay `waiting` and `finished_ms` stays 0 for good: the apply was done
    when the answer came. A newer apply replaces the older push (a new id);
  - so the Show Player waits for no board between films: after the `ok` it reads `status` once (the
    new names are there), and shows a board that is `waiting` as "gets the names when it connects".
    The broadcasts of an absent board stay `no_link` / `off` in `status.broadcasts[].air`; the smartphone
    streams (the broadcasts' and the smartphone-only ones) do not need the S31s and play on.
  - The on-air guard does not look at the boards: a `bcast` change on air asks for the confirmation
    even when no board is connected (the hub cannot know that nobody listens on Auracast).

## Authentication

ADR-0006, details:

- **Where the PIN comes from.** A build PIN (`CONFIG_HUB_CTL_PIN` in `hub_ctl`'s Kconfig, empty by
  default) wins; otherwise `pin = <digits>` in section `[control]` of `/sdcard/control.ini` (a file
  the operator writes; nothing in the repo holds a PIN, and `profile.example.ini` never has one;
  storage.md "control.ini"). **6 to 12 digits.** A build PIN that is not 6 to 12 digits is ignored
  (an error in the log), an invalid one in `control.ini` counts as none. No PIN set: the LAN can
  read, and every change there is refused (`PIN_NOT_SET`).
- **Who checks it.** `hub_ctl` holds the PIN and checks it with the lockout below
  (`hub_ctl_check_pin()`, logic in `hub_api_pin_check()`); the transport passes the header and never
  sees the PIN. `hub_ctl_pin_set()` is `info.pin_set`.
- **How it is sent.** HTTP header `X-Hub-Pin: <digits>` on every change (POST) and on reading a
  profile file (it may hold a broadcast code). Never in a URL, a form field or a cookie. The laptop
  cable needs no PIN (whoever holds the cable has the hub in hand); `info.needs_pin` says whether this
  connection needs one.
- **Wrong PINs.** `PIN_WRONG` (403). After 5 wrong PINs in a row (from any client) every PIN check is
  refused for 60 s (`LOCKED_OUT`, 429, with `retry_after_ms`); each further wrong PIN doubles the
  wait, up to 15 min; a right PIN resets the count. Each failure is journaled with the client's
  address. The hub compares PINs in constant time.
- **Every POST carries `X-Hub-Client: <name>/<version>`** (e.g. `op-app/0.2`); requests without it are
  refused (`BAD_REQUEST`). It names the front end in the journal and, being a custom header, makes a
  browser ask the hub first (CORS preflight), which the hub never grants: a web page from anywhere
  else cannot send changes, not even to `hubctl serve` on the laptop.
- **What the PIN does not do**: HTTP on the LAN is not encrypted; the access point's filter rules
  (ADR-0006, p4-net, p4-wifi) keep the audience network away from the control port. With the control
  open to the LAN (below) the venue guide no longer blocks that port (ADR-0013).
- Status and log never contain the PIN or broadcast codes.

### Open to the LAN (ADR-0013)

Added 2026-09-29. With this option the admins' smartphone app controls the hub over the
LAN **without a PIN**, on the same open Wi-Fi as the audience. Anyone on that Wi-Fi can then control
the hub; we chose this knowing it.

- **The setting: a build option, `CONFIG_HUB_CTL_LAN_OPEN`** (hub_ctl's Kconfig), **off by default**:
  the hub is exactly as above, with a PIN. On (`CONFIG_HUB_CTL_LAN_OPEN=y` in a variant), everything in this
  section applies. Use it only on a network where you trust everyone.
- **Why a build option and not a `control.ini` key**: ADR-0013 makes it a property of the show
  builds, not of a venue. The admins' app must work with or without a readable microSD card (with a
  card key, a card fault would silently turn the LAN read-only; the kit's card failed on 2026-09-29);
  a PIN left on a card from ADR-0006 tests would lock the admins out of an app that has no PIN to
  give; and it needs no new `control.ini` key. Going back to a PIN is a build with the option off;
  our later option, pairing once on the touchscreen (ADR-0013), would be a new addition.
- **What the hub does with it on**:
  - `hub_ctl_check_pin()` passes for the LAN whatever `X-Hub-Pin` holds (none, a wrong or the right
    PIN): no `PIN_REQUIRED`, `PIN_WRONG`, `PIN_NOT_SET` or `LOCKED_OUT`; nothing is counted and no
    PIN line is journaled (logic: `hub_api_lan_pin_check()`). `GET /api/v1/profiles/<name>` opens
    too: anyone on the Wi-Fi can read a profile file, and a profile may hold a broadcast code.
  - The hub loads no PIN: `CONFIG_HUB_CTL_PIN` and `control.ini`'s `pin` are not used (the boot log
    says so), `info.pin_set` is false, `info.needs_pin` is false over the LAN, and `info.lan_open` is
    true (on every transport: it describes the hub, not the connection).
- **What still limits the damage** (ADR-0013), all unchanged: the [guards](#guards) and show mode
  (settings locked on air, changes that restart broadcasts need a confirmation, leaving show mode from
  the LAN waits for a tap on the hub: [Hub confirmation](#hub-confirmation)); `X-Hub-Client` on every
  POST (a web page from elsewhere still cannot send changes); the web server's rate limit; and the
  [journal](#journal): every change over the LAN, accepted or refused, is one line with
  `lan <address> <client>`, the smartphone's address on the Wi-Fi. The laptop cable keeps working.
- A transport needs no switch of its own: it asks `hub_ctl_check_pin()` as before, and a check with
  no PIN given (for `info.needs_pin`) has no side effect in either mode (as p4-web's hub_web asks).

## Venue details

ADR-0012: the kit has three venue settings, read by the hub once at start from `/sdcard/control.ini`
section `[venue]` (sdstore's contract, [storage.md](storage.md) "control.ini: the venue details"), each
with a default used when it is not set. The hub announces them with its streams (p4-mcast), the seat
cards print them (seatcard), and the control API reports them in `info.venue` (added 2026-09-29), so
a front end shows the operator what the audience is told:

```json
"venue": {
  "wifi_name": "Cinema Wi-Fi", "name": "EcoFrames", "url": "http://ecoframes.gr",
  "source": {"wifi_name": "default", "name": "control.ini", "url": "invalid"},
  "line": {"wifi_name": 0, "name": 16, "url": 18}
}
```

| Field | Meaning | Default | Limit |
|---|---|---|---|
| `wifi_name` | the audience Wi-Fi's name (SSID): the seat cards and the listener app's help texts | `Cinema Wi-Fi` | 1 to 32 bytes |
| `name` | the venue name the listener app shows | `EcoFrames` | 1 to 64 bytes |
| `url` | the venue's web page, the app's "Venue website" button: `http://` or `https://` | `http://ecoframes.gr` | 1 to 128 bytes |
| `source.<field>` | where the value came from: `default` (not set: no card, no `control.ini`, no `[venue]`, no key, or an empty value), `control.ini` (the file's value), `invalid` (the file's value was refused, the key was set twice, or the file is over 4 KB: the default is used) | | |
| `line.<field>` | the `control.ini` line of a `control.ini` or `invalid` value; 0 for `default`, and for `invalid` when the whole file was refused | | |

- **Always usable:** each value is the file's or, where the file sets no valid value, the default;
  never empty, cut or repaired. The values follow storage.md's rules (the same as net_proto's
  `np_venue_ok()`), so they are exactly what the streams announce.
- **UTF-8, limits in bytes** (a Greek letter takes 2). The JSON carries them as UTF-8 text, escaping
  only `"` and `\` (the rules allow no control characters); clients must not assume ASCII.
- **Read-only, fixed per boot:** the hub never writes these three keys and no action changes them. The
  operator edits the file on a PC and restarts the hub. (Since 2026-10-26 `info.venue` also carries the
  hub's address keys, the only lines of `control.ini` the hub writes, with `hub_address`, from its next start:
  [The hub's address and restart](#the-setting-infovenue).) A front end may show them ("Audience Wi-Fi:
  Cinema Wi-Fi") and warn on `invalid` ("control.ini line 18: the web page was refused; the default
  is used").
- **Not secret:** anyone on the open audience Wi-Fi hears them in the stream announcements; reading
  `info` needs no PIN. The PIN is never among them.
- On the hub: `hub_ctl_get_venue()` (sdstore's `hub_storage_get_venue()`); the keys in this order are
  `hub_api_venue_key()`, the source names `hub_api_venue_source_name()` ([C API](#c-api)).

## Smartphones listening (ADR-0014)

Added 2026-09-30. With **direct copies** on, the hub sends every smartphone that asks its own copy of the
version it chose (p4-mcast, [multicast.md](multicast.md) "Direct copies to each smartphone"); such a smartphone
keeps playing with its screen locked (seen on the kit, 2026-09-30). Each copy is one smartphone, so the
hub can count its listeners, and the control API reports them: **the setting** in `info.direct`,
**the smartphones now** in `status.direct`.

**What the count is, and is not.** It counts smartphones that get a direct copy. A smartphone that plays the
shared (multicast) stream is not counted: an older app, a smartphone the hub refused, or every smartphone
while direct copies are off; the hub cannot see those. The Auracast listeners are never counted.

### The setting: `info.direct`

The kit setting of `/sdcard/control.ini`, section `[direct]` (sdstore's contract,
[storage.md](storage.md) "control.ini: direct copies"), as the hub read it at start, at the end of
`info`:

```json
"direct": {
  "on": true, "max_copies": 100, "frames": 1,
  "source": {"on": "control.ini", "max_copies": "default", "frames": "invalid"},
  "line": {"on": 21, "max_copies": 0, "frames": 23}
}
```

| Field | Meaning | When `control.ini` does not set it |
|---|---|---|
| `on` | the hub sends direct copies | the build's default: off in every show build (`CONFIG_HUB_MCAST_DIRECT`; on only in the bench build `mcastdirect`) |
| `max_copies` | the cap: the most copies at once, 1 to 500; a smartphone beyond it is refused and plays the shared stream | the build's cap (`CONFIG_HUB_MCAST_DIRECT_MAX_COPIES`, 250 since the bench's load re-run of 2026-09-30; 100 before) |
| `frames` | 20 ms sound frames per packet at most, 1 to 3 | the build's default (`CONFIG_HUB_MCAST_DIRECT_FRAMES`, 1) |
| `source.<key>` | `control.ini` (the file's value), `default` (not set: the build's default), `invalid` (the file's value was refused, the key was set twice, or the file is over 4 KB: the build's default is used) | |
| `line.<key>` | the `control.ini` line of a `control.ini` or `invalid` value; 0 for `default`, and for `invalid` when the whole file was refused | |

- **Always the value in use:** `on`, `max_copies` and `frames` are what the hub works with (the
  file's value or, where the file sets none that is valid, the build's default), never 0 for "not
  set". The three source names and the line rule are those of [`info.venue`](#venue-details).
- **Read-only, fixed per boot:** no action changes it, and the hub never writes `control.ini`. The
  operator edits the file on a PC and restarts the hub. A front end may show it ("Smartphone copies: on,
  up to 100") and warn on `invalid` ("control.ini line 23: frames was refused; the build's default
  is used").
- **The setting is not the state.** `info.direct.on` says what the kit is set to; `status.direct.on`
  says whether copies are being sent now. They differ while the smartphone streams do not run (no
  `[multicast]` in the profile, the first seconds after start), and in a hub whose start sequence
  does not pass the setting on yet (hub_app, p4-core: until then the build's default runs whatever
  `control.ini` says).
- Not secret: no PIN needed, as all of `info`.

### The smartphones now: `status.direct`

At the end of `status` (and of every `events` message), from the smartphone streams' counters
(`net_mcast_get_stats()`, p4-mcast):

```json
"direct": {
  "on": true, "port": 5000, "copies": 37, "peak": 52, "cap": 100, "full": false,
  "per_broadcast": [14, 18, 5, 0],
  "accepted": 61, "refused": 3, "refused_full": 0, "expired": 4, "send_errors": 0
}
```

| Field | Meaning |
|---|---|
| `on` | direct copies are being offered now (the smartphone streams run and the setting is on) |
| `port` | the hub's UDP port for them (the streams announce it as `a=x-direct`); 0 while off |
| `copies` | **smartphones listening now** with a direct copy |
| `peak` | the most at once since direct copies were turned on |
| `cap` | the most the hub gives at once (`info.direct.max_copies`); 0 until direct copies were on once |
| `full` | `on` and `copies` has reached `cap`: further smartphones are refused and play the shared stream, which stops on many smartphones when the screen locks. Show it as a warning |
| `per_broadcast` | always 4 numbers, in profile order (`broadcasts[]`): the smartphones listening to each broadcast, i.e. **per language** (`broadcasts[i].lang`, `.name`); 0 for a disabled broadcast. Their sum is `copies` (with `per_phone_stream`, when there are smartphone-only streams) |
| `per_phone_stream` | (added 2026-10-05) 4 numbers, the smartphones listening to each smartphone-only stream (`phone_streams[]`), after `send_errors`; written only with `status.phone_streams` ([Smartphone-only streams](#smartphone-only-streams-adr-0019)); 0 for one not enabled. `per_broadcast` and `per_phone_stream` add up to `copies` |
| `accepted` | copies started since start (a smartphone that leaves and comes back counts again) |
| `refused` | requests the hub refused since start, for any reason (full, a smartphone that is not on the hub's network, a stream the hub does not send, an app version the hub does not know, off) |
| `refused_full` | of those, because the cap was reached: the number that tells the operator to raise `max_copies` |
| `expired` | copies that ended without a goodbye (the smartphone left the Wi-Fi or the app was closed by the smartphone): normal when people leave; many at once points to the Wi-Fi |
| `send_errors` | copy packets the hub's network stack did not take (dropped, never retried); 0 in a healthy hall |

- While direct copies are off, `on` and `full` are false and `port`, `copies` and every
  `per_broadcast` entry are 0; a hub that never had them on reports all numbers 0.
- `copies <= peak`; while `on`, `copies <= cap`; `refused_full <= refused`. The counters never go
  down within a boot and wrap at 2^32.
- **What an operator needs first:** `copies` and `per_broadcast` ("37 smartphones: INT 14, EL 18, AD 5"),
  then `full` as a warning, then `peak` of `cap` after the screening (was the cap enough?) and
  `refused_full`.
- The hub writes the one-line summary as `hub_api_direct_text()` for front ends that want the same
  words: `Phones listening: 37 (most 52, room for 100).`, `Smartphones listening: 100 of 100: full; more
  smartphones play the shared stream.`, `Smartphone copies are off.`
- On the hub: `hub_ctl_get_direct()` (`hub_api_direct_t`) and `hub_ctl_get_direct_setting()`
  (`hub_api_direct_setting_t`) ([C API](#c-api)).

## The microSD card: `status.microsd`

Added 2026-09-30, at the end of `status`, after `direct`:

```json
"microsd": {"mounted": true, "read_only": false}
```

| Field | Meaning |
|---|---|
| `mounted` | a card is mounted (`hub_storage_ready()`). False: no card, or one the hub cannot read (it reads FAT32 only, storage.md "The card: FAT32 only"): the built-in profile runs, there is no profile library, black-box log or journal, and the actions that need the card answer `NO_CARD` |
| `read_only` | the card is mounted, but **it failed a write this boot** (a faulty card, storage.md "A card that cannot be written"): the hub writes nothing more to it until the next start. No black-box log, no journal file (the journal stays in the hub's log), and `profile_save`, `profile_delete` and `profile_apply` answer `NO_CARD` (once their other checks passed) with the message `The microSD card cannot be written (faulty card?): nothing is saved on it; replace the card.` Reading still works (`GET /profiles`, `reload_profile`). Show it as a warning: such a card belongs in the bin |

`read_only` is never true while `mounted` is false. It goes from false to true at most once per boot
(the card can fail during a show) and never back.

## Presentation time (ADR-0015)

Added 2026-10-01. ADR-0015: one **presentation time T**
for every listener, the moment everything the audience hears is played (smartphones, Auracast, the kit's
local output), counted from the sound leaving the laptop (the hub's USB input). It is the show
profile's `[show] presentation_ms` ([show-profile.md](show-profile.md) "Presentation time"): 0 = off
(every path plays as before ADR-0015), else 100..2000 ms. The control API reports it in two places:

- **`status.profile.presentation_ms`**: the live profile's T, as the file says (0 = off), at the end of
  the profile object. **The laptop's players read T here**: the show runner (media) and the Show
  Player (part player, ADR-0017) show the picture about T later than they send the sound (ADR-0015
  point 4). Read it before each screening: a profile apply can change it (below).
- **`status.presentation`**: what the hub applies now, at the end of `status`, after `microsd`:

  ```json
  "presentation": {"presentation_ms": 500, "announced_ms": 468}
  ```

  | Field | Meaning |
  |---|---|
  | `presentation_ms` | the T the hub holds its paths to now; 0 = off (no delay line, no announcement). Normally the live profile's T; it differs while the hub could not apply it (the P4 had no memory for the delay line: T stays off, a warning in the log) or, on a hub whose control task does not hand T over on a reload yet, until the next start |
  | `announced_ms` | the P the smartphone streams announce in their SDP (`a=x-presentation:P`, [multicast.md](multicast.md) "Presentation time"): T minus the hub's send offset (T 500 announces 468 with the build's defaults); 0 = not announced: T is off, or the smartphone streams have not started |

  Since 2026-10-24 each path's figures follow at the end of this object (`auracast`, `local`, `changing`:
  [The Auracast path's latency](#the-auracast-paths-latency-auracast_latency)): its own latency and where it
  comes from, the delay the hub adds and how late a path slower than T plays.
- **A change of T** (a `reload_profile` or `profile_apply` whose profile has another
  `presentation_ms`) has the impact **`sync`** ([Profiles](#profiles)): on air it needs a
  confirmation (`confirm_text` `Applying moves the presentation time: every listener's sound jumps,
  and the sound is off the picture until the show runner starts again.`), in show mode it is refused
  (`SHOW_MODE`, as every reload). The hub applies it at once: the Auracast feed and the local output
  jump by the difference and every smartphone re-times (a jump or a short gap); the laptop's players follow
  only when they start again (they read `status.profile.presentation_ms` at start). Set T between
  screenings.
- A profile with T set must have `extra_delay_ms = 0` (show-profile.md); such a file is refused with
  `INVALID` and the parser's message, like any other bad profile.
- On the hub: `hub_ctl_get_presentation()` (a `hub_api_presentation_t`) ([C API](#c-api)).

## Now playing (ADR-0017)

Added 2026-10-02 (the kit's screen and the admin app show the film's name, the timecode and the
remaining
time). The Show Player (ADR-0017, part player) **reports what it
plays** to the hub with the action `now_playing`; the hub keeps the last report in RAM and shows it in
`status.now_playing`, so the touchscreen, the operator web app, the admin smartphone app and the laptop
cable all show the same film, timecode, remaining time and next item. The hub only shows it: nothing
in a report changes the sound, the broadcasts or a setting.

### The report: `POST /api/v1/action/now_playing`

The player sends it **about once a second while a film plays, and at once on every change** (another
item, a state change, a jump, an alarm), also while nothing plays (stopped, holding picture, armed:
once a second keeps the report fresh). Form fields as every action; every field but `state` may be
left out (its default then applies). **Fields the hub does not know are ignored**, so a newer player
may send more to an older hub.

| Field | Value | Default |
|---|---|---|
| `state` | **required**: `playing`, `paused`, `stopped` (stopped to black: no film), `holding` (the holding picture), `blackout` (BLACKOUT over a film), `armed` (a film loaded on its first frame for a timed start: `countdown_ms`), or `off` (the player closes: the hub clears the report and `status.now_playing` is gone) | |
| `running` | `1`: under `blackout` the film plays on (BLACKOUT with the sound on), so its position moves; ignored in the other states (`playing` always moves, the others never) | `0` |
| `show` | the show's title (the show file's `title`) | empty |
| `item_id` | the item's `id` in the show file: `[A-Za-z0-9_-]{1,40}`; empty = no item (stopped, holding with nothing cued) | empty |
| `title` | the item's title (the film's file name when the show file has none) | empty |
| `item`, `items` | the item's number 1..`items` in the playlist (0 = none) and the playlist's count 0..999 | `0`, `0` |
| `position_ms` | where the film is (its media time), 0..86400000 | `0` |
| `duration_ms` | the film's length, 0..86400000; 0 = unknown | `0` |
| `out_ms` | the item's out point, 0..86400000; 0 = none (the film plays to its end). The remaining time counts to it | `0` |
| `fps` | the film's frame rate for HH:MM:SS:FF, a decimal with up to 3 decimals, 1..300 (`25`, `23.976`, `29.97`); 0 = unknown | `0` |
| `countdown_ms` | `armed`: ms until the timed start, -86400000..86400000; negative = the start is late (the operator's GO is due; ADR-0017: a missed start is shown, never skipped). Ignored in the other states | `0` |
| `next_title` | the next item's title; empty = no next item | empty |
| `next_at` | the next item's timed start on the player's clock, `HH:MM` or `HH:MM:SS` (24 h); empty = it starts after this one | empty |
| `alarm` | the player's current alarm (the newest), as the operator screen shows it; empty = none | empty |
| `clock` | the player's own clock when it sent the report, local time: `YYYY-MM-DDTHH:MM:SS` with optional `.fff` (`2026-10-03T21:00:05.250`) | empty |

- **Texts are UTF-8** (Greek titles), each with a **byte limit**: `show` 64 bytes, `title`,
  `next_title` and `alarm` 128 bytes (64 Greek letters). A longer text is **cut** to the limit
  **without splitting a character**, as the profile's names (show-profile.md), and taken; a festival
  title is never refused for its length. Control characters (tab, new line) become spaces. Text that is
  not valid UTF-8 is refused.
- A field outside its rule is `BAD_ARG` with `field` and the rule as `message` (e.g. `state: playing,
  paused, stopped, holding, blackout, armed or off`, `position_ms: 0..86400000`, `item: 0..items`,
  `item_id: 1..40 of A-Z a-z 0-9 _ -`, `title: UTF-8 text`, `next_at: HH:MM or HH:MM:SS`,
  `clock: YYYY-MM-DDTHH:MM:SS[.fff]`). The report is then not taken; the last one stays.
- The answer is `{"ok": true}`. A hub that does not take reports answers `NOT_FOUND` (a firmware
  older than this addition) or `NOT_SUPPORTED` (a transport that does not pass the report yet): the
  player then tries again about once a minute, not once a second.
- **At most 2 reports a second from one sender** (on average; bursts of 4 pass, so a quick pause and
  play right after the second's report is taken). Beyond that the hub answers `BUSY` (503) with the
  message `Now playing: at most 2 reports a second from one sender.` and `retry_after_ms`. A sender is
  who asks ([Journal](#journal): `lan <address> <client>`, `cable hubctl`). The player **does not
  repeat** a refused report: its next report replaces it. The web server's own
  [rate limit](#rate-limit) (50 requests a second for all clients) comes first, as for every request.

### Who may send

**Decision (p4-ctl, 2026-10-02): every remote front end may send it, under the same rule as every
other action: `X-Hub-Client` on every POST; on the LAN without a PIN when the control is open to the
LAN (`info.lan_open`, the show builds: ADR-0013), else with
the PIN (`X-Hub-Pin`); the laptop cable without one.** Why:
- The Show Player reaches the hub over the LAN or through `hubctl serve` on the laptop (ADR-0017
  point 7), as op-app does. One rule for every POST keeps the transports unchanged: they check the PIN
  before `hub_ctl_do()` as they do now, and a hub built with the LAN closed asks the player for its
  PIN like any other client.
- A report changes only what screens show, never the sound or a setting, so on the open LAN it adds
  nothing to what ADR-0013 accepted (anyone on the Wi-Fi may already STOP the broadcasts there). The
  worst a stranger can do is show a wrong title; the **origin is shown** with every report and the
  [journal](#journal) records who sent each start, end and state change, so a false report is seen and
  traced.
- **The newest sender wins**: each report replaces the last one, whoever sent it (a player restarted
  on another laptop takes over at once). When a second sender reported in the last 5 s,
  `other_origin` names it, so screens can warn "two players report".
- **Allowed in SETUP, ON AIR and SHOW**: show mode locks the sound and the settings, not this report
  ([Guards](#guards)). The touchscreen never sends it.

### `status.now_playing`

At the end of `status` (and of every `events` message), after `presentation`. **Absent while no report
is held**: none since the start, or after `state=off` (an older hub never writes it). Clients treat an
absent field and `null` alike. Else:

```json
"now_playing": {
  "origin": "lan 192.168.50.20 show-player/0.9", "other_origin": null,
  "age_ms": 420, "stale": false,
  "show": "EcoFrames 2026, day 1, main hall",
  "item": {"id": "opening", "title": "Ο δρόμος του νερού", "number": 1, "count": 5},
  "state": "playing", "running": true,
  "position_ms": 125420, "duration_ms": 5520000, "out_ms": 0, "remaining_ms": 5394580,
  "fps": 25, "countdown_ms": 0,
  "next": {"title": "Salt", "at": "21:00"},
  "alarm": null,
  "clock": "2026-10-03T20:02:05.250",
  "reports": 1234
}
```

| Field | Meaning |
|---|---|
| `origin` | who sent the last report, as the journal names it: `lan 192.168.50.20 show-player/0.9`, `cable hubctl` |
| `other_origin` | another sender that reported in the last 5 s, or `null` (normally `null`: a warning when not) |
| `age_ms` | ms since the hub took the last report, on the hub's clock |
| `stale` | `age_ms` is above **5000**: the player is not reporting (closed without `off`, crashed, the network). The screens then say so ("The player is not reporting (12 s)") instead of counting on; the last report stays until the next one |
| `show` | as reported (`""` = none) |
| `item` | `{"id", "title", "number", "count"}` as reported, or `null` without `item_id` |
| `state` | as reported: `playing`, `paused`, `stopped`, `holding`, `blackout`, `armed` |
| `running` | the position moves: `playing`, or `blackout` with `running=1` |
| `position_ms` | **the hub moves it on by its own clock between reports** while `running`: the reported position plus `age_ms`, at most 5000 ms past the report (it stops when the report goes stale) and never past the end (`out_ms`, else `duration_ms`). So screens that poll or read the event stream count smoothly; each report sets it right again |
| `duration_ms`, `out_ms` | as reported (0 = unknown, none) |
| `remaining_ms` | until the end: `out_ms` when set, else `duration_ms`, minus `position_ms` (never below 0); `null` when the end is unknown or there is no item. **Real time**, not timecode frames |
| `fps` | as reported, a number with up to 3 decimals; 0 = unknown |
| `countdown_ms` | `armed`: as reported, counted down by the hub's clock as `position_ms` counts up (at most 5000 ms past the report), negative once the start is late; 0 in the other states |
| `next` | `{"title", "at"}`, `at` = `"HH:MM"` / `"HH:MM:SS"` or `null` (after this one); `null` without `next_title` |
| `alarm` | the player's alarm or `null` |
| `clock` | the player's clock as sent (`""` = not sent): its clock now is `clock` + `age_ms` |
| `reports` | reports taken since the start (all senders) |

**How to show it** (the touchscreen, op-app, the admin app, hubctl):
- Absent (or `null`): show nothing about a film (no player reports).
- `stale`: the last film and state greyed, with "The player is not reporting (`age_ms` s)".
- Else the film's name (`item.title`, with `show` where there is room), a big **remaining time**
  (`remaining_ms` as H:MM:SS), the elapsed time or the **timecode** HH:MM:SS:FF from `position_ms` and
  `fps` (non-drop, the player's counting: frame = floor(position × rate + 0.001), labelled with the
  nominal rate, 24 for 23.976, 30 for 29.97; `hub_api_np_timecode()` in C; without `fps`, HH:MM:SS),
  a progress bar (`position_ms` of the end), the state (`BLACKOUT` and `armed` with its countdown
  stand out, a negative countdown as "late"), the next film and its start (`next.at`, else "after
  this one"), and `alarm` as a warning.

### Events, RAM and the journal

- **The event stream** (`GET /api/v1/events`) sends `event: now_playing` with `status.now_playing`
  as `data` (`null` after `off`) **when the item, the state, `running`, the alarm, the next item, the
  show, the origin or `stale` changes**, never for a report that only moves the position or the clock. The
  status events (every 200 ms) carry `now_playing` as always; a report that changes nothing of that
  list does not send an extra status event. Clients that do not know the event name ignore it
  (EventSource dispatches named events only to their listeners).
- **RAM only**: the hub never writes the reports to flash or to the card (no flash writes on air);
  after a restart `status.now_playing` is absent until the next report.
- **The journal** gets an **as-run record**: item starts, ends and state changes, never the
  once-a-second reports (and no line for a refused report). Who sent it, the item as
  `<number>/<count> <id>`, the position as `H:MM:SS`:

  ```
  1203500 now_playing lan 192.168.50.20 show-player/0.9: start 1/5 opening "Ο δρόμος του νερού" at 0:00:00
  1490100 now_playing lan 192.168.50.20 show-player/0.9: paused 1/5 opening at 0:04:46
  1495300 now_playing lan 192.168.50.20 show-player/0.9: playing 1/5 opening at 0:04:46
  6720000 now_playing lan 192.168.50.20 show-player/0.9: end 1/5 opening at 1:32:00
  6720000 now_playing lan 192.168.50.20 show-player/0.9: holding
  7180000 now_playing lan 192.168.50.20 show-player/0.9: armed 2/5 salt
  7300400 now_playing lan 192.168.50.20 show-player/0.9: not reporting (no report for 5 s)
  ```

  - `start`: an item begins to play (`playing`, or `blackout` with `running`) and no item started
    since the last `end`; the title is cut to 60 bytes in the journal.
  - `end`: the item that started is left: another item, or `stopped`, `holding` or `off`; at the last
    position the hub knew.
  - `<state>`: every other change of `state` or `running` (`blackout`, `paused`, `playing` again,
    `armed`, `stopped`, `holding`, `off`).
  - `not reporting (no report for 5 s)` when the report goes stale; the first report after it is
    `reporting again: <state> ...` (also when nothing else changed).
  - A sender other than the last one: each of its lines names it, as always; its first report also
    writes a `<state> ...` line when nothing else changed, unless the two senders alternate (another
    sender reported in the last 5 s: `other_origin` shows that, and neither the journal nor the event
    stream fills up with it).

  Words from outside follow the journal's rules ([Journal](#journal)): the client and the id are cut
  to 40 bytes with spaces as `_`; the title keeps its spaces inside the quotes, is cut to 60 bytes on
  a character boundary, and a `"` in it becomes `'`.

### The film title on smartphones

Added 2026-10-02 (a request: the film's name on the audience's smartphones). The hub hands the
film of the last report to the smartphone streams' announcements (p4-mcast's `net_mcast_set_title()`,
[multicast.md "Film title"](multicast.md#film-title): every SDP carries `a=x-title`, the listener app
shows it on its playing screen, its notification and the lock screen). Nothing in the HTTP API
changes: the smartphones read the title from the announcements, never from this API.

**Decisions (p4-ctl, 2026-10-02; open to change by an addition):**

| The last report | The smartphones show | Why |
|---|---|---|
| `playing`, `paused` (also held at its end), `blackout` (with or without `running`) with an item | the item's `title` | the audience is in that film: a pause or a BLACKOUT does not change which film they hear, so the name stays (no flicker in the middle of a film) |
| `armed` with an item | the armed item's `title` | the film about to start: people who join during the countdown see they are in the right screening |
| `stopped`, `holding` (the holding picture between films), or any state without an item (`item_id` empty) or with an empty `title` | **nothing, at once** | the player says no film plays: an old film's name on the holding picture would tell people arriving for the next screening that they hear the wrong film. The next film's name comes with `armed` or `playing` |
| `off` (the player closed), or none since the hub started | **nothing, at once** | the player said it stopped; after a hub restart the title is RAM only and comes back with the next report |
| no report for a while (`stale`) | **the last title, for 60 s after the last report** (`HUB_API_NP_TITLE_KEEP_MS`), then nothing | the sound comes over USB from the same laptop, so a report that does not arrive (the Wi-Fi, a busy laptop, `hubctl serve` restarted) does not mean the film stopped: the smartphones keep the name through a short gap while the touchscreen already greys it (5 s). A player that crashed is silent anyway; after a minute the hub stops naming a film it no longer hears about. A report that comes back sets the title again at once |

- **The title** is the report's `title` as the hub took it: UTF-8, at most **128 bytes**, cut on a
  character boundary without an ellipsis, control characters as spaces (the rules of
  [The report](#the-report-post-apiv1actionnow_playing)): exactly what `status.now_playing.item.title`
  and the touchscreen show. That is below net_mcast's 160 bytes, so it is never cut again; net_mcast's
  own cleaning (`np_title_clean()`) leaves such a text as it is.
- **Only hub_ctl's control task** hands it over (twice a second, the task that already notices
  staleness; never the audio task, never a transport's task): it reads the last report under hub_ctl's
  lock, works out the title with `hub_api_np_phone_title()` and calls `net_mcast_set_title()` after the
  lock **only when the title differs from the last one handed over** (`hub_api_np_title_follow()`). So a
  report every second calls it once per film, the same title from another item or another sender calls
  it not at all, and a smartphone sees a new title within about half a second plus net_mcast's next
  announcement (about 2 s in all, multicast.md). No rate limit of its own: at most two changes a second
  (the task's period), and a title changes once per film; two players that alternate (`other_origin`)
  can make it change at that pace, which the operator already sees as a warning.
- **RAM only**, as the report: no flash writes; after a hub restart the smartphones show no title until the
  player's next report with a film.
- A hub whose smartphone streams do not run (`CONFIG_HUB_MULTICAST` off, or net_mcast did not start) still
  calls it, as it hands over T: net_mcast only keeps the title then, and nothing is announced.
- C (`hub_api`, host-tested with a fake `net_mcast_set_title()`): `HUB_API_NP_TITLE_KEEP_MS` (60000),
  `hub_api_np_phone_title(np, now_ms)` (the table above: the title, or `""`), `hub_api_np_title_t`
  (the title last handed over, `""` at the start = net_mcast's own default) and
  `hub_api_np_title_follow(t, np, now_ms)` (true when the title changed: hand `t->title` over now).

### On the hub (C)

The pure logic is `hub_api` (host-tested): `hub_api_np_parse()` checks the fields through the
transport's own field lookup and fills a `hub_api_np_report_t` (the cut, the defaults, the rules);
`hub_api_np_t` keeps the last report, the senders' rates, the started item and a change counter;
`hub_api_np_report()` takes a report (or `BUSY`) and writes the journal lines; `hub_api_np_tick()`
notices staleness; `hub_api_np_view()` is `status.now_playing` at a given time;
`hub_api_np_timecode()` writes HH:MM:SS:FF. `hub_ctl` holds one `hub_api_np_t` under its lock:
`hub_ctl_do()` with `HUB_API_CMD_NOW_PLAYING` (`rq->np` = the parsed report; a transport that does
not pass one gets `NOT_SUPPORTED`), `hub_ctl_get_now_playing()` for the status, and its control task
calls the tick twice a second. `hub_ctl_result_t.now_playing_changed` tells the transport to send the
`now_playing` event and a status event at once; `hub_api_np_view_t.changes` counts every such change
(also staleness, which no request causes), for the event task to compare.

## Smartphone-only streams (ADR-0019)

Added 2026-10-05 (`contract/hub-control-api-phone-streams`, ADR-0019 wave B, U17). The show profile
may hold up to four **smartphone-only streams** next to the four broadcasts (`[phone.1]` … `[phone.4]`,
[show-profile.md](show-profile.md) "Smartphone-only streams"): versions the hub encodes and announces for
smartphones (multicast with SAP, and direct copies) but that no S31 sends. The control API shows them, and
changes them only through a profile, as everything else in the profile.

**When the fields are there.** Every field below is written **only while the live profile has a
smartphone-only stream in use** (`show_profile_phone_in_use()`: enabled, or with a name, a language or a
program info), and then for all four. Absent means "no smartphone-only streams": a profile without
`[phone.N]` sections, and a hub or a transport older than this addition (it never writes them, even
when its profile has `[phone.N]` sections: that is how a client tells such a firmware apart after it
applied one). So a hub without smartphone-only streams answers exactly as before, byte for byte.

| Where | Field | Added |
|---|---|---|
| `status` | `phone_streams`: 4 objects, right after `broadcasts` | 2026-10-05 |
| `status.profile` | `phone_streams`: 4 objects with the `[phone.N]` keys, right after `broadcasts`; `multicast.phone_groups`: 4 groups (`group.p1..p4`) at the end of `multicast` | 2026-10-05 |
| `status.multicast` | `phone_streams`: 4 counters `{enabled, packets, errors}` at the end, as `streams` for the broadcasts | 2026-10-05 |
| `status.direct` | `per_phone_stream`: 4 numbers at the end, as `per_broadcast` | 2026-10-05 |
| the answer of `reload_profile` / `profile_apply` (also `CONFIRM_REQUIRED`) | `phone_changes`: the smartphone-only streams (1..4) that change, after `restarts`; only when there are some | 2026-10-05 |

Placing the two `phone_streams` arrays right after the `broadcasts` arrays they extend (rather than
at the end of their objects) is decided here (2026-10-05, [Change rules](#change-rules)): clients find
fields by name; `profile.presentation_ms` stays the last field of the profile object.

### `status.phone_streams`

```json
"phone_streams": [
  {
    "index": 1, "stream": 5, "enabled": true, "name": "Cinema CLEAR", "lang": "ell",
    "program_info": "Καθαροί διάλογοι", "usb_channel": 4, "mix": false, "mix_with": 0,
    "group": "239.255.10.5:5012", "air": "on_air", "copies": 12
  }
]
```

| Field | Meaning |
|---|---|
| `index` | 1..4, the N of `[phone.N]` (always 4 entries, in that order) |
| `stream` | the hub's stream number, 5..8 (`4 + index`): the smartphones' list order, the multicast plan |
| `enabled`, `name`, `lang`, `program_info`, `usb_channel`, `mix`, `mix_with` | the live profile's `[phone.N]` keys ([show-profile.md](show-profile.md)); `mix_with` means something only when `mix` is true; a stream not in use has `enabled` false and empty texts (its blank route, USB 5..8) |
| `group` | its multicast group `a.b.c.d:port` (`group.pN`; the default `239.255.10.5:5012` … `239.255.10.8:5018` when the profile has none) |
| `air` | `off` (not enabled), `waiting` (enabled, but not sent to the smartphones now: the smartphone streams do not run (no `[multicast] enabled`, the first seconds after start, no Ethernet), the stream waits for the next start (a group or the stream itself new since the smartphone streams started: p4-mcast applies those at the next start), or this firmware does not send smartphone-only streams yet), `on_air` (encoded and announced: smartphones can play it) |
| `copies` | the smartphones playing it with a direct copy now (`direct.per_phone_stream[index - 1]`; 0 while direct copies are off) |

- **Levels:** a smartphone-only stream has no meters of its own; its sound is `usb.inputs[]` of its route
  (one channel, or the two of a mix).
- **No live routes, no local listening:** `route`, `route_reset`, the routing check and `monitor
  broadcast=` are the broadcasts' (1..4) only. A smartphone-only stream's route changes with a profile
  (Applies `audio`, a 20 ms crossfade); `monitor channel=` plays its USB channel.
- **Not on the S31s:** a smartphone-only stream never needs a board; it plays on a kit without S31s
  (`transmitters[]` offline) as soon as its `air` is `on_air`.

### In the profile object

`status.profile.phone_streams`: 4 objects `{"enabled", "name", "lang", "program_info", "usb_channel",
"mix", "mix_with"}` (the keys of `[phone.N]`, op-app's field names as for the broadcasts), and
`status.profile.multicast.phone_groups`: `["239.255.10.5:5012", ...]` (`group.p1..p4`). A client that
writes a profile from this object (the operator app, the Show Player) writes a `[phone.N]` section
only for a stream in use, with its `group.pN` and, in `[routes.<n>ch]`, its `usb_channel.pN` /
`mix_with.pN` (`show_profile_serialize()`'s rule, show-profile.md "Smartphone-only streams": then the file
is byte for byte the hub's). A profile built from scratch starts from the blank profile
(`show_profile_blank()`: smartphone streams off, routes USB 5..8 mono, the default groups); an all-zero
group means the default `group.pN`. The other card's routes are not in the status (as for the
broadcasts): `GET /api/v1/profiles/<name>` returns the file as written.

**The profile goes in as INI, as before:** `profile_save` takes the file's text (`text=`), and the hub
checks it with its own parser (the rules and messages of show-profile.md "Smartphone-only streams", e.g.
`broadcast.4 and phone.1 both use USB channel 3`, `phone.1 and phone.3 have the same name`, `INVALID`
with `line` 0). There is no JSON-in path: the hub never parses JSON.

### Applying: impact `phone`

A change of `enabled`, `name`, `lang` or `program_info` of a smartphone-only stream (enabled before or after)
is the impact `phone` (show-profile.md Applies `phone`):

- **What happens:** only that stream is re-announced (a new SDP version over SAP; smartphones playing it play
  on and show the new text, the smartphones' lists update) or, for `enabled`, started or stopped (smartphones
  playing a stopped stream lose it). No S31 push (`apply: null`), no broadcast restarts, no other
  stream is touched. A smartphone-only stream's `usb_channel` / `mix_with` is `audio`; its `group.pN` is
  `mcast`; its other-card route is `card`. Keys of a stream disabled before and after are not compared.
- **The guard:** as every profile change that is heard: **confirm on air** (`CONFIRM_REQUIRED` with
  `impact` `["phone"]`, `restarts` `[]`, `phone_changes` e.g. `[1, 3]`), allowed in SETUP; in show mode
  only a change of names, languages and program info between films
  ([Names between films](#names-between-films-in-show-mode-u16)), confirmed as on air. The question names the streams:
  `Applying updates Cinema CLEAR and Cinema FR on the smartphones: no Auracast broadcast restarts; smartphones
  playing a stream that is switched off lose it.` (`hub_api_phone_confirm_text()`; a stream without a
  name is "smartphone stream N"). The first that applies of the texts in [Profiles](#profiles) is shown, so a
  change that also restarts broadcasts asks about the restarts.
- **Between films (U16):** the Show Player applies a film's names as one profile: broadcasts that are
  renamed restart (`bcast`), smartphone-only streams that are renamed are only re-announced (`phone`). It
  answers the on-air question itself when nothing plays (its own rule: for `bcast` since 0.24.0, and
  for `phone` the same way once it writes `[phone.N]`). In show mode the hub takes the same save and
  apply between films only ([Names between films](#names-between-films-in-show-mode-u16): names only,
  no film playing or starting within 10 s, the USB input silent for 2 s); during a film it refuses
  with `rule` `film` or `sound`, and the player must not try then.
- **Since 2026-10-06** (`p4-ctl/plan-live`) `hub_ctl_get_phone_streams()` reports net_mcast's state
  and counters (`air` from `hub_api_phone_air()`: on air while sent and not paused, `waiting` while the
  smartphone streams do not run, the link is down, the stream is paused or its start failed), and hub_ctl
  hands every profile it takes to `net_mcast_apply_profile()`: a new name, or a smartphone-only stream
  switched on or off, reaches the smartphones at once (a group, or multicast on or off, at the next restart).
  Before that branch: every enabled stream `waiting`, and the smartphones followed a change at the next
  start.

## Film audio plan and laptop-encoded streams (ADR-0023, ADR-0025)

Added 2026-10-06 (`contract/control-api-plan`). Two accepted decisions meet here:
ADR-0023 (plan B: the show laptop may send
already-encoded Opus frames of the smartphone streams; the hub encodes the first K streams itself and
takes the rest from the laptop, [multicast.md](multicast.md) "Laptop-encoded streams") and
ADR-0025 (one film audio plan from the Show
Player between films: the hub sends only the plan's streams, and the Opus quality follows how many
the hub encodes). The control API adds:

| What | Where | For |
|---|---|---|
| the laptop input (not secret) | `info.laptop_input` | the player: does this hub take laptop frames, on which port, K |
| the key of the frames' tags (secret) | `GET /api/v1/laptop-input` | the player's encoder service |
| each smartphone stream's source and health | `status.multicast.streams[]`, `status.multicast.phone_streams[]`: `source`, `health` | the operator: which streams come from the laptop, which are quiet and why |
| the laptop as the hub sees it | `status.multicast.laptop` | the operator, the player |
| the plan summary | `status.plan` | every screen: "6 smartphone streams - 96 kbit/s" and why |
| the plan between films in show mode | the [plan rule](#the-plan-rule-in-show-mode), `info.features.show_plan` | the Show Player |
| the profile's plan keys | `status.profile.multicast.hub_encode_max`, `.quality`, `status.profile.ui_lang` | op-app, the player |

Every field here is an addition; a hub without them (older firmware or transport) simply does not
write them, and clients treat that as "no laptop input, the build's quality, no plan rule".

### `info.laptop_input`

At the end of `info`, after `direct`:

```json
"laptop_input": {"accepts": true, "port": 5100, "hub_encode_max": 4}
```

| Field | Meaning |
|---|---|
| `accepts` | the hub takes laptop-encoded frames now: a build with `CONFIG_HUB_MCAST_LAPTOP` (off by default) whose smartphone streams run (`net_mcast_get_laptop_input()` answers with the input on). False in every other build, and in the first seconds after start (the smartphone streams not running yet): then `port` and `hub_encode_max` are 0 |
| `port` | the hub's UDP port for the frames (`CONFIG_HUB_MCAST_LAPTOP_PORT`, 5100) |
| `hub_encode_max` | K in force: of the streams sent, in stream order, the first K are always encoded by the hub; only the streams after them come from the laptop (multicast.md "The source rule") |

Not secret (no key in it): anyone may read `info`. The player reads it, and sends `HELLO`s only to a hub
that `accepts`; the port's own `STATUS` answer is the final word (multicast.md "How the player knows").
It changes within a boot: `accepts` once the smartphone streams run, `hub_encode_max` with a profile that
sets another K (between films).

### The key: `GET /api/v1/laptop-input`

The frames carry a SipHash tag made with a 16-byte key the hub draws at every boot (multicast.md "The
input port and its messages"). The player reads it here:

```json
{"port": 5100, "key": "000102030405060708090a0b0c0d0e0f", "hub_encode_max": 4}
```

- **Who may read it: whoever may change the profile.** The laptop cable always; over the LAN with the
  PIN (`X-Hub-Pin`, the same check, lockout and journal lines as a change), or anyone on the LAN when
  the control is [open to the LAN](#open-to-the-lan-adr-0013) (ADR-0013: anyone who may change the
  profile could put other sound on a stream anyway; the key gives nothing more). Like a change it needs
  `X-Hub-Client` (`BAD_REQUEST` without it), so the journal names the reader. It is allowed in every
  state (also SHOW: a player whose hub restarted mid-evening must read the new key).
- `key`: 32 lowercase hex digits (`hub_api_laptop_key_hex()`), the bytes in order.
- **Never anywhere else:** not in `info`, `status`, the events, `GET /log`, the journal or the hub's
  log. The journal has one line per read, without the key: `lan 192.168.50.20 show-player/0.30
  laptop_key -> OK`. Transports send it with `Cache-Control: no-store`.
- `NOT_SUPPORTED` (501) while `info.laptop_input.accepts` is false, with the message `The hub takes no
  laptop-encoded streams now.`; PIN answers as for a change (`PIN_REQUIRED`, `PIN_WRONG`, `PIN_NOT_SET`,
  `LOCKED_OUT`).
- The key changes only with a restart; a `STATUS` `bad_key` on the port tells the player to read it
  again. On the cable: `GET /api/v1/laptop-input`, the same JSON line.

### Each smartphone stream's source and health

`status.multicast.streams[]` (the broadcasts' streams 1..4) and `status.multicast.phone_streams[]`
(the smartphone-only streams 5..; written only with `status.phone_streams`) get two fields at the end of
each object:

```json
"streams": [{"enabled": true, "packets": 51234, "errors": 0, "source": "hub", "health": "ok"}],
"phone_streams": [{"enabled": true, "packets": 0, "errors": 0, "source": "none", "health": "missing"}]
```

| `source` | Meaning |
|---|---|
| `off` | not sent now: disabled or paused, or the smartphone streams do not run |
| `hub` | encoded by the hub |
| `laptop` | sent from the laptop's frames |
| `none` | should come from the laptop and nothing usable came: **quiet** (still announced, so smartphones keep it in their list; no audio). Show it as a warning with `health` |
| `encoder` | encoded by the **encoder card** (the second P4, ADR-0035; added 2026-10-25): the hub sends the card's frames. `hub_api_stream_source_t` 4 = net_proto's `NP_LAPTOP_SRC_ENCODER`. Before this addition `hub_api_stream_source_name(4)` gave `?` and the plan counted none of these streams (bench 2026-10-25: "streams 0, No smartphone streams." with 16 card streams). Clients that do not know the name show it like `hub` (a stream that sounds) and read `health` as for any source |

| `health` | Meaning |
|---|---|
| `ok` | as it should be |
| `waiting` | no laptop frames yet, or the laptop said `BYE` |
| `late` | laptop frames arrived after their send time in the last second |
| `missing` | no usable laptop frame for the timeout (200 ms): cable, crash |
| `unmapped` | the hub cannot place the laptop's card stream on its USB stream (until p4-audio's USB positions exist, every laptop stream) |
| `overload` | the hub's encoder missed its deadline (an alarm on its own streams), or the stream was handed to the laptop for it; for an `encoder` stream: the card says OVERLOAD |

For an `encoder` stream the other names mean: `waiting` (no frame from the card yet), `late` (card frames dropped in the last second as later than their send time), `missing` (no usable frame for `NET_MCAST_ENC_TIMEOUT_MS`), `unmapped` (a frame's position is not on the tap any more).

From `net_mcast_stats_t.stream_source[]` / `stream_health[]` (the port's `STATUS` values, multicast.md);
without `CONFIG_HUB_MCAST_LAPTOP` every stream sent is `hub` / `ok` and every other `off` / `ok`. A stream the
encoder card makes reads `encoder` (`NP_LAPTOP_SRC_ENCODER`, 4) from `source_all[]` / `stream_source[]`.

**True to what is sent (2026-11-03; bench 2026-11-02, card off: `status.plan` said 1 smartphone stream and stream 2 `off`
while stream 2 sent).** A stream that is sent never reads `off`, and one that is not sent never reads `hub`: `hub_ctl_get_plan()`
checks `source` against `net_mcast_stats_t.sent_all` (`hub_ctl_sources_of()`), so a stream the hub took back from the card
reads `hub` and one the load governor shed reads `off`, and `status.plan` counts them that way. A stream whose
announcement ended (`encoder_ended`) stays `off`. This changes what status says, not what the hub sends.

### `status.multicast.laptop`

At the end of `status.multicast` (after `phone_streams` when there are some):

```json
"laptop": {"on": true, "present": true, "placed": true, "hub_encode_max": 4, "capacity": 8,
           "hub_overload": false, "handoffs": 0, "quiet_streams": []}
```

| Field | Meaning |
|---|---|
| `on` | the input port is open (as `info.laptop_input.accepts`) |
| `present` | an authentic message from the laptop in the last 3 s |
| `placed` | its card stream is placed on the hub's USB stream: its frames can be sent |
| `hub_encode_max` | K in force |
| `capacity` | streams the hub could encode now with margin, 0 = not measured (it informs; K stays the rule) |
| `hub_overload` | alarm: the hub's encoder misses its deadline and nothing could be handed to the laptop. Show it as an error: lower the load (fewer copies, K) |
| `handoffs` | hub streams handed to the laptop on overload since the start |
| `quiet_streams` | the stream numbers (1..4 broadcasts, 5.. smartphone-only) that should come from the laptop and are quiet now |

All false / 0 / `[]` while the input is off. Always written by a hub with this addition.

### `status.plan`: the plan summary

At the end of `status` (after `now_playing`, or after `presentation` while no report is held):

```json
"plan": {"streams": 6, "planned": 6, "hub_encoded": 4, "laptop_encoded": 2, "quiet": 0,
         "bitrate_kbps": 96, "complexity": 2, "quality": "auto", "reason": "cpu", "laptop": "ok",
         "text": "6 phone streams - 96 kbit/s (by stream count); 4 by the hub, 2 by the laptop."}
```

| Field | Meaning |
|---|---|
| `streams` | smartphone streams sent now (any source but `off`): what the smartphones list |
| `planned` | smartphone streams the live profile asks for: the enabled broadcasts and smartphone-only streams, with `[multicast] enabled`; 0 without it. `streams` < `planned` while the smartphone streams start or a stream waits for a restart |
| `hub_encoded`, `laptop_encoded`, `quiet` | of `streams`: source `hub`, `laptop`, `none` (`encoder` counts into `streams` and `card_encoded`, below) |
| `bitrate_kbps`, `complexity` | the Opus bitrate and complexity of **the hub's** encoders now (the laptop encodes at its own setting, 128 kbit/s in ADR-0025's table) |
| `quality` | the profile's `[multicast] quality`: `auto` (ADR-0025's table by the number of hub-encoded streams), or `64`, `96`, `128` (forced); `auto` until the profile has the key |
| `reason` | why the hub runs that bitrate: `cpu` (ADR-0025's step for `hub_encoded` streams: 128 up to 4, 96 up to 6, 64 above), `airtime` (the airtime guard lowered it: multicast at the basic rate would pass about 25 % of the channel), `forced` (`quality` is a number), `build` (this firmware has no quality steps yet: the build's fixed `CONFIG_HUB_MCAST_BITRATE`, 64 kbit/s) |
| `laptop` | the laptop as the plan sees it: `off` (no laptop input), `waiting` (on, nothing heard in 3 s), `unmapped` (heard, its frames cannot be placed), `ok` (heard and placed) |
| `text` | the operator's line (`hub_api_plan_text()`), the same words on every screen: `4 phone streams - 128 kbit/s (by stream count).`, `9 phone streams - 64 kbit/s (airtime guard); 4 by the hub, 5 by the laptop.`, `8 phone streams - 128 kbit/s (by stream count); 4 by the hub, 4 quiet: no laptop frames.`, `No phone streams.` |

Always written by a hub with this addition. Today (2026-10-06) the hub's encoders run the build's rate:
`reason` is `build` until p4-mcast's quality steps report their bitrate, step and reason;
api_sim already simulates ADR-0025's table (`cpu`, `forced`).

### The encoder card in the plan (ADR-0035)

Added 2026-10-25 (`contract/hub-api-encoder-plan`), after the bench found "streams 0, No smartphone streams." with
sixteen streams made by the encoder card. Three fields at the **end** of `status.plan`, after `text`, always
written together by a hub with this addition (a client reads a missing one as 0):

```json
"plan": {"streams": 16, "planned": 16, "hub_encoded": 0, "laptop_encoded": 0, "quiet": 0,
         "bitrate_kbps": 128, "complexity": 2, "quality": "auto", "reason": "cpu", "laptop": "off",
         "text": "16 phone streams - 128 kbit/s (by stream count); 16 by the encoder card.",
         "card_encoded": 16, "card_kbps": 128, "air_rate_mbps": 6,
         "air_permille": 0, "air_over": false, "air_since_ms": 0}
```

(The last three are the guard's state, added 2026-10-26: "The airtime guard in the plan", below.)

| Field | Meaning |
|---|---|
| `card_encoded` | of `streams`: source `encoder` (the encoder card). `streams` = `hub_encoded` + `laptop_encoded` + `card_encoded` + `quiet` |
| `card_kbps` | the Opus bitrate asked of the card's encoders (net_mcast's `encoder_kbps`: the plan's step after the airtime guard), 0 = not reported or no card. `bitrate_kbps` stays **the hub's** encoders' rate |
| `air_rate_mbps` | the access points' multicast rate the airtime guard estimates at (`net_mcast_stats_t.air_rate_mbps`: 6 = the basic rate; 6, 9, 12, 18, 24, 36, 48 or 54), 0 = not reported. The venue sets it in `control.ini` `[venue] multicast_rate`; a slower rate than the real one only makes the guard stricter |

`text` (`hub_api_plan_text_card()`; `hub_api_plan_text()` is the same without a card) names the card's share:
`16 phone streams - 128 kbit/s (by stream count); 16 by the encoder card.` Rules: the rate in the line is
`card_kbps` while the hub encodes no stream and the card some (and `card_kbps` is not 0), else `bitrate_kbps`;
once a card stream is in the plan the "by ..." parts name only the kinds that have streams, in the order hub,
laptop, encoder card, quiet (`8 by the hub, 8 by the encoder card`; `4 by the laptop, 8 by the encoder card`;
`...; 6 by the encoder card, 1 quiet: no laptop frames`). Without a card stream the line is exactly as before.
The line with all four kinds is 139 bytes (a laptop and the card do not send in the same film): a client that
wants it whole gives its buffer 160 bytes; `hub_api` cuts at the buffer's end, with the NUL. In C the fields are a
struct of their own, `hub_api_plan_card_t` (`hub_api_plan_count_card()` counts `card_encoded`), so
`hub_api_plan_t` keeps its fields and positional initializers of it stay valid; `hub_api_plan_count()` counts a
card stream into `streams` only.

`reason` and `quality` explain the card's rate too (`cpu`: ADR-0025's table by `hub_encoded`, 0 for a card that
encodes all, so 128; `airtime`: the guard lowered it, now counting the card's streams; `forced`). api_sim
`--enc-card` (implies `--plan`) simulates a card that sends every stream sent: sources `encoder` / `ok`,
`card_kbps` 128 (or the forced quality), `air_rate_mbps` 6, the guard's fields below 0 / false / 0 (the guard is not
simulated); `--air-rate N` simulates it too. Without `--enc-card` api_sim writes none of the fields (contract_test
accepts a plan with the three, the six, or none).

#### The airtime guard in the plan: `air_permille`, `air_over`, `air_since_ms`

Added 2026-10-26 (op-app's request: the apps need no copy of the guard). Three more fields at the **end** of
`status.plan`, after `air_rate_mbps`, written together with the first three (a hub with this addition writes all
six; a client reads a missing one as 0 / false):

```json
"card_encoded": 16, "card_kbps": 64, "air_rate_mbps": 6, "air_permille": 354, "air_over": true, "air_since_ms": 86420
```

| Field | Meaning |
|---|---|
| `air_permille` | the plan's multicast airtime **after** the guard, per mille of the channel (`net_mcast_stats_t.airtime_permille`; 354 = 35.4 %), 0 = not reported. The guard's limit is 300 (30 %) unless the build says otherwise |
| `air_over` | the guard has nothing left to lower: still above the limit at 64 kbit/s with single send (`airtime_over`; nothing is dropped, the streams keep going). The apps show OVER from this flag; they need not recompute np_quality's model |
| `air_since_ms` | hub uptime in ms when `air_over` last changed (to true or to false), 0 = not reported or never changed. The apps say "since" from it (the hub's clock: compare with `status.uptime_ms`) |

With `air_over` the reason is `airtime` and `card_kbps` is 64 (the card's bitrate after every lever; at 6 Mbit/s,
16 card streams give 64 kbit/s and OVER at 35.4 %: np_quality's vectors `plan.rate_plans`). The fields describe the
**plan** (what the hub sends now), whoever encodes. `air_permille` and `air_over` come from net_mcast's stats today;
`air_since_ms` has no source there yet (`airtime_over_ms`): until it is filled, hub_ctl writes 0.

api_sim `--air-rate N` (6, 9, 12, 18, 24, 36, 48 or 54; implies `--enc-card`) sets `air_rate_mbps` to N and runs the
same guard as the hub (api_sim's port of `np_quality_plan`, checked against the vectors in `contract_test`'s
`check_air_guard`): at 6 `card_kbps` 64, `reason` `airtime`, `air_permille` 354, `air_over` true; at 12: 96, 270; at
18: 128, 242; at 24: 128, 206. `air_since_ms` is the uptime of the first plan when OVER holds from the start, and
moves when a stream plan (the card lost, a profile) turns OVER off or on again. `status.multicast.encoder.kbps`
follows `card_kbps`.

### Is there a card, and what does it do: `info.features.encoder_card`, `status.multicast.encoder`

Added 2026-10-25 (same branch), for the Show Player's film audio plan and the apps. Two additions:

- `info.features.encoder_card` (boolean, at the **end** of `features`, after every flag before it): this firmware has
  the encoder card's code: `hub_enc` in card mode (`CONFIG_HUB_ENC_MODE_CARD`, bench variant `enccard`) with a
  net_mcast that has `NET_MCAST_ENCODER` (`hub_ctl_encoder_card_supported()`). It does **not** say
  that a card is there: that is the state below. Absent = false (an older hub, or a firmware without the card).
- `status.multicast.encoder`, the **last** field of `status.multicast` (after `laptop` and the sender's counters),
  written only when `features.encoder_card` is true:

```json
"encoder": {"state": "up", "channels": 16, "streams": 16, "kbps": 128, "load_permille": 420, "losses": 0}
```

| Field | Meaning |
|---|---|
| `state` | `absent`: no card (never registered, nothing heard). `identifying`: hub_enc is registered or its link is up and the card does not carry streams yet (boot, the first frames; also a card that came back and is not adopted yet). `up`: **adopted**: the card encodes every stream it has a feed for, and the hub's own encoders do not run. `lost`: it carried streams and went (link down, unregistered, frames timed out); the hub took its streams 1..8 back (within K, and beyond K while no laptop is there) and streams 9..16 end (three SAP deletions) until it is back. `hub_api_encoder_state()` from `net_mcast_stats_t` `encoder_registered`, `encoder_up`, `encoder_adopted`, `encoder_losses` |
| `channels` | the streams the card gets sound for: `16` (the wide tap) or `8`; 0 while `absent` |
| `streams` | smartphone streams sent from the card now (`source` `encoder`); the same number as `status.plan.card_encoded` while it is `up` |
| `kbps` | the Opus bitrate asked of the card (the plan's step after the airtime guard), 0 = none (`status.plan.card_kbps`) |
| `load_permille` | the card's CPU load of the last second (1000 = full); 0 while it is not `up`. From about 900 for seconds the card says OVERLOAD (the streams' `health` `overload`) |
| `losses` | times the card went since the hub started (a card that is `up` with `losses` above 0 came back) |

**What an app may plan with:** with `features.encoder_card` true and `state` `up`, `channels` 16: up to **16 smartphone
streams** (the 4 broadcasts' smartphone copies and `[phone.1..12]`, `status.plan.planned` up to 16). With the feature
false, `absent`, `identifying` or `lost`: the rules of before (8 streams from the hub, the rest from the laptop or
not sent). The app does not need to wait for `up` to **write** a 16-stream plan; it asks `state` to know whether the
plan will be sound (`status.plan` and each stream's `source` / `health` say it).

**K (`[multicast] hub_encode_max`) and the plan rule in card mode** (multicast.md "Encoder-card streams", "The
source rule"): while the card is adopted **K is not used**: every stream sent that the card has a feed for comes from
the card, whatever K says, and the hub's encoders do not run (`hub_encoded` 0). K still means what it did for the
streams the card has no feed for (an 8-wide card: streams 9..16, which then follow the laptop rule), and it
applies again at once when the card is `lost` (the hub's own encoders carry streams 1..8 within K). So **a profile
may enable up to sixteen smartphone streams** in card mode (the 4 broadcasts' smartphone copies and `[phone.1..12]`; the bench
runs `kit_one_s31_16` that way); `hub_api_plan_planned()` counts them all, `hub_encode_max` is accepted and changes
nothing while the card carries the streams. The **plan rule in show mode is the same**: between films a profile may
switch smartphone-only streams on and off (`rule` `plan`), the four broadcasts stay on; the card takes the streams that are
on at the next plan. A plan above what the card could carry (16 with `channels` 8) shows in `status.plan`: `streams`
below `planned`, the surplus streams `none` / `off`. The player's laptop encoder (plan B) is not used while the card
is `up`: `status.multicast.laptop.quiet_streams` stays empty.

api_sim `--enc-card` writes both (`encoder_card` true, `state` `up`, `channels` 16, `kbps` 128, `load_permille`
420); `POST /api/v1/sim/encoder state=up|identifying|lost|absent` moves it: `up` every stream `encoder`; any other
state streams 1..8 `hub` (K not applied: the hub encodes what it has a feed for) and 9..16 `off`; `lost` adds 1 to
`losses`.

### The plan rule in show mode

ADR-0025 point 1: the Show Player sends the film's audio plan **between films, with the names**, also
in show mode, under the names rule's conditions (no film playing or armed within 10 s, the USB input
quiet for 2 s: [Names between films](#names-between-films-in-show-mode-u16)). Rule 1 of that section
lets through, next to the names, languages and program info:

- **which smartphone-only streams are on**: `[phone.N] enabled` (a stream switched off is paused: three SAP
  deletions, no RTP, its direct copies stop; switched on, it starts or resumes: multicast.md "Live
  profile changes");
- **the route of a smartphone-only stream that starts or stops** (`usb_channel.pN`, `mix_with.pN`: enabled
  before or after, not both); a stream that stays on keeps its route, and the broadcasts keep theirs;
- `[multicast] hub_encode_max` and `quality` (once the profile has them; show-profile.md,
  `contract/show-profile-plan`);
- `[show] ui_lang` (the touchscreen's language, nothing heard; Applies `live`) counts with the names;
- **a version's `stereo`** (added 2026-11-02, ADR-0036 point 4: mono or stereo changes between films only): of a
  smartphone-only stream, and of a broadcast under `auracast_layout = A`, where only its smartphone stream changes. It brings
  its pair: a version that turns stereo may add `mix_with` = `usb_channel` + 1 (a version that turns mono may drop
  it), though it stays on; `usb_channel` stays. A broadcast's Auracast slot then plays the pair's mix, by rule 3.
  Under `S` a broadcast's `stereo` restarts its board and stays refused, as does `auracast_layout`;
- `role` and `[show] original_lang` (added 2026-11-02; nothing heard, Applies `announce`) count with the names;
- **the hall's line out**, every `[line_out]` key with `level_db` (added 2026-11-04, decisions 2 and 3): the
  next film's hall version on its own channels ([The hall's own
  pair](#the-halls-own-pair-the-profiles-line_out-2026-11-04)); never during a film.

The hub picks the profile round's keys up as soon as show_profile has them (`SHOW_HUB_ENCODE_MAX`,
`SHOW_UI_LANG_MAX`): `hub_api_profile_impact()` then reports `encode` for `hub_encode_max` / `quality`
(confirm on air: `Applying changes which smartphone streams the hub encodes and their quality: a smartphone stream
may lose sound for a moment.`) and `live` for `ui_lang`; before that a profile has none of them.
Smartphone-only streams 5..12 (`[phone.5..12]`) are a later step of this contract (the arrays, the impact and
net_mcast's sixteen streams).

Everything else stays refused in show mode (`rule` `names_only`, with its message of 2026-10-05): broadcasts on or off (ADR-0025 point 4: the Auracast broadcasts stay on air),
any broadcast key but its texts and the above, the routes of streams that stay on (but a stereo pair, above), groups, T, TX power, the show's
name. A taken apply answers `rule` `plan` (or `names` when only texts changed). The question is the
usual one (`phone` in `impact`, `phone_changes` names the streams switched on or off: "Applying updates
Cinema FR and Cinema COMM on the smartphones: ...").

`info.features.show_plan` (added 2026-10-06) is true on a hub that takes the plan in show mode; an older
hub refuses such an apply with `names_only`, and the player then sends the names alone.

### The profile's plan keys in `status.profile`

Once the profile has them (`contract/show-profile-plan`): `status.profile.multicast.hub_encode_max`
(0 = the build's K) and `status.profile.multicast.quality` (`"auto"`, `"64"`, `"96"`, `"128"`: the INI
text) at the end of `multicast`, after `phone_groups` (or `double_send`), and `status.profile.ui_lang`
(`""` = none) at the end of the profile object, after `presentation_ms`. With smartphone streams up to 12,
`status.phone_streams`, `profile.phone_streams`, `profile.multicast.phone_groups`,
`multicast.phone_streams` and `direct.per_phone_stream` carry one entry per possible smartphone-only stream
(`SHOW_MAX_PHONE_STREAMS`): clients take the count from the array, not from the number 4.

Since 2026-10-07 (the profile round is on main, a0eb677): the profile holds twelve smartphone-only streams
(`SHOW_MAX_PHONE_STREAMS_ALL`; `[phone.1..12]`, the hub's streams 5..16). A transport that writes them
all writes **12 entries** in each of those arrays (index 1..12, stream 5..16) on the 16-channel card or while a
smartphone stream 5..12 is in use, else the 4 of before (every client written so far expects 4); today's hub JSON
writes the first 4, until hubctl's console_api takes all twelve. api_sim does the same with `--plan` (and
`--laptop`, `--mono16`), and writes the plan keys only with it; so a client must take any count of entries
from 4 to 12.

**On the hub** (`p4-ctl/sixteen-hub` and `p4-ctl/sixteen-api`, 2026-10-07): on the 16-channel card's wide path
(`CONFIG_AUDIO_HUB_WIDE16`) hub_ctl counts 16 USB channels for the card check, the router maps (all twelve smartphone
feeds), the routing check and every reload or apply, so a profile with `input_channels = 16` is taken (hub_app's
boot check follows, p4-core). hub_api compares all twelve smartphone-only streams like the first four (the impact
`phone` / `audio` / `mcast`, `phone_changes` 1..12, the names and plan rules in show mode, the confirmation's
names, the default groups 239.255.10.5:5012 .. 239.255.10.16:5034), and live routes (`route`) reach USB 1..16 on
that card. `hub_ctl_get_phone_streams_all()` gives the twelve entries' state and counters, and `hub_ctl_plan_t`
`stream_all[16]` every stream's source and health (`status.plan`'s counts and `multicast.laptop.quiet_streams`
cover all sixteen); the transports write twelve entries from them (hubctl). The speaker's raw channels stay USB
1..8.

### On the hub (C)

- `hub_ctl_get_laptop_input()` (a `hub_api_laptop_input_t`: `info.laptop_input`).
- `hub_ctl_get_laptop_key(who, out)` (a `hub_api_laptop_key_t`, the key as hex): `NOT_SUPPORTED` while
  the input is off; journals the read. The transport checks the PIN and `X-Hub-Client` first, as for a
  change, and writes the JSON; it never logs the answer.
- `hub_ctl_get_plan()` (a `hub_ctl_plan_t`: `plan` = `status.plan`, `laptop` = `status.multicast.laptop`,
  `stream[]` = each stream's `source` and `health`, index 0..3 the broadcasts' streams, 4.. the smartphone-only
  ones), the names `hub_api_stream_source_name()`, `hub_api_stream_health_name()`,
  `hub_api_plan_reason_name()`, `hub_api_laptop_state_name()`, `hub_api_plan_quality_name()`, the line
  `hub_api_plan_text()`.
- The plan rule: `hub_api_profile_plan_only()` inside `hub_api_show_names_check()`; the taken rule
  `hub_ctl_result_t.show_rule` = `hub_api_show_taken_rule()` (`names`, `plan`).

## Captions on smartphones (ADR-0026)

Added 2026-10-07 (`contract/control-api-captions`). ADR-0026
(accepted 2026-10-07): each film's captions reach the smartphones **before** they are needed, as a whole cue
list per language, and every smartphone shows each cue with the sound it plays by a film clock the hub sends. The wire
part (the cue list `ACU`, the caption sessions announced by SAP, the carousel's pieces, the timeline, live cues, the
caption push on direct copies) is p4-mcast's: [multicast.md](multicast.md) "Captions on smartphones". The control API adds
the player's side:

| What | Where | For |
|---|---|---|
| whether and how the hub takes captions | `info.captions` | the player |
| a cue list, uploaded in chunks | `POST /api/v1/action/caption_upload` | the player, between films |
| a list removed | `POST /api/v1/action/caption_delete` | the player, op-app |
| a live cue (an introduction, a Q&A, an operator's message) | `POST /api/v1/action/caption_live` | op-app, the player |
| the film position for the timeline | five more fields of [`now_playing`](#the-report-post-apiv1actionnow_playing): `film`, `epoch`, `usb_pos`, `rate`, `reason` | the player, about once a second |
| the stored lists, which are on air, the timeline | `status.captions` | every screen |

Every field and action here is an addition: a hub without them answers `NOT_FOUND` to the actions and ignores the
five report fields (fields it does not know); clients then offer no captions.

### `info.captions`

At the end of `info`, after `laptop_input`:

```json
"captions": {"accepts": true, "sessions": 8, "list_max": 204800, "chunk_max": 8192, "on_air": false,
             "kinds": ["subtitles", "sdh", "ad"]}
```

| Field | Meaning |
|---|---|
| `accepts` | the hub takes caption uploads: its firmware sends captions (net_mcast's `HUB_MCAST_CAPTIONS`). It stores the lists in RAM whether or not they are on air. **false** (since 2026-10-29: a firmware built without captions): the three actions are `NOT_SUPPORTED` (`Captions: this hub's firmware does not send them (HUB_MCAST_CAPTIONS off).`) and clients offer no captions; before, such a hub said `true` and kept lists no smartphone could get |
| `sessions` | caption sessions 1..`sessions` (`NP_CAPTION_MAX_SESSIONS`, 8: one per language and kind) |
| `list_max` | a cue list's bytes at most (`NP_CAPTION_LIST_MAX`, 204 800) |
| `chunk_max` | an upload chunk's bytes at most before encoding (`HUB_API_CC_CHUNK_MAX`, 8192: base64url 10 923 characters, inside the 25 600-byte request line of hub_web and the laptop cable) |
| `on_air` | the smartphone streams send caption sessions now (net_mcast's `HUB_MCAST_CAPTIONS`, off by default, and its sender running): false = the lists are stored and shown in `status.captions` but reach no smartphone (`air` `waiting`) |
| `kinds` | the list kinds the hub takes in a `caption_upload`, in this order: `["subtitles", "sdh", "ad"]` on a hub with [audio description](#audio-description-lists-kind-ad) (added 2026-10-29, `contract/p4-ctl-captions-ad`; at the end, after `on_air`), `["subtitles", "sdh"]` on a hub whose firmware cannot send AD lists. **Absent** (an older hub) = `subtitles` and `sdh` only. The Show Player uploads an AD list only when `kinds` has `ad` |

### The upload: `caption_upload`

The Show Player makes one cue list per language and kind of a film (multicast.md "The cue list": binary `ACU`, at
most 204 800 bytes, its 64-bit hash) and uploads it **between films** (ADR-0026 point 1; the rules below). It sends
the list in order in chunks of at most 8192 bytes, each a separate request:

| Field | Value |
|---|---|
| `session` | the caption session 1..8 that carries the list; the player picks it (e.g. 1 = the film's Greek subtitles, 2 = Greek SDH, 3 = English). A new complete list **replaces** the session's list |
| `label` | the name in the smartphones' caption menu, 1..64 bytes of UTF-8 (`np_title_ok()` rules), e.g. `Ελληνικά`, `English SDH` |
| `size` | the whole list's bytes, 16..204800 |
| `hash` | the list's hash (`np_caption_list_hash()`: SipHash-2-4 with a zero key over the whole list, 0 written as 1), 16 lowercase hex digits |
| `offset` | this chunk's first byte, a multiple of 8192; `0` starts the upload (and drops any unfinished upload, of any session) |
| `data` | the chunk, **base64url** (RFC 4648 section 5: `A-Z a-z 0-9 - _`, no padding, so no URL-encoding is needed): 8192 bytes, the last chunk the rest |

- **One upload at a time:** the hub keeps one unfinished list (the last `offset=0`). The chunks come in order: a chunk
  at the offset the hub expects is taken; the **same chunk again** (the offset just taken, the same bytes: a
  retry after a lost answer) is `ok` and changes nothing; any other offset is `BAD_ARG` (`field` `offset`, message
  `offset: <expected>`, the offset the hub waits for), so the player resumes from there. `size`, `hash`, `session`
  and `label` must stay those of the chunk at 0 (`BAD_ARG` with the field).
- **Answer of a chunk:** `{"ok": true, "complete": false, "received": 16384}`.
- **The last chunk** completes it: the hub checks the list's hash and its rules (multicast.md "The cue list", as `np_caption_list_check()`; hub_api's `hub_api_cc_list_info()` walks them); a list
  that breaks them is `INVALID` with `line` 0 and the message `caption list: <error> at byte <offset>` (the error
  names of multicast.md: `header`, `truncated`, `trailing`, `times`, `order`, `kind`, `text`, `size`; a wrong hash
  `caption list: hash`), and nothing changes. A good list replaces the session's list (the guard below) and answers
  `{"ok": true, "complete": true, "session": 1, "film": 7, "lang": "ell", "kind": "subtitles", "cues": 1412,
  "pieces": 87}`.
- The same list again (the same hash in the same session) is taken and changes nothing on the smartphones (they keep a
  list by its hash).
- An **audio description** list (header kind 4, `ad`; [below](#audio-description-lists-kind-ad)) is uploaded the same
  way, with the same chunks, hash, checks and rule; its answer says `"kind": "ad"`.
- RAM only: after a restart the player uploads the lists again (`status.captions` is empty).
- Journal: one line per chunk is too many; the hub journals the start and the end: `<who> caption_upload session=1
  size=85320 -> STARTED`, `<who> caption_upload session=1 -> OK (ell subtitles, film 7, 1412 cues)` or `-> INVALID`.

`caption_delete` (`session` 1..8, or `all`): removes the session's list (its caption session ends: three SAP
deletions) and any unfinished upload of it. `{"ok": true}`; a session without a list is `ok` too.

### The rule: captions never change during a film

ADR-0026 and our round (2026-10-07): **the lists of the film that plays do not change while it plays**; only live
cues do.

- A `caption_upload` that completes, and a `caption_delete`, are refused while the Show Player's last report
  ([Now playing](#now-playing-adr-0017); stale or not, by its last state) is `playing`, `paused`, `blackout`, or
  `armed` with less than 10 s to its start: `FILM_PLAYING` (409, a new error code) with `rule` `film` and the message
  `Captions change only between films: a film plays or starts within 10 s.` (the plan rule's film condition, in
  **every state**, not only in show mode),
- **unless** neither the session's stored list nor the new one is for the film that plays: the report's `film` (the
  cue lists' film number) is known and differs from both lists' `film`. So the player may upload the **next** film's
  lists during the current film, in sessions the current film does not use.
- The chunks before the last one change nothing that plays: they are taken in every state (the player may start a
  long upload during the end credits).
- No `sound` rule and no on-air confirmation: nothing anyone hears changes, and the smartphones show a new list only for
  its own film. The PIN rule and `X-Hub-Client` are those of every change.
- **Live cues** (`caption_live`) are taken in every state, show mode included.

### Live cues: `caption_live`

| Field | Value |
|---|---|
| `session` | 1..8: the session of the cue's language. A session without a list becomes a `live` session (no list, only live cues) with `lang` and `label` |
| `lang`, `label` | only for a session without a list: ISO 639-3 (`ell`), and its menu name |
| `line1`, `line2` | the text: 1..200 bytes and 0..200 bytes of UTF-8 (the cue list's text rules: no control characters) |
| `speaker` | 0..32 bytes, empty = none |
| `kind` | `dialogue` (default), `sound`, `music` |
| `show_ms` | 1..600000 ms, 0 = until the next live cue or a clear (default 0) |
| `clear` | `1`: remove the live cue now (no text) |

`{"ok": true, "id": 3}` (the live cue's number). The hub sends it three times (multicast.md "Live cues"); it is not
stored and not journaled by its text (`<who> caption_live session=1 id=3 -> OK`).

A live cue has no `description` kind (2026-10-29, [audio description](#audio-description-lists-kind-ad)): `kind`
stays `dialogue`, `sound` or `music` (`kind: dialogue, sound or music` otherwise). A live describer (a describer
speaking at a live event, typed by a helper) would make sense, but today's smartphones drop a cue kind they do not know
on a live session, so it needs a session kind of its own on the wire first (p4-mcast, multicast.md "Live cues"); the
control API adds it then, as an addition.

### Audio description lists (kind `ad`)

Added 2026-10-29 (`contract/p4-ctl-captions-ad`; our subtitle-reader work, ADR-0026). A film's **audio
description script** (the describer's lines with their times, e.g. an `.ad.srt`) goes to the smartphones as text, as a
cue list of its own: the smartphone reads it aloud with its own voice or shows it on a braille display. The wire part is
p4-mcast's ([multicast.md](multicast.md) "Captions on smartphones": list header kind **4** `ad`, `a=x-cc:ad ...`, cue
kind 3 `description`):

- **The list:** header kind 4 (`ad`; 3 is `live`, a session kind that is never in a list). Its cues may be of kind
  3 `description` (a describer's line) and also 0..2 (`dialogue`, `sound`, `music`: a deaf-blind script that mixes
  the dialogue with the descriptions; braille shows them all, the smartphone's voice reads only `description` by
  default). A plain `.ad.srt` becomes a list whose cues are all `description`.
- **The checks:** those of every list ([The upload](#the-upload-caption_upload)), plus: a `description` cue in a
  `subtitles` or `sdh` list is `INVALID` with `caption list: kind at byte <offset>` (the cue's kind byte), because
  smartphones without AD would refuse that whole list. A list of kind 4 on a hub without AD is refused:
  - a hub without this addition (no `info.captions.kinds`): `INVALID`, `caption list: header at byte 7`;
  - a hub with it whose firmware cannot send AD lists (`kinds` without `ad`; net_proto without
    `NP_CAPTION_HAS_AD`): `NOT_SUPPORTED`, `Captions: this hub's firmware does not send audio description lists
    (kind ad).`; nothing changes.
- **The session:** the player picks it as for any list (e.g. 4 = Greek AD); the label is the menu name, e.g.
  `Ελληνικά AD` (net_mcast's default when it names one itself: `EL AD`). `status.captions.sessions[].kind` is `ad`,
  the upload's answer and the journal say `ad` (`-> OK (ell ad, film 7, 512 cues)`).
- **The rule** of the film that plays, the PIN and the journal are those of every list.

### The film position: five more `now_playing` fields

ADR-0026 point 1 "Timing": the player reports **where the film's sample went on the hub's USB card**, so the hub can
send the timeline "film ms X at RTP timestamp R". These fields join the [report](#the-report-post-apiv1actionnow_playing)
(fields an older hub does not know are ignored):

| Field | Value | Default |
|---|---|---|
| `film` | the film's number in the cue lists (their header's `film`, not 0), 1..4294967295 | `0` = none: the timeline shows no list |
| `epoch` | the card stream's epoch E of ADR-0023 ("Positions and epochs"): the PCM tap's, 1..4294967295 | `0` = unknown: the hub places the report by its arrival (`approx`) |
| `usb_pos` | the USB position N of the sample at `position_ms` (frames written to the hub's card since that card stream started), 0..999999999999 | (needs `epoch`) |
| `rate` | film ms per ms of sound, 16.16 fixed point: `65536` = normal speed, 0..524288 | `65536` while it plays |
| `reason` | why the report is sent now: `tick` (the periodic one), `seek`, `pause`, `play`, `film` (another film), `play_now`, `stop` | `tick` |

- The timeline's state follows `state`: `playing` and `blackout` play, `paused` is paused, every other state is
  stopped (no captions).
- A report with a reason other than `tick` makes the hub send the timeline at once (multicast.md). The player sends
  one at once on a seek, pause, resume, PLAY NOW, a film change and a stop, within the rate limit of 2 a second
  (bursts of 4).
- `BAD_ARG` with the field: `film: 1..4294967295`, `epoch: 1..4294967295`, `usb_pos: 0..999999999999`, `rate:
  0..524288`, `reason: tick, seek, pause, play, film, play_now or stop`; `usb_pos` without `epoch` is `usb_pos: needs
  epoch`.

### `status.captions`

At the end of `status` (after `plan`):

```json
"captions": {
  "on_air": false, "stored_bytes": 170640,
  "sessions": [
    {"session": 1, "kind": "subtitles", "lang": "ell", "label": "Ελληνικά", "film": 7,
     "hash": "1f2e3d4c5b6a7980", "bytes": 85320, "cues": 1412, "pieces": 87, "air": "waiting", "plays": true}
  ],
  "upload": {"session": 2, "received": 16384, "size": 85320},
  "timeline": {"film": 7, "state": "playing", "position_ms": 3725000, "rate": 65536, "approx": false, "stale": false}
}
```

| Field | Meaning |
|---|---|
| `on_air` | as `info.captions.on_air` |
| `stored_bytes` | the lists' bytes in the hub's RAM |
| `sessions[]` | one per session with a list or a live session, by number: `kind` (`subtitles`, `sdh`, `live`; `ad` since 2026-10-29: an [audio description](#audio-description-lists-kind-ad) list), `lang`, `label`, `film` (0 for `live`), `hash` (16 hex, zeros for `live`), `bytes`, `cues`, `pieces` (`ceil(bytes / 992)`), `air` (`waiting`: not sent, captions off or the smartphone streams not running; `on_air`: announced and sent, from net_mcast's stats: a list's session while net_mcast announces that session with its list; a `live` session while net_mcast announces it, or any session without a list, since net_mcast opens a new live language in its first free session), `plays` (its film is the timeline's film) |
| `upload` | the unfinished upload, or `null` |
| `timeline` | the film clock as the hub sends it (from the last report): `film`, `state` (`stopped`, `playing`, `paused`), `position_ms` (moved on by the hub's clock while it plays, as `status.now_playing`), `rate`, `approx` (placed by arrival: no `epoch`, or an epoch the hub cannot place), `stale` (no report for more than 5 s); `null` before any report |

Always written by a hub with this addition (`sessions` `[]` before any list).

### On the hub (C)

- hub_api (pure, host-tested): `hub_api_cc_req_t` and `hub_api_cc_parse()` (the fields of the three actions,
  base64url decoded into the caller's buffer), `hub_api_cc_upload_t` / `hub_api_cc_upload_chunk()` (the one
  unfinished upload: order, the same chunk again, completion), `hub_api_cc_list_info()` (a list's header and cue
  walk: kind, lang, film, cues; the structural error names), `hub_api_cc_change_check()` (the rule), the names
  `hub_api_cc_kind_name()`, `hub_api_cc_air_name()`, `hub_api_cc_reason_name()`; `hub_api_np_report_t` gains `film`,
  `epoch`, `usb_pos`, `rate`, `reason` (at its end), `hub_api_np_parse()` reads them; `HUB_API_CMD_CAPTION_UPLOAD`,
  `_DELETE`, `_LIVE` with their names, guards and journal entries.
- hub_ctl: `hub_ctl_do()` for the three actions (`rq->cc`), the lists in PSRAM (the staging list allocated on the
  first upload, each stored list by its size), the hash with net_proto's `np_siphash24()`, `hub_ctl_get_captions()`
  (`hub_ctl_captions_t`: `status.captions` and `info.captions`). Since 2026-10-29 (`p4-ctl/captions-wiring`) it
  hands them to net_mcast (p4-mcast, multicast.md "The hub's side: captions"; `src/hub_ctl_cc.c`, host-tested with
  net_mcast faked) in a build with `HUB_MCAST_CAPTIONS`:
  - a completed `caption_upload`: `net_mcast_caption_set(session, label, list, size)` after the rule and before the
    list replaces the session's; a list net_mcast refuses is `INVALID` with `caption list: <np_caption_error_name()>
    at byte <offset>` and changes nothing (no memory: `BUSY`). hub_ctl's own copy stays the source of `status.captions`;
  - `caption_delete`: `net_mcast_caption_set(session, NULL, NULL, 0)` for each session that had a list or live cues
    (three SAP deletions);
  - `caption_live`: `net_mcast_caption_live(lang, label, kind, speaker, line1, line2, show_ms)` with the session's
    language and menu name (its list's, or the request's for a new live session; `clear`: line 1 NULL); a cue
    net_mcast cannot queue (4 waiting) is `BUSY`, nothing stored;
  - every `now_playing` report the hub takes (not a `BUSY` one): `net_mcast_caption_position()` with `film`,
    `position_ms` (as reported: the media time of the sample at `usb_pos`, not moved on), `state` (as the timeline:
    `playing`/`blackout` play, `paused`, anything else stopped with film 0, `off` with reason `stop`), `reason`,
    `rate` (while playing), `epoch` and `usb_pos` as the player sent them: the player's count of the frames it wrote
    to the hub's USB card since that card stream started (ADR-0023 "Positions and epochs"); the hub does not
    compute them, net_mcast places them on its tap (no epoch: by the report's arrival, `approx`);
  - `hub_ctl_get_captions()`: `accepts` = the build, `on_air` and each session's `air` from `net_mcast_get_stats()`
    (`cc_on`, `running`, `cc_sessions`, `cc_lists`), the timeline's `approx` also when net_mcast placed the report by
    arrival, and its counters in `hub_ctl_captions_t.net` (`cc_sessions`, `cc_lists`, `cc_list_bytes`, `cc_pieces`,
    `cc_timelines`, `cc_live`, `cc_push`, `cc_send_errors`, the last report's state, film, position, approx and
    stale), C only (not in the JSON).
  Without `HUB_MCAST_CAPTIONS`: `accepts` false, the actions `NOT_SUPPORTED`, nothing called.
- Audio description lists (2026-10-29, `contract/p4-ctl-captions-ad`): hub_api's `HUB_API_CC_AD` (4, `ad`) and
  `HUB_API_CC_CUE_DESCRIPTION` (3, `description`, only in an AD list) in `hub_api_cc_list_info()`;
  `hub_ctl_cc_kind_check()` refuses an AD list with `HUB_CTL_CC_AD_OFF_TEXT` in a build whose net_proto has no
  `NP_CAPTION_HAS_AD` (before net_mcast is called); `hub_ctl_captions_t.kind_ad` at its end (`info.captions.kinds`).

## The audio task's health: `status.audio` (ADR-0028)

Added 2026-10-08 (`contract/control-api-stall`). ADR-0028 point 2
("never let the sound stall"): on the night of 2026-10-07 the hub's audio task took up to 116 ms for a 5 ms
block and fell behind real time, so every output broke up, while the plan said all was well. audio_hub's stall
watchdog (p4-audio, `contract/audio-hub-stall`; docs/runbooks/p4-audio-stall.md)
times every block and its parts; the control API reports it, so the Show Player and the admin app can name the
cause instead of "the hub's encoder misses its deadline".

At the end of `status` (after `captions`, or after the field before it on a hub without captions):

```json
"audio": {
  "stall": {
    "block_max_us": 116060, "cause": "taps", "at_ms": 4123456,
    "parts_us": {"input": 900, "trim": 0, "router": 1400, "taps": 113600, "delay_line": 160},
    "tap": "stream", "tap_us": 112900,
    "now": {"block_us": 2300, "cause": "router", "at_ms": 8100000},
    "blocks_per_s": 200, "load_pct": 38, "behind_s": 41, "slow_blocks": 1207, "late_blocks": 233,
    "held_max_us": 9000, "lean": false, "lean_s": 0,
    "text": "Audio: on time, load 38 %; the slowest block took 116 ms (taps: stream).", "alarm": false
  }
}
```

| Field | Meaning (audio_hub_stats_t) |
|---|---|
| `block_max_us`, `cause`, `at_ms` | the slowest block since start (`stall.block_us`), what took most of it (`none`, `input`, `trim`, `router`, `taps`, `delay line`: `audio_hub_stall_cause_name()`) and when (ms since boot) |
| `parts_us` | its parts: `input` (the USB read, `trim` included), `trim` (the catch-up trim's share), `router`, `taps` (building the tap blocks and their callbacks), `delay_line` (the presentation time's delay) |
| `tap`, `tap_us` | the slowest single tap callback in it: `none`, `raw`, `feed`, `local`, `stream`, `local stream`, `wide` (`audio_hub_tap_kind_name()`) and its time |
| `now` | the slowest block of the last full 10 s window (`stall_recent`): `block_us`, `cause`, `at_ms`; all 0 / `none` in the first 10 s |
| `blocks_per_s` | blocks in the last full second, 200 = real time. Below 199 the task was slow; whether every output broke up is `alarm` (since 2026-11-05: the DMA cushion covers a short dip, [When the line is an alarm](#when-the-line-is-an-alarm-2026-11-05)) |
| `load_pct` | the task's own work in % of the last second |
| `behind_s` | seconds behind real time since start: below 199 blocks with the default 3-block DMA cushion, one block fewer for each deeper block (`dmacushion`, 6 blocks: below 196); audio_hub's own count |
| `slow_blocks`, `late_blocks` | blocks over 5 ms (one period) / over 10 ms (the DMA cushion: the buses may have played silence) since start |
| `held_max_us` | the longest time between a block's end and the next one's start (something took the CPU) |
| `lean`, `lean_s` | lean mode is on (the router meters and checks one block in four while behind or at 90 % load; the sound is never touched) and its seconds since start |
| `text` | the operator's line (`hub_api_stall_text()`): `Audio: on time, load 38 %; the slowest block took 116 ms (taps: stream).`, or while behind `Audio: BEHIND real time (147 blocks a second): every output breaks up; cause taps: stream.` The Show Player shows the second as its alarm. Since 2026-11-05 a third form, a note, while the task is slow but not behind: `Audio: slow for a moment (198 blocks a second); the output buffers covered it; cause router.` ([When the line is an alarm](#when-the-line-is-an-alarm-2026-11-05)) |

- Times are integers in µs (`_us`) and ms (`_ms`) as the watchdog keeps them; a client shows `block_max_us /
  1000` as ms with one decimal.
- Always written by a hub with this addition; a hub or transport without it writes no `audio` (clients then show
  nothing). Read-only: no action changes it; a restart clears it.
- On the hub: `hub_ctl_get_stall()` (`hub_api_stall_t`: the values and the names from audio_hub's
  `audio_hub_stall_cause_name()` / `audio_hub_tap_kind_name()`), the line `hub_api_stall_text()`; the transports
  write the JSON (hubctl's console_api).
- Next (ADR-0028 points 6 and 7, a second addition once p4-mcast's fields are written down): per stream `sound`
  (`active` / `shared` / `asleep` / `not_sent`), a `load` object, `multicast.late_blocks` / `tap_overruns`.

### When the line is an alarm (2026-11-05)

Added 2026-11-05 (`contract/p4-ctl-stall-alarm`; a request of 2026-11-05, our all-channel test on
eee3e6db): the line said `Audio: BEHIND real time (198 blocks a second): every output breaks up; cause router.` for
ONE second (one 7.7 ms block, two slow blocks in a row) while `behind_s` stayed 0, `late_blocks` 0 and every underrun
counter 0: the 25 ms DMA cushion (`dmacushion`) covered it and nothing was heard. Since then the line is the alarm
only when the hub is really behind:

- `alarm` is `true` while `blocks_per_s` is 1..198 **and** either, in the last 3 s, `behind_s`, `late_blocks`, the USB
  input's underruns or a bus's underruns grew, or `blocks_per_s` has stayed under 199 for 3 s or more (counted from
  the first reading under it). The text is then the BEHIND line, as before.
- `blocks_per_s` 1..198 without that: `alarm` `false` and the note `Audio: slow for a moment (198 blocks a second); the
  output buffers covered it; cause router.` (the cause as in the BEHIND line: of the last 10 s, else of the slowest
  block). Clients show it as a note (no alarm, no sound).
- `blocks_per_s` 0 and 199 or more: the lines and `alarm` `false` as before.
- The counters grow since start, so the rule takes their growth, not their value: one bad second at the start of the
  evening does not make every later dip an alarm.
- On the hub: hub_ctl's control task feeds `hub_api_stall_follow()` twice a second with audio_hub's `blocks_per_s`,
  `behind_s`, `late_blocks` and the underruns (`underruns` + every `tdm_underruns[]`); `hub_ctl_get_stall()` fills
  `hub_api_stall_t.followed` and `.alarm` (new at its end); `hub_api_stall_text()` takes them; the JSON writes
  `hub_api_stall_alarm()` after `text` (hubctl's console_api). A caller that leaves `followed` false (zero-filled)
  keeps the rule before 2026-11-05: 1..198 is the alarm, so a transport or test without the follower reads as before.
- Clients before this addition: the Show Player already shows the line as a warning while `behind_s` is 0; with
  `alarm` it can take the field instead. hubctl's and op-app's line is the text as it comes.

## The kit's load and each stream's sound: `status.load` (ADR-0028)

Added 2026-10-08 (`contract/control-api-load`). ADR-0028 points 4-7:
streams with the same source share one encoder, a stream of digital silence sleeps (a pre-encoded silence frame,
no encode), and a load governor keeps the sender under its margin, shedding one stream only as a last resort
(p4-mcast: [multicast.md](multicast.md) "Encode only what sounds"). The control API shows the result in one line
and per stream:

```json
"load": {"cycle_pct": 35, "margin_pct": 70, "streams_with_sound": 2, "shared": 1, "asleep": 1, "not_sent": 0,
         "lost": 0, "short": false, "saving": true,
         "text": "Kit load 35 %: 2 streams with sound, 1 shared, 1 asleep; 0 lost."}
```

At the end of `status` (after `audio`, or the field before it on a hub without the stall addition).

| Field | Meaning (net_mcast_stats_t) |
|---|---|
| `cycle_pct` | the sender's whole cycle (encoders, sends, direct copies) in % of 20 ms, the last second (`load_cycle_pct`; every build) |
| `margin_pct` | the governor's margin (`load_margin_pct`, 70 by default) |
| `streams_with_sound`, `shared`, `asleep` | of the streams sent at the last frame: those with their own encoder (the hub's or the laptop's), those sending another stream's encode, those asleep on digital silence; they add up to the streams sent |
| `not_sent` | streams the governor shed until the next plan |
| `lost` | 20 ms stream frames due and not sent since the start (`frames_lost`: the sender or the second encoder late, frames shed, encode errors) |
| `short` | the last second was above the margin (the governor pulls a lever) |
| `saving` | this build shares and sleeps (`share_sleep`, `CONFIG_HUB_MCAST_SHARE_SLEEP`; off: `shared` and `asleep` stay 0, the load is still measured) |
| `text` | ADR-0028 point 7's line (`hub_api_load_text()`): `Kit load 35 %: 2 streams with sound, 1 shared, 1 asleep; 0 lost.`, with `; 1 not sent` before the lost count when the governor shed one |

**Per stream** (at the end of each object of `status.multicast.streams[]` and `.phone_streams[]`, after `source` /
`health`): `sound` = `off` (not sent by the plan), `active`, `shared`, `asleep` or `not_sent` (`sound_all[i]`,
`hub_api_sound_name()`), and `shared_with` = the stream number whose encode it sends (1..16), 0 when not shared. A
smartphone does not see any of it: a shared or sleeping stream is the same stream on the wire.

**The sender's own counters** (at the end of `status.multicast`): `tap_overruns` (5 ms blocks the audio tap could
not hand over: the sender's ring was full, a slow sender), `late_blocks` (blocks the sender skipped, more than
100 ms behind) and `log_lines_lost` (periodic log lines the log task dropped). With `dropped_blocks` they tell a
stalled hub (`status.audio.stall`) from a slow sender.

- Always written by a hub with this addition; absent on an older hub or transport.
- `sound` is written for every listed stream, `off` included (multicast.md's table lists no name for `off`; the
  control API names it, as `source` does).
- On the hub: the fields come from `net_mcast_get_stats()`, multicast.md "Status: load and sound" (`share_sleep`,
  `sound_all`, `share_leader_all`, `load_cycle_pct`, `load_margin_pct`, `streams_with_sound` / `_shared` /
  `_asleep` / `_not_sent`, `frames_lost`, `governor_short`; p4-mcast's contract, on main 2026-10-08; the code on
  `p4-mcast/budget-share`); hub_api has the names and the line (`hub_api_sound_name()`, `hub_api_load_t`,
  `hub_api_load_text()`); hub_ctl's getter (`hub_ctl_get_load()`) follows once p4-mcast's fields are in
  net_mcast.h on main; the transports write the JSON (hubctl). Off in the build (`share_sleep` false): `saving`
  false, `shared` and `asleep` 0, every stream sent `active`.

## Listeners: the smartphones' reports (ADR-0034)

Added 2026-10-18 (`contract/hub-control-api-listeners`). ADR-0034:
the reception details leave the listener's screen, and every smartphone that plays a stream sends the hub an anonymous
**REPORT** every 10 s and once when it stops (p4-mcast's wire format: [multicast.md](multicast.md) "REPORT", type 4
on the direct-copy port, sent only to a hub whose SDP carries `a=x-report`). The hub keeps the reports in RAM and the control API gives staff the picture: per stream
how many smartphones listen, by direct copy or by the shared stream (multicast), their loss and lateness, the smartphones that
stopped reporting, and every smartphone by its random id. The admin app and the operator app build their **Listeners**
view on it; the venue check reads it instead of a listener's smartphone.

**What it counts.** Smartphones with an app that reports (ADR-0034's listener app and later). An older app plays on and
is not seen; Auracast listeners are never seen. So `status.direct.copies` (copies the hub sends) and
`listeners.totals.direct` (smartphones that say they play a copy) are two measurements of nearly the same thing: they
differ by older apps, by smartphones between two reports and by a copy that is sent but does not arrive.

**Privacy.** A report carries no personal data: a random id that the app makes for each show (not the device id,
not the smartphone's address), and reception facts only. The hub keeps the reports in RAM only, never writes a smartphone's
id to the card, the journal or the log (the show log gets per-stream totals only, p4-mcast), and forgets a smartphone
10 minutes after its last report; a restart forgets them all. The API never names a smartphone's address. No PIN is
needed to read it, as for all of `status`: there is nothing personal in it.

### The request: `GET /api/v1/listeners`

`GET /api/v1/listeners[?stream=S][&n=N]`, a read (no `X-Hub-Client` needed, not journaled), over HTTP and the
cable alike.

| Query | Meaning | Limits |
|---|---|---|
| `stream` | only this stream in `streams` and `phones` (the hub's stream number: 1..4 the broadcasts, 5..16 the smartphone-only streams); without it every stream | 1..16; empty, not a whole number or outside: `BAD_ARG`, `field` `stream`, message `stream: 1..16` |
| `n` | list at most this many smartphones in `phones` | 0..200 (`HUB_API_LSN_LIST_MAX`), 50 without it (`HUB_API_LSN_LIST_DEFAULT`); 0 = the per-stream figures only; empty, not a whole number or outside: `BAD_ARG`, `field` `n`, message `n: 0..200`. The hub never clamps it |

| Answer | When |
|---|---|
| 200 and the object below | a hub with this addition, `info.features.listeners` true |
| 501 `NOT_SUPPORTED`, message `This hub's build has no phone streams: no listener reports.` | a build without smartphone streams (`info.features.listeners` false) |
| 404 `NOT_FOUND`, message `Unknown request /api/v1/listeners.` | **an older hub** (firmware before this addition; no `features.listeners`). A client shows "This Inclusia's firmware does not report listeners yet." and keeps working |

Clients poll it at most **once a second** (a smartphone reports every 10 s; nothing in it moves faster) and only while
the Listeners view is open; it is not in `GET /events`. `status.listeners` (below) has the totals for every screen.

```json
{
  "on": true, "uptime_ms": 754000,
  "window_ms": 10000, "silent_ms": 25000, "keep_ms": 600000, "phones_max": 500,
  "totals": {"phones": 37, "direct": 30, "multicast": 7, "left": 2, "silent": 1, "known": 40,
             "reports": 1830, "rejected": 0, "dropped": 0},
  "streams": [
    {"stream": 1, "name": "Cinema INT", "phones": 14, "direct": 12, "multicast": 2, "left": 1, "silent": 0,
     "loss_pct": {"median": 0.0, "p95": 0.8}, "behind_ms": {"median": 0, "p95": 120},
     "worst": [{"id": "9f3ac210", "loss_pct": 1.2, "behind_ms": 140}, {"id": "04b1e7aa", "loss_pct": 0.4, "behind_ms": 0}]},
    {"stream": 3, "name": "Cinema AD", "phones": 0, "direct": 0, "multicast": 0, "left": 0, "silent": 0,
     "loss_pct": null, "behind_ms": null, "worst": []}
  ],
  "phones": [
    {"id": "9f3ac210", "stream": 1, "state": "playing", "path": "multicast", "reason": "full", "age_ms": 3400,
     "app": "1.0.0+52", "window_ms": 10000, "received": 500, "lost": 4, "concealed": 4, "late": 2, "loss_pct": 1.2,
     "behind_ms": 140, "output_ms": 45, "delay_ms": 150, "timing": "late_wifi", "clock": "ok", "clock_ppm": -2.1,
     "frames": 0, "captions": false, "voice": false, "screen_off": false, "reports_lost": 0}
  ],
  "listed": 1, "more": 39,
  "text": "Listeners: 37 phones (30 direct copy, 7 shared stream); 1 stopped reporting."
}
```

**The object**

| Field | Meaning |
|---|---|
| `on` | the hub takes reports now: the smartphone streams run. False: `streams` and `phones` empty, the smartphone counts of `totals` 0 (its counters `reports`, `rejected`, `dropped` keep their values), `text` the "off" line |
| `uptime_ms` | the hub's time of this answer (ms since boot), the clock of every `age_ms` |
| `window_ms` | a report's window: a smartphone reports every 10 000 ms, its counts are those of its last window (`HUB_API_LSN_WINDOW_MS`) |
| `silent_ms` | a smartphone without a report for this long counts as `silent` (25 000 ms, two and a half windows: `HUB_API_LSN_SILENT_MS`) |
| `keep_ms` | the hub forgets a smartphone this long after its last report (600 000 ms, `HUB_API_LSN_KEEP_MS`) |
| `phones_max` | the most smartphones the hub keeps (500, `HUB_API_LSN_PHONES_MAX`); a new smartphone beyond it is not kept (`dropped`) until one is forgotten |
| `totals` | over every stream, whatever `stream` asks: `phones` (state `playing`), `direct` and `multicast` (of those, by their `path`), `left`, `silent`, `known` (every smartphone kept: `phones + left + silent`), and the hub's counters since start: `reports` (taken), `rejected` (refused: malformed, an unknown version, over the rate limit), `dropped` (new smartphones not kept: the table was full). The counters never go down within a boot and wrap at 2^32 |
| `streams[]` | one object per stream, in stream order: every stream the hub sends now (0 smartphones included), then any other stream a kept smartphone names, with stream number 0 last for a stream the hub does not send (an old plan, another hub's) |
| `phones[]` | at most `n` kept smartphones in **listing order** (below), only of `stream` when asked |
| `listed`, `more` | the smartphones in `phones` and the kept smartphones of the same choice left out (`listed + more` = the kept smartphones of `stream`, or `totals.known`) |
| `text` | the operator's line (`hub_api_lsn_text()`), from `totals`: `Listeners: 37 phones (30 direct copy, 7 shared stream); 1 stopped reporting.` (`1 phone`; the part after `;` only while `silent` is not 0), `Listeners: no phone has reported yet.` (`known` 0), `Listener reports: off (the phone streams do not run).` (`on` false) |

**Each stream** (`streams[]`)

| Field | Meaning |
|---|---|
| `stream` | the hub's stream number 1..16 (as in `status.direct`, `status.phone_streams[].stream`), 0 = a stream the hub does not send |
| `name` | its name in the live profile (`[broadcast.N]` / `[phone.N]` `name`), `""` for stream 0 or a stream the profile does not name |
| `phones`, `direct`, `multicast`, `left`, `silent` | its kept smartphones by state, and of those `playing` by path (`direct + multicast <= phones`: a smartphone between two streams reports `path` `none`) |
| `loss_pct` | `{"median", "p95"}` of the `loss_pct` of its `playing` smartphones, one decimal; `null` while `phones` is 0 |
| `behind_ms` | `{"median", "p95"}` of the (signed) `behind_ms` of its `playing` smartphones; `null` while `phones` is 0 |
| `worst` | at most 3 (`HUB_API_LSN_WORST`) of its `playing` smartphones, the worst first: `{"id", "loss_pct", "behind_ms"}`; the order of the listing below; a smartphone with `loss_pct` 0.0 and `behind_ms` under +40 (`HUB_API_LSN_WORST_BEHIND_MS`, nobody hears it; a smartphone that plays earlier included) is never in it, so a healthy stream has `[]` |

Median and 95th percentile are the nearest-rank values of the sorted figures: of n values the
`ceil(n / 2)`-th and the `ceil(95 n / 100)`-th (one smartphone: both its value; 20 smartphones: the 10th and the 19th).

**Each smartphone** (`phones[]`)

| Field | Meaning (the REPORT's field: multicast.md "Reports from the smartphones: REPORT", p4-mcast) |
|---|---|
| `id` | its random id for this show (`show_id`, 32 bits), 8 lowercase hex digits; the same smartphone keeps it for the show, also when it changes language, so staff can follow one smartphone ("9f3a...") |
| `stream` | the stream it plays: the hub's number for the REPORT's group and port (0 = one the hub does not send: an old plan, another hub's) |
| `state` | `playing` (its last report is under `silent_ms` old and not its last), `left` (its last report was the one sent when it stopped: the listener stopped or closed the app), `silent` (no report for `silent_ms`, without a goodbye: the smartphone asleep, out of the Wi-Fi, the app killed) |
| `path` | how the sound came in its last window: `direct` (the direct copy), `multicast` (the shared stream), `none` (nothing played: between two streams) |
| `reason` | why (the REPORT's `reason`, the names of `np_direct_reason_name()`): `none` for `direct`; else the hub's last answer to the smartphone: `full` (the hub is full, the app asks again soon), `not_local` (the smartphone is not on the hub's network), `unknown_stream` (the hub does not send this stream), `off` (direct copies off on the hub), `version` (the hub does not know this app's version), `on_request` (the smartphone stopped its copy), `expired` (the copy stopped without renewals), `replaced` (another socket of the smartphone took it); or the app's own state: `no_offer` (the hub offers no direct copies: no `a=x-direct`), `app_off` (direct copies off in this app), `asking` (asked, no answer yet), `not_arriving` (accepted, but no copy arrives), `no_answer` (the hub does not answer); `unknown` for a code this hub does not know (a newer app) |
| `age_ms` | since its last report |
| `app` | the listener app's version as it reports it (printable ASCII, at most 15 characters, e.g. `1.0.0+52`; `""` when none) |
| `window_ms` | the window of the counts below (10 000 normally; shorter for a REPORT sent early, on a change of path or the last one) |
| `received`, `lost`, `concealed`, `late` | packets of its last window: arrived (late ones included, duplicates not), never arrived, 20 ms frames the smartphone filled in, arrived after their playout time |
| `loss_pct` | the sound it missed in its last window: `100 * (lost + late) / (received + lost)`, one decimal, 0.0 when the window had no packets; computed by the hub (`hub_api_lsn_loss_pml()`, in per mille, rounded half up) |
| `behind_ms` | signed: how much later than the presentation time it plays, negative = earlier (`timing` `early`), 0 = on time or without a presentation time |
| `output_ms` | the smartphone's audio output latency (Bluetooth headphones add 150-250 ms), -1 = not measured yet |
| `delay_ms` | the playout delay it uses now (150 ms by default, about 500 ms with the screen off) |
| `timing` | its presentation state: `off` (no presentation time), `on_time`, `late_wifi` (the Wi-Fi needs more than P), `late_output` (the output alone takes nearly all of P), `measuring` (the output latency not measured yet), `early` (its own adjustment beyond what the smartphone holds), `unknown` |
| `clock` | the Inclusia clock as the smartphone measures it: `ok`, `off` (the hub's audio clock is beyond what the smartphone follows: a hub problem, ADR-0015 / listener-app.md 4.13), `unknown` (its first 10 s) |
| `clock_ppm` | the hub's audio clock against the smartphone's in ppm, one decimal (+ = the hub runs fast); `null` = not measured yet. The same few ppm on every smartphone is the hub; one smartphone far off is that smartphone |
| `frames` | the direct copy's 20 ms frames per packet (1..3), 0 on the shared stream |
| `captions`, `voice`, `screen_off` | captions shown, captions read aloud (ADR-0026), the smartphone's screen off |
| `reports_lost` | REPORTs of this smartphone that never reached the hub (gaps in their numbers, `hub_api_lsn_tag_gap()`) since the hub first kept it: the Wi-Fi's way back from the smartphone |

**Listing order** (`phones[]` and `worst`): `playing` smartphones first, the worst first: the higher `loss_pct` (per
mille), then the higher (signed) `behind_ms`, then the lower id; then `silent` smartphones, the most recent report first; then
`left` smartphones, the most recent first. Equal smartphones (the same id twice, which a random 32-bit id makes very rare)
keep the hub's table order. So `?n=10` gives the ten smartphones staff need to look at.

- The figures are the smartphones' last windows, not an average since the start: a smartphone that lost 3 % one minute ago
  and nothing since shows 0.0. The show log keeps the per-stream totals over the show (p4-mcast).
- `streams[].phones` add up to `totals.phones` without `stream`; `listed <= n`.
- A smartphone that reports again after `silent` or `left` is `playing` again, with the same id.

### `status.listeners`

At the end of `status` (after `load`, or the field before it on a hub without the earlier additions), the totals
for every screen and the Show Player's kit panel, from the same table:

```json
"listeners": {"on": true, "phones": 37, "direct": 30, "multicast": 7, "silent": 1,
              "text": "Listeners: 37 phones (30 direct copy, 7 shared stream); 1 stopped reporting."}
```

Its fields are `listeners.on` and `listeners.totals` `phones`, `direct`, `multicast`, `silent` and `text` of the same
moment. Written by every hub with this addition (with `on` false and zeros in a build without smartphone streams);
absent on an older hub or transport.

`info.features.listeners` (at the end of `features`): `GET /api/v1/listeners` answers 200. A client opens its
Listeners view only when it is true, and treats a missing flag as an older hub (404).

### On the hub (C)

`hub_api` (host-tested, `hub_api_lsn.c`) has the rules: the smartphone as the hub keeps it (`hub_api_lsn_phone_t`),
its state (`hub_api_lsn_state()`), loss (`hub_api_lsn_loss_pml()`), the per-stream figures and totals
(`hub_api_lsn_aggregate()` into a `hub_api_lsn_view_t`), the listing order (`hub_api_lsn_list()`), the query
(`hub_api_lsn_query()`), the names (`hub_api_lsn_path_name()`, `_reason_name()`, `_timing_name()`,
`_clock_name()`, `_state_name()`), the id, the per-mille figure and the ppm as text (`hub_api_lsn_id_hex()`,
`hub_api_lsn_pct()`, `hub_api_lsn_ppm()`), the missed REPORTs (`hub_api_lsn_tag_gap()`) and the line
(`hub_api_lsn_text()`). The smartphone table is p4-mcast's (net_mcast takes the REPORTs and keeps the smartphones in RAM;
ADR-0034 point 3; its callback names the stream as an index into the hub's list, -1 = not sent, which is stream 0
here); `hub_ctl_get_listeners()` copies it under net_mcast's lock and the transports write the JSON (hubctl's
console_api, p4-web). The numbers of `path`, `reason`, `timing` and `clock` are the REPORT's
(`contract/multicast-wire-format-report`): reason 0 `none`, 1..8 the direct copy's `REFUSED` / `STOPPED` codes,
16..20 the app's states; `hub_api_lsn_reason_t` has the same numbers.

Implemented 2026-10-19 (`p4-ctl/listeners`, with p4-mcast's `p4-mcast/listener-reports`):
- p4-mcast's getter `net_mcast_get_reports(hub_api_lsn_phone_t *out, size_t max, net_mcast_reports_t *c)` copies
  the kept smartphones (stream as the hub's number 1..16, 0 = not sent) and gives `on`, the counters `reports`,
  `rejected`, `dropped`, the moment `now_ms` and the streams sent (`sent[1..16]`): hub_api's
  `hub_api_lsn_source_t`.
- `hub_ctl_listeners_supported()` is `info.features.listeners`: the build has the smartphone streams
  (`CONFIG_HUB_MULTICAST`) **and** net_mcast's REPORT table, switched on by its Kconfig `HUB_MCAST_REPORTS` (bench
  variant `mcastreports`; **off by default** until the bench has tested it). Without it
  `GET /api/v1/listeners` answers 501 `NOT_SUPPORTED` with the message above and `status.listeners` is written with
  `on` false and zeros.
- `hub_ctl_get_listeners(stream, n, out)` builds the whole answer (`hub_api_lsn_answer_t`, about 12 KB, the
  caller's; every smartphone and each stream's `worst` copied out, the names of the live profile's enabled streams):
  the transport checks the query with `hub_api_lsn_query()` first and writes each field of the table above from it
  (`phones[]` = `phone[0..listed)`, `streams[]` = the `shown` entries 1..16 then 0, `worst[s][0..worst_n)`).
  `hub_ctl_get_listeners_summary()` gives `status.listeners` in one pass (`hub_api_lsn_summary_t`).
- The pure rules are host-tested against a fake getter on the contract's table (test_lsn.c, the same smartphones and
  answers as `sim_listeners.answer()`); `hub_api_lsn_list()` inserts in order (500 smartphones, `n=200` in a few ms).

## The Auracast chain: path latency, channel map, transmitter health

Added 2026-10-24 (`contract/hub-api-chain`; our task of 2026-10-24: the film's sound through the
whole chain to Auracast and the smartphones with the delay measured, and a clean choice of radio channels
coordinated by the P4). Three additions, all by addition:

1. **The Auracast path's latency** ([`auracast_latency`](#the-auracast-paths-latency-auracast_latency)): the
   bench measures how long the sound takes from the hub's USB input to an Auracast receiver and sets it; the
   hub holds the Auracast path to the presentation time T with it (ADR-0015) instead of its built-in estimate.
2. **The Bluetooth channel map** ([`chan_map`](#the-bluetooth-channel-map-chan_map)): the 2.4 GHz Wi-Fi channels
   to avoid near the seats; the hub turns them into one Bluetooth LE data channel map for every S31.
3. **Each transmitter's slots and map in the status**
   ([`transmitters[].status`](#the-transmitters-slots-and-map-transmittersstatus)): level, silence, clipping and
   input per broadcast slot, and the map each S31 uses, from the S31's STATUS (link-protocol.md, 2026-10-24).

Both settings are **kit settings**: they belong to the kit and the hall, not to a film, so they are not in the
show profile. The hub keeps them in a file of its own on the card ([kit.ini](#the-settings-the-hub-writes-kitini))
and applies them again at every start. Neither touches the P4's Wi-Fi chip: the map comes from the setting, never
from a radio scan on the P4 (ADR-0005).

`info.features` gets `"auracast_latency": true` and `"chan_map": true` at its end (after `listeners`) on a hub
that has the two actions; an older hub answers them `NOT_FOUND` (`Unknown action.`).

### The settings the hub writes: `kit.ini`

`/sdcard/kit.ini`, written **by the hub** (unlike `control.ini`, which only the operator writes), read once at
start:

```ini
; Inclusia kit settings, written by the hub (docs/control-api.md "The Auracast chain").
; The hub rewrites this whole file when a setting changes: lines it does not know are not kept.
[auracast]
path_latency_us = 131000
[radio]
avoid_wifi = 1,6
```

| Section, key | Value | Without it |
|---|---|---|
| `[auracast] path_latency_us` | the measured Auracast path latency in µs, 20000..1000000 ([below](#the-auracast-paths-latency-auracast_latency)) | the built-in estimate (125.5 ms, p4-audio's `AUDIO_HUB_AURACAST_LATENCY_US_EST`) |
| `[radio] avoid_wifi` | the 2.4 GHz Wi-Fi channels to avoid: numbers 1..13 separated by commas, or empty ([below](#the-bluetooth-channel-map-chan_map)) | none avoided: all 37 Bluetooth data channels |

- **Rules of the file** (as `control.ini`'s, storage.md): sections and keys lowercase, one `key = value` per
  line, spaces around `=` and CRLF line ends allowed, a UTF-8 BOM skipped, lines starting with `;` or `#` are
  comments, other sections and keys ignored. At most 1024 bytes (`HUB_API_KIT_MAX_BYTES`): a larger file is not
  read at all. A value that breaks its rule, or a key set twice, is not used (the hub logs
  `kit.ini line N: <the rule>` and uses the default); the other key still counts.
- **The hub writes it** when an action changes a setting, the whole file at once with both keys
  (`hub_api_kit_format()`), atomically as profiles are written (storage.md "Atomic writes"; the card, not the
  P4's flash, so it is allowed on air). A key whose setting is the default is written empty
  (`path_latency_us =`, `avoid_wifi =`).
- **No card, or a card that cannot be written:** the action still applies the setting for this boot and answers
  `"stored": false`; the setting is lost at the next start. Front ends say so ("Applied, not saved: no microSD
  card").
- The operator may edit the file on a PC while the hub is off; a changed file counts at the next start.
- The file I/O is sdstore's (`hub_storage` of 2026-10-24); its format and rules are this
  contract's: `hub_api_kit_parse()`, `hub_api_kit_format()`, host-tested.

### The Auracast path's latency: `auracast_latency`

The time from a sample's arrival over USB to its sound in an Auracast receiver (p4-audio's
`AUDIO_HUB_PATH_AURACAST`). With the presentation time T on, the hub delays the Auracast feed by
`T - latency`, so a wrong latency puts Auracast listeners off the picture by the error. The built-in value is an
**estimate** (125.5 ms: USB 13 + P4 DMA 15 + S31 ring 20 + LC3 12.5 + encode 15 + transport 10 + presentation
delay 40); the bench measures the real one (research `s31-auracast-20261024/latency-measurement.md`) and sets it:

`POST /api/v1/action/auracast_latency` with `us` (and `confirm`):

| Field | |
|---|---|
| `us` | `0` = back to the built-in estimate, or the measured latency in µs, **20000..1000000** (20 ms to 1 s); anything else `BAD_ARG` (`field` `us`, message `us: 0 (the estimate) or 20000..1000000`) |
| `confirm` | on air, while T is on and the value moves the Auracast delay |

- **Guard** (a row of [Guards](#guards)): SETUP yes; ON AIR **confirm, if heard**: T is on and the latency in use
  changes (`confirm_text` from `hub_api_latency_confirm_text()`, e.g. `Applying moves the Auracast sound 5.5 ms
  earlier: Auracast listeners hear a short jump.`); with T off nothing is heard and no confirmation is needed;
  SHOW: refused (`SHOW_MODE`).
- **Effect:** at once (hub_ctl's control task, within half a second): p4-audio's
  `audio_hub_set_path_latency_us(AUDIO_HUB_PATH_AURACAST, us)`; while T is on the Auracast feed moves to its new
  delay with the delay line's crossfade (a jump by the difference). Stored in `kit.ini` and set again at every
  start. The smartphones and the kit's speaker do not change.
- **Answer:** `{"ok": true, "latency_us": 131000, "source": "measured", "stored": true}`: the latency in use now
  (the estimate after `us=0`), its source and whether `kit.ini` holds it.
- Journaled: `cable hubctl auracast_latency us=131000 confirm=1 -> OK`.

**`status.presentation`** gets, at its end (after `announced_ms`), each path's figures from p4-audio's
`audio_hub_get_presentation()` (the fields its request of 2026-10-01 asked for):

```json
"presentation": {"presentation_ms": 500, "announced_ms": 468,
  "auracast": {"latency_us": 131000, "source": "measured", "stored": true, "delay_us": 369000, "late_us": 0},
  "local": {"latency_us": 41500, "source": "reported", "delay_us": 458500, "late_us": 0},
  "changing": false}
```

| Field | Meaning |
|---|---|
| `auracast`, `local` | the Auracast path (S31s to earbuds and hearing aids) and the kit's speaker (local output) |
| `.latency_us` | the path's latency the hub uses (USB input to sound) |
| `.source` | `estimate` (the built-in value), `measured` (set by `auracast_latency` or `kit.ini`), `reported` (set by the hub's own part: the local output's monitor_out reports its ring and codec) |
| `auracast.stored` | `kit.ini` holds the value in use (false for the estimate, or when the card could not be written) |
| `.delay_us` | the delay the hub adds now: `T - latency` in whole frames; 0 while T is off or the path is slower than T |
| `.late_us` | how much later than T the path plays when it is slower than T (its latency above T), else 0: show it as a warning |
| `changing` | a crossfade to new delays is still running |

`auracast`, `local` and `changing` are written together or not at all (an older hub writes only the first two
fields). A front end shows "Auracast: 131.0 ms measured (delay 369 ms)" and warns on `late_us`.

### The Bluetooth channel map: `chan_map`

Each S31 sends its broadcasts' periodic advertising and BIGs on the Bluetooth LE data channels 0..36. A busy
2.4 GHz Wi-Fi access point near the seats covers about 10 of them and costs Auracast listeners lost frames; the
S31 can be told to leave those channels out (link-protocol.md SET_CHAN_MAP). The research (`channels-coexistence.md`
section 5) gives the rules this setting follows:

- **One map for every S31** of the kit (no per-board split: it does not help and costs more collisions between
  our own boards).
- **Exclude only strong Wi-Fi channels heard at the seats**, by the "standard" margin: every Bluetooth data
  channel whose centre is within 11 MHz of the Wi-Fi channel's centre (2407 + 5n MHz) is left out:

  | Wi-Fi | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 | 13 |
  |---|---|---|---|---|---|---|---|---|---|---|---|---|---|
  | Bluetooth data channels left out | 0-9 | 1-11 | 4-13 | 6-16 | 9-18 | 11-21 | 13-23 | 15-26 | 18-28 | 20-31 | 23-33 | 25-36 | 28-36 |

  (Bluetooth data channel *i* is at 2404 + 2*i* MHz for *i* 0..10 and 2428 + 2(*i* − 11) MHz for *i* 11..36.)
- **At least 15 channels stay** (`HUB_API_CHAN_MIN`, the S31's own floor `LINK_CHAN_MAP_MIN_USED`): a setting that
  leaves fewer is refused. **22 or more** are recommended (`HUB_API_CHAN_GOOD`): fewer is accepted but
  `crowded` (more collisions between our transmitters). Wi-Fi 1 alone leaves 27, 1 + 6 leave 16, 1 + 6 + 11
  only 5 (refused: avoid only the strongest).
- The three primary advertising channels (37, 38, 39) are never left out.

`POST /api/v1/action/chan_map` with `avoid_wifi`:

| Field | |
|---|---|
| `avoid_wifi` | the Wi-Fi channels to avoid, numbers 1..13 separated by commas (`1,6`; spaces allowed, any order, each once), or empty = none (all 37). Else `BAD_ARG` (`field` `avoid_wifi`): `avoid_wifi: Wi-Fi channels 1..13, separated by commas`, `avoid_wifi: Wi-Fi 6 twice`, or for too few channels `Avoiding Wi-Fi 1, 6 and 11 leaves 5 Bluetooth channels; at least 15 are needed.` (a front end adds the advice: avoid only the strongest Wi-Fi channels near the seats) |

- **Guard:** SETUP yes; ON AIR **yes** (nothing heard changes now); SHOW refused (`SHOW_MODE`: set it between
  shows).
- **Effect:** stored in `kit.ini` and handed to the S31 links (p4-link's hub_link): each S31 gets SET_CHAN_MAP in
  its start-up sequence and again whenever its STATUS shows another map; **a running broadcast keeps its map**:
  while a board is on air the map waits (`NEXT_START`) and is taken when its broadcasts next start from idle
  (STOP then START, a restart of the S31 or of the hub). The status shows whether every transmitter took it
  (`applied`). An S31 without channel-map support (older firmware) keeps all 37.
- **Answer:** `{"ok": true, "channels": 16, "crowded": true, "stored": true}`.
- Journaled: `lan 192.168.50.20 op-app-admin/0.9 chan_map avoid_wifi=1,6 -> OK` (`avoid_wifi=` for none).
- **Who chooses the channels.** The operator, from the venue's Wi-Fi: the admin app (op-app) may scan the 2.4 GHz
  networks **at a seat** (the smartphone's own Wi-Fi scan) and propose the channels of networks heard above about
  −80 dBm there, which the operator confirms and sends with this action. A later addition may take the scan itself
  (signal per channel, the wide margin for networks above about −55 dBm, lamps on 802.15.4); v1 takes only
  `avoid_wifi`.

**`status.chan_map`**, at the end of `status` (after `listeners`):

```json
"chan_map": {"avoid_wifi": [1, 6], "channels": 16, "map": "0004c0ff1f",
             "excluded": [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21],
             "crowded": true, "stored": true, "applied": "waiting",
             "text": "Bluetooth channels: 16 of 37, avoiding Wi-Fi 1 and 6 (fewer than 22: more collisions between the transmitters). The transmitters take it at their next start."}
```

| Field | Meaning |
|---|---|
| `avoid_wifi` | the setting: Wi-Fi channels, ascending; `[]` = none |
| `channels` | Bluetooth data channels the map leaves in use, 15..37 |
| `map` | the map as 10 lowercase hex digits, byte 0 first, as SET_CHAN_MAP carries it (bit *i* of the 40 = channel *i*); all 37 = `ffffffff1f` |
| `excluded` | the data channels left out, ascending; `[]` for all 37 |
| `crowded` | `channels` below 22 |
| `stored` | `kit.ini` holds this setting (false: no card or a failed write; true also for "none" once written) |
| `applied` | `all`: every transmitter that reports a map uses this one; `waiting`: at least one uses another map or holds this one for its next start; `unknown`: no transmitter reports a map (no link, or older S31 firmware) |
| `text` | the operator's line, `hub_api_chan_map_text()`: `Bluetooth channels: all 37 (no Wi-Fi channel avoided).`, `Bluetooth channels: 27 of 37, avoiding Wi-Fi 1.`, plus ` The transmitters take it at their next start.` while `waiting` |

### The transmitters' slots and map: `transmitters[].status`

From the S31's STATUS fields appended on 2026-10-24 (link-protocol.md "STATUS"), at the end of each
`transmitters[].status` object (after `slots`):

```json
"status": {"...": "as before", "slots": [{"state": "on_air", "sent": 1200, "late": 0}],
  "chan_map": {"map": "0004c0ff1f", "channels": 16, "pending": false, "hci": 0, "venue": true},
  "level_window_ms": 1000,
  "health": [
    {"slot": 0, "broadcast": 1, "source": 0, "input": "locked", "state": "ok", "rms_dbfs": -20.1, "peak_dbfs": -9.3,
     "silent": false, "digital_zero": false, "clipping": false, "not_fed": false, "clips": 0}
  ]}
```

| Field | Meaning |
|---|---|
| `chan_map` | the map this S31 **uses**: `map` and `channels` as in `status.chan_map`; `pending`: a map from the hub waits for its next start; `hci`: the controller's status of the last map given (0 = taken); `venue`: `map` equals `status.chan_map.map`. `null` when the S31 does not report one (older firmware: STATUS without the fields) |
| `level_window_ms` | the window the level figures cover (e.g. 1000); 0 when not reported |
| `health[]` | one per **broadcast slot** of this S31 (`slot` 0..5 = the index of `slots[]` and of the profile's `slot` on this board; a board may carry up to 6), `[]` when the S31 reports none |
| `.broadcast` | the profile's broadcast (1..4, the N of `[broadcast.N]`) on this board and slot, or `null` |
| `.source` | the input channel that feeds the slot (TDM slot 0..3 or I2S channel 0..1), `null` = not fed |
| `.input` | that input's lock: `no_clock`, `locking`, `locked` (as `status.input`) |
| `.state` | one word for the screen, the first that applies: `not_fed` (no encoder: the slot sends silence frames), `no_input` (the input is not locked), `silent` (RMS under −60 dBFS for the whole window, or only zeros), `clipping` (a full-scale sample in the window), else `ok` (`hub_api_tx_health_state()`) |
| `.rms_dbfs`, `.peak_dbfs` | over the window, one decimal; −120 = digital silence |
| `.silent`, `.digital_zero`, `.clipping`, `.not_fed` | the S31's flags (`LINK_HEALTH_*`) |
| `.clips` | full-scale samples since the input started |

- These are **what the S31 receives**, next to `broadcasts[]`' meters (what the hub sends): a broadcast loud on
  the hub and `silent` on its S31 points to the wires between them (the TDM bus).
- A board without a STATUS (`status` `null`) has none of them; an older S31 sends STATUS without the appended
  fields: `chan_map` `null`, `level_window_ms` 0, `health` `[]`.
- The transports write them from `hub_link_get()`'s `link_status_t` (no hub_ctl call); hub_api gives the names
  and the word: `hub_api_tx_input_name()`, `hub_api_tx_health_state()`, `hub_api_tx_health_state_name()`,
  `hub_api_dbfs_x10()`, `hub_api_chan_map_hex()`, `hub_api_broadcast_at()`.

### On the hub (C)

- `hub_api` (host-tested, `hub_api_chain.c`, suite `hub_api`): `HUB_API_LATENCY_US_MIN` / `_MAX`,
  `hub_api_latency_ok()`, `hub_api_latency_confirm_text()`, `hub_api_path_source_t` and
  `hub_api_path_source_name()`, `hub_api_path_t` and the fields at the end of `hub_api_presentation_t`;
  `HUB_API_CHAN_MAP_LEN`, `HUB_API_CHAN_MIN`, `HUB_API_CHAN_GOOD`, `hub_api_wifi_excluded()`,
  `hub_api_chan_map_from_wifi()`, `hub_api_wifi_parse()`, `hub_api_wifi_list_text()`, `hub_api_chan_map_t`,
  `hub_api_chan_map_set()`, `hub_api_chan_map_count()`, `hub_api_chan_map_hex()`, `hub_api_chan_map_applied()`
  (`hub_api_chan_applied_t`, `hub_api_chan_applied_name()`), `hub_api_chan_map_text()`; `hub_api_kit_t`,
  `hub_api_kit_parse()`, `hub_api_kit_format()`; the transmitters' words above; `HUB_API_CMD_AURACAST_LATENCY`,
  `HUB_API_CMD_CHAN_MAP`, `HUB_API_ACT_AURACAST_LATENCY`, `HUB_API_ACT_CHAN_MAP`, and `hub_api_req_t.us` /
  `.list` at its end (the transport passes `avoid_wifi` as text: `list`).
- `hub_ctl` (p4-ctl, after this contract): the two actions in `hub_ctl_do()`; `kit.ini` read in `hub_ctl_init()`
  and the latency handed to audio_hub by the control task; `hub_ctl_get_presentation()` fills the path fields;
  `hub_ctl_get_chan_map_setting(hub_api_chan_map_t *)` for `status.chan_map`; for the links,
  `uint32_t hub_ctl_get_chan_map(uint8_t map[HUB_API_CHAN_MAP_LEN])`: the map to send (all 37 without a
  setting), from any task, never blocking, valid from `hub_ctl_init()` on (before `hub_link_start()`), returning a
  number that grows with every change; and, once p4-link offers `hub_link_set_chan_map()`,
  hub_ctl hands it every map itself (in `hub_ctl_init()`, before the first start-up sequence, and on every change).
- **Four slots a bus** (p4-audio's s31tdm, our Option A): `hub_api_slot_of()`, `hub_api_profile_routes_slots()`
  and `hub_api_build_map_slots()` take the hub's slots a bus (`audio_hub_bus_slots()`: 2 stereo I2S, 4 TDM). With 4,
  and p4-audio's router with bus slots 2-3 (`ROUTER_TDM_SLOTS`, `router_map_from_profile_slots()`), a broadcast on
  slot 2 or 3 plays there; otherwise they are exactly `hub_api_output_of()` / `hub_api_profile_routes()` /
  `hub_api_build_map()`. Live routes, the routing check and local listening stay on slots 0 and 1 for now.

## The hub's address and restart

Added 2026-10-26 (`contract/hub-api-hub-address`; the decision of 2026-10-26 "fixed hub address to
settings", and an older request for a restart command). The operator chooses a fixed address for the
hub in the operator web page and the admin app, so a show hub needs no DHCP server (bench step 4 B2: 1 boot in 35
got no DHCP address), and restarts the hub from the app to use it. Four additions, all by addition:

1. **`info.venue`** gets the five `control.ini` keys of the address, with their source and line
   ([below](#the-setting-infovenue)).
2. **`status.network`**: how the hub takes its address this boot and the address it has now
   ([below](#the-address-now-statusnetwork)).
3. **`hub_address`**, a change: writes the five keys to `control.ini` (sdstore's
   `hub_storage_set_hub_address()`, storage.md "The hub's address"); **they count from the hub's next start**
   ([below](#the-change-hub_address)).
4. **`restart`**, a change: the hub answers, then restarts about 1 s later ([below](#restart)).

Both changes are **refused while a film plays** (no storage writes, nothing that stops the sound,
during a film; the same "between films" rules as the [names in show mode](#names-between-films-in-show-mode-u16):
the Show Player's report and 2 s of silence on the USB input) and **in show mode**. With nothing set the hub takes
its address exactly as before (the build's way).

`info.features` gets `"hub_address"` and `"restart"` at its end (after `chan_map`, or after the last flag the hub
writes). `hub_address` is `true` on a hub with the action and a network (a build with the smartphone streams'
Ethernet), `false` on one without a network (the action then answers `NOT_SUPPORTED`); `restart` is `true` on a
hub with the action. An older hub writes neither and answers both actions `NOT_FOUND` (`Unknown action.`).

### The setting: `info.venue`

The five keys of [storage.md "The hub's address"](storage.md#the-hubs-address), after `url` in `info.venue` and in
its `source` and `line` objects, in this order:

```json
"venue": {
  "wifi_name": "Cinema Wi-Fi", "name": "EcoFrames", "url": "http://ecoframes.gr",
  "hub_address": "192.168.50.20", "hub_netmask": "255.255.255.0", "hub_gateway": "0.0.0.0", "hub_dhcp": "off",
  "hub_dhcp_wait": 0,
  "source": {"wifi_name": "default", "name": "control.ini", "url": "default", "hub_address": "control.ini",
             "hub_netmask": "control.ini", "hub_gateway": "control.ini", "hub_dhcp": "control.ini",
             "hub_dhcp_wait": "control.ini"},
  "line": {"wifi_name": 0, "name": 16, "url": 0, "hub_address": 21, "hub_netmask": 0, "hub_gateway": 0,
           "hub_dhcp": 0, "hub_dhcp_wait": 0}
}
```

| Field | Meaning |
|---|---|
| `hub_address`, `hub_netmask`, `hub_gateway` | dotted quads as read at this start (`hub_gateway` `0.0.0.0` = none); `""` when not set or refused |
| `hub_dhcp` | `off` (this address at once, no DHCP) or `first` (DHCP first, this address after `hub_dhcp_wait` seconds without one); `""` when not set or refused |
| `hub_dhcp_wait` | seconds, 2..120, with `first`; 0 otherwise |
| `source.<key>` | the same word for all five (they count together or not at all): `default` (not set: the build's way), `control.ini` (set and taken), `invalid` (a key was refused, set twice, or the file is over 4 KB: **all five are ignored**, the build's way) |
| `line.<key>` | `control.ini` with `source` `control.ini`: `hub_address`'s line in `line.hub_address`, 0 for the other four (the hub reports one line); `invalid`: the refused line under the refused key's name, 0 for the others (all 0 when the whole file was refused); `default`: 0 |

- **Read once at start**, like the other venue keys: after a `hub_address` action `info.venue` still shows what
  was read at this start; the saved setting is `status.network.next_start`.
- A front end warns on `invalid`: "control.ini line 21: the hub's address was refused; the build's way is used".
- On the hub: `hub_ctl_get_venue()` (sdstore's `hub_storage_venue_t`: `hub_ip`, `hub_netmask`, `hub_gw`,
  `hub_dhcp`, `hub_dhcp_wait_s`, `hub_addr_src`, `hub_addr_line`, `hub_addr_key`); the keys
  `hub_api_hub_addr_key()`, the values `hub_api_ipv4_text()` and `hub_api_hub_dhcp_name()`.

### The address now: `status.network`

At the end of `status` (after `chan_map`, or after the last field the hub writes):

```json
"network": {"mode": "fixed", "link_up": true, "address": "192.168.50.20", "netmask": "255.255.255.0",
            "gateway": "0.0.0.0", "from": "setting", "since_ms": 2840, "dhcp_wait": 0,
            "next_start": null,
            "text": "Address 192.168.50.20, the fixed address from the settings."}
```

| Field | Meaning |
|---|---|
| `mode` | how the hub takes its address **this boot**: `build` (this firmware's fixed address), `dhcp` (this firmware asks a DHCP server), `fixed` (the setting, `hub_dhcp = off`), `dhcp_first` (the setting, `hub_dhcp = first`), `off` (a build without a network) |
| `link_up` | the Ethernet cable is connected and up |
| `address`, `netmask`, `gateway` | what the interface has now, dotted quads; `""` while it has none (no link, or no DHCP answer yet) |
| `from` | where that address came from: `dhcp` (a DHCP lease), `setting` (the fixed address of `control.ini`), `build` (this firmware's fixed address), `none` (no address) |
| `since_ms` | when the interface took this address (ms since boot, within half a second); 0 while it has none |
| `dhcp_wait` | with `dhcp_first`: the seconds the hub waits for DHCP; 0 otherwise |
| `next_start` | `null`, or the address the hub takes **from its next start** after a `hub_address` action this boot: `{"mode", "address", "netmask", "gateway", "dhcp_wait"}` as in the [answer](#the-change-hub_address) |
| `text` | the operator's line, `hub_api_net_text()`: `Address 192.168.1.34 from the DHCP server.`, `Address 192.168.50.10, this firmware's fixed address.`, `No address yet: waiting for a DHCP server.`, `No network: the Ethernet cable is not connected.`, `This firmware has no network.`; with `next_start` it adds ` From the next start: 192.168.50.20 (fixed). Restart the hub to use it.` (or `... the build's way ...` after a clear) |

- `mode` is what the setting (or the build) asks; `from` is what happened. They differ when DHCP answered in
  `dhcp_first` (`from` `dhcp`), and, until the firmware's network part takes the setting (p4-mcast's
  `net_mcast_set_address()`), a `fixed` setting still runs the build's way (`from` `build` or `dhcp`).
- A front end that follows the hub to its new address uses `next_start.address` (or the `hub_address` answer), and
  `address` when it reconnects.
- On the hub: `hub_ctl_get_network()` (a `hub_api_net_t`), filled by hub_ctl's control task twice a second from
  esp_netif and the venue setting (p4-mcast's getter of the address state replaces esp_netif once it exists).

### The change: `hub_address`

`POST /api/v1/action/hub_address` with the PIN rules of every change (`X-Hub-Client`; `X-Hub-Pin` unless the
control is open to the LAN):

| Field | |
|---|---|
| `address` | the hub's IPv4 address, a dotted quad (four numbers 0..255 without leading zeros, e.g. `192.168.50.20`); required unless `clear=1` |
| `netmask` | a contiguous mask `255.0.0.0` .. `255.255.255.252`; empty or absent = `255.255.255.0` |
| `gateway` | `0.0.0.0` = none, or an address of the hub's subnet other than `address`; empty or absent = none |
| `dhcp` | `off` (this address at once, no DHCP; empty or absent = `off`) or `first` (ask DHCP first, this address after `dhcp_wait` seconds without one) |
| `dhcp_wait` | with `dhcp=first`: 2..120 seconds, empty or absent = 8; ignored with `off` |
| `clear` | `1`: remove the setting (the build's way from the next start; the other fields are ignored); `0`, empty or absent: set it |

The rules are sdstore's (storage.md "The hub's address", `hub_storage_hub_addr_check()`): the address not
`0.x.x.x`, `127.x.x.x`, `169.254.x.x`, `224.0.0.0` and above, nor the subnet's network or broadcast address; the
gateway by the same rule inside the subnet. Checked in this order (the first refusal answers): `clear`, `address`,
`netmask`, `gateway`, `dhcp`, `dhcp_wait`, then the address against the mask and the gateway against both.

- **Guard** (a row of [Guards](#guards)): SETUP yes; ON AIR **yes** (nothing heard changes now); SHOW refused
  (`SHOW_MODE`); and in every state refused **while a film plays** (`FILM_PLAYING`, below).
- **Effect:** the five lines in `/sdcard/control.ini` (only those; every other line, the PIN included, stays byte
  for byte; atomic), and `status.network.next_start`. **Nothing changes now**: the network is set up once at
  start. When the file already says so, nothing is written and the answer is the same.
- **Answer** (200): what the hub uses **from its next start**:

  ```json
  {"ok": true, "mode": "fixed", "address": "192.168.50.20", "netmask": "255.255.255.0", "gateway": "0.0.0.0",
   "dhcp_wait": 0, "applies": "next_start",
   "text": "Saved: from its next start the hub uses 192.168.50.20 (no DHCP). Restart the hub to use it."}
  ```

  | Field | |
  |---|---|
  | `mode` | `fixed`, `dhcp_first`, or after `clear=1` the build's way: `build` (this firmware's fixed address) or `dhcp` |
  | `address`, `netmask`, `gateway` | the address it takes (`dhcp_first`: the one it falls back to; `build`: this firmware's); `""` for `dhcp` (a DHCP server decides) |
  | `dhcp_wait` | with `dhcp_first` the seconds; 0 otherwise |
  | `applies` | `next_start` (the only value today: a later hub might apply a change at once and say `now`) |
  | `text` | the operator's line (`hub_api_hub_addr_saved_text()`): `Saved: from its next start the hub asks a DHCP server first and uses 192.168.50.20 if none answers within 8 s. Restart the hub to use it.`, `Cleared: from its next start the hub takes this firmware's fixed address 192.168.50.10. Restart the hub to use it.` / `... asks a DHCP server for its address. ...` |

  The operator page offers "Open Inclusia at `<address>` after the restart"; EcoFrames Admin and the Show Player
  switch their saved kit address after asking; hubctl prints it. With `mode` `dhcp` there is no address to follow:
  the apps say so (find the hub by its name or on the touchscreen).
- **Errors**, each naming what refused:

  | `error` | When; `field` / `rule` / `message` |
  |---|---|
  | `BAD_ARG` (400) | a field breaks its rule: `field` = `address`, `netmask`, `gateway`, `dhcp`, `dhcp_wait` or `clear`, `message` its rule (`hub_api_hub_addr_rule_text()`), e.g. `address: the hub's IPv4 address a.b.c.d; not 0.x, 127.x, 169.254.x, 224.0.0.0 and above, nor the subnet's first or last address` |
  | `SHOW_MODE` (409) | in show mode: `Show mode is on: leave show mode first.` |
  | `FILM_PLAYING` (409) | a film plays: `rule` `film` (`A film is playing or starts within 10 s: change the hub's address between films.`) or `sound` (`The USB input carries sound: change the hub's address between films.`) |
  | `NO_CARD` (503) | no microSD card (`There is no microSD card in the hub: the address cannot be saved.`), a card that cannot be written (`HUB_API_CARD_READ_ONLY_TEXT`), or a failed write (`The microSD card could not be written: the address was not saved.`) |
  | `INVALID` (422) | `control.ini` on the card is over 4 KB, or would be with the five lines: `line` 0, `control.ini is larger than 4096 bytes: shorten it on a PC.` |
  | `BUSY` (503) | the card is busy (another card operation for 2 s): `The microSD card is busy: try again.` (not repeated by a client: [Rate limit](#rate-limit)) |
  | `NOT_SUPPORTED` (501) | a build without a network: `This hub has no network.` |

- Journaled with its values: `lan 192.168.50.21 op-app/0.9 hub_address address=192.168.50.20 netmask=255.255.255.0
  gateway=0.0.0.0 dhcp=off -> OK` (`dhcp_wait=N` with `first`; `clear=1` alone for a clear; the fields as sent,
  one word each, when they are refused). The hub also logs sdstore's line `control.ini: hub address ... saved
  (from the next start)`.

### Restart

`POST /api/v1/action/restart` with `confirm`:

- **Guard:** SETUP yes; ON AIR **confirm** (every broadcast and smartphone stream stops until the hub is back:
  `confirm_text` `HUB_API_RESTART_CONFIRM_TEXT`, `Restart the hub? Every broadcast and smartphone stream stops until
  the hub is back.`); SHOW refused (`SHOW_MODE`); in every state refused **while a film plays** (`FILM_PLAYING`
  with `rule` `film`: `A film is playing or starts within 10 s: restart the hub between films.`, or `sound`: `The
  USB input carries sound: restart the hub between films.`). The checks in this order: show mode, the film, the
  confirmation.
- **Answer first, then the restart:** `{"ok": true, "restart_in_ms": 1000, "next_start": {"mode", "address",
  "netmask", "gateway", "dhcp_wait"}, "text": "The hub restarts in 1 s."}`; about 1 s later (so the answer reaches
  the client over the LAN or the cable) the hub restarts. `next_start` is where it will be: the saved
  `status.network.next_start`, else this boot's way (`mode`, `address`, ... as `status.network` would read with
  the same setting). A second `restart` while one is due answers the same with the time left.
- **Journaled and logged**: `cable hubctl restart confirm=1 -> OK`, then `hub_ctl: restart in 1000 ms (asked by
  cable hubctl)`. The hub waits for hub_ctl's card work under its reload lock (a profile load or apply,
  `kit.ini`, the address) to finish before it restarts, at most 2 s more; the card's files are written atomically
  (storage.md "Atomic writes"), so a restart during any other write is no worse than a power cut.
- **After the restart** the hub starts as at power-on: ON AIR (it asks START itself), the live profile from
  `profile.ini`, live routes, the routing test, a waiting hub confirmation and the Show Player's report gone,
  `uptime_ms` from 0. A client sees the connection drop and polls `GET /api/v1/info` until it answers (at the new
  address after a `hub_address`).
- Not from the touchscreen today (screen may add it; it calls `hub_ctl_do()` with who = touch, and asks with its
  own dialog).

### On the hub (C)

- `hub_api` (host-tested, `hub_api_net.c`, suite `hub_api`): `HUB_API_CMD_HUB_ADDRESS`, `HUB_API_CMD_RESTART`
  (`HUB_API_CMDS` 22), `HUB_API_ACT_HUB_ADDRESS`, `HUB_API_ACT_RESTART`, `hub_api_req_t`'s text fields at its end
  (`address`, `netmask`, `gateway`, `dhcp`, `dhcp_wait`, `clear`: the transport passes them as sent, NULL when
  absent); `hub_api_film_check()` (the two "between films" rules alone; `hub_api_show_names_check()` uses it) and
  `hub_api_film_text()`; `hub_api_ipv4_parse()`, `hub_api_ipv4_text()`; `hub_api_hub_addr_t`,
  `hub_api_hub_addr_parse()`, `hub_api_hub_addr_key()`, `hub_api_hub_addr_field()`, `hub_api_hub_addr_rule_text()`,
  `hub_api_hub_dhcp_name()`; `hub_api_net_mode_t`, `hub_api_net_from_t` and their names, `hub_api_net_build_t`,
  `hub_api_net_plan_t`, `hub_api_net_plan()`, `hub_api_net_from()`, `hub_api_net_t`, `hub_api_net_text()`,
  `hub_api_hub_addr_saved_text()`; `HUB_API_RESTART_CONFIRM_TEXT`, `HUB_API_RESTART_DELAY_MS`.
- `hub_ctl` (p4-ctl, in the same branch): the two actions in `hub_ctl_do()` (the range rule is sdstore's
  `hub_storage_hub_addr_check()`, the write `hub_storage_set_hub_address()` with `no_film_playing` true only after
  `hub_api_film_check()` passed; the restart by an esp_timer 1 s after the answer, under hub_ctl's lock);
  `hub_ctl_result_t.hub_addr` (a `hub_api_net_plan_t`: the answer's fields) and `.restart_in_ms` at its end;
  `hub_ctl_get_network()`; `hub_ctl_network_supported()` (`info.features.hub_address`).
- The JSON (hubctl's console_api, for the cable and hub_web): the five `info.venue` keys, `status.network`, the
  two features, the actions' fields and answers.

## Stereo, the hub's id and the line out (ADR-0036)

Added 2026-10-28 (`contract/p4-ctl-stereo`; ADR-0036 phase S1, the first of its four contracts: p4-ctl, p4-mcast,
profile, router, each landed alone). **Read only, and today's values everywhere**: this firmware sends every version
in mono and drives no line out, so every new field reads mono, 0, false or absent until the code of S2 (smartphones), S3
(Auracast) and the DAC board lands. Nothing the hub does changes with this addition. **Since 2026-11-02 (S2 on the
hub, `p4-ctl/stereo-roles`) `info.stereo.phone_streams`, `channels` and the versions' `stereo` / `usb_channel_r` carry
the real values; `broadcasts`, `air_stereo` and the line out still read 0, false and absent (S3, the DAC board).** Four
parts:

1. **Each version of the film plan** says whether it is stereo and its second USB channel
   ([below](#each-version-stereo-and-usb_channel_r)).
2. **`info`** gets the hub's stereo capacity in plain words, the hub's id and its analog line out
   ([`info.stereo`](#the-hubs-stereo-capacity-infostereo), [`info.hub_id`](#the-hubs-id-infohub_id),
   [`info.line_out`](#the-line-out-infoline_out-and-statusline_out)).
3. **`status`** gets per smartphone stream `channels` and per broadcast `air_stereo`: what each path carries now
   ([below](#what-each-path-carries-now-channels-and-air_stereo)).
4. **`status.line_out`**: what the line out carries, its level and mute ([below](#the-line-out-infoline_out-and-statusline_out)).

**All or none.** A hub with this addition writes every field below; an older hub (or a transport that does not
write them yet: hubctl's console_api until its change) writes none. A client reads a missing field as today's value
(mono, `channels` 1, `air_stereo` false, capacity 0, no line out) and follows the hub by its address as before (no
`hub_id`). `contract_test` warns, without failing, on a server that writes none, and checks all of them on one that
writes any.

### Each version: `stereo` and `usb_channel_r`

Two fields at the **end** of each version object: `status.profile.broadcasts[]` and `status.profile.phone_streams[]`
(the plan as the profile holds it), and `status.broadcasts[]` (after `finding`) and `status.phone_streams[]` (after
`copies`), which carry the same profile keys:

```json
{"usb_channel": 2, "mix": true, "mix_with": 3, "...": "...", "stereo": true, "usb_channel_r": 3}
```

| Field | Default | Meaning |
|---|---|---|
| `stereo` | `false` | the plan asks for this version **in stereo**: its left and right channels are kept apart for every stereo destination (a stereo smartphone stream, a stereo Auracast broadcast, the line out) |
| `usb_channel_r` | `-1` | the version's **right** channel (0-based, as `usb_channel`) while `stereo` is true; `-1` for a mono version |

- **A stereo version is a pair on two adjacent USB channels starting on an odd one** (ADR-0036 point 2: USB 1+2,
  3+4, ... 15+16): `usb_channel` is the left (0-based 0, 2, ... 14), `usb_channel_r` = `usb_channel + 1` the right.
  The same version has `mix` true and `mix_with` = `usb_channel_r`: the profile names the pair as it does today.
- **So an older client reads a stereo version right**: as the mono mix of the pair (`mix`, `mix_with`), which is
  exactly what every **mono** destination plays (ADR-0036 rule 3: (L + R) at -6 dB): the speaker, a mono Auracast
  broadcast, the mono copy, one DAC output, the hub's fallback encoder.
- **Where it comes from:** show-profile.md's `stereo = 1` key in `[broadcast.N]` / `[phone.N]` (the **profile**
  contract, ADR-0036 S1, after this one; its rules refuse a pair that is not adjacent or not on an odd first
  channel). The profile goes in as INI, as before (`profile_save text=`); there is no JSON-in path.
- **Until the hub's profile has the key**, every version reads `stereo` false and `usb_channel_r` -1. Such a hub
  takes a file with `stereo = 1` and only notes an unknown key (show_profile warns about unknown keys; it does not
  refuse them), so it plays the mono mix of the pair: a Show Player may write the key to any hub, and reads in
  `status.profile` whether the hub took it.
- **`stereo` is the plan, not the air.** Whether a smartphone stream really carries two channels is its
  [`channels`](#what-each-path-carries-now-channels-and-air_stereo), and whether an Auracast broadcast is stereo its
  `air_stereo`: a stereo version on a hub without the stereo code (capacity 0) still goes out in mono, by rule 3.
- **What a change of `stereo` interrupts** follows show-profile.md's Applies column for the key (written with the
  profile contract), reported with the impact names of [Profiles](#profiles): a smartphone stream that changes between
  mono and stereo is re-announced (its SDP's `sprop-stereo`; smartphones play on: ADR-0036 point 4), an Auracast
  broadcast restarts (its BIG changes: point 5, S3). In show mode the [plan rule](#the-plan-rule-in-show-mode) takes
  a version's `stereo` between films (point 4). hub_api compares the keys since 2026-11-02: `stereo` of a smartphone-only
  stream, and of a broadcast under layout `A`, is `phone` in `impact`; `stereo` of a broadcast under `S` and any change
  of `auracast_layout` are `all`. A smartphone-only stream that turns stereo with its pair (`mix_with` = `usb_channel` + 1
  added in the same change, how the Show Player writes it) is `phone` alone; a broadcast's pair is also `audio`, since
  its Auracast slot then plays the mix.
- api_sim (`--stereo`) and every hub with this addition write both fields; with `stereo` false today.

### The hub's stereo capacity: `info.stereo`

At the end of `info` (after the last field the hub writes; before `hub_id`):

```json
"stereo": {"phone_streams": 0, "broadcasts": 0, "text": "This firmware sends every version in mono."}
```

| Field | Default | Meaning |
|---|---|---|
| `phone_streams` | `0` | how many smartphone streams this firmware can send **in stereo** at once (by its own encoders and the encoder card's together), 0 = none |
| `broadcasts` | `0` | how many Auracast broadcasts it can send **in stereo** at once over all its S31 boards, each with its mono copy (ADR-0036 point 6: three slots per stereo language), 0 = none |
| `text` | | the same in plain words (`hub_api_stereo_text()`), the line every screen shows: `This firmware sends every version in mono.`, `Stereo: up to 4 phone streams; Auracast in mono.`, `Stereo: up to 4 phone streams and 1 Auracast broadcast (with its mono copy).`, `Stereo: up to 2 Auracast broadcasts (each with its mono copy); phone streams in mono.` |

- **`phone_streams`** since S2 (2026-11-02): the encoder card's limit while it is adopted, on a build with the stereo
  code (`HUB_MCAST_STEREO`); the hub's own encoders are mono and add nothing, and a laptop encoder is not counted (the
  player knows its own). An encoder that announces its room (docs/p4-enc.md section 12) can send the most stereo
  streams when it sends nothing else: at K 1.8 and room 9.0 this is **8** (`enc_link_stereo_fit()`, the best over any
  number of streams), also while the plan on the hub has 16 mono streams, where no frame could be stereo. An encoder
  with a fixed `stereo_max` says its `stereo_max`. 0 on a build without the code, with an encoder without stereo, and
  while no card is adopted (absent, lost, or up but waiting for the film to end).
- **`broadcasts`** is 0 until S3 (the layout "S", two S31 boards): Auracast stays mono, whatever the plan says.
- These are **the hub's limits**, not the room left in a plan: the Show Player counts the room per film (USB
  channels, slots, the encoder) and says it in its own words (ADR-0036 point 7). A version marked `stereo` beyond
  the limits goes out in mono (rule 3). With an encoder that announces its room, a film's streams also limit each
  other (5 of 11, 4 of 12, 2 of 14, 1 of 15, 0 of 16 at K 1.8): the lowest stream numbers keep stereo, the others go
  out in mono, and `channels` says which.
- It changes within a boot (the encoder card adopted or lost): a client reads it again before it plans a film. api_sim `--stereo-phones N` / `--stereo-broadcasts N` simulate a later firmware's limits (only the
  numbers and the line: api_sim's streams stay mono).

### The hub's id: `info.hub_id`

The last field of `info` but `line_out`:

```json
"hub_id": "inclusia-a1b2c3d4e5f6"
```

- **A stable id of this hub**, for the Show Player and the admin app to find the same box again at a new address
  (2026-10-27: the player follows the SAME hub without asking, spec item 25).
- **Format today:** `inclusia-` and the 12 lowercase hex digits of the hub P4's **Ethernet MAC address**
  (`esp_read_mac(..., ESP_MAC_ETH)`: from the chip's factory eFuse, so the same digits the venue's router lists in
  its DHCP table), e.g. `inclusia-a1b2c3d4e5f6` for `A1:B2:C3:D4:E5:F6`. Built by `hub_api_hub_id_text()`.
- **Stable** across restarts, reflashes, a new or fixed address, another microSD card and another profile; it
  changes only with another hub board (another P4 chip). The encoder card and the touchscreen's P4 have MACs of their
  own; `hub_id` is always the hub's.
- **Clients treat it as opaque:** a string of up to 32 bytes, compared whole (a later product may use another
  prefix); they never take an address from it.
- **Not secret:** every device on the hub's LAN can see its MAC anyway. Written in every build, also one without a
  network (the eFuse is always there).
- api_sim writes `inclusia-02005e100001` (a locally administered address: no real hub has it), or `--hub-id <id>`.

### What each path carries now: `channels` and `air_stereo`

- **`channels`** at the end of each object of `status.multicast.streams[]` and `status.multicast.phone_streams[]`
  (after `source` / `health`, or after the load's fields): **1 or 2**, the channels of the Opus packets the stream
  sends now (multicast.md: the SDP stays `opus/48000/2`; 2 = `sprop-stereo=1` and stereo packets). 1 for a mono
  stream and for a stream not sent. Since S2 (2026-11-02) 2 for a stream whose packets are stereo now: encoded in
  stereo by the card, or by a laptop that said so; a version planned `stereo` that the hub's own fallback encoder
  carries reads 1 (rule 3).
- **`air_stereo`** at the end of each object of `status.broadcasts[]` (after `usb_channel_r`): the Auracast broadcast
  is on air as **a stereo BIG** now (two BIS, front left and front right, ADR-0036 point 5); false while it is mono or
  not on air. **Always false** until S3 (the layout round): Auracast stays mono, also under `auracast_layout = S`. How the stereo broadcast's mono copy shows (its own
  slot and name, `Cinema EL mono`) is written with S3, by addition.
- The "stereo" mark of the touchscreen, the operator web page and the admin app comes from these two (ADR-0036 point
  7): a smartphone stream with `channels` 2, a broadcast with `air_stereo` true.

### The line out: `info.line_out` and `status.line_out`

The hub may get an **analog line output** to a venue's sound system (our new board of 2026-10-29: a PCM5122
I2S DAC HAT, a stereo line out; later the 8-output DAC of ADR-0031). The Show Player's "Analog out" column (its spec
item 17, hidden until the hub has one) and op-app show it from these two objects. **Since 2026-11-03 both objects
report the real line out in a firmware with the `dac5122` variant (p4-audio's `audio_hub_get_line_out()`, the DAC found
at boot); every other firmware reads `present` false, `state` `absent`.** Since 2026-11-04 the live profile's
`[line_out]` chooses what it carries and its level ([The hall's own
pair](#the-halls-own-pair-the-profiles-line_out-2026-11-04)); a live level and mute without a profile stay a later
addition.

`info.line_out`, at the very end of `info` (what the hub has; fixed for a boot):

```json
"line_out": {"present": false, "kind": "none", "outputs": 0, "chip": "", "level": false, "text": "No line out."}
```

| Field | Default | Meaning |
|---|---|---|
| `present` | `false` | this firmware drives an analog line output and found its board at start |
| `kind` | `none` | `none`, or `line_stereo`: two outputs, left and right ("line out, stereo"); more kinds by addition (an 8-output board) |
| `outputs` | `0` | its outputs: 0, or 2 for `line_stereo` |
| `chip` | `""` | the DAC chip found, e.g. `PCM5122`; `""` without one |
| `level` | `false` | the hub sets its output level and mute (`status.line_out.level_db`, `muted` mean something) |
| `text` | | plain words (`hub_api_line_out_info_text()`): `No line out.`, `Line out, stereo (PCM5122).` |

`status.line_out`, at the very end of `status` (after `network`; what it does now):

```json
"line_out": {"state": "absent", "source": "none", "stream": 0, "name": "", "usb_channel": -1, "usb_channel_r": -1,
             "mono": false, "level_db": 0, "muted": false, "text": "No line out."}
```

| Field | Default | Meaning |
|---|---|---|
| `state` | `absent` | `absent` (no line out: `info.line_out.present` false), `off` (present, carries nothing: silence), `on` (plays its source), `error` (the board stopped answering: silence) |
| `source` | `none` | what it carries: `none`, `stream` (a version as its hub stream carries it: the broadcast's or smartphone stream's route and mix), `usb` (USB channels as they come, before any route) |
| `stream` | `0` | with `stream`: the hub's stream number, 1..4 the broadcasts, 5..16 the smartphone-only streams; 0 otherwise |
| `name` | `""` | with `stream`: that stream's name (`Cinema EL`); `""` otherwise |
| `usb_channel`, `usb_channel_r` | `-1`, `-1` | the USB channels it plays now (0-based): left and right of a stereo source, or one channel (`usb_channel_r` -1); -1 = none |
| `mono` | `false` | both outputs carry the same signal: one channel, or a pair mixed by rule 3 (ADR-0036's DAC row: "two outputs as a pair, or one output with the mono mix") |
| `level_db` | `0` | the output level in dB below full scale (0 = full, -6 = 6 dB down), whole dB; 0 when `info.line_out.level` is false |
| `muted` | `false` | the output is muted (silence, the source kept) |
| `text` | | the operator's line (`hub_api_line_out_text()`): `No line out.`, `Line out: off.`, `Line out: Cinema EL in stereo, -6 dB.`, `Line out: Cinema EL (mono), muted.`, `Line out: USB 3+4 in stereo.`, `Line out: the board does not answer.` |

- With `state` `absent` or `off` every other field reads its default (`source` `none`). With `on` the source is
  never `none`.
- api_sim `--line-out` simulates the HAT (`present` true, `line_stereo`, `PCM5122`, `level` true): it carries stream 1
  (the first broadcast's version; `mono` true, as the version is mono) at -6 dB; `POST /api/v1/sim/line_out`
  (`state=on|off|error`, `muted=0|1`, `level_db=-60..0`, `stream=1..16`) moves it. Simulation only.

### The hall's own pair: the profile's `[line_out]` (2026-11-04)

Added 2026-11-04 (`contract/p4-ctl-line-out`; our hall layout; p4-audio's runbook
`p4-audio-dac5122.md` section 9; show-profile.md [The hall's line
out](show-profile.md#the-halls-line-out-2026-11-04)). The hall's speakers play **their own pair**, usually USB 1+2,
on the line out, while the broadcasts and the smartphone streams carry other channels (our example: USB 3..6 on
the four broadcasts). Nothing new to send: the profile says it, the hub applies it.

- **When the hub applies it:** at boot (the boot profile), and with every profile it takes (`reload_profile`,
  `profile_apply`): the line out plays `[line_out]` at the next block (a source change dips the speakers 10 ms down
  and 10 ms up, a level change is the DAC's own ramp). **A profile without the section plays stream 1 at the build's
  level, as before** (decision 1, 2026-11-04). A firmware without the line out takes the section and plays
  nothing (`info.line_out.present` false).
- **What a change interrupts:** every `[line_out]` key is Applies `audio`; the S31s, the broadcasts and the smartphone
  streams are not touched, only the hall hears it. On air outside show mode it asks the usual confirmation; when the
  line out is all that is heard (other changes only `live`), `confirm_text` is `Applying changes what the hall's
  speakers play (the line out); the broadcasts and smartphones are not touched.` (`HUB_API_LINE_CONFIRM_TEXT`), else the
  text of the first other impact. The other card's `[routes.<n>ch]` `line_out.*` keys stay `card` (never heard).
- **Show mode: the film's plan, between films only** (decisions 2 and 3): every `[line_out]` key, `level_db`
  included, counts with [the plan rule](#the-plan-rule-in-show-mode): taken between films with `rule` `plan`,
  refused with `SHOW_MODE` `rule` `film` while a film plays or is armed within 10 s and `rule` `sound` while the
  USB input carries sound. **Never during a film.**
- **The card check** (`reload_profile`, `profile_apply`, after the other card's routes are taken): with `source = usb`,
  a channel the card does not have is `INVALID` (`line` 0), e.g. `cinema.ini: line_out: USB 9 is not on this
  Inclusia's 8-channel card` (show_profile's own check against `input_channels` comes first and says it in its words;
  this one stays as a last guard: the firmware would play silence there). `profile_save` keeps such a file.
- **`status.line_out`** says what it plays now with the fields above: `source` `usb`, `usb_channel` / `usb_channel_r`
  (-1 for one channel on both sides), `mono` (one channel, or the pair's mix), `stream` 0, `name` `""`, and the line
  `Line out: USB 1+2 in stereo, -6 dB.`, `Line out: USB 1+2 (mono), -6 dB.`, `Line out: USB 3 (mono).`; `source = off`
  reads `state` `off`. `info.line_out` is unchanged (`level` true with the DAC).
- **`status.profile.line_out`**, at the very end of `profile` (after `auracast_layout`), the live profile's section as
  this card plays it, written by every firmware with this addition (with or without a DAC):

  ```json
  "line_out": {"source": "usb", "stream": 1, "usb_channel": 0, "usb_channel_r": 1, "mono": false, "level_db": -6}
  ```

  | Field | Default (no section) | Meaning |
  |---|---|---|
  | `source` | `stream` | `stream`, `usb` or `off` (show_profile's words) |
  | `stream` | `1` | the hub stream 1..16 it plays with `source` `stream`; the file's value (1 when not set) with another source |
  | `usb_channel`, `usb_channel_r` | `-1`, `-1` | with `usb`: the left channel and the right one, 0-based (`usb_channel_r` -1 = the left on both sides); -1 and -1 with another source |
  | `mono` | `false` | with `usb` and a right channel: both sides the mix; false otherwise |
  | `level_db` | `null` | -60..0 dB below the DAC's full scale; `null` = the build's level (-6 dB) |

  A client that writes the section (the Show Player's hall row) reads it back here; an older hub has no such field.
- api_sim writes `status.profile.line_out` only with `--hall` (its own flag, off by default, which implies `--stereo`,
  the way `--panel` writes the panel's fields: no change to the API, only to the simulator, so that hubctl's tests
  keep passing until console_api writes it); `--stereo` without it plays the profile's section but does not write
  the field, and contract_test WARNs "not written yet". `--line-out` plays the live profile's `[line_out]`;
  `POST /api/v1/sim/line_out` also takes `source=stream|usb|off`, `usb_channel=0..15`, `usb_channel_r=-1..15` and
  `mono=0|1` (the bench console's `hub dac src`: until the next profile is taken). Simulation only.
- **C:** `hub_api_line_set_t` with `HUB_API_LINE_SET_STREAM` / `_USB` / `_OFF`, `HUB_API_LINE_KEEP`,
  `HUB_API_LINE_LEVEL_DEFAULT` (audio_hub's numbers), `hub_api_line_set_of()`, `hub_api_line_out_same()`,
  `hub_api_line_out_card_ok()`, `hub_api_profile_line_out_only()`, `HUB_API_LINE_CONFIRM_TEXT`; at the end of
  `hub_api_line_in_t`: `source`, `usb_l`, `usb_r`, `mono`; `hub_api_profile_impact()` and
  `hub_api_profile_plan_only()` count `[line_out]` (all host-tested, `hub_api_stereo.c`, suite `hub_api`). hub_ctl
  hands the set to p4-audio's `audio_hub_set_line_out()` (`ESP_ERR_NOT_SUPPORTED` = no line out in this build:
  ignored) and fills the four fields from `audio_hub_get_line_out()`. The JSON of `status.profile.line_out`: hubctl's
  console_api.

### On the hub (C)

- `hub_api` (host-tested, `hub_api_stereo.c`, suite `hub_api`): `hub_api_stereo_cap_t` and
  `hub_api_stereo_text()`; `hub_api_stereo_t` (the capacity, `channels[]` per hub stream 1..16, `air_stereo[]` per
  broadcast) and `hub_api_stereo_mono()` (today's values); `hub_api_version_right()` (a version's `usb_channel_r`
  from its `stereo`, `usb_channel`, `mix`, `mix_with`: -1 unless it is a valid pair); `HUB_API_HUB_ID_MAX`,
  `hub_api_hub_id_text()`; `hub_api_line_out_info_t`, `hub_api_line_out_t`, their enums and names
  (`hub_api_line_kind_name()`, `hub_api_line_state_name()`, `hub_api_line_source_name()`),
  `hub_api_line_out_none()`, `hub_api_line_out_info_text()`, `hub_api_line_out_text()`.
- `hub_ctl` (p4-ctl, in the same branch): `hub_ctl_get_hub_id()` (the Ethernet MAC once at start),
  `hub_ctl_get_stereo()`, `hub_ctl_get_line_out()` (since 2026-11-03 from `audio_hub_get_line_out()` with
  `hub_api_line_out_of()`: `level` true with the DAC; a stream's name and USB channels from the live profile and routes;
  `mono` false only while the last block played the stream's own left/right pair). Since 2026-11-02 `hub_ctl_get_stereo()` fills the
  capacity and `channels` from net_mcast's stats (`hub_ctl_stereo_of()`, `src/hub_ctl_stereo.c`, host-tested; the
  encoder's room needs p4-mcast's `NET_MCAST_STEREO_ROOM`, without it the capacity is `stereo_cap`, the cap for the
  plan's streams now). Who fills the rest later: p4-link and s31-bcast (`air_stereo`, `broadcasts`: S3).
- The JSON (hubctl's console_api, for the cable and hub_web): every field above, `stereo` / `usb_channel_r` from the
  live profile with `hub_api_version_right()` (false / -1 until show_profile has the key).

## Each version's role and the film's original language

Added 2026-10-29 (`contract/p4-ctl-captions-ad`; an audio description may come as a subtitle file, as audio, or both).
The film plan says **what each version is** and **which language the film was made in**, so the smartphones
can tell an audio description mix from a dub, and an AD script ([Audio description
lists](#audio-description-lists-kind-ad)) from its audio. **Read only.** Since 2026-11-02 the hub reports the
profile's keys (show-profile.md "Roles and the original language", the profile contract); before that every version
read `unknown` and the film's language unknown.

| Field | Where | Value | Absent (an older hub) |
|---|---|---|---|
| `role` | at the **end** of each version object: `status.profile.broadcasts[]`, `status.profile.phone_streams[]`, `status.broadcasts[]`, `status.phone_streams[]` (after the [stereo](#each-version-stereo-and-usb_channel_r) fields on a hub that writes them) | one of `original`, `dub`, `ad`, `hoh`, `kids`, `easy`, `commentary`, `spoken`, `unknown`: media's `tracks_rules.json` `audio_roles`, the Show Player's own vocabulary (`ad` = the film mix with the describer; `hoh` = clear dialogue for the hard of hearing; `spoken` = spoken subtitles, ADR-0026 point 3) | `unknown` |
| `original_lang` | at the **end** of `status.profile` (the film's) | the film's original language, ISO 639-3 (`ell`, `eng`), or `""` = unknown | unknown |

- **A hub with this addition writes both fields always**: `role` on every version (`unknown` when the plan does not
  say), `original_lang` (`""` when unknown). **An older hub** writes neither: a client reads a missing `role` as
  `unknown` and a missing `original_lang` as unknown, and shows the version by its name and language as today.
- **An older client** ignores both (fields it does not know).
- **A value the client does not know** (a later role): read it as `unknown`. The list grows only by addition.
- **Where they come from:** show-profile.md keys, written with the **profile** contract after this one:
  `role = ad` in `[broadcast.N]` and `[phone.N]`, `original_lang = ell` in `[show]`. The profile goes in as
  INI, as before (`profile_save text=`). Until the hub's profile has them, every version reads `unknown` and
  `original_lang` `""`; such a hub takes a file with the keys and only notes unknown keys (show_profile warns, it does
  not refuse), so a Show Player may write them to any hub and reads in `status.profile` whether the hub took them.
- **On the smartphones** (a later implementation step; the wire is p4-mcast's `contract/p4-mcast-captions-ad`,
  multicast.md "The version's role"): the hub announces each stream's role and the film's language in its SDP
  (session-level `a=x-role:<name>` and `a=x-orig-lang:<lang3>` after `a=x-title`; `unknown` and `""` write no
  line), filled from these fields. A smartphone pairs an AD audio version with the AD text session by the film that plays
  and the same language (multicast.md "Finding the AD pair").
- **What a change interrupts:** nothing anyone hears; the stream's SDP is announced again (as a name). Applies
  `announce` (show-profile.md), reported as `live` in `impact` (no confirmation on air, no new impact name). In show
  mode they count with the names, between films (U16): rule 1 of [Names between
  films](#names-between-films-in-show-mode-u16), `rule` `names`.
- C: `hub_api_role_t` (the numbers of net_proto's `np_role_t`: 0 `unknown`, then the order above;
  `_Static_assert`ed in hub_ctl), `hub_api_role_name()`, `hub_api_role_parse()` (`""` = `unknown`, another
  text -1; the rule text `HUB_API_ROLE_RULE`), `hub_api_orig_lang_ok()`, `hub_api_roles_t` (per hub stream 1..16, as
  `hub_api_stereo_t.channels`, and `original_lang`), `hub_api_roles_unknown()`; `hub_ctl_get_roles()` (from the live
  profile, `hub_ctl_roles_of()`: broadcasts streams 1..4, `[phone.N]` stream 4 + N). The JSON: hubctl's console_api.
- api_sim (`--roles`) writes both fields: `role` from a version's `role` key and `original_lang` from `[show]`
  `original_lang` when the profile text has them (ahead of the profile contract: the twin of what the hub will
  write), else `unknown` and `""`.

## The panel: its answer, the change counter and its reads (ADR-0041)

Added 2026-11-03 (`contract/p4-ctl-panel`). ADR-0041 moves the touchscreen to its own
P4, which speaks this API inside link_proto frames over its own UART (docs/link-protocol.md "The panel link"). The rules
do not change. Every addition is for any client, but only the panel needs them to work at all.

### Who the panel is

The hub's panel task (p4-link's `hub_panel`) calls the API with who = `{HUB_API_FROM_TOUCH, "panel", NULL}`: it **is**
the touchscreen, so leaving show mode needs no second tap, and the journal says `touch panel show_mode on=0 confirm=1 ->
OK`. Only the wire to the panel may use that origin: the laptop cable stays `cable`, the LAN stays `lan`.

### The answer to a hub confirmation: `POST /api/v1/action/pending_answer`

| Field | Values | |
|---|---|---|
| `id` | 1..4294967295 | `status.pending.id` of the request answered |
| `confirm` | `1` or `0` | `1` carries it out, `0` declines it. Required: a missing field never declines by accident |

| Answer | When |
|---|---|
| `200 {"ok": true}` | it waited and is answered: `status.pending` is `null`, `status.pending_result` says `confirmed` or `declined`, and a confirmed request is carried out before that shows |
| `400 BAD_ARG` | `id` missing, not a whole number or 0 (`field` `id`, `id: 1..4294967295`), `confirm` not `0` or `1` (`field` `confirm`, `confirm: 0 or 1`). From any front end: the transport checks these first |
| `501 NOT_SUPPORTED` | it did not come from the touchscreen: `Only the hub's touchscreen can answer a hub confirmation.` Checked before the hub looks at what waits, so the cable and the LAN learn nothing about it. **This is ADR-0006's confirmation on the hub: a remote client that could answer would answer itself** |
| `404 NOT_FOUND` | no such request waits: it expired, or another tap answered it. `That request no longer waits.` The panel closes its dialog either way, as `answer_pending` does |

Allowed in every state. Journaled like any action (`touch panel pending_answer id=7 confirm=1 -> OK`), after the lines
of a hub confirmation ([Journal](#journal)). C: `hub_ctl_do()` with `HUB_API_CMD_PENDING_ANSWER` (`rq->pending_id`, `rq->confirmed`); the check
is `hub_api_pending_answer_check()`; `hub_ctl_answer_pending()` stays for a touchscreen on the hub itself.

### The change counter: `status.change_count`

The last field of `status`, a whole number that moves when something changes that a screen shows and does not tick by
itself. A screen far from the hub re-reads `GET /api/v1/status` when it moves, and every 5 s as a safety (plan: most of
a status takes 70-160 ms on the panel's wire, so it cannot be read just in case). In C `hub_ctl_change_count()` reads it
at any time from any task without blocking (an atomic): `hub_panel` puts it in each PANEL_LEVELS frame, 10 times a second.

- **Compare with "different", never "greater".** It starts at 1 after a boot (0 in PANEL_LEVELS means a hub without it)
  and wraps at 2^32. A restart starts it again: a panel that sees it go back simply re-reads.
- **It moves for:** a taken action (a pending request included), a hub confirmation answered or expired, the state, a push's
  progress, new findings, the address, a new film title, the Show Player gone quiet, a report that changes the item, state
  or sender. Twice a second the control task also compares what the modules report: USB mounted, state and card; each S31's
  link, state, version mismatch and slot states; the streams sent, paused, failed, laptop, quiet, ended and from the card,
  with their source, health and stereo; multicast running, its link and bitrate; the encoder's state; the microSD;
  the line out; the querier; the panel itself. **Within about 0.5 s.**
- **It does not move for** what ticks: meters and clip lights (PANEL_LEVELS has them), `uptime_ms`, `expires_ms`, packet and error
  counters, S31 load, drift and ring, a report that only moves the film's position (the panel interpolates from `running`,
  `position_ms`, `fps`), `caption_live`, a `caption_upload` chunk, a refused action, the number of smartphones, `status.load`,
  `status.listeners`. Those are at most 5 s old on the panel.
- **No change is ever missed:** a build reads the counter before anything else, so a change during a build means one read
  too many, never one too few. The counter moves after the generation of the [answer cache](#how-fresh-the-answers-are), so a
  status read because it moved is built anew.
- A health that flaps (`late`, one film second at a time) moves it each time. That is at most one status a second: plan
  step 9 measures exactly that load.

### Fields at the ends of objects

All written by the same firmware, all or none; a client ignores them on an older hub.

| Field | Values | Meaning |
|---|---|---|
| `status.profile.auracast_layout` | `A`, `S` | the live profile's `[show] auracast_layout`, at the very end of `profile` (after `original_lang`). The firmware sends layout A until ADR-0036's S3 whatever this says |
| `status.network.querier` | `{"state": "off"\|"standby"\|"active", "text": "querier: standby (heard 192.168.50.1, 12 s ago)"}` | the IGMP querier (ADR-0038, docs/network.md "Status"), at the very end of `network`; `off` and `querier: off` in a build without it |
| `status.multicast.encoder_ended` | `[9, 10]` | the streams in the plan that nobody sends: the card went and nobody could fill them (their announcement ended). Stream numbers 1..16, as `laptop.quiet_streams`. After `encoder`, only with it |
| `status.multicast.encoder_late` | 16 numbers | per stream 1..16 (index stream - 1) the card's frames dropped because they came after their send time, since the start. After `encoder_ended` |
| `status.multicast.streams[].mono_reason`, `.phone_streams[]` | `hub_encoder`, `laptop_mono`, `card_no_stereo`, `card_full`, `no_link_channel`, `no_pair` | why a stream announced stereo is sent in mono now (multicast.md "The encoder's room and why a stream is sent mono"). After `channels`, **only on such a stream** (absent = no such reason, so a status stays small) |
| `status.panel` | `{"present": false, "last_ms": -1}` | after `line_out`. `present`: a valid frame heard within 2 s (`LINK_PANEL_SILENCE_MS`). `last_ms`: how long ago, -1 = never since the boot |
| `status.change_count` | a number | above; the last field |

**The warning (ADR-0024 point 4):** `present` false with `last_ms` at or above 0 means a panel that stopped answering. A
screen may warn; nothing on air changes. A hub that never heard a panel (`last_ms` -1) has nothing to warn about: it may
have none. `hub_panel` reports with `hub_ctl_panel_heard()` for each valid frame.

**Not in `status`: the smartphone feeds' meters.** PANEL_LEVELS carries every stream's level 10 times a second, and these
would cost 1.3 KB in a status whose largest form is already at the 32 KB answers' limit (`console_api.h`,
`CONSOLE_STATUS_JSON_MAX`). The other clients do not show them. They can come by addition once a client needs them.

### On the hub (C)

- `hub_api` (host-tested, `hub_api_panel.c`, suite `hub_api`): `HUB_API_CMD_PENDING_ANSWER`, `hub_api_req_t.pending_id`,
  `hub_api_pending_answer_check()` and its two texts; `hub_api_change_in_t`, `hub_api_change_sig()`, `hub_api_change_feed()`,
  `hub_api_change_by_action()`; `hub_api_querier_t`, `hub_api_querier_state_name()`; `hub_api_panel_t`, `hub_api_panel_of()`;
  `hub_api_auracast_layout_name()`; `hub_api_mono_reason_name()` and `hub_api_stereo_t.mono_reason[]`;
  `hub_api_line_in_t`, `hub_api_line_out_of()` in `hub_api_stereo.c`.
- `hub_ctl` (in the same branch): `hub_ctl_change_count()`, `hub_ctl_panel_heard()`, `hub_ctl_get_panel()`,
  `hub_ctl_get_querier()`, `hub_ctl_plan_t.encoder_ended` / `.encoder_late[]`, a real `hub_ctl_get_line_out()`.
- The JSON and `pending_answer`'s fields: hubctl's console_api, `panel_fields` in `console_snapshot_t` (with
  a ready patch). **Until it lands the hub takes no `id` from a request, so the panel's `pending_answer` answers
  `BAD_ARG`, and it writes none of these fields.**
- api_sim `--panel` writes all of it, and a request with the simulation-only header `X-Sim-From: touch` counts as the
  panel (never on a hub); `POST /api/v1/sim/panel` with `heard=1` or `lost=1` moves `status.panel`.

## HTTP

Base path `/api/v1`. Reads are `GET` and answer JSON (or text where noted). Changes are
`POST /api/v1/action/<name>` with an `application/x-www-form-urlencoded` body of the action's fields,
plus the headers `X-Hub-Client` and, where needed, `X-Hub-Pin`. The hub serves op-app from the same
origin and sends no CORS headers (api_sim can, for development: `--cors`).

| Request | Answer |
|---|---|
| `GET /api/v1/info` | `{"api": 1, "firmware", "simulated", "needs_pin", "pin_set", "usb_channels", "usb_card", "features": {"monitor_out", "monitor_broadcast", "multicast", "routing_check", "events", "profiles", "log"}, "usb_port", "usb_card_decided", "venue": {"wifi_name", "name", "url", "source": {...}, "line": {...}}, "lan_open", "direct": {"on", "max_copies", "frames", "source": {...}, "line": {...}}, "laptop_input": {"accepts", "port", "hub_encode_max"}}` (`features.show_plan` at the end of `features` and `laptop_input`: [Film audio plan](#film-audio-plan-and-laptop-encoded-streams-adr-0023-adr-0025); added 2026-10-06. `features.listeners` after it (or after `log`): `GET /api/v1/listeners` answers, [Listeners](#listeners-the-smartphones-reports-adr-0034); added 2026-10-18. `features.auracast_latency` and `features.chan_map` at the end of `features`: the two actions of [The Auracast chain](#the-auracast-chain-path-latency-channel-map-transmitter-health); added 2026-10-24. `features.hub_address` and `features.restart` after them, and the five `hub_*` keys at the end of `venue` and of its `source` and `line`: [The hub's address and restart](#the-hubs-address-and-restart); added 2026-10-26. `stereo`, `hub_id` and `line_out` at the end of `info`, in that order: [Stereo, the hub's id and the line out](#stereo-the-hubs-id-and-the-line-out-adr-0036); added 2026-10-28. `log`: `GET /log` and `/log.txt` answer; added 2026-09-27. `usb_port`, `usb_card_decided`: [The USB card and its port](#the-usb-card-and-its-port); added 2026-09-29. `venue`: [Venue details](#venue-details); added 2026-09-29. `lan_open`: the hub takes changes over the LAN without a PIN, [Open to the LAN](#open-to-the-lan-adr-0013); added 2026-09-29. `direct`: the direct-copies setting, [Smartphones listening](#smartphones-listening-adr-0014); added 2026-09-30) |
| `GET /api/v1/status` | the [status snapshot](#status-snapshot) |
| `GET /api/v1/events` | `text/event-stream`: `event: status` with the snapshot as `data`, every 200 ms and right after each change; `event: now_playing` with `status.now_playing` as `data` when the film, its state or its sender changes ([Now playing](#events-ram-and-the-journal); added 2026-10-02). The hub serves at most 2 streams (`BUSY` beyond); without it (`NOT_SUPPORTED`) poll `/status` at up to 5 Hz. |
| `GET /api/v1/profiles` | `{"profiles": [{"name": "cinema.ini", "bytes": 812}], "live_source": "cinema.ini"}` (the library, sorted) |
| `GET /api/v1/profiles/<name>` | the file as `text/plain; charset=utf-8` (PIN, unless the control is open to the LAN); `profile.ini` is the live file |
| `GET /api/v1/laptop-input` | `{"port", "key", "hub_encode_max"}`: the key of the laptop's frames, with the rules of a change (PIN on a closed LAN, `X-Hub-Client`); `NOT_SUPPORTED` while `info.laptop_input.accepts` is false ([The key](#the-key-get-apiv1laptop-input); added 2026-10-06) |
| `GET /api/v1/listeners?stream=1&n=50` | the smartphones' reports per stream and per smartphone ([Listeners](#listeners-the-smartphones-reports-adr-0034); added 2026-10-18): `{"on", "uptime_ms", "window_ms", "silent_ms", "keep_ms", "phones_max", "totals", "streams", "phones", "listed", "more", "text"}`; `NOT_SUPPORTED` while `info.features.listeners` is false; `NOT_FOUND` on an older hub |
| `GET /api/v1/log?n=200` | `{"lines": [{"ms": 1234, "level": "I", "tag": "hub_ctl", "msg": "..."}]}`, oldest first, at most `n` lines. `n` is 1..1000, 200 without it; an empty `n`, one that is not a whole number or one outside 1..1000 is `BAD_ARG` (`field` `n`, message `n: 1..1000`; the hub never clamps it) |
| `GET /api/v1/log.txt` | this boot's whole log as text, ESP-IDF style `I (1234) hub_ctl: ...` |
| `POST /api/v1/action/<name>` | `{"ok": true, ...}` or an [error](#errors) |

### Actions

| `<name>` | Fields | Success answer |
|---|---|---|
| `start` | — | `{"ok": true}` |
| `stop` | `confirm` | `{"ok": true}` |
| `show_mode` | `on` (0/1), `confirm` | `{"ok": true}`; leaving it remotely: 202 with `pending` |
| `routing_test` | `on` (0/1), `confirm` | `{"ok": true}` |
| `monitor` | `channel` (-1 = off, 0..n-1) **or** `broadcast` (1..4: what it carries, -1 = off) | `{"ok": true}` |
| `monitor_volume` | `volume` (0..100) | `{"ok": true}` |
| `route` | `broadcast` (1..4), `ch` (-1..n-1), `ch2` (-1..n-1, default -1), `confirm` | `{"ok": true, "route": {"ch", "ch2"}}` |
| `route_reset` | `broadcast` (1..4, or `all`), `confirm` | `{"ok": true}` |
| `suggestion_apply` | `broadcast`, `confirm` | `{"ok": true, "route": {...}}` |
| `suggestion_dismiss` | `broadcast` | `{"ok": true}` |
| `reload_profile` | `confirm` | `{"ok": true, "impact": [...], "apply": <id or null>}`, then `"phone_changes": [...]` when smartphone-only streams change (added 2026-10-05), then `"rule"` (`names`, `plan`) when taken in show mode (added 2026-10-06) |
| `profile_apply` | `name`, `confirm` | as `reload_profile` |
| `profile_save` | `name`, `text` (the INI file) | `{"ok": true, "bytes": 812}` |
| `profile_delete` | `name` | `{"ok": true}` |
| `now_playing` | `state`, `running`, `show`, `item_id`, `title`, `item`, `items`, `position_ms`, `duration_ms`, `out_ms`, `fps`, `countdown_ms`, `next_title`, `next_at`, `alarm`, `clock` ([Now playing](#the-report-post-apiv1actionnow_playing); added 2026-10-02); `film`, `epoch`, `usb_pos`, `rate`, `reason` ([the film position](#the-film-position-five-more-now_playing-fields); added 2026-10-07) | `{"ok": true}` |
| `caption_upload` | `session`, `label`, `size`, `hash`, `offset`, `data` ([Captions on smartphones](#the-upload-caption_upload); added 2026-10-07) | `{"ok": true, "complete": false, "received"}`, the last chunk `{"ok": true, "complete": true, "session", "film", "lang", "kind", "cues", "pieces"}` |
| `caption_delete` | `session` (1..8 or `all`) (added 2026-10-07) | `{"ok": true}` |
| `caption_live` | `session`, `line1`, `line2`, `speaker`, `kind`, `show_ms`, `clear`, and `lang`, `label` for a session without a list ([Live cues](#live-cues-caption_live); added 2026-10-07) | `{"ok": true, "id"}` |
| `auracast_latency` | `us` (0 = the estimate, or 20000..1000000), `confirm` ([The Auracast path's latency](#the-auracast-paths-latency-auracast_latency); added 2026-10-24) | `{"ok": true, "latency_us", "source", "stored"}` |
| `chan_map` | `avoid_wifi` (Wi-Fi channels 1..13, comma-separated, or empty) ([The Bluetooth channel map](#the-bluetooth-channel-map-chan_map); added 2026-10-24) | `{"ok": true, "channels", "crowded", "stored"}` |
| `hub_address` | `address`, `netmask`, `gateway`, `dhcp` (`off`/`first`), `dhcp_wait`, or `clear=1` ([The change](#the-change-hub_address); added 2026-10-26) | `{"ok": true, "mode", "address", "netmask", "gateway", "dhcp_wait", "applies": "next_start", "text"}` |
| `restart` | `confirm` ([Restart](#restart); added 2026-10-26) | `{"ok": true, "restart_in_ms": 1000, "next_start": {...}, "text"}`, then the hub restarts |
| `pending_answer` | `id`, `confirm` (`0` declines); the touchscreen only ([The panel](#the-panel-its-answer-the-change-counter-and-its-reads-adr-0041); added 2026-11-03) | `{"ok": true}` |

`confirm` is `1` once the operator confirmed; sending it when no confirmation is needed is fine.
`ch2` is ignored when `ch` is -1; `ch2` equal to `ch` is refused. `route` for a disabled broadcast is
refused (`BAD_ARG`: it has no output). An action that changes nothing (START while on air, the same
route again) answers `ok`.

### Errors

`{"ok": false, "error": "<CODE>", "message": "<one sentence for the operator>", ...}`

| `error` | HTTP | When; extra fields |
|---|---|---|
| `BAD_REQUEST` | 400 | malformed request, missing `X-Hub-Client` |
| `BAD_ARG` | 400 | a field out of range: no such broadcast or channel, `ch2 = ch`, a disabled broadcast, a bad file name; `field` |
| `PIN_REQUIRED` | 401 | no `X-Hub-Pin` where one is needed |
| `PIN_WRONG` | 403 | wrong PIN; `attempts_left` |
| `PIN_NOT_SET` | 403 | the hub has no PIN: changes over the LAN are off |
| `NOT_FOUND` | 404 | unknown path or action, no such profile file |
| `SHOW_MODE` | 409 | refused in show mode; `rule` (`names_only`, `film`, `sound`) for a reload, apply or save refused by the [names between films](#names-between-films-in-show-mode-u16) rules (added 2026-10-05; since 2026-10-06 names and the film's audio plan) |
| `CONFIRM_REQUIRED` | 409 | on air: repeat with `confirm=1`; `confirm_text`, and for profiles `impact`, `restarts` (and `phone_changes` with `phone`, added 2026-10-05; `rule` `names` / `plan` in show mode, added 2026-10-06) |
| `FILM_PLAYING` | 409 | a caption list of the film that plays would change ([The rule](#the-rule-captions-never-change-during-a-film); added 2026-10-07); `rule` `film`. Since 2026-10-26 also `hub_address` and `restart` while a film plays: `rule` `film` (the Show Player's report) or `sound` (the USB input) ([The hub's address and restart](#the-hubs-address-and-restart)) |
| `NO_SUGGESTION` | 409 | `suggestion_apply` for a broadcast without a finding that suggests a route |
| `INVALID` | 422 | a profile the hub refuses (`show_profile`'s message, the other USB card, over 8192 bytes); `line` (0 = not one line). Since 2026-10-26 also `hub_address` when `control.ini` is (or would be) over 4 KB (`line` 0) |
| `LOCKED_OUT` | 429 | too many wrong PINs; `retry_after_ms` |
| `NOT_SUPPORTED` | 501 | not in this build (monitor output, multicast, events, profile library), or not now (`GET /laptop-input` while the hub takes no laptop frames), or not from this front end (`pending_answer` from the cable or the LAN, added 2026-11-03) |
| `BUSY` | 503 | not now: another hub confirmation waits, the audio engine did not settle, the card is busy, the web server's [rate limit](#rate-limit); retry (what a client repeats: [Rate limit](#rate-limit)). `now_playing` above 2 reports a second from one sender: `retry_after_ms`, not repeated ([Now playing](#the-report-post-apiv1actionnow_playing)) |
| `NO_CARD` | 503 | the action needs the microSD card and there is none (or it failed; a card that cannot be written: [`status.microsd`](#the-microsd-card-statusmicrosd)) |

### Rate limit

Added 2026-10-01 (written down; hub_web has worked this way since it was merged). The hub's web
server answers `CONFIG_HUB_WEB_RATE_PER_S` requests a second on average (50 by default; a build can set
5..200), for all clients together, and twice that in a burst. Beyond that it answers `503` with
`{"ok": false, "error": "BUSY", "message": "Too many requests: slow down."}` before it looks at the
request: nothing was done, nothing is journaled. It sends no `Retry-After` today; it may add one. The
laptop cable (hubctl) has no rate limit, and api_sim none either.

A well-behaved client (op-app, the admin app, the show runner, the Show Player, contract_test):
- **Polls** `GET /api/v1/status` at most 5 times a second, or reads `GET /api/v1/events`; scripts and
  tests that wait for a state poll at most 4 times a second (contract_test does).
- **On `503 BUSY`** waits `Retry-After` (seconds) when the answer has one, else about 300 ms, and
  repeats the request, a few times (contract_test: 5) before it treats the `BUSY` as the answer.
  - A read (`GET`) may be repeated after any `BUSY`: it changes nothing.
  - A change (`POST`) is repeated only after the rate limit's `BUSY` (the message above) or one with
    `Retry-After`. Every other `BUSY` of a change is the answer: another hub confirmation waits, or
    "The hub's control API gave no answer: retry." (the change may or may not have happened: read
    `GET /status` before sending it again). Show those to the operator.
- contract_test counts its repeated requests and prints them (`N requests repeated after 503 BUSY`);
  they are not failures. Every other answer is checked as it comes.

### How fresh the answers are

Added 2026-10-26 (show-ready step 4 part A: about 25 answers a second during a 16-stream film took the
web server and the TCP/IP task on core 1 to about 38 % and slowed the audio task on core 0). The polled
reads are built at most once per age and the polls in between get a copy of the last answer, byte for
byte:

| Read | At most this old | Built anew at once after |
|---|---|---|
| `GET /api/v1/status` (and each `events` status) | 250 ms | any change made through the control API |
| `GET /api/v1/info` | 1 s | the same |
| the file list of `GET /api/v1/profiles` (the card's library) | 2 s | the same (every save, delete and apply) |
| the smartphones' reports (`status.listeners`, `GET /api/v1/listeners`) | 500 ms | (the smartphones report every 1-2 s) |

- **A change shows in the very next answer.** Every action (taken or refused), a hub confirmation
  answered or expired, a change of state, a push finished, new routing findings, the Show Player gone
  quiet: the next `status` and `info` are built anew. What the hub's modules count on their own
  (meters, packets, `uptime_ms`, `pending.expires_ms`, the load) shows within the age: two answers
  within 250 ms may be the same bytes, `uptime_ms` included. A client that times something with
  `uptime_ms` reads it as "at most 250 ms old".
- **Nothing in the answers changes**: the same fields, in the same order, the bytes of a build. An
  answer that is not `200` (for example `503` "too long for the cable") is never kept.
- **Polling faster than the age gains nothing** (the rule of "Rate limit" stays: at most 5 status polls
  a second per client; `GET /api/v1/events` for live changes).
- api_sim builds every answer anew (an age of 0 is within these limits); the laptop cable and the LAN
  share the hub's copies.
- On the hub: `hub_ctl_answer_cached()` / `hub_ctl_generation()` (hub_ctl.h, "The answer cache of the
  polled reads") over hub_api's `hub_api_cache_*` (hub_api.h, "The answer cache", host-tested); the
  copies live in PSRAM (about 56 KB; a build without PSRAM builds every answer, as before). hubctl's
  console_api hands the cache the status and info builds through `console_hub_t.cached`.

## Laptop cable

hubctl talks to the P4's USB-serial console (ADR-0006) with the same requests, one per line:

```
GET /api/v1/status
POST /api/v1/action/route broadcast=2&ch=2&ch2=3&confirm=1
```

`<method> <path>[?query] [<form body>]`, the body URL-encoded as in HTTP (a profile's text goes in
`text=` with its newlines as `%0A`). The hub answers each request with **one JSON line**:
`{"status": <HTTP status>, "body": <the HTTP answer>}`, text answers as a JSON string. No PIN and no
`X-Hub-Client` on the cable (hubctl names itself `hubctl` in the journal). `hubctl serve` offers the
HTTP API on the laptop at `127.0.0.1` only, with `needs_pin: false`, and forwards each request over
the cable. Log lines of the console stay out of the JSON lines (hubctl, part hubctl, separates them).

- **Unknown paths name themselves.** A request for a path the hub does not know answers `NOT_FOUND`
  with the message `Unknown request <path>.` (the path as sent, without the query), on the cable and
  over HTTP alike (api_sim does the same). hubctl relies on it to keep answers and requests in step:
  it sends `GET /api/v1/sync-<nonce>` and skips answers until the one naming that path.
- `GET /events` answers `NOT_SUPPORTED` on the cable (`features.events` false there); `hubctl serve`
  makes the stream on the laptop.

## Status snapshot

`GET /api/v1/status` (and every `events` message). Fields in order; `...` marks repeated entries.

```json
{
  "api": 1,
  "simulated": false,
  "uptime_ms": 123456,
  "state": "on_air",
  "on_air": true,
  "mode": "normal",
  "usb": {
    "mounted": true, "state": "streaming", "channels": 4, "card": "Inclusia Hub 4ch",
    "fifo_ms": 8.0, "feedback_hz": 48000.041, "underruns": 0,
    "inputs": [
      {"ch": 0, "rms_dbfs": -20.1, "peak_dbfs": -9.3, "hold_dbfs": -6.0, "clips": 0, "clipping": false, "silent": false}
    ],
    "port": "USB-A port 1", "card_decided": true
  },
  "broadcasts": [
    {
      "index": 1, "enabled": true, "name": "Cinema INT", "lang": "eng", "program_info": "International",
      "preset": "24_2_1", "board": "A", "slot": 0, "usb_channel": 0, "mix": false, "mix_with": 0,
      "encrypted": false,
      "route": {"ch": 0, "ch2": -1}, "route_live": false,
      "air": "on_air",
      "rms_dbfs": -20.1, "peak_dbfs": -9.3, "hold_dbfs": -6.0, "clips": 0, "clipping": false, "silent": false,
      "finding": null
    }
  ],
  "phone_streams": [
    {"index": 1, "stream": 5, "enabled": true, "name": "Cinema CLEAR", "lang": "ell", "program_info": "...",
     "usb_channel": 4, "mix": false, "mix_with": 0, "group": "239.255.10.5:5012", "air": "on_air", "copies": 12}
  ],
  "routing_check": {"running": true, "windows": 64},
  "transmitters": [
    {
      "board": "A", "state": "ready", "link_up": true, "version_mismatch": false,
      "link_downs": 0, "retransmits": 3, "rejected": 0,
      "info": {"fw": "0.1.0", "role": "A", "chip": "v0.1", "bt_addr": "7C:DF:A1:E3:31:0A"},
      "status": {
        "age_ms": 400, "input": "locked", "ring_ms": 20.0, "drift_ppm": 12.3, "slips": 0, "inserts": 0,
        "resets": 0, "i2s_overruns": 0, "cpu_enc_pct": 22, "cpu_other_pct": 9, "heap_free": 183512,
        "tx_power_dbm": 0,
        "slots": [{"state": "on_air", "sent": 1200, "late": 0}]
      },
      "last_event": "INFO: slot 1 on air"
    }
  ],
  "multicast": {
    "enabled": false, "eth_up": true, "ip": "192.168.50.10", "running": false, "dropped_blocks": 0,
    "streams": [{"enabled": true, "packets": 0, "errors": 0, "source": "hub", "health": "ok"}],
    "phone_streams": [{"enabled": true, "packets": 0, "errors": 0, "source": "hub", "health": "ok"}],
    "laptop": {"on": false, "present": false, "placed": false, "hub_encode_max": 0, "capacity": 0,
               "hub_overload": false, "handoffs": 0, "quiet_streams": []}
  },
  "tools": {"routing_test": false, "monitor_channel": -1, "monitor_broadcast": 0},
  "profile": {"name": "Cinema", "extra_delay_ms": 0, "tx_power_dbm": 0, "mode": "normal", "input_channels": 4,
              "broadcasts": ["..."], "phone_streams": ["..."],
              "multicast": {"enabled": false, "groups": ["239.255.10.1:5004"], "sap": true, "double_send": true,
                            "phone_groups": ["239.255.10.5:5012"], "hub_encode_max": 0, "quality": "auto"},
              "presentation_ms": 0, "ui_lang": ""},
  "profile_source": "profile.ini",
  "apply": null,
  "pending": null,
  "pending_result": null,
  "monitor": {"ready": true, "channel": -1, "broadcast": 2, "no_source": false, "volume": 70},
  "direct": {"on": true, "port": 5000, "copies": 37, "peak": 52, "cap": 100, "full": false,
             "per_broadcast": [14, 18, 5, 0],
             "accepted": 61, "refused": 3, "refused_full": 0, "expired": 4, "send_errors": 0,
             "per_phone_stream": [12, 0, 0, 0]},
  "microsd": {"mounted": true, "read_only": false},
  "presentation": {"presentation_ms": 0, "announced_ms": 0},
  "now_playing": {"...": "only while a report is held"},
  "plan": {"streams": 4, "planned": 4, "hub_encoded": 4, "laptop_encoded": 0, "quiet": 0, "bitrate_kbps": 64,
           "complexity": 2, "quality": "auto", "reason": "build", "laptop": "off",
           "text": "4 phone streams - 64 kbit/s (this firmware's fixed rate)."}
}
```

| Field | Meaning |
|---|---|
| `state` | `setup`, `on_air` or `show` ([States](#states)) |
| `on_air` | START was asked last (true from boot until STOP) |
| `mode` | the live profile's mode: `normal` or `show` |
| `usb.state` | `idle` (no stream: the broadcasts carry silence), `buffering`, `streaming` |
| `usb.channels`, `usb.card` | this boot's USB sound card: 4 or 8 channels, and its product name |
| `usb.port`, `usb.card_decided` | the card's connector (`USB-A port 1`, `H2`) and whether a laptop has talked to it: [The USB card and its port](#the-usb-card-and-its-port) (added 2026-09-29) |
| `usb.inputs[]` | one per USB channel (`channels` entries): meters, clip light, silence ([Clip lights](#clip-lights-and-meters)) |
| `broadcasts[]` | always 4, in profile order: the profile's fields of `[broadcast.N]` (without `broadcast_code`; `mix_with` means something only when `mix` is true) and: |
| `broadcasts[].route` | what it plays now ([Routing](#routing)); `route_live`: differs from the profile's route |
| `broadcasts[].air` | `off`, `starting`, `on_air`, `error`, or `no_link` (its S31's link is down: it keeps its last state) |
| `broadcasts[]` meters | what the broadcast carries (after routing and mixing) |
| `broadcasts[].finding` | `null`, or `{"kind", "ch", "ch2", "other" (1..4 or null), "suggest" ({"ch", "ch2"} or null), "dismissed", "text"}` |
| `phone_streams[]` | only while the live profile has a smartphone-only stream in use, then always 4: the `[phone.N]` keys, `index` (1..4), `stream` (5..8), `group`, `air` (`off`, `waiting`, `on_air`), `copies`: [Smartphone-only streams](#smartphone-only-streams-adr-0019) (added 2026-10-05) |
| `routing_check` | `running` (false while USB is idle or the build has no check), `windows` of evidence so far (0..64) |
| `transmitters[]` | one per S31 (A, B): link and handshake state (`offline`, `handshake`, `configuring`, `ready`), firmware info (`null` before the handshake), the last STATUS (`null` if none yet; `age_ms` = how old), the last event; at the end of `status` the map the S31 uses, `level_window_ms` and `health[]` per broadcast slot ([The transmitters' slots and map](#the-transmitters-slots-and-map-transmittersstatus); added 2026-10-24) |
| `multicast` | the smartphone streams (Wi-Fi multicast, p4-mcast): `streams`, one per broadcast; `phone_streams`, one per smartphone-only stream, only with `status.phone_streams` (added 2026-10-05); each stream's `source` and `health` at the end of its object, and `laptop` at the end (added 2026-10-06, [Film audio plan](#each-smartphone-streams-source-and-health)) |
| `tools` | routing test, local listening: `monitor_channel` (-1 = off) or `monitor_broadcast` (1..4, 0 = none) |
| `profile`, `profile_source` | the live profile (op-app's field names = the INI keys; `groups` as `a.b.c.d:port`) and the file it came from (`default` for the built-in one; [Profiles](#profiles)); `profile.presentation_ms` (at the end, added 2026-10-01): the live profile's presentation time T, 0 = off ([Presentation time](#presentation-time-adr-0015)); `profile.phone_streams` and `profile.multicast.phone_groups` only with `status.phone_streams` ([In the profile object](#in-the-profile-object); added 2026-10-05); `profile.multicast.hub_encode_max`, `.quality` and `profile.ui_lang` once the profile has them ([The profile's plan keys](#the-profiles-plan-keys-in-statusprofile); added 2026-10-06) |
| `apply` | the last push to the S31s: `{"id", "what", "started_ms", "finished_ms" (0 while running), "boards": [{"board", "state"}]}` or `null`. `id` is hub_link's push number: the boot profile is push 1 (the hub shows it from the start), each later push counts on. `what`: `Profile "<name>"`, `Show mode on`, `Show mode off`. `state` per board: `waiting`, `sending`, `done`, `rejected`; `finished_ms` is set once no board waits or sends (a board without link keeps it at 0) |
| `pending`, `pending_result` | [Hub confirmation](#hub-confirmation); `pending` also has `origin`, who asks (`cable hubctl`, `lan 192.168.50.20 op-app/0.2`; added 2026-09-27) |
| `monitor` | [local listening](#local-listening): `ready` (false without a speaker, or a build without it), `channel` (raw USB channel, -1 = none), `broadcast` (1..4, 0 = none), `no_source` (the selection names nothing that plays), `volume` (0..100); `tools.monitor_channel` / `monitor_broadcast` say the same |
| `direct` | the smartphones listening with a direct copy (ADR-0014): `copies` now, `per_broadcast` (4 numbers in profile order: per language), `peak`, `cap`, `full`, and the counters `accepted`, `refused`, `refused_full`, `expired`, `send_errors`: [Smartphones listening](#the-smartphones-now-statusdirect) (added 2026-09-30); `per_phone_stream` (4 numbers, the smartphone-only streams) at the end, only with `status.phone_streams` (added 2026-10-05) |
| `microsd` | the card: `mounted`, and `read_only` when it failed a write this boot: [The microSD card](#the-microsd-card-statusmicrosd) (added 2026-09-30) |
| `presentation` | the presentation time the hub applies now: `presentation_ms` (T, 0 = off) and `announced_ms` (P told to the smartphones, 0 = none): [Presentation time](#presentation-time-adr-0015) (added 2026-10-01); then `auracast`, `local` (each path's latency, its source, the delay added, how late) and `changing` ([The Auracast path's latency](#the-auracast-paths-latency-auracast_latency); added 2026-10-24) |
| `now_playing` | what the Show Player plays (its last report, moved on by the hub's clock); absent while no report is held: [Now playing](#statusnow_playing) (added 2026-10-02) |
| `captions` | the stored caption lists, the unfinished upload and the timeline: [`status.captions`](#statuscaptions) (added 2026-10-07; at the end, after `plan`) |
| `load` | the kit's load and the streams with sound, shared, asleep, not sent, frames lost, the operator's line: [`status.load`](#the-kits-load-and-each-streams-sound-statusload-adr-0028) (added 2026-10-08; at the end, after `audio`); per stream `sound` / `shared_with` and `multicast.tap_overruns`, `late_blocks`, `log_lines_lost` with it |
| `audio` | the audio task's health: [`status.audio.stall`](#the-audio-tasks-health-statusaudio-adr-0028), the slowest block, its cause, real time or behind (added 2026-10-08; at the end) |
| `listeners` | the smartphones' reports in totals: `on`, `phones`, `direct`, `multicast`, `silent`, `text`: [`status.listeners`](#statuslisteners) (added 2026-10-18; at the end, after `load`); the details in `GET /api/v1/listeners` |
| `chan_map` | the Bluetooth channel map setting: Wi-Fi channels avoided, channels left, the map, whether the transmitters took it, the operator's line: [`status.chan_map`](#the-bluetooth-channel-map-chan_map) (added 2026-10-24; at the end, after `listeners`) |
| `network` | how the hub takes its address this boot, the address it has, where it came from and since when, the address of the next start after a `hub_address`, the operator's line: [`status.network`](#the-address-now-statusnetwork) (added 2026-10-26; at the end, after `chan_map`) |
| `plan` | the plan summary: smartphone streams sent and planned, how many the hub and the laptop encode, the hub's bitrate and why, the laptop's state, the operator's line: [`status.plan`](#statusplan-the-plan-summary) (added 2026-10-06) |
| `line_out` | the analog line out: its state, what it carries, level and mute, the operator's line: [The line out](#the-line-out-infoline_out-and-statusline_out) (added 2026-10-28; at the very end, after `network`); with it, at the end of each version object (`broadcasts[]`, `phone_streams[]`, `profile.broadcasts[]`, `profile.phone_streams[]`) `stereo` and `usb_channel_r`, then `broadcasts[].air_stereo`, and `channels` at the end of each `multicast.streams[]` / `multicast.phone_streams[]` object ([Stereo](#stereo-the-hubs-id-and-the-line-out-adr-0036)); since 2026-11-04 `source` `usb` from the profile's `[line_out]`, and `profile.line_out` at the very end of `profile`, after `auracast_layout` ([The hall's own pair](#the-halls-own-pair-the-profiles-line_out-2026-11-04)) |
| `panel`, `change_count` | the touchscreen's own P4 heard, and a number that moves when something a screen shows changes: [The panel](#the-panel-its-answer-the-change-counter-and-its-reads-adr-0041) (added 2026-11-03; at the very end, after `line_out`, `change_count` last); with them `profile.auracast_layout`, `network.querier`, `multicast.encoder_ended`, `multicast.encoder_late`, each stream's `mono_reason` |

api_sim also writes `status.scenario` and `info.scenarios`: simulation-only (only with `simulated`
true; the hub never sends them).

## Journal

Every change request, accepted or refused, is one journal line: time since boot, front end
(`touch`, `cable`, `lan <address>`), `X-Hub-Client`, action and fields (never a PIN or a profile's
text: its name and size), and the result code. Also journaled: routing-check suggestions applied and
dismissed, hub confirmations and their result, wrong PINs and lockouts, and the changes of state.

On the hub (2026-09-27) `hub_ctl` writes each entry to this boot's journal file on the card
(`/sdcard/journal/NNNNN.txt`, sdstore's format: storage.md "Journal") and, always, to the hub's log as
`hub_ctl: journal: ...`. A request's entry is `hub_api_journal_text()`: who asks, the action as its
`<name>`, its fields as they are sent (broadcasts 1..4, `broadcast=all`, `confirm=1` only when given,
a profile as `name=` and `bytes=`), `->` and the result code (`PENDING` while a hub confirmation
waits). Words from outside (client, address, file name) are cut to 40 bytes, spaces become `_`:

```
15234 state setup -> on_air
98311 touch reload_profile -> CONFIRM_REQUIRED
99020 cable hubctl route broadcast=2 ch=2 ch2=3 confirm=1 -> OK
99410 lan 192.168.50.20 op-app/0.2 profile_save name=cinema.ini bytes=812 -> OK
99500 lan 192.168.50.21 op-app/0.2 wrong PIN (1 in a row)
99800 cable hubctl show_mode on=0 -> PENDING
100900 hub confirmation 1 (Leave show mode, cable hubctl) confirmed
100901 touch show_mode on=0 confirm=1 -> OK
```

The two kit settings (2026-10-24) are journaled with their values: `99700 cable hubctl auracast_latency us=131000
confirm=1 -> OK`, `99710 lan 192.168.50.20 op-app-admin/0.9 chan_map avoid_wifi=1,6 -> OK`.

The hub's address and a restart (2026-10-26) with their values: `99720 lan 192.168.50.21 op-app/0.9 hub_address
address=192.168.50.20 netmask=255.255.255.0 gateway=0.0.0.0 dhcp=off -> OK`, `99730 cable hubctl restart confirm=1
-> OK`.

A read of the laptop key (`GET /api/v1/laptop-input`, added 2026-10-06) is journaled like a change,
without the key: `99600 lan 192.168.50.20 show-player/0.30 laptop_key -> OK`.

The Show Player's `now_playing` reports are not journaled one by one: the hub writes an as-run record of item starts, ends and state changes instead ([Now playing](#events-ram-and-the-journal)).

With the control open to the LAN ([Open to the LAN](#open-to-the-lan-adr-0013)) the journal is the
record of who changed what: each LAN line names the smartphone's address on the Wi-Fi and its
`X-Hub-Client` (e.g. `lan 10.42.0.57 op-app-admin/0.3 stop confirm=1 -> OK`); there are no wrong-PIN
lines then.

## C API

`fw-p4-hub/components/hub_ctl/include/hub_ctl.h` is the C side of this contract. The touchscreen
calls it through hub_app's adapters; p4-web and hubctl will call it from their request handlers. The
pure logic (states, the guard table, route checks, what a profile change interrupts, the card check,
the routing-check dismissals and texts) is `common/components/hub_api`, host-tested. The functions for
this file's actions, as `hub_ctl` has them (branch `p4-ctl/api-v1`):

| Action | `hub_ctl` |
|---|---|
| status `state` | `hub_ctl_get_state()` |
| `start`, `stop` | `hub_ctl_set_on_air()` |
| `show_mode` | `hub_ctl_set_show_mode()` |
| `routing_test` | `hub_ctl_routing_test()` |
| `monitor` | `hub_ctl_monitor_select()` (`channel`), `hub_ctl_monitor_select_broadcast()` (`broadcast`) |
| `monitor_volume`, status `monitor` | `hub_ctl_monitor_set_volume()`, `hub_ctl_get_monitor()` |
| `route`, broadcast `route` | `hub_ctl_set_route()`, `hub_ctl_get_route()` |
| `route_reset` | `hub_ctl_reset_routes()` |
| `finding`, `suggestion_apply`, `suggestion_dismiss` | `hub_ctl_get_findings()`, `hub_ctl_apply_suggestion()`, `hub_ctl_dismiss_finding()` |
| `reload_profile` | `hub_ctl_reload()` |
| every action, for any front end | `hub_ctl_do(who, request, result)` (2026-09-27) |
| `GET /profiles`, `GET /profiles/<name>` | `hub_ctl_profile_list()`, `hub_ctl_profile_read()`, `hub_ctl_get_profile_source()` |
| `info.pin_set`, the PIN check | `hub_ctl_pin_set()`, `hub_ctl_check_pin()` |
| `info.lan_open`, the control open to the LAN (ADR-0013) | `hub_ctl_lan_open()` (`CONFIG_HUB_CTL_LAN_OPEN`); the check's logic `hub_api_lan_pin_check()` (2026-09-29) |
| status `on_air`, `tools.routing_test`, `routing_check`, `profile_source`, `apply`, `pending`, `pending_result` | `hub_ctl_get_status()` |
| the touchscreen's answer to a hub confirmation | `hub_ctl_answer_pending()`; the touchscreen on its own P4: `hub_ctl_do()` with `HUB_API_CMD_PENDING_ANSWER`, who = touch (2026-11-03) |
| `status.change_count`, `status.panel`, `status.network.querier`, `multicast.encoder_ended` / `encoder_late`, `mono_reason`, `profile.auracast_layout` (2026-11-03) | `hub_ctl_change_count()`, `hub_ctl_get_panel()`, `hub_ctl_get_querier()`, `hub_ctl_plan_t`, `hub_api_stereo_t.mono_reason[]`, the live profile ([On the hub (C)](#on-the-hub-c-7)) |
| `status.profile.line_out`, the line out's `source` `usb` (2026-11-04) | the live profile's `[line_out]` (`hub_ctl_get_profile()`, `hub_api_line_set_of()`); `hub_ctl_get_line_out()` with audio_hub's `source`, `usb_l`, `usb_r`, `mono` ([The hall's own pair](#the-halls-own-pair-the-profiles-line_out-2026-11-04)) |
| `info.usb_*`, `status.usb` `channels`, `card`, `port`, `card_decided` | not `hub_ctl`: the transport reads p4-usb's `usb_audio_channels()`, `usb_audio_product()`, `usb_audio_port()`, `usb_audio_card_decided()` (`usb_audio.h`) |
| `info.venue` | `hub_ctl_get_venue()` (a `hub_storage_venue_t`); the keys `hub_api_venue_key()`, the source names `hub_api_venue_source_name()` (2026-09-29) |
| `info.direct` | `hub_ctl_get_direct_setting()` (a `hub_api_direct_setting_t`: sdstore's `hub_storage_get_direct()` with the build's defaults filled in by `hub_api_direct_resolve()`); the keys `hub_api_direct_key()`, the source names `hub_api_venue_source_name()` (2026-09-30) |
| status `direct` | `hub_ctl_get_direct()` (a `hub_api_direct_t` from p4-mcast's `net_mcast_get_stats()`; `full` is `hub_api_direct_full()`); the one-line summary `hub_api_direct_text()` (2026-09-30) |
| status `microsd` | `hub_ctl_get_card()` (`hub_ctl_card_t`: `hub_storage_ready()` and `hub_storage_get_stats().card_read_only`); the message of a refused save `HUB_API_CARD_READ_ONLY_TEXT` (2026-09-30) |
| `now_playing`, status `now_playing`, `event: now_playing` | `hub_ctl_do()` with `HUB_API_CMD_NOW_PLAYING` (`rq->np` from `hub_api_np_parse()`), `hub_ctl_get_now_playing()` (a `hub_api_np_view_t`; false: no field), `hub_ctl_result_t.now_playing_changed` and `retry_after_ms`, `hub_api_np_view_t.changes`; the timecode `hub_api_np_timecode()` (2026-10-02) |
| `status.phone_streams`, `status.multicast.phone_streams`, `status.direct.per_phone_stream` (ADR-0019) | `hub_ctl_get_phone_streams()` (false: none in use, write none of the smartphone-stream fields; else 4 `hub_api_phone_live_t`: `air`, `copies`, `packets`, `errors`); the profile's keys from the live profile (`show_profile_t.phone[]`), the group `hub_api_phone_group()`, `air`'s name `hub_api_phone_air_name()`, whether to write them `hub_api_phone_streams_in_use()` (2026-10-05) |
| names between films in show mode (U16) | `hub_ctl_do()` for `reload_profile`, `profile_apply`, `profile_save` in show mode: `hub_api_show_names_check()` (`hub_api_profile_names_only()`, the Show Player's report, the USB input's quiet time from `hub_api_quiet_t`, fed twice a second by hub_ctl's control task with `hub_api_usb_sound()` of audio_hub's held peaks); `hub_ctl_result_t.show_rule` = `hub_api_show_names_rule()` (`rule`), the message `hub_api_show_names_text()` (2026-10-05) |
| the impact `phone`, `phone_changes` | `HUB_API_IMPACT_PHONE` (in `HUB_API_IMPACT_HEARD`) from `hub_api_profile_impact()`, the streams `hub_api_profile_phone_changes()` (`hub_ctl_result_t.phone_changes`), the question `hub_api_phone_confirm_text()` (2026-10-05) |
| `info.laptop_input`, `GET /laptop-input`, `status.multicast` `source` / `health` / `laptop`, `status.plan` (ADR-0023, ADR-0025) | `hub_ctl_get_laptop_input()` (`hub_api_laptop_input_t`), `hub_ctl_get_laptop_key()` (`hub_api_laptop_key_t`; journals the read), `hub_ctl_get_plan()` (`hub_ctl_plan_t`: `hub_api_plan_t`, `hub_api_laptop_t`, `hub_api_stream_src_t`); names `hub_api_stream_source_name()`, `hub_api_stream_health_name()`, `hub_api_plan_reason_name()`, `hub_api_laptop_state_name()`, `hub_api_plan_quality_name()`, the line `hub_api_plan_text()`, the key `hub_api_laptop_key_hex()` (2026-10-06) |
| captions (ADR-0026): `caption_upload`, `caption_delete`, `caption_live`, the report's film position, `info.captions`, `status.captions` | `hub_ctl_do()` with `HUB_API_CMD_CAPTION_UPLOAD` / `_DELETE` / `_LIVE` (`rq->cc` from `hub_api_cc_parse()`), `hub_ctl_get_captions()` (`hub_ctl_captions_t`); hub_api's `hub_api_cc_*` and the five `hub_api_np_report_t` fields; `HUB_API_ERR_FILM_PLAYING` (2026-10-07) |
| the plan rule in show mode (ADR-0025), `rule` of a taken apply | `hub_api_profile_plan_only()` in `hub_api_show_names_check()`; `hub_ctl_result_t.show_rule` = `hub_api_show_taken_rule()` on a taken reload or apply in show mode (2026-10-06) |
| status `audio.stall` (ADR-0028) | `hub_ctl_get_stall()` (`hub_api_stall_t` from p4-audio's `audio_hub_get_stats()` stall watchdog), the line `hub_api_stall_text()` (2026-10-08) |
| `GET /listeners`, status `listeners`, `info.features.listeners` (ADR-0034) | `hub_ctl_listeners_supported()`, `hub_ctl_get_listeners()` (`hub_api_lsn_answer_t`), `hub_ctl_get_listeners_summary()` (`hub_api_lsn_summary_t`) over p4-mcast's `net_mcast_get_reports()` (2026-10-19); `hub_api_lsn_phone_t`, `hub_api_lsn_aggregate()` (`hub_api_lsn_view_t`), `hub_api_lsn_list()`, `hub_api_lsn_query()`, the names, `hub_api_lsn_id_hex()`, `hub_api_lsn_pct()`, `hub_api_lsn_ppm()`, `hub_api_lsn_tag_gap()`, `hub_api_lsn_text()` (2026-10-18) |
| status `presentation`, the impact `sync` | `hub_ctl_get_presentation()` (a `hub_api_presentation_t`: the T applied, the P announced by p4-mcast's `net_mcast_get_stats()`); `HUB_API_IMPACT_SYNC` in `hub_api_profile_impact()`, `hub_api_impact_names()` and `hub_api_impact_confirm_text()` (2026-10-01). `status.profile.presentation_ms` is `show_profile_t.presentation_ms` of the live profile |
| `auracast_latency`, `chan_map`, `status.presentation` `auracast` / `local` / `changing`, `status.chan_map`, `transmitters[].status` `chan_map` / `level_window_ms` / `health`, `info.features.auracast_latency` / `chan_map` (2026-10-24) | `hub_ctl_do()` with `HUB_API_CMD_AURACAST_LATENCY` (`rq->us`) and `HUB_API_CMD_CHAN_MAP` (`rq->list`: the `avoid_wifi` text); `hub_ctl_get_presentation()` with the path fields; `hub_ctl_get_chan_map_setting()` (`hub_api_chan_map_t`); `hub_ctl_get_chan_map()` for the S31 links; the transmitters' fields from `hub_link_get()`'s `link_status_t` with hub_api's words; the rules and texts in `hub_api` ([On the hub (C)](#on-the-hub-c-4)) |
| `hub_address`, `restart`, `status.network`, the five `hub_*` keys of `info.venue`, `info.features.hub_address` / `restart` (2026-10-26) | `hub_ctl_do()` with `HUB_API_CMD_HUB_ADDRESS` (`rq->address` ... `rq->clear` as sent) and `HUB_API_CMD_RESTART`; `hub_ctl_result_t.hub_addr` (`hub_api_net_plan_t`) and `.restart_in_ms`; `hub_ctl_get_network()` (`hub_api_net_t`), `hub_ctl_network_supported()`; `info.venue`'s keys from `hub_ctl_get_venue()`; the rules and texts in `hub_api` ([On the hub (C)](#on-the-hub-c-5)) |
| `info.stereo`, `info.hub_id`, `info.line_out`, `status.line_out`, the versions' `stereo` / `usb_channel_r`, `channels`, `air_stereo` (ADR-0036, 2026-10-28) | `hub_ctl_get_stereo()` (`hub_api_stereo_t`), `hub_ctl_get_hub_id()`, `hub_ctl_get_line_out()` (`hub_api_line_out_info_t`, `hub_api_line_out_t`); `hub_api_version_right()` over the live profile; the names and texts in `hub_api` ([On the hub (C)](#on-the-hub-c-6)) |
| the answer cache of the polled reads ([How fresh the answers are](#how-fresh-the-answers-are)) | `hub_ctl_answer_cached()` (the transport's build of `GET status` / `info`, kept in PSRAM), `hub_ctl_generation()`, `hub_ctl_answer_cache_stats()`; hub_api's `hub_api_cache_*` (host-tested); `hub_ctl_profile_list()` keeps the card's listing for 2 s (2026-10-26) |

Guarded functions return `hub_api_err_t`, whose names (`hub_api_err_name()`) and HTTP statuses
(`hub_api_err_http()`) are the `error` codes above; `confirmed` is the `confirm` field. The functions
of the table's first rows are the touchscreen's: it asks the operator first, so the ones without a
`confirmed` argument count as confirmed. hub_app calls `hub_ctl_init()` with the boot profile,
`hub_ctl_set_profile_source()` with where it came from, then `hub_ctl_start()` after
`hub_link_start()` (the S31 states for the guards, the push progress, the hub confirmation's timeout
and the routing check run in hub_ctl's control task).

**Remote front ends** (the cable, the LAN) call `hub_ctl_do()` for every action: a
`hub_api_req_t` (the action as `hub_api_cmd_t`, `hub_api_cmd_parse()` of its `<name>`, and its fields
as numbers: broadcasts 0..3 in C) and a `hub_api_who_t` (`HUB_API_FROM_CABLE` or `HUB_API_FROM_LAN`,
the client's name, the LAN address). `hub_ctl_result_t` holds what the answer needs: `err`, `message`
(the operator's sentence; `hub_api_err_text()` unless something more precise is known), `confirm_text`,
`field` (`BAD_ARG`), `line` (`INVALID`), `impact` and `restarts` (profiles, also with
`CONFIRM_REQUIRED`), `apply_id`, `route`, `pending_id` (202) and `bytes`. The touchscreen's functions
are `hub_ctl_do()` with who = touch, so the guards, the journal and the effects are one code path
for every front end. The transport checks the PIN first (`hub_ctl_check_pin()`, OK for the cable),
parses the fields and writes the JSON; `hub_ctl` never parses a request line or writes JSON.

