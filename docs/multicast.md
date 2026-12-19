# Multicast streams to smartphones — wire formats

Implemented in `common/components/net_proto` (pure C, host-tested). The ESP-IDF component `net_mcast`
in `fw-p4-hub` owns the sockets, the Opus encoder and the timing. Background: study pp.24–35.

## Default plan (study p.25)

| Version | Group | Port |
|---|---|---|
| International (INT) | 239.255.10.1 | 5004 |
| Greek dub (EL) | 239.255.10.2 | 5006 |
| Audio description (AD) | 239.255.10.3 | 5008 |
| Kids (KIDS) | 239.255.10.4 | 5010 |
| SAP catalogue | 239.255.255.255 | 9875 |

`np_default_streams[]`. The smartphone-only streams 5..8 (ADR-0019, added 2026-10-05) have their own defaults,
239.255.10.5:5012 .. 239.255.10.8:5018 (`np_default_phone_streams[]`, [Smartphone-only streams](#smartphone-only-streams-contract-addition-2026-10-05-adr-0019)).
`np_mcast_check_plan()` validates a custom plan:
- **Multicast:** the group is in 224/4.
- **Scope:** local scope 239.255/16 (RFC 2365).
- **MAC collision:** not `x.0.0.y` / `x.128.0.y`. These share the MAC of 224.0.0.y, which switches flood (RFC 4541).
- **SAP address:** not the SAP group.
- **Ports:** even and non-zero.
- **Duplicates:** no two streams share a group MAC or a port.

## RTP (RFC 3550, Opus per RFC 7587)

12-byte header: `80 | M·PT(96) | seq(16) | timestamp(32) | SSRC(32)`, all in network order.

- **Clock:** 48 kHz for every Opus mode. A 20 ms frame adds 960 to the timestamp.
- **Restart:** `np_rtp_stream_init()` takes random SSRC, sequence and timestamp from the caller's RNG
  (`esp_random`) on every start. A restart of the P4 gives a new SSRC, and the app resets its buffer (study p.28).
- **Marker:** set on the first packet after a (re)start.
- **Double send:** each packet is sent again 20 ms later with the **same bytes**. Do not call
  `np_rtp_stream_next()` twice. Receivers drop the duplicate with `np_rtp_seq_newer()`.
- **Dropped frames:** `np_rtp_stream_skip()` keeps the timestamp continuous when a frame is dropped.

Encoder settings (not in this component): Opus 48 kHz mono, 64 kbit/s CBR, 20 ms frames, AUDIO mode,
FEC and DTX off.

## SDP (RFC 4566)

`np_sdp_build()` writes CRLF lines. With the study's parameters (session 1002 version 1, origin
192.168.50.10, group 239.255.10.2/1, `ell`, port 5006) the output is byte-for-byte identical to the example
on study p.35:

```
v=0
o=- 1002 1 IN IP4 192.168.50.10
s=«Χώρος» EL
i=Ελληνική μεταγλώττιση
c=IN IP4 239.255.10.2/1
t=0 0
a=recvonly
a=lang:el
m=audio 5006 RTP/AVP 96
a=rtpmap:96 opus/48000/2
a=fmtp:96 sprop-stereo=0; cbr=1
a=ptime:20
```

- The `o=` session id stays the same for each stream. Bump `session_version` only when a setting changes, so
  VLC and the app do not list duplicates after a reboot.
- `a=lang` uses BCP 47 tags mapped from ISO 639-3 (`np_lang_bcp47`): ell→el, eng→en, fra→fr, deu→de, ita→it,
  spa→es, tur→tr, bul→bg, ron→ro, rus→ru, ukr→uk, ara→ar, zho→zh. An unknown code is rejected.

### Reading an SDP: `np_sdp_parse()` (contract addition, 2026-09-28)

`int np_sdp_parse(const char *sdp, size_t len, np_sdp_desc_t *out)` reads the fields a receiver needs from an
SDP (a SAP payload, a `.sdp` file), for the listener app, mcastsim and sap_listen alike. It reads at most `len`
bytes (no NUL needed) and returns 0 or `NP_ERR_MALFORMED`; on an error `*out` is zeroed.

| Field of `np_sdp_desc_t` | From | When absent |
|---|---|---|
| `session_id`, `session_version` (uint64) | `o=<user> <id> <version> IN IP4 <addr>` | malformed |
| `origin_ip` | `o=` address (IPv4 only) | malformed |
| `name` (`NP_SDP_TEXT_MAX` 128 bytes with NUL) | session `s=` | `""` |
| `info` (128 bytes) | session `i=`; else the audio section's `i=` | `""` |
| `lang` (`NP_SDP_LANG_MAX` 16 bytes) | the audio section's `a=lang:`; else the session's | `""` |
| `group`, `ttl` | the audio section's `c=IN IP4 <addr>[/<ttl>[/<n>]]`; else the session's (`ttl` 0 without `/ttl`) | malformed |
| `port`, `payload_type` | the first `m=audio <port>[/<n>] RTP/AVP <fmt> ...`: port 1-65535, the first format 0-127 | malformed |
| `encoding` (`NP_SDP_ENC_MAX` 16), `clock_hz`, `channels` | `a=rtpmap:<payload_type> <enc>/<clock>[/<ch>]` in the audio section (`channels` 1 without `/ch`) | `""`, 0, 0 |
| `ptime_ms` | the audio section's `a=ptime:`; else the session's | 0 |
| `sprop_stereo` (added 2026-10-28, ADR-0036, at the end) | the audio section's `a=fmtp:<payload_type> ... sprop-stereo=1` ([Stereo streams](#stereo-streams-contract-addition-2026-10-28-adr-0036)) | false |
| `role` (added 2026-10-29, at the end) | session `a=x-role:<name>`, `np_role_t` ([The version's role](#the-versions-role-contract-addition-2026-10-29)); a name it does not know = 0 | 0 (`unknown`) |
| `orig_lang` (4 bytes, added 2026-10-29, at the end) | session `a=x-orig-lang:<lang3>`, three letters a-z | `""` |

Rules:
- Lines end in CRLF or LF; empty lines and one trailing NUL are skipped. The first line must be `v=0`; every
  line must be `<letter>=...`.
- Sections: lines before the first `m=` are the session; the **audio section** is the first `m=audio` whose
  transport is `RTP/AVP`; lines of every other media section (video, a second audio, `RTP/SAVP`) are ignored.
  A media-level `c=`, `a=lang` or `a=ptime` in the audio section overrides the session's (RFC 4566 5.7).
- A bad `o=`, a bad `c=` in the session or the audio section, a bad port on an `m=audio` line or a bad format on
  the `m=audio ... RTP/AVP` line is malformed; a bad `a=rtpmap` / `a=ptime` value is ignored (fields stay at
  their "absent" value).
- Text (`s=`, `i=`, `a=lang`, the encoding) is copied as bytes and cut at a UTF-8 character boundary to fit.
- Every SDP `np_sdp_build()` writes parses back to its parameters (`lang` as the BCP 47 tag, `info` `""`
  for NULL, `encoding` "opus", `clock_hz` 48000, `channels` 2, `ptime_ms` as given): host tests and the
  `sdp_parse` byte vectors check this.

### Venue details (contract addition, 2026-09-29, ADR-0012)

The hub announces three venue details with its streams (`docs/decisions/0012-easy-audience-setup.md`), so the
listener app can show them and remember them for the next start: the audience **Wi-Fi name** (the name on the
seat cards and in every help text), the **venue name**, and the **venue's web page** (a "Venue website" button
that opens it in the smartphone's browser). They are three session-level SDP attributes, after `a=lang` and before
`m=`, in every stream's SDP (the same three values in all of them):

```
a=recvonly
a=lang:el
a=x-venue-wifi:Cinema Wi-Fi
a=x-venue-name:EcoFrames
a=x-venue-url:http://ecoframes.gr
m=audio 5006 RTP/AVP 96
```

| Attribute | Value | Limit | `np_sdp_params_t` (sender) | `np_sdp_desc_t` (receiver) | Default |
|---|---|---|---|---|---|
| `a=x-venue-wifi:` | the audience Wi-Fi name (an 802.11 SSID) | 1-32 bytes (`NP_VENUE_WIFI_MAX`) | `venue_wifi` | `venue_wifi[NP_VENUE_WIFI_MAX + 1]` | `NP_VENUE_WIFI_DEFAULT` "Cinema Wi-Fi" |
| `a=x-venue-name:` | the venue name | 1-64 bytes (`NP_VENUE_NAME_MAX`) | `venue_name` | `venue_name[NP_VENUE_NAME_MAX + 1]` | `NP_VENUE_NAME_DEFAULT` "EcoFrames" |
| `a=x-venue-url:` | the venue's web page | 1-128 bytes (`NP_VENUE_URL_MAX`) | `venue_url` | `venue_url[NP_VENUE_URL_MAX + 1]` | `NP_VENUE_URL_DEFAULT` "http://ecoframes.gr" |

What a value may hold: `bool np_venue_ok(np_venue_field_t field, const char *s, size_t len)` (`NP_VENUE_WIFI`,
`NP_VENUE_NAME`, `NP_VENUE_URL`; `len` bytes, no NUL needed), the same check for senders and receivers:
- **Wi-Fi name and venue name:** 1 to the limit in bytes (not characters: a Greek letter is 2 bytes, so a Greek
  Wi-Fi name has at most 16 letters), well-formed UTF-8 (RFC 3629: no overlong forms, no surrogates, nothing
  above U+10FFFF) and no control characters (U+0000-U+001F, U+007F-U+009F). Spaces count as they are: nothing
  is trimmed, since a Wi-Fi name may end in a space.
- **Web page:** 1-128 bytes, starting with `http://` or `https://` in lowercase (Android matches schemes
  case-sensitively), then at least one character of the host (not `/`, `?` or `#`), and only the characters
  RFC 3986 allows in a URI (`A-Z a-z 0-9 - . _ ~ : / ? # [ ] @ ! $ & ' ( ) * + , ; = %`): no spaces, no
  letters outside ASCII (a Greek domain goes in its `xn--` form, other characters percent-encoded). Any other
  scheme (`javascript:`, `file:`, `intent:`, `tel:`) is refused.

Sender (`np_sdp_build`): the three fields are **at the end** of `np_sdp_params_t`, so existing callers that
leave them out (NULL) write exactly the SDP they wrote before. NULL or `""` omits the line; a value that fails
`np_venue_ok` makes the build fail with `NP_ERR_INVALID`.

Receiver (`np_sdp_parse`): the three fields are **at the end** of `np_sdp_desc_t`:
- Only the session level counts (lines before the first `m=`); the same attributes in a media section are
  ignored. Attribute names are case-sensitive; the value is everything after the first `:` up to the line end.
- A value that fails `np_venue_ok` (empty, too long, not UTF-8, a control character, another scheme) is
  ignored: never cut, never "malformed", the SDP reads as if the line were not there. A later valid line
  replaces an earlier one.
- **Absent reads as `""`.** `""` means "the hub did not say": the app keeps what it remembered from an earlier
  announcement, or its built-in default (the three `NP_VENUE_*_DEFAULT`) before it has heard a hub. It never
  shows an empty Wi-Fi name, venue name or button because of a missing line. A hub sends the same values in all
  its SDPs; a receiver may take them from any of them (the latest announcement wins).
- The app opens the page only in the smartphone's browser (never inside the app) and only when it passes
  `np_venue_ok`. Anyone on the open audience Wi-Fi could send a SAP announcement of their own (ADR-0012
  accepts an open network), so the app treats the three values as display text only and may show the page's
  host next to the button.

**Size.** The three lines add at most 274 bytes to an SDP (15 + 32, 15 + 64 and 14 + 128, each with CRLF); with
the defaults 90 bytes, i.e. 1.4 kbit/s more for four streams every 2 s. The largest SDP net_mcast can write
(Broadcast Name 32 bytes, Program_Info 63 bytes, a 10-digit session version, the three limits) is 589 bytes,
its SAP packet 613 bytes: under the 1024 bytes RFC 2974 section 6 asks for (`NP_SAP_MAX_LEN`, a host test builds
that SDP). The venue attributes are ignored by VLC and other SDP readers (unknown `a=` lines).

## SAP (RFC 2974)

```
byte 0   : 0x20 announce / 0x24 delete   (V=1, A=0 IPv4, R=0, T, E=0, C=0)
byte 1   : auth length = 0
byte 2-3 : message-id hash (CRC-16/CCITT-FALSE of the SDP, never 0)
byte 4-7 : originating source (P4 IPv4)
then     : "application/sdp\0" + SDP
```

- **Hash:** it changes whenever the SDP text changes.
- **Interval:** announce every 2 s, one packet per stream, to 239.255.255.255:9875. On a closed network 4 streams
  cost about 6 kbit/s.
- **Parser:** `np_sap_parse()` accepts packets with or without the payload-type field. It rejects IPv6,
  encrypted and compressed packets.

## Socket settings (for net_mcast, study p.33)

- `IP_MULTICAST_IF` = Ethernet, `IP_MULTICAST_TTL` 1, `IP_MULTICAST_LOOP` 0, `IP_TOS` 0xB8 (DSCP EF).
- `sendto(..., MSG_DONTWAIT)`. On error, drop the packet and count it.
- Static IP for the P4.
- lwIP and the Ethernet driver run on core 1.

## Direct copies to each smartphone (contract addition, 2026-09-29, ADR-0014)

Some smartphones drop all IPv4 multicast while their screen is off, whatever the app holds (a Redmi 14C,
HyperOS 3 / Android 16: ADR-0014). Unicast passes. So a smartphone may ask
the hub for a **direct copy**: the hub sends the RTP packets of one stream to that smartphone's address and port, as
long as the smartphone keeps asking. The multicast streams and SAP stay as they are (discovery, VLC, fallback).

### Announcement: `a=x-direct:<port>`

A hub that offers direct copies adds one session-level line to every stream's SDP, after the venue lines and
before `m=`:

```
a=x-venue-url:http://ecoframes.gr
a=x-direct:5000
m=audio 5006 RTP/AVP 96
```

- `<port>`: the hub's **direct port**, a UDP port (1-65535) that serves only these messages, separate from the
  control API (TCP 80): it gives no access to the hub's controls. `NP_DIRECT_PORT_DEFAULT` 5000. The hub's
  address is the SDP's `o=` address (the SAP origin).
- Readers take the first token after the colon; later tokens are reserved (ignored). A bad port or a line in a
  media section is ignored. A later valid line replaces an earlier one.
- `np_sdp_params_t.direct_port` (sender, **at the end**; 0 = no line, so existing callers write the same bytes)
  and `np_sdp_desc_t.direct_port` (receiver, **at the end**; 0 = absent or not valid).
- **No line = no direct copies** (an older hub, or the hub's setting off): the app plays the multicast as today.
  A hub that turns direct copies off on air stops every copy (`STOPPED`, `off`) and announces its SDPs without
  the line (version + 1); turned on, with the line (version + 1).

### Messages

UDP, all numbers big-endian. A smartphone sends from the **socket it receives the stream on** (bound to the stream
port on any address and joined to the group) to the hub's address and direct port. The hub answers, and sends
the copies, **from its direct port to the address and port the message came from**.

| Bytes | Field | Smartphone messages (48 bytes) | Hub messages (36 bytes) |
|---|---|---|---|
| 0-2 | magic | `41 43 44` ("ACD") | same |
| 3 | version | 1 (`NP_DIRECT_VERSION`) | 1 |
| 4 | type | 1 `REQUEST`, 2 `RENEW`, 3 `STOP`; since 2026-10-18 4 `REPORT`, 64 bytes with its own layout ("Reports from the smartphones" below) | 16 `COOKIE`, 17 `ACCEPTED`, 18 `REFUSED`, 19 `STOPPED` |
| 5 | code | 0 | the reason for `REFUSED` / `STOPPED` (table below), else 0 |
| 6-7 | tag | any value the smartphone chooses (1-65535 advised) | the tag of the message answered; 0 in a `STOPPED` the hub sends by itself |
| 8-11 | group | the stream: its multicast group (the SDP's `c=`) | echoed |
| 12-13 | port | ... and its RTP port (the SDP's `m=`) | echoed |
| 14 | frames | the most 20 ms Opus frames per packet the smartphone takes: 1, 2 or 3 (0 reads as 1, above 3 as 3) | `ACCEPTED`: frames per packet of the copies (a packet may carry fewer); else 0 |
| 15 | flags | 0 (reserved); bit 0 since 2026-10-02: send me my stream's announcements ("Film title") | 0 (reserved); `ACCEPTED` bit 0 since 2026-10-02: this copy gets them |
| 16-23 | cookie | 0 in the first `REQUEST`; then the hub's cookie | `COOKIE`, `ACCEPTED`, `STOPPED`: the smartphone's cookie; else 0 |
| 24-27 | ssrc | 0 (reserved) | `ACCEPTED`: the SSRC of the copies |
| 28-29 | renew_ms | 0 | `ACCEPTED`: renew every (2000, `NP_DIRECT_RENEW_MS`) |
| 30-31 | expiry_ms | 0 | `ACCEPTED`: the copy stops this long after the last renew (8000, `NP_DIRECT_EXPIRY_MS`) |
| 32-33 | retry_ms | 0 | `REFUSED` `full`: ask again after this long (15000); else 0 |
| 34-35 | | 0 (reserved) | 0 (reserved) |
| 36-47 | | 0 (reserved) | (not sent) |

- A smartphone message is at least 48 bytes (`NP_DIRECT_PHONE_LEN`), a hub message at least 36
  (`NP_DIRECT_HUB_LEN`). The padding is on purpose: **no answer is larger than the message it answers**, so the
  port cannot be used to amplify traffic. Readers ignore bytes beyond these lengths (later versions add fields
  at the end) and reserved fields; a shorter message, another magic or an unknown type is dropped.
- A later version keeps this layout and adds only at the end; a message whose version is not 1 gets `REFUSED`
  `version` from a version-1 hub.
- `np_direct_build(const np_direct_msg_t *m, uint8_t *out, size_t cap)` writes a message (48 or 36 bytes, or
  `NP_ERR_INVALID` for an unknown type, `NP_ERR_NOSPACE`); `np_direct_parse(in, len, m)` reads one (0 or
  `NP_ERR_MALFORMED`); `np_direct_type_name()` / `np_direct_code_name()` give the names used here and in the
  vectors.

| Code | Name | Sent in | The app then |
|---|---|---|---|
| 1 | `full` | `REFUSED` | plays the multicast; asks again after `retry_ms` |
| 2 | `not_local` | `REFUSED` | the smartphone is not on the hub's own network: multicast; does not ask this hub again |
| 3 | `unknown_stream` | `REFUSED`, `STOPPED` | the hub does not send (or no longer sends) that group and port: reads the SAP again |
| 4 | `off` | `REFUSED`, `STOPPED` | direct copies are off (the kit setting): multicast; asks again only when an SDP of this hub carries `a=x-direct` again |
| 5 | `version` | `REFUSED` | multicast; does not ask again with this version |
| 6 | `on_request` | `STOPPED` | the answer to `STOP` |
| 7 | `expired` | `STOPPED` | no `RENEW` for `expiry_ms`: sends `REQUEST` at once if it still listens |
| 8 | `replaced` | `STOPPED` | another socket of the same smartphone address took the copy (one copy per address): this socket stops asking |

### The exchange

```
phone (socket on 5006)                         hub (direct port 5000)
REQUEST  EL, frames 1, cookie 0      ------->
                                     <-------  COOKIE  cookie C (proves the phone listens at that address)
REQUEST  EL, frames 1, cookie C      ------->
                                     <-------  ACCEPTED  frames 1, ssrc S, renew 2000, expiry 8000
                                     <-------  RTP, RTP, RTP ... (50 packets/s)
RENEW    EL, cookie C (every 2 s)    ------->
                                     <-------  ACCEPTED (every renew: the phone sees the hub is alive)
STOP     EL, cookie C                ------->
                                     <-------  STOPPED on_request
```

- **Cookie.** The hub starts a copy only for a message that carries a cookie valid for its source address and
  port, so nobody can point copies at another device: a message with a forged source address never sees the
  cookie. The hub keeps no state for a cookie: it is SipHash-2-4 (`np_siphash24`), keyed with 16 random bytes
  chosen at each hub start, of the source address (4 bytes), source port (2) and the epoch (4, the hub's time in
  ms / 16000, `NP_DIRECT_EPOCH_MS`), all big-endian, as a big-endian 64-bit number, 0 written as 1
  (`np_direct_cookie()`). Valid: the cookie of this epoch or the one before (16-32 s), or the cookie the smartphone's
  current copy was accepted with (so renewals stay valid for a whole film). After a hub restart the old cookie is
  invalid: the next `RENEW` gets a `COOKIE`, the echo an `ACCEPTED`.
- **REQUEST and RENEW** are handled the same way (the type only tells the log which one it was): a `RENEW` from a
  smartphone whose copy has expired or whose hub restarted starts a new copy. A `REQUEST` for another stream with a
  valid cookie switches the copy at once (a language change from the same socket).
- **The copies.** With `frames` 1 the copies are **the multicast packets themselves**, byte for byte (same SSRC,
  sequence numbers and timestamps), sent once (no double send: Wi-Fi retries unicast frames itself), DSCP EF, no
  DTX. A smartphone that also receives the multicast drops the duplicates by sequence number as it does for the double
  send, so switching between the paths is seamless. With `frames` 2 or 3 (a hub setting, off by default, for
  fewer packets on the air; ADR-0014 point 5) a copy carries 2 or 3 consecutive Opus frames combined into one
  Opus packet without re-encoding (RFC 6716 section 3.2, `np_opus_combine()`), with its own SSRC (the one in
  `ACCEPTED`) and sequence numbers; its timestamp is the multicast timestamp of its first frame, so the clock is
  the same. A packet may hold fewer frames (after a lost frame), and frames whose Opus configuration differs go
  in separate packets.
- **Renew** about every 2 s (`renew_ms`); the hub stops a copy 8 s (`expiry_ms`) after the last `REQUEST` or
  `RENEW`, and at once on `STOP`.

### What the hub checks: `np_direct_hub_*`

`np_direct_hub_t` is the hub's side as plain C (host-tested; net_mcast uses it; mcastsim can replay the
`direct.session` vectors to behave the same). For each message, `np_direct_hub_rx()` goes through these steps
and stops at the first that applies:

| Step | Condition | Answer | Counter |
|---|---|---|---|
| 1 | more than 5 messages/s from this address (`NP_DIRECT_RATE_SOURCE`, bursts of 10; 256 buckets by a hash of the address; a bench load build may raise it: `rate_source`, below), checked first so one flooding address does not use up everyone's rate | none | `rate_limited` |
| 2 | more than 500 messages/s from all smartphones (`NP_DIRECT_RATE_ALL`, bursts of 500) | none | `rate_limited` |
| 3 | not a smartphone message (length, magic, type) | none | `malformed` |
| 4 | version not 1 | `REFUSED` `version` | `refused_version` |
| 5 | direct copies off | `REFUSED` `off` | `refused_off` |
| 6 | the source is not on the hub's network: outside the hub's subnet (address and netmask), the subnet's own or broadcast address, the hub itself, 0.0.0.0, 127/8, multicast, or source port 0 (`np_direct_source_ok()`) | `REFUSED` `not_local` | `refused_not_local` |
| 7 | `STOP` | valid cookie: the copy stops, `STOPPED` `on_request`; else none | `stopped`, `bad_cookie` |
| 8 | the group and port are not a stream the hub sends | `REFUSED` `unknown_stream` | `refused_unknown` |
| 9 | no valid cookie | `COOKIE` | `cookies` |
| 10 | this address and port already have a copy | the copy follows the asked stream and frames, `ACCEPTED` | `renewed` (same stream) / `switched` |
| 11 | this address has as many copies as allowed (1, `per_address`) | the oldest of them stops: `STOPPED` `replaced` to its port; go on | `replaced` |
| 12 | as many copies as the cap (`max_copies`) | `REFUSED` `full`, `retry_ms` 15000 | `refused_full` |
| 13 | otherwise | a new copy, `ACCEPTED` | `accepted` |

- `np_direct_hub_tick(h, now_ms)` (every 0.5 s or so) stops copies without a renew for 8 s: `STOPPED` `expired`.
- `np_direct_hub_set_on(h, false)` stops every copy: `STOPPED` `off`. `np_direct_hub_set_streams()` (the stream
  list changed) stops the copies of streams that are gone: `STOPPED` `unknown_stream`.
- The limits are hub settings: `max_copies` (the cap; the kit's default is set after the bench measurement),
  `per_address` (1; more only in a bench build that tests many copies from one PC), `frames_max` (1 = 20 ms
  packets; 2 or 3 after the hall test). The table size is fixed by the caller.
- **Addition (2026-09-30): the per-address message rate of step 1 is a hub setting too**, `rate_source`
  (messages/s) and `burst_source` (messages), two fields **at the end** of `np_direct_hub_t`. 0 (what
  `np_direct_hub_init()` sets, so existing callers behave as before) = the protective 5/s and bursts of 10
  (`NP_DIRECT_RATE_SOURCE`, `NP_DIRECT_BURST_SOURCE`): a smartphone sends one message every 2 s, so a show never needs
  more. Only a bench build that tests many copies from one PC raises them, together with `per_address`: N copies
  at one address send N / 2 renewals per second (250 copies: 125/s), and with 5/s one address keeps only
  about 10-18 copies alive (the others' renewals are dropped and they expire after 8 s; measured on the kit,
  measurements/direct-2026-09-30.md). The all-smartphones rate of step 2 stays 500/s in every build. Nothing on the
  wire changes.
- Counters (`np_direct_counters_t`): the copies now and at most since start, per stream, and one counter per
  row above, plus `expired`, `stream_gone`, `turned_off`. The hub adds the copies sent and the send errors.

### Old and new apps and hubs

| App | Hub | What happens |
|---|---|---|
| older (no direct copies) | any | it ignores `a=x-direct` (an unknown attribute) and plays the multicast, which the hub always sends |
| new | older, or direct copies off | no `a=x-direct` in the SDP: it plays the multicast (and shows the "keep the screen on" text, ADR-0014 point 3). It sends nothing to the hub |
| new | direct copies on | it asks, plays the copy, keeps the multicast joined as the fallback |
| new | turned off on air | `STOPPED` `off`, then SDPs without `a=x-direct`: back to the multicast |

What a new app does (advice to the listener; the rules the hub relies on are above):
1. No `a=x-direct` → multicast only. Otherwise send `REQUEST` from the stream's receive socket; no answer within
   1 s → send it again, up to 3 times, then play the multicast and try again every 5 s (the listener app's
   choice, 2026-09-30: a smartphone whose screen is off has no other path, and one 48-byte message per 5 s is far
   inside the 5 messages/s per address).
2. Play only packets from the hub's address with the `ACCEPTED` SSRC; ignore the multicast audio while copies
   arrive (with `frames` 1 both are the same packets anyway). The hub's answers and copies always come **from
   its direct port** (source port 5000), the multicast from another port of the hub, so the source port tells
   them apart; the hub sends each multicast packet just before its copies.
3. No copy for 1 s → play the multicast (still joined) and keep renewing; `STOPPED` `expired` → `REQUEST` at once.
4. Leaving the stream or the app: `STOP` (the hub stops by itself 8 s later if it gets lost).

### Venue network and cost

- Smartphones must reach the hub's UDP direct port and receive unicast from it (client isolation between smartphones can
  stay: the wired hub is not a Wi-Fi client); the venue's filter rules must allow it (venue-network.md).
- One copy at 64 kbit/s: 50 packets/s of 12 + 160 bytes of RTP, about 80 kbit/s on the Ethernet with headers
  (ADR-0014 "Capacity"). With `frames` 3: 17 packets/s of 12 + 480 bytes.
- The requests: one 48-byte `RENEW` and one 36-byte `ACCEPTED` per smartphone every 2 s.

### Reports from the smartphones: `REPORT` (contract addition, 2026-10-18, ADR-0034)

The listener app no longer shows its reception details to the audience
(ADR-0034); instead every smartphone that plays a stream sends the hub a
small, anonymous **REPORT**: how the sound comes and how well. Staff see the totals and each smartphone (by a random id)
in their tools through the control API (`/api/v1/listeners`, an addition to the control-API contract by p4-ctl), and
the show log gets per-stream totals. A REPORT is message type 4 on the direct port; **the hub never answers one**.

#### Announcement: `a=x-report:<port>`

A hub that takes REPORTs adds one session-level line to every stream's SDP, after `a=x-direct` (when there is one)
and before `m=`:

```
a=x-direct:5000
a=x-report:5000
a=x-presentation:468
m=audio 5006 RTP/AVP 96
```

- `<port>`: the UDP port the REPORTs go to, the hub's direct port (`NP_DIRECT_PORT_DEFAULT` 5000: one socket serves
  both). The hub's address is the SDP's `o=` address. The line follows the rules of `a=x-direct`: readers take the
  first token, later tokens are reserved; a bad port or a media-level line is ignored; a later valid line replaces an
  earlier one.
- `np_sdp_params_t.report_port` (sender, **at the end**; 0 = no line, so existing callers write the same bytes) and
  `np_sdp_desc_t.report_port` (receiver, **at the end**; 0 = absent or not valid).
- **No line = send no REPORT** (an older hub, or the hub's reports off). Reports do not depend on the direct copies: a
  hub with copies off but reports on announces `a=x-report` without `a=x-direct` and keeps its direct port open for
  REPORTs only (every other message there gets `REFUSED` `off`, as today).
- Why a line rather than sending to the direct port blindly: an older hub never gets REPORTs from a new app, and a
  hub whose copies are off (its direct port closed today) is not sent to.
- Size: `a=x-report:65535` and CRLF add 18 bytes; the largest SDP net_mcast writes (842-byte SAP packet,
  `phone_streams` key) stays at 860 of the 1024 bytes of a SAP packet.

#### The message

UDP, all numbers big-endian, **64 bytes** (`NP_DIRECT_REPORT_LEN`, more than `NP_DIRECT_PHONE_LEN`). Bytes 0-15 are
the header of every smartphone message; the report follows from byte 16.

| Bytes | Field | Value |
|---|---|---|
| 0-2 | magic | `41 43 44` ("ACD") |
| 3 | version | 1 (`NP_DIRECT_VERSION`) |
| 4 | type | 4 (`NP_DIRECT_REPORT`) |
| 5 | | 0 (reserved) |
| 6-7 | tag | the REPORT's number for this show id: 1, 2, 3 ... (65535 is followed by 1; never 0): a gap = a lost REPORT |
| 8-11 | group | the stream the smartphone plays: its multicast group (the SDP's `c=`) ... |
| 12-13 | port | ... and RTP port (the SDP's `m=`), as a `REQUEST` names it |
| 14 | frames | the copy's frames per packet as `ACCEPTED`; 0 on the multicast |
| 15 | | 0 (reserved) |
| 16 | report_version | 1 (`NP_DIRECT_REPORT_VERSION`) |
| 17 | path | what plays now: 0 none, 1 multicast, 2 direct copy (`np_direct_path_t`, the numbers of the listener core's `lsn_path_t`) |
| 18 | reason | why: 0 = none (the direct copy plays); 1-8 = the hub's last `REFUSED` / `STOPPED` code (the code table above: `full`, `not_local`, `unknown_stream`, `off`, `version`, `on_request`, `expired`, `replaced`); the smartphone's own: 16 `no_offer` (the SDP has no `a=x-direct`), 17 `app_off` (the app does not ask, e.g. a bench build), 18 `asking` (`REQUEST` sent, no `ACCEPTED` yet), 19 `not_arriving` (accepted, but no copy in the last second: the multicast plays), 20 `no_answer` (the hub does not answer: asking again every 5 s) |
| 19 | timing | 0 `off` (no presentation time), 1 `on_time`, 2 `late_wifi`, 3 `late_output`, 4 `measuring` (the output latency is not measured yet), 5 `early` (P beyond what the smartphone holds); the numbers of `lsn_pres_state_t` |
| 20 | clock | the hub's audio clock: 0 `unknown` (not measured yet, the first 10 s), 1 `ok` (followed), 2 `off` (beyond what the smartphone follows, `sender_clock_bad`) |
| 21 | flags | bit 0 captions shown, bit 1 captions read aloud, bit 2 **last** (the smartphone stopped: its last REPORT of this stream), bit 3 screen off; other bits reserved (0) |
| 22-23 | window_ms | the counts below are for this long, up to now (since the previous REPORT; 10000 normally) |
| 24-27 | show_id | the smartphone's random id for this show (below); never 0 |
| 28-31 | sdp_id | the stream's SDP `o=` session id (its low 32 bits; 1001.. for the hub's streams) |
| 32-33 | received | in the window: distinct packets that arrived, the late ones included (a double send's second copy and other duplicates not) |
| 34-35 | lost | ... packets that never arrived (by sequence number) |
| 36-37 | concealed | ... 20 ms frames played by loss concealment |
| 38-39 | late | ... packets that arrived after their playout time (dropped) |
| 40-41 | behind_ms | now, signed: how much later than the presentation time it plays (`behind_ms`); negative = earlier (`-early_ms`); 0 = on time or no P (`timing` says which) |
| 42-43 | output_ms | now, signed: the audio output latency the smartphone corrects for; -1 = not measured |
| 44-45 | delay_ms | now: the playout delay in use |
| 46-47 | clock_ppm10 | now, signed: the hub's clock against the smartphone's in 0.1 ppm (+ = the hub runs fast, `sender_ppm` x 10); -32768 = not measured |
| 48-63 | app | the app's version, printable ASCII (0x20-0x7E), at most 15 bytes (`NP_DIRECT_REPORT_APP_MAX`), NUL-padded, e.g. `1.14.0+52`; empty = not given |
| 64-65 | channels, wifi_band | **report version 2 only** (added 2026-10-28, 66 bytes; flags bit 4 = the Mono switch): what the smartphone decodes (1 mono, 2 stereo) and its Wi-Fi band ([Stereo streams](#stereo-streams-contract-addition-2026-10-28-adr-0036), "The REPORT, version 2") |

- **No answer, ever:** not to a good REPORT, not to a bad one (version, length, source). So the port gives nothing
  back for a REPORT (no amplification). A REPORT starts, renews and stops no copy: a smartphone with a copy keeps sending
  `RENEW` every 2 s.
- Readers ignore bytes beyond 64 (a later report version adds fields at the end, `report_version` + 1, and keeps this
  layout), the reserved bytes and unknown flag bits; unknown `path`, `reason`, `timing` and `clock` values are read as
  they are (the hub counts them as unknown). A REPORT shorter than 64 bytes, another magic, `report_version` 0 or
  `show_id` 0 is malformed. Counts saturate at 65535, `behind_ms` at +-32767.
- Loss as staff see it: (lost + late) / (received + lost) over the window.
- `np_direct_report_build(r, out, cap)` writes one (64 bytes; `NP_ERR_INVALID` for `show_id` 0, `path` above 2 or a bad
  app version), `np_direct_report_parse(in, len, r)` reads one (0 or `NP_ERR_MALFORMED`; an app byte outside
  0x20-0x7E reads as `?`); `np_direct_reason_name()`, `np_direct_path_name()`, `np_direct_timing_name()` and
  `np_direct_clock_name()` give the names above (the vectors and the API use them). `np_direct_type_name(4)` is
  `"report"` (it was `NULL`); `np_direct_build()` and `np_direct_parse()` stay for the 48- and 36-byte messages and
  still refuse type 4.

For the listener, from `lsn_stats_t` (advice; the bytes above are the rule): `path` = `path`; `reason` = 0 on the
direct path, else by `direct_state`: `NONE` with no `direct_port` 16, `NONE` with the app's switch 17, `ASKING` 18,
`ACCEPTED` 19, `NO_ANSWER` 20, `REFUSED` `direct_code`; `timing` = `pres_state`; `clock` = 0 for the first 10 s
(`sender_ppm` 0), then 2 if `sender_clock_bad` else 1; `received`, `lost`, `concealed`, `late` = the growth of
`packets` (plus `late` if `packets` leaves the late ones out), `lost`, `concealed`, `late` since the previous REPORT;
`behind_ms` = `behind_ms`, or `-early_ms` when `pres_state` is 5; `output_ms`, `delay_ms`; `clock_ppm10` =
`sender_ppm` x 10 rounded.

#### When a smartphone sends

- Only while it plays a stream whose SDP carries `a=x-report`: to the `o=` address and that port, **from the stream's
  receive socket** (the socket that asks for copies: the hub then knows whether the reporting socket has a copy).
- The first REPORT 10 s after the sound starts plus a random 0-1 s, then every 10 s (`NP_DIRECT_REPORT_MS`). Smartphones
  start at different moments, so their REPORTs spread out by themselves.
- One more at once when the path changes (direct and multicast), never sooner than 2 s (`NP_DIRECT_REPORT_GAP_MS`)
  after the previous one (then at the 2 s mark); its window is shorter.
- When it stops playing a stream (the listener leaves it, picks another language, the app closes, the stream is
  withdrawn): one REPORT with flag bit 2 (**last**) for the time since the previous one. A smartphone that changes language
  sends the old stream's last REPORT and starts the new stream's with the same show id and tag numbering. A smartphone that
  dies sends none: the hub calls it silent after 25 s without a REPORT (`NP_DIRECT_REPORT_SILENT_MS`).
- Rates: the REPORT goes through the same limits as every message on the port (5 per second per address with bursts of
  10, 500 per second from all smartphones). A smartphone with a copy sends 0.5 `RENEW` + 0.1 `REPORT` per second; 500 smartphones with
  copies 300 messages per second. On the air: 64 bytes + headers per smartphone every 10 s, about 9 bytes/s per smartphone
  (500 smartphones: under 5 kB/s).

#### The show id: anonymous, one per show

- The app draws a random 32-bit number from the system's secure random source (Dart `Random.secure()`), not 0. It is
  not made from anything about the smartphone (no Android ID, MAC address, advertising id or a hash of them), it is kept in
  memory only (never written to the smartphone's storage) and sent nowhere else.
- A new id at every app start, when the hub changes (another `o=` address), and after 20 minutes without playing
  (`NP_DIRECT_REPORT_ID_IDLE_MS`: the break between screenings). While playing it stays, also across a language
  change, so staff see one smartphone moving between streams. An id therefore lives for one screening.
- Two smartphones with the same id (about 1 in 34,000 shows with 500 smartphones) become one entry on the hub: harmless.

#### Privacy (ADR-0034 point 2)

- A REPORT holds only the reception facts above and the app version: no device id, model, OS version, name, account,
  location, Wi-Fi or smartphone-number data. (Version 2, 2026-10-28: the Wi-Fi **band** only, 2.4 / 5 / 6 GHz, which every
  smartphone on the same radio shares; not the network, the access point, the channel or the signal: "Stereo streams".)
- The hub keeps REPORTs **in RAM only**: per smartphone (its show id) the latest REPORT and its totals since its first one,
  forgotten 10 minutes after its last REPORT (`NP_DIRECT_REPORT_FORGET_MS`) and at every restart. Nothing of a smartphone
  is written to flash or the microSD card, and nothing leaves the venue's network (only the control API on the hub's
  own network serves it, to staff tools).
- The hub keeps no address with a report: `np_direct_hub_rx` uses the source address for the rate limit and the
  locality check and hands the report on without it. The staff views show the random id, never an address.
- The **show log gets per-stream totals only** (smartphones listening, direct and multicast, loss and lateness), no ids;
  written when the hub writes its show log, never on air.
- No cookie is asked for: a REPORT changes only statistics. The locality check and the rate limits protect it; a
  forged REPORT can at worst add a made-up smartphone to the staff view.

#### What the hub checks (`np_direct_hub_rx` with a report callback)

`np_direct_hub_t` gets two fields **at the end**: `report` (an `np_direct_report_fn`) and `report_ctx`. With `report`
NULL (what `np_direct_hub_init()` sets) a REPORT is handled as before: step 3 drops it as malformed. With a callback,
after steps 1 and 2 of the table above (the same buckets: a REPORT costs a token like any message):

| Step | Condition | Answer | Counter |
|---|---|---|---|
| R3 | type 4 but not a REPORT (`np_direct_report_parse`: length, magic, `report_version` 0, `show_id` 0) | none | `malformed` |
| R4 | version (byte 3) not 1 | none (never `REFUSED`) | `reports_dropped` |
| R5 | the source is not on the hub's network (`np_direct_source_ok`, as step 6) | none | `reports_dropped` |
| R6 | otherwise: `report(ctx, r, stream, has_copy, now_ms)`; `stream` = its index in the hub's stream list, -1 for a group and port the hub does not send (a last REPORT after a stream was withdrawn); `has_copy` = this address and port have a copy | none | `reports` |

- REPORTs are taken while direct copies are off too (step 5 does not apply to them).
- `np_direct_counters_t` gets `reports` and `reports_dropped` at the end.

#### Old and new apps and hubs

What the current hub does with a type-4 message (checked on main 4c4e5336, 2026-10-18): net_mcast's `direct_poll`
reads the first 64 bytes of a datagram into `np_direct_hub_rx`, which takes a rate token, finds no known type in
`np_direct_parse` (3), counts it in `malformed` and answers nothing (vectors: `report.older_hub`). With direct copies
off the port is closed. A new app sends REPORTs only to a hub that announces `a=x-report`, so this never happens in
practice.

| App | Hub | What happens |
|---|---|---|
| older (no REPORTs) | any | it ignores `a=x-report` (an unknown attribute) and sends nothing; the hub's view does not list it |
| new | older, or reports off | no `a=x-report`: it sends no REPORT; it plays as before |
| new | reports on | a REPORT every 10 s while playing, one when it stops |

#### Reports from the smartphones: the hub's side (p4-mcast/listener-reports, 2026-10-19)

net_mcast, Kconfig `HUB_MCAST_REPORTS` (**off by default**, until the bench has tried it with a smartphone;
bench variant `mcastreports`). On:

- **Announcement and port:** every stream's SDP carries `a=x-report:<HUB_MCAST_DIRECT_PORT>` (5000) from the first
  SDP on. The direct port is open from the sender's start, also with direct copies off: then a REPORT is taken and
  every other message gets `REFUSED` `off`, as the contract says; turning copies off on air no longer closes the port.
  The SDP grows by 17 bytes (`a=x-report:5000` + CRLF).
- **The table** (`src/mcast_reports.c`, host-tested): one entry per smartphone, found by its random show id (never by its
  address, which net_mcast never sees: `np_direct_hub_rx` keeps it), at most `HUB_API_LSN_PHONES_MAX` 500 smartphones.
  Each entry is the control API's `hub_api_lsn_phone_t` (its last REPORT as hub_api reads it: the stream as the hub's
  number 1..16, 0 for a group and port the hub does not send; `left` = the last flag; `clock_ppm10` -32768 = not
  measured; the app version), plus the tag of its last REPORT (`reports_lost` grows by `hub_api_lsn_tag_gap`). A REPORT
  that repeats the smartphone's last tag (a doubled packet) updates the entry but is not summed twice. A new smartphone beyond
  500 is not kept (`dropped`) until one is forgotten.
- **Ageing:** `playing`, `silent` (25 s without a REPORT) and `left` are hub_api's rules on the copy
  (`hub_api_lsn_state`). A smartphone is **forgotten 10 minutes after its last REPORT**: the sender task clears its slot
  (every byte of it) at the next 500 ms tick; a copy never contains it, even before the clear. A restart forgets all.
- **Memory (bytes per smartphone):** 56 (`hub_api_lsn_phone_t`) + 4 (the id again, packed for the search) + 2 (the last tag)
  = **62 bytes**, 500 smartphones = **31 000 bytes of PSRAM**, allocated once at the sender's start (only with the switch
  on); the table's own struct (the counters and the per-stream sums, two sets of 17 streams: about 860 bytes on the
  P4) is a PSRAM static too since 2026-10-27 (`EXT_RAM_BSS_ATTR`; before: internal RAM in every build). With copies
  off, the copies' table (`HUB_MCAST_DIRECT_MAX_COPIES` x 32 bytes, 8 KB at 250) is allocated too, as the hub's checks
  need it. Nothing on the audio path. Every allocation of the report path: "Into the show build" below.
- **Cost on the sender task (core 1):** the report callback runs in `direct_poll` (at most 16 messages per wake-up):
  a search over the packed ids (2 KB for 500 smartphones, in cache lines of 64 bytes) and one entry written under the lock;
  the entries themselves (PSRAM, one cache line each) are read only for a **new** smartphone, to find a free or forgotten
  slot (since 2026-10-27; before, a known smartphone's search also read the entry of every slot it passed: up to 32 KB of
  PSRAM per REPORT with 500 smartphones). On the PC 1.5 us per REPORT with 500 smartphones kept (`test_burst_500`; 1.7-2.2
  before). 500 smartphones send 50 REPORTs a second. The P4's figure is a bench step (below).
- **Thread rule:** the sender task is the only writer. It searches without the lock and takes `s_reports_lock` (a
  spinlock) only to write one smartphone (about 60 bytes). `net_mcast_get_reports()` (any task, hub_ctl) copies 8 smartphones
  per hold of the same lock, so neither side holds it for more than a few microseconds and nobody allocates.
- **The getter**, agreed with p4-ctl on 2026-10-19 (net_mcast.h):
  `size_t net_mcast_get_reports(hub_api_lsn_phone_t *out, size_t max, net_mcast_reports_t *c)`: the kept smartphones in
  table order and `net_mcast_reports_t` {`on`, `reports`, `rejected`, `dropped`, `now_ms`, `sent[17]`}; `now_ms` is
  taken after the copy (no smartphone's `last_ms` is later), `sent[s]` = stream s is sent now (the hub's stream list).
  `NET_MCAST_REPORTS` (defined) tells hub_ctl the function exists. hub_ctl aggregates the copy with
  `hub_api_lsn_aggregate()` / `hub_api_lsn_list()` (median and 95th percentile by nearest rank, the worst three, the
  listing order: control-api.md "Listeners"), so the API's figures and the hub's agree by construction.
- **Counters:** `reports` = REPORTs handed to the callback; `rejected` = type-4 messages that did not become a report
  (malformed, over the rate limit, another version, not from the hub's network); `dropped` = new smartphones not kept.
- **The log (no ids):** every `HUB_MCAST_REPORTS_LOG_S` (60) seconds, while any smartphone is kept or reported in the
  minute, and when a film ends (its title changes or goes: "Film title"), a head line and one line per stream with
  smartphones or REPORTs, through the sender's log ring (never waiting on the UART):

  ```
  listeners: 37 smartphones (30 direct, 7 multicast), 1 silent, 2 left; last 60 s: 222 REPORTs
  listeners: stream 1: 14 smartphones (12 direct, 2 multicast), 0 silent, 1 left, 1 late by 40 ms or more; 84 REPORTs, loss 0.3 % (lost 12, late 3 of 42000), behind max 140 ms
  listeners: stream -: 0 smartphones (0 direct, 0 multicast), 0 silent, 1 left, 0 late by 40 ms or more; 1 REPORT, loss 0.0 % (lost 0, late 0 of 500), behind max 0 ms
  ```

  The film's lines read `film ended:` and sum the whole film. Loss there is `(lost + late) / (received + lost)` over
  every window counted; "stream -" is a stream the hub does not send (a last REPORT after it was withdrawn). These
  lines are the per-stream totals ADR-0034 puts in the show log: they reach the hub's log (`GET /api/v1/log`) and
  whatever records it (the Show Player's show log, our recorder); nothing is written to flash or the card.
- **Bench steps** (only with agreement): image A's line with `mcastreports`
  (`tools\idf.ps1 fw-p4-hub -Variant mcast,mcastdirect,usb16,mcastlaptop,noui,mcastshare,mcastbr128,mcastopusc1,mcastreports,rev_lt_v3`).
  1. Boot: the line `listener reports (ADR-0034): on, a=x-report:5000, at most 500 phones ...`; `sap_listen.py`
     prints a `reports:` line for every stream. 2. `sap_listen.py`'s `report_build` (or the listener app with
     reports) sends REPORTs: a `listeners:` head line within 60 s, the stream lines with the counts sent; nothing
     answers on the port. 3. Load: 500 made-up smartphones (show ids 1..500) every 10 s from one PC (the rate limit per
     address needs `mcastload`, or several PCs): the `cost:` and `stats:` lines unchanged within their noise, no
     late frames; 501 smartphones: `dropped` 1. 4. Stop sending: after 25 s the smartphones count silent, after 10 minutes
     the head line stops.

## Presentation time (contract addition, 2026-09-30, ADR-0015)

Everyone in the hall should hear the film at the same moment, in sync with the picture: smartphones, Auracast and the
kit's local output (ADR-0015). The show has one **presentation time T**
(a show-profile value, about 500 ms, set per hall). The hub holds its own outputs to T and tells each receiver
when to play the audio it sends with one number, **P**.

### Announcement: `a=x-presentation:<ms>`

A hub that announces a presentation time adds one session-level line to every stream's SDP, after the venue
lines and `a=x-direct` (when present) and before `m=`:

```
a=x-venue-url:http://ecoframes.gr
a=x-direct:5000
a=x-presentation:468
m=audio 5006 RTP/AVP 96
```

(P 468 = T 500 minus O 32 ms: the 4-channel H2 card's 8 ms USB FIFO, `usbh2fs`. The 8-channel card's show builds,
`usbauto` and `usb8`, hold a 16 ms cushion since p4-audio's c306f18 of 2026-10-03: O 40 ms, **P 460** at T 500. The
vectors keep 468.)

- `<ms>`: **P** in whole milliseconds, **1-5000** (`NP_PRESENTATION_MAX_MS`). A decimal number, no sign, no unit.
- Readers take the first token after the colon; later tokens are reserved (ignored). A value that is not a
  number, 0, above 5000, or a line in a media section is ignored (the SDP reads as if the line were not there).
  Attribute names are case-sensitive. A later valid line replaces an earlier one.
- `np_sdp_params_t.presentation_ms` (sender, **at the end**; 0 = no line, so existing callers write the same
  bytes; above 5000 = `NP_ERR_INVALID`) and `np_sdp_desc_t.presentation_ms` (receiver, **at the end**; 0 = absent
  or not valid).
- Each stream's SDP carries its own line; a hub sends the same P in all of them (one T for the show). A receiver
  uses the P of the stream it plays.
- **No line (or 0) = no presentation time:** the receiver behaves exactly as before this addition (the listener
  app: its fixed 150 ms buffer and its automatic delay). This is ADR-0015 point 7, the backup of ADR-0014 point 7:
  an older hub, or a hub whose show has no T, changes nothing for anyone.

### What P means: the anchor and the sound at the ear

P is the time **from the anchor of a packet to the sound of that packet at the listener's ear**.

1. **The anchor.** For every packet of the stream a receiver gets (multicast or direct copy), it computes
   `r = arrival time − ts / 48000` (its own clock in seconds; `ts` the RTP timestamp, extended across the 32-bit
   wrap). The **anchor offset** `R` is the **smallest** `r` over the recent packets, i.e. the fastest-arriving
   ones. The anchor of timestamp `ts` is `A(ts) = ts / 48000 + R`: when that packet would arrive on the fastest
   path.
   - The fastest packets met no queue on the way (no Wi-Fi power-save burst, no retry, no DTIM wait), so their
     arrival is the hub's send time plus the network's fixed delay `d_min` (about 1-5 ms on the LAN and Wi-Fi).
     Every later packet only makes `r` larger; the minimum ignores it. No clock protocol and no hub timestamps are
     needed.
   - The second send of the double send (20 ms later, same bytes) never sets the minimum; nothing to do.
   - Direct copies of 1 frame (`frames` 1) leave the hub together with the multicast packet and count as they
     are. A copy of k frames (`frames` 2-3) leaves (k − 1) × 20 ms after the multicast packet of its first frame:
     use `arrival − (k − 1) × 20 ms` for it.
   - The minimum is taken over a **sliding window** (the receiver's choice; 10-30 s is a good start), so the
     anchor follows the drift between the receiver's clock and the RTP clock (the hub's audio clock, which is
     the laptop's: up to about ±100 ppm, 0.36 s per hour). A new SSRC (the hub restarted) starts a new anchor.
     Dropped frames keep the timestamps continuous (`np_rtp_stream_skip`), so they do not move it.
2. **The sound.** Sample `j` of the decoded frame of the packet with timestamp `ts` (0 ≤ j < 960 for 20 ms)
   must reach the listener's ear at `A(ts) + j / 48000 + P / 1000`. A receiver therefore writes it to its audio
   output at `A(ts) + j / 48000 + P / 1000 − L_out`, where `L_out` is its own output latency (from the write to
   the sound at the speaker or headphones; Android: AAudio timestamps, ADR-0015 point 3).
3. **What P covers.** Everything after the hub's send: the network's queueing and Wi-Fi bursts, the receiver's
   buffer, decoding and its output. It is **not** a buffer size: the receiver's buffer is what remains, about
   `P − L_out − decoding`.
4. **Late, never early.** A receiver that cannot make P (its output latency, or bursts that need a longer buffer
   than P leaves) plays later than P, never earlier, and says so (the listener: in its details, ADR-0015 point 3).
   It never cuts the sound to keep P.
5. **P changes on air** (the operator changed T): the SDP's version goes up by 1 and the new line is announced
   with the next announcement. The receiver moves to the new P when it sees it; how (at once with a short fade,
   or by resampling) is its choice.

### How the hub computes P: `P = T − O`

- **T** is the show's presentation time: from the moment a sample reaches the hub over USB (i.e. leaves the
  laptop) to the moment the audience hears it. The laptop shows the picture T after it sends the sound
  (ADR-0015 point 4), so every path that plays at T is in sync with the picture.
- **O** is the hub's **send offset**: from the moment the first sample of a decoded frame reaches the hub over
  USB to the moment the packet carrying that frame leaves the hub. For net_mcast, about 31-35 ms (39-43 ms with the
  8-channel card's 16 ms cushion):

  | Part of O | net_mcast |
  |---|---|
  | Opus lookahead: the decoded frame starts this long before the frame's first input sample | 6.5 ms (libopus in AUDIO mode: 2.5 + 4 ms, `OPUS_GET_LOOKAHEAD` = 312 samples); 2.5 ms with `CONFIG_HUB_MCAST_OPUS_LOWDELAY` (off by default, "Encoder budget for sixteen streams") |
  | The frame: the packet can leave only after its last sample | 20 ms |
  | USB FIFO: the audio task reads a 5 ms block from a FIFO held at `CONFIG_HUB_USB_TARGET_MS` | 8 − 5 = 3 ms; 16 − 5 = 11 ms with the 8-channel card (`usbauto`, `usb8`: P 460 at T 500) |
  | Waiting, encoding and sending: from the feed tap's last block of the frame to `sendto()` | 1.3-5 ms (the four streams are encoded one after another, about 1.25 ms each on the kit) |

  The four streams leave a few ms apart; the hub announces one P for all of them, so the later streams are up to
  about 4 ms later than the first (inside the tolerance). Where the hub takes O from and how it measures it:
  "Firmware implementation" and "The stats line".
- So the sound reaches the ear at: USB input + O + `d_min` + P = **T + `d_min`**. `d_min`, the network's fixed
  delay of a few ms, is known to neither side and is left in; ADR-0015 aims at −60 to +20 ms around the picture.
- A hub announces P only when its show has a T; T ≤ O (P would be 0 or less) announces nothing and logs why.
  Another sender (mcastsim, a PC tool) announces its own T minus its own offset the same way.

### Old and new receivers and hubs

| Receiver | Hub | What happens |
|---|---|---|
| older (no presentation time) | any | it ignores `a=x-presentation` (an unknown attribute) and plays at its own delay, as before. The laptop now shows the picture T after the sound, so such an app is off by about T minus its own delay (for T = 500 ms: a smartphone with the screen on about 0.2 s early): update the app before a show with a T |
| VLC and other SDP readers | any | they ignore the line (an unknown `a=` line) and play with their own buffer |
| new | older, or no T in the show | no `a=x-presentation`: the app plays exactly as before (fixed 150 ms, automatic delay) |
| new | announces P | it plays each packet at anchor + P − `L_out`; later if it cannot make it, and says so |
| new | P changed on air | a new SDP version with the new P: the app moves to it |

**Size.** The line adds at most 23 bytes to an SDP (`a=x-presentation:5000` with CRLF). The largest SDP net_mcast
can write, with the venue limits, `a=x-direct:65535` and `a=x-presentation:5000`, is 630 bytes, its SAP packet
654 bytes: still under the 1024 bytes of `NP_SAP_MAX_LEN` (a host test builds that SDP).

## Film title (contract addition, 2026-10-02)

We asked (2026-10-02) for the film's name on the smartphones, so the audience knows they are on the right film:
the laptop's player tells the hub what it plays (the now-playing report, `docs/control-api.md`, part p4-ctl), and
the hub announces that title with every stream. The listener app shows it on its playing screen, in its media
notification and on the lock screen. Display text only: it changes nothing about the sound.

### Announcement: `a=x-title:<title>`

A hub that knows the film adds one session-level line to every stream's SDP, the **last line before `m=`** (after
the venue lines, `a=x-direct` and `a=x-presentation` when present):

```
a=x-venue-url:http://ecoframes.gr
a=x-presentation:468
a=x-title:Το Μεγάλο Πράσινο Τείχος
m=audio 5006 RTP/AVP 96
```

- `<title>`: everything after the first `:` up to the line end, **UTF-8, 1 to 160 bytes** (`NP_TITLE_MAX`; a Greek
  letter takes 2 bytes, so a Greek title has up to 80 letters). The same title in every stream's SDP: the film is
  one, its versions are the streams (`s=` and `i=` stay the version's name and Program_Info).
- **No film known (or the title cleared): no line.** Nothing else changes; the SDP is byte for byte the SDP of
  before this addition.
- `np_sdp_params_t.title` (sender, **at the end**; NULL or `""` = no line, so existing callers write the same bytes)
  and `np_sdp_desc_t.title[NP_TITLE_MAX + 1]` (receiver, **at the end**; `""` = no title).

### What a title may hold: `np_title_clean()` and `np_title_ok()`

The hub gets the title from the laptop (a file name, a playlist entry), so it cleans it before announcing it.
`int np_title_clean(const char *in, size_t len, char *out, size_t cap)` reads `len` bytes (no NUL needed; NULL =
no title) and writes the title as it is announced, NUL-terminated (`cap` at least `NP_TITLE_MAX + 1`, else
`NP_ERR_NOSPACE`), returning its length, **0 = no title**:

1. **Not UTF-8:** each maximal ill-formed byte sequence becomes U+FFFD `�` (Unicode's "substitution of maximal
   subparts", as Python's and the browsers' decoders do): a stray byte, a cut-off sequence, an overlong form, a
   surrogate, anything above U+10FFFF.
2. **Line breaks and control characters become a space:** CR, LF, NUL, TAB and every other C0 control
   (U+0000-U+001F), DEL and the C1 controls (U+007F-U+009F, NEL among them), U+2028 LINE SEPARATOR and U+2029
   PARAGRAPH SEPARATOR. So **CR, LF and NUL are never sent**, and no title can end an SDP line or start a new one.
3. **Spaces:** a run of spaces becomes one space; spaces at the start and the end are removed. (Other characters
   are kept as they are, no-break spaces included.)
4. **Too long:** above 160 bytes the title is cut after its last whole character that leaves room for `…`
   (U+2026, 3 bytes), a space before the cut is removed, and `…` is added: at most 160 bytes, **never a split
   character**.
5. Nothing left (empty, only spaces or control characters): 0, no title.

`bool np_title_ok(const char *s, size_t len)` is true for exactly the strings `np_title_clean()` leaves as they
are (1-160 bytes, well-formed UTF-8, none of the characters of rule 2, no leading, trailing or double space).
`np_sdp_build()` refuses a title that fails it (`NP_ERR_INVALID`): a sender cleans first.

### Reading it

`np_sdp_parse()` reads `a=x-title:` at the session level only (a media-level line is ignored); the attribute name
is case-sensitive. The value is cleaned with `np_title_clean()`, so a receiver shows exactly what a hub would have
sent: an untidy title from another sender is tidied and cut, never refused; a value that cleans to nothing reads
as no title. A later line with a title replaces an earlier one; a later line that cleans to nothing does not.

The app treats the title as display text: anyone on the open audience Wi-Fi could announce a SAP of their own
(ADR-0012); the listener's catalogue already takes only announcements whose SAP origin is their sender's address.

### When the title changes: version, hash, and how fast a smartphone sees it

- The hub rebuilds every stream's SDP with the new line, **raises the `o=` version by 1** (RFC 4566 5.2: the
  session description changed; the session id stays, so it is the same stream) and announces the new SDPs at once,
  with the next 20 ms frame, not only at the next 2 s tick; then every 2 s as always. Clearing the title (no line)
  is a change too (version + 1). Setting the same title again changes nothing: no new version, no extra
  announcement.
- The SAP **message id hash** is the CRC-16 of the SDP text, so it changes with the title (and with the version).
  RFC 2974: a new hash means a new announcement of the session, which receivers take as an update. The listener's
  catalogue compares the hash: a new hash updates the entry (same group and port: playing goes on untouched, the
  direct copy is not asked again). Two different SDPs can have the same CRC-16 (1 in 65536): a receiver that also
  compares the `o=` version (it always goes up on a change) never misses one; one that compares only the hash
  misses that change until the next one.
- **How fast:** a smartphone that receives the multicast sees the new title with that immediate announcement: within
  the Wi-Fi's multicast delay (the DTIM wait: up to about 0.3 s with DTIM 3). If that one packet is lost, the next
  periodic announcement brings it, 2 s later (`CONFIG_HUB_MCAST_SAP_PERIOD_S`), and so on: in practice within
  about 2 s. SAP has no double send.
- A smartphone whose screen is off may receive no multicast at all (ADR-0014): it gets the title on its direct copy,
  below.

### On direct copies: the announcements to each copy

The direct-copy messages (36 / 48 bytes, "no answer larger than the message it answers") have no room for a
160-byte title, and the RTP copies must stay the multicast packets byte for byte. But the copy path already
delivers the hub's unicast to a locked smartphone. So a smartphone may ask for **its stream's SAP announcement on its copy**:

- **The ask:** bit 0 of the `flags` byte (byte 15) of `REQUEST` and `RENEW`, `NP_DIRECT_FLAG_ANNOUNCE` (0x01):
  "send me my stream's announcements". The other bits stay 0 (reserved). An older hub ignores the byte (it was
  reserved): the copy runs as before, without announcements.
- **The answer:** a hub that sends them sets the same bit in `ACCEPTED`'s `flags` (byte 15, reserved 0 so far):
  "this copy gets the announcements". A copy whose smartphone did not set the bit gets 0 there and no announcements,
  exactly as before. The bit follows the smartphone's latest `REQUEST` / `RENEW`.
- **What the hub sends:** the stream's SAP announcement packet, **byte for byte the one it sends to the SAP
  group** (header, `application/sdp`, the SDP with the title and everything else), from its direct port to the
  copy's address and port, **once every SAP period (2 s) per copy**, spread over the period (copy slot i in the
  20 ms cycle i mod 100), so a change reaches every locked smartphone **within about 2 s**, and a lost one comes
  again 2 s later. No `delete` packets on this path (a stream that is gone ends the copy: `STOPPED`
  `unknown_stream`). With SAP off in the profile, none.
- **The smartphone** receives three kinds of packets from the hub's direct port on its stream socket and tells them
  apart by the first byte: `0x41` ("A" of "ACD") a hub message, `0x80`-`0xBF` RTP (version 2), `0x20` a SAP
  announcement (version 1, IPv4, announce). It feeds the SAP packet to its SAP reader as it would one from the
  multicast (origin = the hub's address, which is also the packet's source address).
- **Cost:** one SAP packet (about 500-830 bytes) per copy per 2 s: about 2-3.3 kbit/s per smartphone next to the copy's
  80 kbit/s, 0.5-0.8 Mbit/s for 250 copies; on the P4 at most 3 `sendto()` per 20 ms cycle at the cap of 250 (about
  0.2 ms).
- net_proto: `np_direct_msg_t.flags` (**at the end**; written to and read from byte 15 of every message; 0 = the
  bytes as before), `np_direct_sub_t.flags` (**at the end**: the copy's bits as asked), `np_direct_hub_t.announce`
  (**at the end**; false, what `np_direct_hub_init()` sets = the bit is never echoed, the hub as before) and
  `np_direct_hub_announce(h, cycle, period, fn, ctx)`: calls `fn(ctx, ip, port, stream)` for each copy that gets an
  announcement in this cycle (slots `cycle mod period`, `+ period`, ...; only while on and `announce`), returns how
  many.

### Old and new apps and hubs

| App | Hub | What happens |
|---|---|---|
| older (no title) | any | `np_sdp_parse()` of the older app skips an unknown session attribute (checked in the listener core, `app-listener/core/src/lsn_sdp.c` on `np_sdp_parse()`: only `x-venue-*`, `x-direct`, `x-presentation`, `lang`, `ptime`, `rtpmap` are read; any other `a=` line is passed over), and a new SDP version with the same group and port only updates the catalogue entry (`lsn_catalog.c`): it plays on and shows no title. It never sets the flag, so it never gets announcements on its copy |
| VLC and other SDP readers | any | they ignore the line (an unknown `a=` line); a new version of a known session updates VLC's playlist entry |
| new | older, or no film known | no `a=x-title`: no title shown (the app's own text, e.g. the version's name). `ACCEPTED` without the bit: no announcements on the copy; the app keeps the last title it heard |
| new | announces a title | it shows it; a change within about 2 s (multicast, or the copy's announcements when the screen is off) |
| new | title cleared | the line is gone (version + 1): the app stops showing the old film's name |

**Size.** The line adds at most 172 bytes (`a=x-title:` + 160 + CRLF). The largest SDP net_mcast can write (venue
limits, `a=x-direct:65535`, `a=x-presentation:5000`, a 160-byte title) is 802 bytes, its SAP packet 826 bytes: under
the 1024 bytes of `NP_SAP_MAX_LEN` (a host test builds that SDP). net_mcast's SDP buffer grows from 768 to 832 bytes.

### The hub's side: `net_mcast_set_title()`

`esp_err_t net_mcast_set_title(const char *title)`: the film being played, from hub_ctl's now-playing report
(p4-ctl). NULL or `""` = no film (the line removed). Any task, before or after `net_mcast_start()`, also on air;
safe from another task (the value is copied under a lock; the sender task takes it with the next 20 ms frame,
compares it, and only a changed title makes a new version). **RAM only**: never written to flash (no
flash writes on air); after a restart no title is announced until hub_ctl sets it again. The title is cleaned
with `np_title_clean()` (any length is accepted and cut; the call always returns `ESP_OK`, there is nothing for the
caller to handle). The log says `title: "..." (a=x-title)` (`title: "..." (a=x-title; cleaned from N bytes)` when
the title given had to be cleaned or cut) or `title: none (no a=x-title)` on every change, and at boot
`title: none (no a=x-title until the player reports a film)`; `net_mcast_stats_t` has `title_len` (bytes announced, 0 = none) and `direct_announcements` (SAP
packets sent to copies) at the end; the `direct:` stats line ends in `| sap N` (that counter). The pure part
(cleaning, comparing, the log text: `src/mcast_title.c`) is host-tested (`test/test_mcast_title.c`: random bytes, the
version sequence of a series of reports, the hand-over between two threads under a lock).

## Live profile changes (2026-10-05, U16)

The decision U16 (2026-10-05): the four broadcast names, program info and language follow each film's audio
versions automatically, **between films only** (a film loaded or armed while nothing plays; never during a film or
an intermission). hub_ctl (p4-ctl) and the player decide when; this section is what the smartphone streams do with it.
No wire format changes: `s=`, `i=` and `a=lang` were always there, the version rule is RFC 4566's and the deletion
packet is RFC 2974's (`0x24`, "SAP" above). Not a contract change.

### What happened before (found 2026-10-05)

`hub_ctl_reload_profile()` (and `profile_apply`, the touchscreen, the admin app) ends in hub_ctl's
`take_profile_locked()`: it makes the profile live, republishes the router map and pushes the profile to the S31s
when a `bcast` / `all` key changed (the broadcasts concerned restart with the new Broadcast Name). Of net_mcast it
called only `net_mcast_set_presentation()` (Applies `sync`). net_mcast built every SDP from the copy of the profile
that `net_mcast_start()` took at boot, so after a reload with only names changed:
- every SAP announcement still carried the **old** `s=`, `i=` and `a=lang`, with the **same** `o=` version and the
  same message hash, every 2 s, until the hub restarted: the smartphones' lists kept the old names while the touchscreen,
  the admin app and the Auracast receivers showed the new ones;
- the audio was right as long as only names changed (each stream encodes its broadcast's output, and route changes
  reach that output on air), but a changed `board` / `slot` kept the stream on the old output, and a broadcast
  disabled on air kept its stream (and its old name) going.

### What the hub does now: `net_mcast_apply_profile()`

`esp_err_t net_mcast_apply_profile(const show_profile_t *profile)`: hub_ctl calls it with every profile it makes
live. Any task, cheap (the profile is copied under a spinlock; the sender task compares it with
what it runs at the next 20 ms frame). Before `net_mcast_start()` it does nothing (`ESP_OK`): the profile given to
`net_mcast_start()` is the start. RAM only. net_mcast applies what it is given at once: **when** (between films) is
hub_ctl's rule.

| Profile change | Smartphone streams | The other streams |
|---|---|---|
| a broadcast's `name`, `program_info` or `lang` | its SDP's `s=`, `i=`, `a=lang` (`a=lang` left out for a code without a BCP-47 tag, as at boot); **that SDP's `o=` version + 1**, its SAP announcement **at once**, then every 2 s as always. Its RTP stream goes on untouched: same SSRC, sequence numbers and timing, **no gap** | not touched: same SDP bytes, same version, not announced early |
| the same values again (or keys smartphones do not see: preset, rtn, usb_channel, encryption, ...) | nothing: no version, no announcement | — |
| a broadcast's `board` / `slot` | the stream encodes the new output from the next frame (same SSRC; no crossfade: the Auracast side restarts anyway) | not touched |
| a broadcast `enabled = false` | the stream **pauses**: a SAP deletion (`0x24`, the SDP last announced) at once and with the next 2 announcement ticks, no RTP packets (the RTP clock goes on), its direct copies stop (`STOPPED unknown_stream`) | not touched |
| that broadcast `enabled = true` again | it **resumes**: version + 1 (with any names changed meanwhile), announced at once, same SSRC; the sequence numbers jump by the time it was paused | not touched |
| `[multicast] double_send`, `sap` | from the next frame | — |
| a broadcast not streamed since the start (disabled at boot) enabled now | (since 2026-10-05, "Smartphone-only streams: the hub's side") it **starts on air** when its group fits beside the streams sent: a new SSRC, version 1, announced at once | not touched |
| `[multicast] enabled`, a streamed broadcast's group or port, a stream to start whose group collides with one sent | **only at the next start**: a warning `phone streams: group of stream 2: applies at the next restart (the rest applies now)`, the call returns `ESP_ERR_INVALID_STATE`, `net_mcast_stats_t.profile_restart` is true until a profile without such a change is given. Everything else in the profile is applied all the same | — |

**Versions per stream.** Each stream now has its own `o=` version (1 at boot). A change of something every SDP
carries (venue details, P, the film title, `a=x-direct`) raises every stream's version by 1, as before; a name change
raises only that stream's. RFC 4566 counts versions per session, so receivers compare a stream only with itself.

**How fast a smartphone sees it:** as for the film title ("When the title changes"): the immediate announcement within the
Wi-Fi's multicast delay (up to about 0.3 s), else the next periodic one, 2 s later. A smartphone whose screen is off and
that asked for announcements on its direct copy (flag bit 0) gets the new SDP there within about 2 s. A deletion
reaches copies only as `STOPPED unknown_stream` (no deletions on the copy path).

**The log** (one line per stream that changed; nothing for the others):

```
I (912345) net_mcast: stream 4: name "Cinema KIDS" -> "Cinema HI", program info "Παιδική εκδοχή" -> "Hard of hearing", lang ell -> eng (o= version 2, announced)
I (912345) net_mcast: stream 3: "Cinema AD" paused (disabled in the profile; SAP deletion sent)
I (975000) net_mcast: stream 3: resumed, name "Cinema AD" -> "Cinema AD2" (o= version 3, announced)
W (975000) net_mcast: phone streams: group of stream 2: applies at the next restart (the rest applies now)
```

`(o= version N)` without `announced`: the change was taken while the link was down or SAP is off; `announced when
the network is up`: before the first SDPs were built. The `stats:` line marks a paused stream (`s3 41200/0 paused`).
`net_mcast_stats_t` gains at the end `live_changes` (stream changes taken on air), `paused_streams` (bit i = stream
i+1 paused) and `profile_restart`.

### Smartphones and other receivers

| Receiver | What it does with a renamed stream |
|---|---|
| listener app (core) | `lsn_catalog.c`: a new `o=` version (or hash) for the same group and port updates the entry in place (same id): the stream list shows the new name, program info and language; playing goes on (same group and port, the RTP is untouched; the direct copy is not asked again). A deletion removes the entry |
| listener app (screens) | the playing screen, the spoken status and the media notification / lock screen show the name the stream was **selected** with until it is selected again (`current` is the player's stream snapshot; `StreamInfo` is the MediaItem's title) |
| VLC and other SDP readers | a new version of a known session updates the playlist entry; a deletion removes it |
| sap_listen | prints the new announcement and a line `stream 239.255.10.4:5010: name "Cinema KIDS" -> "Cinema HI", program info ... , lang el -> en, version 1 -> 2`; a deletion prints `SAP DELETE` |

## Smartphone-only streams (contract addition, 2026-10-05, ADR-0019)

ADR-0019 (the decision U17): up to eight versions per film.
Four go on Auracast and to smartphones: the broadcasts' smartphone streams, **streams 1..4**, as before. Up to four more go to
smartphones only: `[phone.1]` .. `[phone.4]` of the show profile ([show-profile.md](show-profile.md) "Smartphone-only
streams"), the hub's **streams 5..8**. No S31 sends them, so headsets and hearing aids cannot hear them. Everything
else about a smartphone-only stream is what a broadcast's smartphone stream has always been: Opus, RTP, double send, SAP every
2 s, direct copies (ADR-0014), the presentation time (ADR-0015, the same P for all eight), the venue details and the
film title.

### Default plan for streams 5..8

| Stream | Profile | Group | Port | `o=` session id |
|---|---|---|---|---|
| 5 | `[phone.1]`, `group.p1` | 239.255.10.5 | 5012 | 1005 |
| 6 | `[phone.2]`, `group.p2` | 239.255.10.6 | 5014 | 1006 |
| 7 | `[phone.3]`, `group.p3` | 239.255.10.7 | 5016 | 1007 |
| 8 | `[phone.4]`, `group.p4` | 239.255.10.8 | 5018 | 1008 |

- `np_default_phone_streams[NP_DEFAULT_PHONE_STREAM_COUNT]` (4, tags `P1` .. `P4`): **an addition**, next to
  `np_default_streams[]`, which stays the four broadcasts. A zero-filled `group.pN` in the profile means this default,
  as a zero-filled broadcast group means `np_default_streams[]`.
- The eight defaults pass `np_mcast_check_plan()` as one plan: eight groups with eight MACs, eight even ports
  (vectors `phone_streams.plan_checks`). A hub checks all the streams it sends as one plan, the broadcasts first.
- The `o=` session id is 1000 + the stream number, as for streams 1..4 (1001..1004).

### Announcement: `a=x-phone-only`

A smartphone-only stream's SDP carries one more session-level line, a property attribute (RFC 4566 section 5.13,
`a=<flag>`, no value), **right after `a=lang`** (or after `a=recvonly` when there is no `a=lang`), before the venue
lines:

```
v=0
o=- 1005 1 IN IP4 192.168.50.10
s=Cinema CLEAR
i=Καθαροί διάλογοι
c=IN IP4 239.255.10.5/1
t=0 0
a=recvonly
a=lang:el
a=x-phone-only
a=x-venue-wifi:Cinema Wi-Fi
a=x-venue-name:EcoFrames
a=x-venue-url:http://ecoframes.gr
m=audio 5012 RTP/AVP 96
a=rtpmap:96 opus/48000/2
a=fmtp:96 sprop-stereo=0; cbr=1
a=ptime:20
```

- **Meaning:** this version is sent to smartphones only (Wi-Fi multicast and direct copies). No Auracast broadcast carries
  it. The listener app marks it in its list (for example "Smartphone only"), so a guest with an Auracast receiver or a
  hearing aid knows it is not on the air for them, and a smartphone user knows only the smartphone has it.
- **Absent:** a broadcast's smartphone stream, also heard on Auracast, as every stream before this addition. **The
  broadcasts' SDPs do not change**, byte for byte.
- **The line never changes while a stream lives:** a stream number is either a broadcast (1..4) or smartphone-only (5..8).
  A version that moves from a smartphone-only stream to a broadcast between films moves to another stream, with another
  group and port.
- `np_sdp_params_t.phone_only` (sender, **at the end**; false = no line, so existing callers write the same bytes) and
  `np_sdp_desc_t.phone_only` (receiver, **at the end**; false = absent).
- **Reading** (`np_sdp_parse()`): session level only. The value is `x-phone-only` exactly, or `x-phone-only:` with
  anything after it (reserved for a later value; read as true today). Media level, another case (`X-Phone-Only`) and a
  longer name (`x-phone-only-x`, `x-phone-onlyx`) are ignored. A receiver that finds the line knows the stream is
  smartphone only; one that finds none treats the stream as before.
- **Size:** the line is 16 bytes with CRLF. The largest SDP net_mcast can write grows from 802 to 818 bytes, its SAP
  packet from 826 to 842 bytes: still under `NP_SAP_MAX_LEN` (1024) and net_mcast's 832-byte SDP buffer (a vector
  builds that SDP).

### Old and new apps and hubs

| App | Hub | What happens |
|---|---|---|
| older (no smartphone-only reading) | sends smartphone-only streams | the line is an unknown session attribute: an older `np_sdp_parse()` (which the listener core's `lsn_sdp.c` wraps) passes it over. The older app lists the stream like any other (name, language, program info) and plays it. It shows no mark, so a smartphone-only version looks like the others. Its catalogue holds 32 streams (`LSN_MAX_STREAMS`), eight are fine. A listener built with this `np_sdp_parse()` has `phone_only` in the parsed SDP and only needs to show it |
| VLC and other SDP readers | any | they ignore the line and play the stream |
| new | older (four streams, no line) | no stream is marked: all are also on Auracast, which is true |
| new | sends smartphone-only streams | streams 5..8 are marked smartphone only |
| sap_listen | any | prints `phone only: no Auracast broadcast carries this version (a=x-phone-only)` after the announcement |

A smartphone tells streams apart by group and port, as always. The hub's stream list for direct copies
(`np_direct_hub_set_streams()`) holds the streams sent now, up to `NP_DIRECT_MAX_STREAMS` (8, unchanged since
ADR-0014). A smartphone asks for a copy by group and port, so a smartphone-only stream needs nothing new on the direct port.

### Smartphone-only streams: the hub's side

net_mcast (p4-mcast/phone-streams, 2026-10-05). Not a contract change: what the hub does with the profile's
`[phone.N]`.

- **Which streams.** Stream 1..4 per enabled broadcast with an output, as before; stream 5..8 per enabled
  `[phone.1..4]` (`show_profile_t.phone[k].enabled`). **Default unchanged:** a profile without `[phone.N]` (every
  built-in default, every file written before 2026-10-05) has none, and the hub sends the broadcasts' streams only:
  the same packets, SDPs, SAP and direct copies as before (the stats count no more streams, the `stats:` line is the
  same).
- **Where the sound comes from.** The 8-wide stream tap of audio_hub (`audio_hub_add_stream_tap()`, p4-audio's
  contract addition of 2026-10-05, runbooks/p4-audio-phone-feeds.md): channel
  4 + *k* is the router's smartphone feed of `[phone.(k+1)]`, one USB channel or the mono mix of two, rendered by the
  router like an output (crossfades, routing test, meters). All eight channels come from the same USB frames and are
  taken before the delay line, so **P = T − O holds for the smartphone-only streams unchanged**: one `a=x-presentation`
  for all eight.
- **Groups.** `group.p1..p4`, a zero-filled entry = the default 239.255.10.5:5012 .. .8:5018. At the start the
  enabled broadcasts must form a valid plan, as before (else no stream at all). Each enabled smartphone stream is then
  added with `np_mcast_check_plan()` beside them; one that does not fit is **left out** with
  `stream 5 "..." smartphone only (feed ch4) -> 239.255.10.2:5012: not streamed (two streams share a group MAC or a
  port)` and `start_failed` bit 4: never the broadcasts. (show_profile already refuses such a profile when
  `[multicast] enabled`.)
- **The SDP:** `o=` session id 1005..1008, `s=` / `i=` / `a=lang` from `[phone.N]`, `a=x-phone-only`, and the
  venue, `a=x-direct`, P and title lines as every stream. SAP every 2 s, the same 2-s period for all.
- **Live (Applies `phone`, U16).** `net_mcast_apply_profile()` treats streams 5..8 like the broadcasts' ("Live
  profile changes"): a new `name`, `program_info` or `lang` changes that stream's SDP only (version + 1, announced
  at once, RTP untouched); `enabled = false` pauses it (three SAP deletions, its copies `STOPPED unknown_stream`);
  `enabled = true` resumes it (same SSRC). **New:** a stream enabled that was not streamed since the start (a
  smartphone-only stream the next film uses, or a broadcast that was disabled at boot) **starts on air**: the sender task
  checks its group against the streams set up, opens its encoder (about 39 KB, in PSRAM), takes a new random SSRC
  and announces version 1 at once:
  `I (912345) net_mcast: stream 5 "Cinema CLEAR" smartphone only (feed ch4) -> 239.255.10.5:5012: started on air (o=
  version 1, announced)`. Smartphones see it in their list within about 2 s; its RTP starts with the next frame. Only a
  changed group of a stream already set up (`group.pN` is Applies `mcast`), a stream to start whose group collides
  with one sent (`stream 6 (group or port collides with a stream sent now)`), and `[multicast] enabled` wait for a
  restart (`ESP_ERR_INVALID_STATE`, `profile_restart`). This replaces the earlier rule "a broadcast not streamed
  since the start waits for a restart" (2026-10-05).
- **Direct copies:** the hub's stream list holds every stream sent now in stream order (up to 8,
  `NP_DIRECT_MAX_STREAMS`); a stream started, paused or resumed changes the list, and the copies follow their
  stream by group and port (`np_direct_hub_set_streams()`).
- **Send order and the offset.** The streams are encoded and sent one after another in stream order, the broadcasts
  first. With eight streams the last one leaves about 9 ms after the first (seven more encodes, about 1.35 ms each on
  the kit at complexity 2), so its smartphones play about 8 ms after the nominal P assumes (the default
  `CONFIG_HUB_MCAST_SEND_WAIT_US` 2.5 ms is the middle of four streams). Within lip-sync tolerance; P stays one
  value for all streams (an `a=x-presentation` per stream would differ by stream, which the listener does not
  expect). The `offset:` line shows `s5` .. `s8`.
- **Stats** (`net_mcast_stats_t`, additions at the end): `phone_on` (bit *k*: stream 5 + *k* is sent now: set up and
  not paused), `start_failed` (bit *i*: stream *i* + 1 is enabled but not sent: its group does not fit, or its encoder
  could not be opened), `phone_packets_sent[4]`, `phone_send_errors[4]`, `phone_direct_per_stream[4]` (the copies:
  `direct_copies` is the sum of `direct_per_stream` and these), `phone_send_offset_us[4]`. `paused_streams` has bits
  4..7 for streams 5..8 and `streams` counts every stream set up. The arrays sized 4 stay the broadcasts': a
  consumer written before reads the same numbers. For hub_ctl's `status.phone_streams[k].air`: `phone_on` bit *k* =
  `on_air`; enabled in the live profile but not `phone_on` = `waiting` (paused, a restart pending, `start_failed`,
  or multicast not running). `packets` / `errors` / `copies` = `phone_packets_sent[k]` / `phone_send_errors[k]` /
  `phone_direct_per_stream[k]`.
- **The log:** the `stats:` line lists `s5` .. `s8` after `s4` (`pkts/err ... s5 1000/0 s6 1000/0`), the
  `offset:` and `direct:` lines likewise.

## Laptop-encoded streams (contract addition, 2026-10-06, ADR-0023)

ADR-0023 (plan B, accepted 2026-10-06): the show
laptop decodes every version of the film anyway and a laptop CPU encodes 16 Opus streams with a few percent of one
core, while the P4 runs out of core time somewhere between 8 and 16 streams (ADR-0020 point 6, "Encoder budget for
sixteen streams"). So the laptop may send **already-encoded Opus frames** of the smartphone streams to the hub over Ethernet.
The hub stays the clock and the voice of the system: it wraps each frame in **its own** RTP stream (its SSRC, its
sequence numbers, its timestamps), sends it at the time its own encoder would have, and keeps SAP, the presentation
time P (ADR-0015), double send, direct copies (ADR-0014), live renames (U16) and the smartphone-only mark exactly as they
are. **Nothing changes for smartphones, the listener app or VLC**: they cannot tell a laptop frame from a hub frame.

**Off by default** (`CONFIG_HUB_MCAST_LAPTOP=n`): the hub encodes every stream as before, opens no
port, and its SDPs are byte for byte the same. The player sends only to a hub that says it accepts the frames
("How the player knows").

### The source rule: the hub encodes first

Our rule (2026-10-06): **shows with 4 or 8 versions never depend on the laptop's encoder**, and
work with any player or `show.ps1`.

- **K** (`hub_encode_max`, `CONFIG_HUB_MCAST_HUB_ENCODE_MAX`, default **4**; 8 if bench test 1 shows the margin): of the
  streams the hub sends now, **in stream order** (the enabled broadcasts 1..4 by number, then the smartphone-only streams
  5..8; a disabled or paused stream does not count), the **first K are always encoded by the hub itself**, whatever the
  laptop sends. Only the streams after them come from the laptop.
  - Four broadcasts and four smartphone-only streams, K 4: streams 1..4 from the hub, 5..8 from the laptop.
  - Broadcast 2 without a version in this film: streams 1, 3, 4, 5 from the hub, 6..8 from the laptop.
  - K 8 (or fewer than K streams): the hub encodes everything, the laptop's frames are not used.
- **Sources move between films only:** the plan is made at the start and again with a profile that changes which
  streams are sent or K (`net_mcast_apply_profile()`, which hub_ctl calls between films, U16). The same profile again,
  or a change of other keys (names, T), moves nothing. **During a film a stream changes source only because something
  failed** (below).
- **Laptop frames stop** (cable out, the player crashed, `BYE`): the streams after the first K go **quiet**: still
  announced (SAP every 2 s, so smartphones keep them in their list and resume at once), no audio, and **never silently**:
  their status says `none` with the reason (`missing`, `waiting`, `unmapped`) on the stats, the `laptop:` log line, the
  `STATUS` answer and the control API. Streams 1..K are not affected. When usable frames come again
  the stream plays from them at once.
- **Overload hand-off (optional):** when the hub's own encoder misses its 20 ms deadline (3 cycles over 20 ms in one
  second, "Encoder complexity"), and the laptop said it can send the hub's streams too (`HELLO` flag `standby`) and
  sends them, the hub hands **its highest stream** to the laptop (one per second at most) until the next plan (the
  next profile that changes the streams or K) or until those laptop frames stop (then the hub encodes it again).
  Without standby frames, or with `CONFIG_HUB_MCAST_LAPTOP_STANDBY=n`, it only raises an **alarm** (`hub_overload`,
  health `overload` on its own streams).
- **Capacity:** once a second the hub computes how many streams it could encode now with margin (75 % of the 20 ms
  cycle over its measured time per stream, at most 8): `STATUS.capacity`, `net_mcast_stats_t.capacity`. It informs the
  operator and the player (a laptop with standby may offer to take the streams above it); K stays the rule.

### The input port and its messages

One **unicast UDP port** on the hub, `NP_LAPTOP_PORT_DEFAULT` **5100** (`CONFIG_HUB_MCAST_LAPTOP_PORT`), open only while
the input is on; separate from the control API (TCP 80) and the direct port (5000). The laptop sends every message
from one socket to the hub's address and this port; the hub answers `HELLO` and `BYE` with `STATUS` to the address
and port they came from. All numbers big-endian.

Every message ends in an **8-byte tag**: SipHash-2-4 (`np_siphash24`, the direct copies' function) with a 16-byte
**key** over all the bytes before the tag, written as a big-endian 64-bit number. The hub makes a new random key at
every boot (`esp_fill_random`); the player gets it from the control API ("How the player knows").
A message whose tag does not match is dropped (`NP_ERR_TAG`), so a smartphone on the open audience Wi-Fi cannot put its
own sound on a smartphone stream; the only answer to a wrong key is an untagged `STATUS` `bad_key` (below).

**AUDIO** (laptop → hub): one 20 ms frame of one stream, `NP_LAPTOP_AUDIO_HDR` (32) + payload + 8 bytes.

| Bytes | Field | Value |
|---|---|---|
| 0-2 | magic | `41 43 4c` ("ACL") |
| 3 | version | 1 (`NP_LAPTOP_VERSION`) |
| 4 | type | 1 `AUDIO` |
| 5 | stream | the hub's stream number 1..16 (`NP_LAPTOP_MAX_STREAMS`; the hub has 8 today: 1..4 broadcasts, 5..8 smartphone-only) |
| 6 | codec | 1 `NP_LAPTOP_CODEC_OPUS`: one Opus frame (RFC 6716) of 20 ms, mono, the RTP clock 48 kHz (RFC 7587); 2 `NP_LAPTOP_CODEC_OPUS_STEREO` (added 2026-10-28): the same, stereo ("Stereo streams") |
| 7 | flags | 0 (reserved) |
| 8-11 | epoch | the laptop's card stream ("Positions and epochs"), not 0 |
| 12-19 | position | the **USB position of the frame's first input sample**: frames written to the hub's USB card since that card stream started |
| 20-23 | seq | frames of this stream, +1 per frame (for the laptop's own logs; the hub numbers its RTP itself) |
| 24-25 | lookahead | the laptop encoder's lookahead in samples at 48 kHz (`OPUS_GET_LOOKAHEAD`: 312 in AUDIO, 120 in RESTRICTED_LOWDELAY), at most 960 |
| 26-27 | payload_len | 1..1275 |
| 28-31 | | 0 (reserved) |
| 32.. | payload | the Opus packet: one frame, TOC code 0, mono (s bit 0), 20 ms (CELT config 19/23/27/31, hybrid 13/15, SILK 1/5/9) |
| last 8 | tag | SipHash-2-4 of bytes 0 .. 31 + payload_len |

The length must be exactly 40 + payload_len; a payload that is not one 20 ms mono frame
(`np_opus_frame_samples() != 960`), stream 0 or above 16, or epoch 0 is malformed. The hub takes frames of up to 512
bytes (204 kbit/s, its RTP packet size); longer ones are dropped and counted. **Encoder settings** are the laptop's
choice (ADR-0023 point 2: complexity, bandwidth, bit rate): the smartphones decode any Opus. Advised: 64 kbit/s CBR like the
hub (the same airtime, the same Wi-Fi sizing), no DTX (a continuous stream), no in-band FEC.

**HELLO** (laptop → hub, every `NP_LAPTOP_HELLO_MS` 1000 ms) and **BYE** (the laptop stops on purpose), 68 bytes:

| Bytes | Field | Value |
|---|---|---|
| 0-4 | magic, version, type | "ACL", 1, 2 `HELLO` / 3 `BYE` |
| 5 | flags | bit 0 `NP_LAPTOP_FLAG_STANDBY`: the laptop can also send the hub's own streams (overload hand-off); other bits 0 |
| 6 | codec | 1 (Opus) |
| 7 | | 0 |
| 8-11 | epoch | the card stream now (not 0) |
| 12-19 | position | the next position the laptop writes (information, logs) |
| 20-23 | streams | bit s-1: the laptop sends stream s |
| 24-25 | lookahead | as in `AUDIO` |
| 26-27 | | 0 |
| 28-59 | name | the sender, UTF-8, NUL-padded (32 bytes, no NUL when full), e.g. "Inclusia Player 0.29.0" |
| 60-67 | tag | over bytes 0-59 |

**STATUS** (hub → laptop, the answer to each `HELLO` and `BYE`, at most one per 50 ms), 68 bytes: the capability and
every stream's source and health.

| Bytes | Field | Value |
|---|---|---|
| 0-4 | magic, version, type | "ACL", 1, 16 `STATUS` |
| 5 | code | 0 `ok`, 1 `off` (the input is off: the hub encodes every stream; send nothing), 2 `bad_key` (the tag did not match: fetch the key again; this answer carries **no tag**, 8 zero bytes), 3 `bad_codec`, 4 `version` (the `HELLO`'s version is not 1) |
| 6 | flags | bit 0: the hub takes hand-offs (standby) |
| 7 | hub_encode_max | K |
| 8-11 | epoch | the `HELLO`'s, echoed |
| 12-15 | offset_us | the hub's send offset O (`NET_MCAST_SEND_OFFSET_US`, 32000 with the defaults): every laptop frame leaves so that its O is this |
| 16-19 | want | bit s-1: the hub sends stream s **from the laptop's frames** now (the streams after the first K, and handed ones): send these |
| 20-23 | standby | bit s-1: the hub encodes s itself and takes the laptop's frames for it on overload (only with flags bit 0): send these too if you can |
| 24-25 | timeout_ms | the hub's timeout of a stream (`CONFIG_HUB_MCAST_LAPTOP_TIMEOUT_MS`, 200) |
| 26 | streams_max | streams the hub can send (8) |
| 27 | capacity | streams the hub could encode now with margin, 0 = not measured |
| 28-59 | source, health | per stream 1..16 two bytes: source (0 `off`, 1 `hub`, 2 `laptop`, 3 `none`: quiet, it should come from the laptop) and health (0 `ok`, 1 `waiting`: no frames yet or after `BYE`, 2 `late`: frames arrived after their send time in the last second, 3 `missing`: no usable frame for `timeout_ms`, 4 `unmapped`: the hub cannot place the epoch on its USB stream, 5 `overload`: the hub's encoder missed its deadline, or the stream was handed to the laptop for it) |
| 60-67 | tag | over bytes 0-59 (0 for `bad_key`) |

- `HELLO`, `BYE` and `STATUS` are all 68 bytes (`NP_LAPTOP_MSG_LEN`): **no answer is larger than the message it
  answers**. Readers ignore bytes after the 68 (later versions add fields at the end); a later version keeps this
  layout and gets `STATUS` `version` from a version-1 hub.
- The hub never answers `AUDIO`, an unknown type, a malformed message or a `STATUS`.
- `np_laptop_build(m, key, out, cap)` writes a message with its tag (`NP_ERR_INVALID`, `NP_ERR_NOSPACE`);
  `np_laptop_parse(in, len, key, m)` reads one and checks its tag (0, `NP_ERR_MALFORMED`, or `NP_ERR_TAG`; an untagged
  `bad_key` `STATUS` reads with `authentic` false); `np_opus_frame_samples()`; `np_laptop_type_name()`,
  `np_laptop_code_name()`, `np_laptop_source_name()`, `np_laptop_health_name()` give the names used here and in the
  vectors (key `laptop`).

### Positions and epochs (the laptop's side)

- **Position** = the count of sample frames the laptop has written to the hub's USB card since **its card stream**
  started (the WASAPI stream it opened on the card, i.e. the USB streaming interface going active): the first frame of
  that stream is position 0. ADR-0023 point 1's mpv tap counts exactly these frames (after the mapping and gains,
  before WASAPI), silence it wrote included.
- **Epoch** = a random non-zero 32-bit number for that card stream, kept as long as the positions count on, new
  whenever they restart (the player opened the card again, e.g. a new mpv). The epoch belongs to the card stream, not
  to the encoder process: an encoder service restarted in the middle of a film goes on with the tap's epoch and
  positions.
- **Frames:** each stream's frames are consecutive (`position` +960 each), and all streams share one grid: the frames
  start at multiples of 960 (position 0 is the first frame's first sample). A missing frame is a gap (the smartphones
  conceal it); a frame not after the last one is dropped.
- **When to send:** each frame as soon as it is encoded. The hub sends it at the time its own encoder would ("How the
  hub places a frame"): about 2.5 ms after the frame's last sample has come out of the hub's USB FIFO. The tap writes
  the samples before WASAPI's buffer and the hub's 8 ms FIFO, so a frame encoded at once arrives in time with a margin
  of about the WASAPI buffer plus the FIFO; one that arrives up to 40 ms later is still sent (`late`), later or more
  than 250 ms early is dropped. The `STATUS` health and the `laptop:` line's `lead min` show the margin.
- **Which streams:** `STATUS.want` (needed) and, with standby, `STATUS.standby`. A frame of a stream the hub encodes
  itself without standby is ignored. The hub holds 16 frames per stream; it reads up to 18 messages each time it wakes
  (every 5 ms), and lwIP queues 32 (`CONFIG_LWIP_UDP_RECVMBOX_SIZE` in the laptop builds): sending a frame of every
  stream back to back is fine.
- **Bandwidth:** 16 streams at 64 kbit/s are about 50 × 16 packets of 200 bytes a second, 1.3 Mbit/s on the wired LAN.

### How the hub places a frame and keeps P (ADR-0015)

1. **USB positions from audio_hub** (a contract addition of audio_hub): for every 5 ms block of the
   stream tap, the USB stream it belongs to (a count of card streams) and the USB position of its first frame, the
   frames read from USB (then pad frames of a dry FIFO) and the frames trimmed inside it (catch-up). On main since
   2026-10-07 (p4-audio's `contract/audio-hub-block-pos`: `AUDIO_HUB_BLOCK_POS`, `audio_hub_block_pos()`, called
   by net_mcast's tap for every block); a hub built without it keeps every laptop stream quiet with health
   `unmapped`.
2. **The epoch on the USB stream:** a new epoch is placed on the card stream running at its first message (or the
   first that runs after it); it stays there until audio_hub runs another card stream (the laptop's ended); after that
   only a new epoch is placed. Placed: `STATUS` health is not `unmapped`, `net_mcast_stats_t.laptop_placed`.
3. **Position → the hub's clock:** the newest full block of that stream gives (USB position after it, tap index after
   it, its tap time). A position maps to the tap index by the frame count, and to a time by the **rate measured from
   the tap's own stamps** over each second (the P4's audio clock: the USB feedback holds the laptop to exactly this
   rate). A dry or trimmed block re-anchors with the next full block.
4. **The send time:** a frame leaves at
   `due = t(position + 960) + (L_hub − L_laptop) + CONFIG_HUB_MCAST_SEND_WAIT_US + (CONFIG_HUB_USB_TARGET_MS − FIFO level)`,
   `t(position + 960)` being the tap time of the frame's end, `L` the lookaheads. These are the parts of the hub's own
   measured offset ("The stats line"), so a laptop frame sent at `due` has **O = `NET_MCAST_SEND_OFFSET_US`** exactly:
   the hub's nominal offset, 32 ms with the defaults (40 ms with the 8-channel card's cushion), whatever the laptop's lookahead (a laptop in
   RESTRICTED_LOWDELAY is sent 4 ms later, so its decoded frame starts where the hub's would).
5. **P per stream:** each stream's P is T − O of its source; a laptop stream's O is the nominal one, so **every stream
   announces the same `a=x-presentation` as today**, and a source change (plan, failure, hand-off) moves neither P
   nor any receiver's anchor (the RTP timestamps follow the same clock).
6. **RTP:** the hub's SSRC and sequence numbers; the timestamp is the tap index of the frame's first sample plus the
   stream's random offset, the same rule as its own frames, so the timestamps stay continuous across a source change
   (a jump of less than one frame at most, inside the gap such a change makes). Double send, direct copies (20 ms and
   combined 40/60 ms), SAP, `a=x-phone-only`, live renames and the title: as for the hub's frames.

### How the player knows

- **The control API (a contract addition):** a capability in `info` (not secret: the hub accepts
  laptop frames, the port, K) and the **key** in a read that needs what changing the profile needs (the laptop cable,
  or the PIN on a closed LAN; the key gives no more than the control API itself does). From `net_mcast_get_laptop_input()`.
- **On the port:** the player sends `HELLO` once a second; a hub that accepts answers `STATUS` `ok` with `want`.
  No answer (an older hub, or the input off with the port closed), or `STATUS` `off`: the player sends no frames and
  the hub encodes as before. `bad_key`: the hub rebooted (new key): read the key again.

| Player | Hub | What happens |
|---|---|---|
| none / older (no sender) | any | the hub encodes every stream it sends as today: with the input on, the streams after the first K are quiet (`waiting`), so a hub with the input on wants a player that sends; the default build has it off |
| new | older, or input off | no `STATUS` `ok`: the player sends nothing, the hub encodes everything |
| new | input on | streams 1..K from the hub, the rest from the laptop; smartphones see no difference |
| new, standby | input on, hand-off on | as above; on an overload the hub's highest stream comes from the laptop until the next film |

### The hub's side: net_mcast (Kconfig `HUB_MCAST_LAPTOP`, off)

- **Kconfig:** `CONFIG_HUB_MCAST_LAPTOP` (n), `_LAPTOP_PORT` (5100), `CONFIG_HUB_MCAST_HUB_ENCODE_MAX` (4),
  `_LAPTOP_TIMEOUT_MS` (200), `_LAPTOP_STANDBY` (y), `_LAPTOP_KEY` (empty = random; a fixed key only for bench builds).
  Bench variant `mcastlaptop` (the vectors' key, lwIP's UDP queue 32):
  `-Variant mcast,mcastdirect,usbauto,mcastlaptop,rev_lt_v3`.
- **API:** `net_mcast_set_laptop(on, hub_encode_max)` (on air: taken with the next profile; ESP_ERR_NOT_SUPPORTED
  without the Kconfig option), `net_mcast_get_laptop_input()` (port, key, K for hub_ctl).
- **Stats** (`net_mcast_stats_t`, additions at the end): `laptop_on`, `laptop_present`, `laptop_placed`,
  `hub_encode_max`, `capacity`, `hub_overload`, `laptop_streams`, `quiet_streams`, `stream_source[8]`,
  `stream_health[8]` (the `STATUS` values), `laptop_packets[8]`, `laptop_late[8]`, `laptop_dropped[8]`,
  `laptop_refused`, `laptop_handoffs`, `laptop_lead_min_us`. Without the option every stream sent reads source `hub`.
  For hub_ctl's status: each smartphone stream's `source` and `health`.
- **Where the work is:** the sender task (core 1) reads the port each time it wakes, places and holds the frames
  (16 per stream, about 68 KB of PSRAM), and an `esp_timer` wakes it when the next one is due; due frames also leave
  between the hub's own encodes. The pure part is `src/mcast_laptop.c` (host tests `test_mcast_laptop.c`: the rule with
  K 4 and 8, laptop on and off, films moving streams between sources, the laptop stopping mid-film, late and unmapped
  frames, the hand-off and the alarm, the capacity, placing and the due time giving the nominal O, the queue, the
  `STATUS`).
- **Log:** at the start `laptop input: UDP 5100, the hub encodes the first 4 stream(s), timeout 200 ms, hand-off on,
  key random`; on every source change `smartphone stream sources (new profile): s1 hub s2 hub s3 hub s4 hub s5 laptop s6
  none (missing)`; with the stats `laptop: present Inclusia Player 0.29.0, placed | K 4, capacity 8 | s1 hub ... |
  frames sent/late/dropped s5 500/0/0 ... | lead min 6.3 ms | refused 0 | handoffs 0` (`OVERLOAD!` with the alarm).

## Film audio plan: sixteen streams, quality steps, airtime guard (contract addition, 2026-10-07, ADR-0025)

ADR-0025 (accepted 2026-10-06, U22): the Show
Player sends one film audio plan per film between films; the hub sends only the plan's smartphone streams, and their Opus
quality follows how many of them the hub encodes itself. This section is what the smartphone streams do with a plan. The
plan reaches net_mcast as the live show profile (hub_ctl turns the control API's plan into a profile and calls
`net_mcast_set_laptop()` and `net_mcast_apply_profile()` with it, p4-ctl/plan-live), so **there is no new call**: the
plan is the profile's enabled broadcasts and `[phone.1..12]`, `[multicast] hub_encode_max`, `quality` and
`double_send` ([show-profile.md](show-profile.md) "The film audio plan"). **When** (between films) stays hub_ctl's
rule, as for the names (U16).

Additions only: no byte a smartphone, the listener app, VLC or the laptop reads today changes. The SDPs of streams 1..8
stay byte for byte the same, a bitrate change is not announced (the SDP has no bitrate line: `a=fmtp:96
sprop-stereo=0; cbr=1`), and the laptop protocol keeps its layout.

### What a new plan does

| Plan change (a profile given to `net_mcast_apply_profile()`) | Smartphone streams |
|---|---|
| a stream in the old plan and the new one | **carries on**: same SSRC, sequence, timing and announcement; only its bitrate may change (below) and a new name re-announces it (U16) |
| a stream in the old plan only (its broadcast or `[phone.N]` now disabled) | **paused** ("Live profile changes"): three SAP deletions, no RTP, its direct copies `STOPPED unknown_stream`; the smartphones drop it within seconds. Its encoder and group stay reserved |
| a stream in the new plan only | paused before: **resumed** (version + 1, announced at once, same SSRC); never sent since the start: **started on air** (new SSRC, version 1, announced at once) when its group fits |
| `hub_encode_max` (K), `quality` or `double_send` changed, or a stream joined or left | the sources ("The source rule") and the **quality step** are worked out again for the new plan; the overload guard's lowered step is forgotten (below) |
| the same plan again (only names, T or the title changed) | sources and step stay as they are |

The Auracast broadcasts stay on air (ADR-0025 point 4): the player keeps the four broadcasts enabled, so a film with
fewer versions pauses smartphone-only streams, never a broadcast's stream. net_mcast does not enforce that (a broadcast
disabled in the profile pauses its smartphone stream as before).

### Sixteen streams

- **Numbers:** streams 1..4 = the broadcasts, streams **5..16** = `[phone.1..12]` (`show_profile_t.phone[0..11]`,
  `SHOW_MAX_PHONE_STREAMS_ALL`). `NP_MAX_STREAMS` 16 (= `NP_LAPTOP_MAX_STREAMS`). The `o=` session id is
  `NP_SESSION_ID_BASE` (1000) + the stream number: 1001..1016.
- **Default groups:** a zero-filled `group.pN` is `np_default_phone_streams_all[N-1]`: P1..P4 = 239.255.10.5:5012 ..
  .8:5018 as before (`np_default_phone_streams`), **P5..P12 = 239.255.10.9:5020 .. 239.255.10.16:5034**. The sixteen
  defaults are one valid plan (`np_mcast_check_plan`), vectors key `plan`.
- **SDP:** streams 9..16 are smartphone-only streams like 5..8 (`a=x-phone-only`, the same lines); their SDPs are in the
  vectors (`plan.sdp`).
- **Feeds: which streams the hub can encode.** audio_hub's stream tap is 8 channels wide
  (`AUDIO_HUB_STREAM_CHANNELS`: the four outputs, then `ROUTER_PHONE_FEEDS` 4 smartphone feeds), so the hub has sound for
  streams **1..8** only. Streams 9..16 always come **from the laptop** (ADR-0023); a wider tap later (p4-audio) only
  raises this number (`net_mcast_stats_t.hub_feeds`).
- **The source rule with sixteen streams** (refines "The source rule"): of the streams sent, in stream order, the hub
  encodes the first K **that it has a feed for**; every other stream comes from the laptop or is quiet. With the
  four broadcasts on air and K at most 8 this is exactly streams 1..K.
- **Without the laptop input** (`CONFIG_HUB_MCAST_LAPTOP=n`, or `net_mcast_set_laptop(false)`): the hub sends only
  the streams it can encode itself: every stream with a feed (1..8), as before ADR-0023. A stream 9..16 in the plan
  is **not announced** (a version nobody can fill should not appear on the smartphones): `start_failed` bit, the log
  line `stream 9 "Cinema PT-BR" phone only: not streamed (no hub feed: streams 9..16 need the laptop input)`.
- **Direct copies:** the hub's stream list holds up to 16 streams (`NP_DIRECT_MAX_STREAMS` 16; a table size in
  `np_direct_hub_t`, nothing on the wire: copies name their stream by group and port).

### The quality steps

The Opus bitrate of the hub's encoders, by the number of streams the hub encodes now (`hub_encoded`: streams sent
whose source is `hub`), complexity 2 and 20 ms in every step (ADR-0025 point 5, the bench of 2026-10-06):

| Streams the hub encodes | Hub's bitrate (`np_quality_auto_kbps()`) | Laptop's streams |
|---|---|---|
| 0-4 | 128 kbit/s (`NP_QUALITY_KBPS_HIGH`) | 128 kbit/s (`NP_QUALITY_LAPTOP_KBPS`) |
| 5-6 | 96 kbit/s (`NP_QUALITY_KBPS_MID`) | 128 kbit/s |
| 7-8 | 64 kbit/s (`NP_QUALITY_KBPS_LOW`) | 128 kbit/s |

- `[multicast] quality` = `auto` (0, `NP_QUALITY_AUTO`): the table. `64`, `96`, `128`: **forced** for every smartphone
  stream, the hub's and the laptop's. The guards below may lower a step, never raise it. This is the same table as
  show_profile's `show_profile_auto_kbps()` / `show_profile_mcast_kbps()`; net_proto has its own copy because the
  listener, mcastsim and the player's tools do not link show_profile (the vectors pin both).
- **The step is chosen per plan**, with the sources: at the start, and with every plan that changes the streams sent,
  K, `quality` or `double_send`.
- **No restart, no click:** the sender task changes each hub encoder's bitrate (`esp_opus_enc_set_bitrate()`, Opus's
  `OPUS_SET_BITRATE`) between two of its 20 ms frames. Opus CBR takes a new bitrate at any frame; the decoder needs
  nothing (the TOC and the frame size stay the same, CELT 20 ms full band), so a smartphone hears no gap and no click; RTP
  and the announcements are untouched (no version + 1).
- Complexity stays the build's (`CONFIG_HUB_MCAST_COMPLEXITY`, 2): esp_audio_codec offers no complexity call on an
  open encoder, and ADR-0025 keeps 2 in every step.

### The airtime guard

Wi-Fi sends multicast at the basic rate (6 Mbit/s) without retries, so the smartphone streams' **airtime**, not their
bandwidth, is the limit (ADR-0025 point 5). The guard estimates the multicast airtime of the plan and lowers the
quality when it would pass the limit.

- **Cost of one packet** (`np_airtime_packet_us(kbps)`): a 20 ms Opus CBR frame of kbps × 2.5 bytes in RTP/UDP/IPv4
  with an 802.11 MAC header, LLC/SNAP and FCS (76 bytes), at 6 Mbit/s OFDM (4 µs symbols of 24 bits, 22 bits of
  service and tail, a 20 µs preamble), plus DIFS (34 µs) and the mean backoff of an empty channel (68 µs):

  | kbit/s | bytes in the air | µs per packet | per stream, one send | double send |
  |---|---|---|---|---|
  | 64 | 236 | 442 | 2.2 % | 4.4 % |
  | 96 | 316 | 550 | 2.75 % | 5.5 % |
  | 128 | 396 | 654 | 3.3 % | 6.5 % |

  (our figures in ADR-0025: 2.25 / 2.8 / 3.3 %.) A direct copy is unicast at the smartphone's own rate with retries
  (about 1 % of the channel each, whatever the bitrate) and SAP is one packet per stream every 2 s: **the guard counts
  neither**. Many listening smartphones never lower the quality; 40 ms copies (`frames` 2) and more access points carry
  them (ADR-0025, "Direct copies on the bench").
- **Estimate** (`np_airtime_permille()`): the sum over the streams sent (hub-encoded at the hub's bitrate, from the
  laptop at the laptop's; quiet streams count, since they fill as soon as the laptop sends) of sends × the packet's
  µs, over the 20 ms cycle, in per mille.
- **Limit:** `CONFIG_HUB_MCAST_AIRTIME_LIMIT_PCT`, default **30 %** (`NP_AIRTIME_LIMIT_DEFAULT` 300 ‰). ADR-0025 says
  "about 25 %"; its own first row (four streams at 128 kbit/s, double send: 26.2 % by this model, 26.4 % by our
  figures) is our choice by ear and must pass, so the default limit sits just above it. 0 in the call =
  the default; 1000 ‰ or more turns the guard off (a bench build).
- **Levers, in this order**, until the estimate is at or below the limit:
  1. **single send**: the multicast packets go out once instead of twice (`double_send` stays in the profile; the
     guard only overrides it for this plan). A smartphone with a direct copy loses nothing (its copy is unicast with Wi-Fi
     retries); double send protects only the smartphones on plain multicast.
  2. **one step down**, the highest bitrate first: of the hub's and the laptop's bitrate (only those with streams),
     the higher one goes one step down (128 → 96 → 64); equal ones go down together.
  3. at 64 kbit/s, single send, still above the limit: **over** (`airtime_over`, a warning in the log and the
     status). Nothing is dropped: fewer streams (the plan), a 24 Mbit/s multicast rate on the access points or 40 ms
     multicast packets (a later contract) are the operator's levers.
- `np_quality_plan(in, out)` does all of this, pure and host-tested: in = streams by the hub, streams from the laptop,
  `double_send`, `quality`, the limit; out = the hub's and the laptop's bitrate before and after the guard, single
  send, over, the reason, the estimate before and after. The hub, mcastsim and the player's tools get the same answer
  for the same plan (vectors key `plan`).

Examples (limit 30 %, double send on in the profile; vectors `plan.plans`):

| Plan | Before the guard | After | Reason |
|---|---|---|---|
| 4 by the hub (the four broadcasts) | 128, 26.2 % | 128, double send | `cpu` |
| 5 by the hub | 96, 27.5 % | 96, double send | `cpu` |
| 6 by the hub | 96, 33.0 % | 96, **single send**, 16.5 % | `cpu` (the bitrate is the table's) |
| 8 by the hub | 64, 35.4 % | 64, single send, 17.7 % | `cpu` |
| 4 by the hub, 5 by the laptop | 128 / 128, 58.9 % | 128 / 128, single send, 29.4 % | `cpu` |
| 8 by the hub, 8 by the laptop | 64 / 128, 87.7 % | 64 / 64, single send, **35.4 % over** | `cpu` for the hub (64 is its step); the laptop's 128 → 64 |
| 4 by the hub, 12 by the laptop | 128 / 128, 104.6 % | 64 / 64, single send, 35.4 % over | `airtime` |
| `quality = 128`, 8 by the hub | 128, 52.3 % | 128, single send, 26.2 % | `forced` |
| `quality = 128`, 4 by the hub, 6 by the laptop | 128 / 128, 65.4 % | 96 / 96, single send, 27.5 % | `airtime` |
| `quality = 64`, 4 by the hub | 64, 17.7 % | 64, double send | `forced` |

### The access points' multicast rate (contract addition, 2026-10-25)

The model above assumes the 6 Mbit/s basic rate. Many access points can send multicast faster (OpenWrt
`mcast_rate`, "multicast rate" or "multicast to unicast" settings of other makes); with sixteen streams (the encoder
card, ADR-0035) the rate decides whether the plan fits: sixteen streams at 128 kbit/s, one send, are **52.3 %** of
the channel at 6 Mbit/s, **31.2 %** at 12 and **20.6 %** at 24. A venue whose access points send multicast faster
tells the hub, and the guard estimates at that rate.

- **The rate** (`air_rate_mbps`, Mbit/s): one of the 802.11a/g OFDM rates 6, 9, 12, 18, 24, 36, 48, 54
  (`np_air_rate_ok`; the model's preamble, 4 µs symbols and DIFS are OFDM's, so 802.11b's 1 / 2 / 5.5 / 11 are not
  accepted). **Default 6** (`NP_AIR_RATE_DEFAULT_MBPS`): the model above, unchanged; 0 in any call means 6.
- **Cost of one packet at the rate** (`np_airtime_packet_us_at(kbps, rate_mbps)`): the same frame and headers, 4 ×
  rate data bits per 4 µs symbol, the same preamble, DIFS and mean backoff (the backoff of an empty channel does not
  depend on the rate). `np_airtime_packet_us(kbps)` = `np_airtime_packet_us_at(kbps, 6)`.

  | kbit/s | 6 Mbit/s | 12 Mbit/s | 18 Mbit/s | 24 Mbit/s | 54 Mbit/s |
  |---|---|---|---|---|---|
  | 64 | 442 µs | 282 µs | | 202 µs | |
  | 96 | 550 µs | 338 µs | | 230 µs | |
  | 128 | 654 µs (3.3 %) | 390 µs (1.95 %) | 302 µs | 258 µs (1.3 %) | 182 µs |

- **Estimate and guard:** `np_airtime_permille_at(..., rate_mbps)`, and `np_quality_in_t.air_rate_mbps` (a field
  **at the end**: callers that leave it 0 get exactly the plans of 2026-10-07). The limit (30 %) and the levers stay
  as they are; only the cost per packet changes. `np_quality_plan` refuses a rate other than 0 and the eight
  (`NP_ERR_INVALID`).
- **The kit's sixteen card streams** (double send on in the profile; vectors `plan.rate_plans`):

  | Rate | After the guard | Airtime |
  |---|---|---|
  | 6 Mbit/s (default) | 64 kbit/s, single send, **over** | 35.4 % |
  | 12 Mbit/s | 96 kbit/s, single send | 27.0 % |
  | 18 Mbit/s | 128 kbit/s, single send | 24.2 % |
  | 24 Mbit/s | **128 kbit/s**, single send | 20.6 % |

- **The setting must be true.** The hub cannot see the access points' rate; if the setting says 24 and the access
  points send multicast at 6, the plan uses about 2.5 times the airtime the guard counted and the sound breaks up on
  every smartphone. The venue checklist (venue-network.md, p4-wifi) sets the access points first, then the hub.
- **Where it is set** (owners and their contracts): the venue's file `control.ini`, `[venue] multicast_rate = 24`
  (Mbit/s; absent or not valid = 6, with a log line), next to the venue's Wi-Fi name: it is a fact of the venue's
  network, not of a film or a show profile, and it changes only after a restart like the other venue details
  (hub_storage reads and checks it with `np_air_rate_ok`; hub_app hands it to
  the multicast at boot). The hub's side (p4-mcast/sync-airtime): `net_mcast_set_air_rate(mbps)` (any task, never
  blocks; `ESP_ERR_INVALID_ARG` for a rate `np_air_rate_ok` refuses; the sender re-plans at once: a new plan input,
  as a changed `double_send`), the build's default `CONFIG_HUB_MCAST_AIR_RATE_MBPS` (6) until it is called, and the
  stats field `air_rate_mbps` (`status.plan.air_rate_mbps`, optional).

### The overload guard (during a film)

The steps are planned between films; the hub's real load also depends on the programme audio (music costs about 1.8×
silence) and on direct copies. When the hub's own encoders do not keep up **during** a film, it lowers its step
rather than drop packets (p4-audio's REQUEST from the T4b analysis, 2026-10-06):

- **Over:** a second with 3 or more cycles whose work took longer than 20 ms (`cycles_over`, the hand-off's trigger
  in "The source rule"). Each such second lowers the hub's bitrate **one step** (128 → 96 → 64), at most one step per
  second, at the next frame boundary, without a click; log `overload: 3 cycles over 20 ms in the last second: hub
  streams 128 -> 96 kbit/s (until the next plan)`. Reason `cpu`; `overload_steps` counts the steps taken.
- **At 64 kbit/s:** the hand-off to a laptop in standby (ADR-0023) if there is one; else the alarm `hub_overload`,
  and the sender **sheds** rather than encodes back to back: when it wakes a whole frame or more behind its tap (the
  frame due is older than one cycle), it skips that frame for every hub-encoded stream (no packet; the RTP sequence
  and timestamp move on as for a lost packet, `np_rtp_stream_skip`) and counts it (`cycles_shed`), so core 1 never
  runs at 100 % for seconds (the task watchdog's register dump costs the I2S buses and the USB path).
- **Until the next plan:** the lowered step stays for the rest of the film and for films with the same plan (same
  streams, same load); a plan with other streams, K, `quality` or `double_send` starts again from its own step. A
  restart starts from the table.
- The laptop's streams are not touched (its CPU is not the hub's).

### Status: what hub_ctl reads

`net_mcast_stats_t` additions at the end (the status fields of p4-ctl's `status.plan`, control-api.md "Film audio
plan"; the older fields stay as they were and keep covering streams 1..8):

| Field | Meaning | `status.plan` |
|---|---|---|
| `enc_kbps` | the hub encoders' bitrate now, kbit/s (after both guards) | `bitrate_kbps` |
| `enc_complexity` | their complexity (2) | `complexity` |
| `quality_reason` | `np_quality_reason_t`: 0 `build` (a build with `CONFIG_HUB_MCAST_QUALITY_STEPS=n`: the fixed `CONFIG_HUB_MCAST_BITRATE`), 1 `cpu`, 2 `airtime`, 3 `forced`; the same numbers and names as `hub_api_plan_reason_t` | `reason` |
| `quality_kbps` | the profile's `[multicast] quality` in force (0 = auto) | `quality` |
| `step_kbps` | the hub's step before the guards (the table, or forced) | |
| `laptop_kbps` | the bitrate the laptop's streams should have (128, or lower by the airtime guard; 0 = no laptop streams) | (`laptop_kbps`) |
| `airtime_permille`, `airtime_limit_permille` | the multicast estimate of the plan after the guard, and the limit | (`airtime`, optional) |
| `airtime_single`, `airtime_over` | the guard sends once although `double_send`; still above the limit at the lowest step | |
| `overload_steps`, `cycles_shed` | steps the overload guard lowered since the plan; frames skipped at the lowest step since the start | |
| `air_rate_mbps` (added 2026-10-25) | the access points' multicast rate the guard estimates at (6 = the basic rate; "The access points' multicast rate") | (`air_rate_mbps`, optional) |
| `plan_card_streams` (added 2026-10-25) | the plan's streams from the encoder card (ADR-0035): in the guard they are the laptop's class, so `laptop_kbps` is 0 when only the card sends them and `encoder_kbps` is their bitrate | (the card's streams in `status.plan`) |
| `hub_feeds` | streams the hub has sound for (8) | |
| `streams_max` | streams the hub can send (16) | |
| `sent_all`, `paused_all`, `start_failed_all`, `laptop_all`, `quiet_all` | 16-bit masks, bit i = stream i+1 (the 8-bit `phone_on`, `paused_streams`, `start_failed`, `laptop_streams`, `quiet_streams` keep streams 1..8) | `streams`, the per-stream `source` |
| `source_all[16]`, `health_all[16]`, `packets_all[16]`, `send_errors_all[16]`, `direct_all[16]`, `send_offset_all_us[16]` | per stream 1..16 (`stream_source[8]`, ... keep 1..8) | each stream's `source` / `health`, `phone_streams[]` |

The laptop learns its bitrate the same way the operator does (the laptop protocol's `STATUS` has no free byte and
its 68 bytes must not grow, "no amplification"): from the control API's `status.plan` (`laptop_kbps`),
or by computing `np_quality_plan()` itself from the plan it sends (the same inputs, the same answer).
A laptop that sends another bitrate is still sent as it comes (ADR-0023: encoder settings are the laptop's); only
the estimate assumes the asked one.

## Captions on smartphones (contract addition, 2026-10-07, ADR-0026)

ADR-0026 (accepted 2026-10-07): each film's
captions go to the smartphones **before** they are needed, as a whole file per language, and every smartphone shows each cue
with the sound it plays, by a film clock the hub sends. No microphone, no fingerprint, nothing per smartphone through the
hub's HTTP server. This section is the wire part: the **cue list** (the file the Show Player prepares and uploads), the
**caption sessions** announced by SAP, the **pieces** of the carousel, the **timeline**, **live cues**, and the
**caption push** on direct copies. The player's upload and position report are control-API additions;
what the listener shows is ADR-0026 point 2.

**Additions only.** The audio streams' SDPs, RTP, SAP and the direct-copy messages keep every byte they have today
(new bits in reserved bytes, read by nobody so far). A caption session is a new SAP announcement whose SDP has no
`m=audio` section, so every reader of today skips it (`np_sdp_parse()` returns `NP_ERR_MALFORMED` for it, and the
listener and sap_listen already pass such announcements over). **Off by default** on the hub (Kconfig
`HUB_MCAST_CAPTIONS`, "The hub's side" below): no caption session, no announcement, no port.

```
Show Player (laptop)                      hub (net_mcast)                               phone (listener)
  SRT/VTT/... -> cue list "ACU" ------->  stores it (PSRAM, <= 200 KB)
  (control API upload, between films)     SAP: caption session C1 (lang, film, hash) --> knows the list
                                          PIECE 0..N-1, looping, ~25/s in all ---------> assembles, checks hash
  position report every 1 s + events     TIMELINE every 1 s + at once on events ----->  film ms at RTP ts R
  "film X ms at USB position N"  ------>  X at R = tap index of N + stream offset        shows a cue when the sound
                                                                                         it plays reaches its start
  live text (operator) ---------------->  LIVE cue, sent 3 times ----------------------> shows it at once
```

### The cue list (`ACU`, version 1)

One language and kind of one film: what the player makes from SRT, WebVTT, ASS text or an embedded text track
(ADR-0026 point 1), and what it uploads. A compact binary, all numbers big-endian, **at most 204 800 bytes**
(`NP_CAPTION_LIST_MAX`, 200 KB: a 90-minute film with 1 500 cues of two Greek lines is about 130 KB).

**Header** (16 bytes, `NP_CAPTION_LIST_HDR`):

| Bytes | Field | Value |
|---|---|---|
| 0-2 | magic | `41 43 55` ("ACU") |
| 3 | version | 1 (`NP_CAPTION_VERSION`) |
| 4-6 | lang | ISO 639-3 code, 3 lowercase ASCII letters (`ell`, `eng`, `por`) |
| 7 | kind | 1 `subtitles` (the dialogue, translated or not), 2 `sdh` (for the deaf and hard of hearing: with sounds, music and speakers), 4 `ad` (added 2026-10-29: audio description as text, [below](#audio-description-as-text-contract-addition-2026-10-29)); 3 is `live`, a session kind that is never in a list |
| 8-11 | film | the film's number, **not 0**: the player's id of the film in this show, the same in the position reports and so in the timeline |
| 12-15 | count | the number of cues that follow (0 allowed: a list without cues) |

**Cue** (12 bytes, `NP_CAPTION_CUE_HDR`, then its text), `count` times:

| Bytes | Field | Value |
|---|---|---|
| 0-3 | start_ms | film time in ms when the cue appears (the film's media time, as the player's position counts it) |
| 4-7 | end_ms | when it goes, **greater than** start_ms |
| 8 | kind | 0 `dialogue`, 1 `sound` (a sound description, "[door slams]"), 2 `music` ("♪ ..."), 3 `description` (added 2026-10-29: an audio description, **only in an `ad` list**) |
| 9 | speaker_len | 0..32 bytes (`NP_CAPTION_SPEAKER_MAX`): the speaker's name, 0 = none |
| 10 | line1_len | 1..200 bytes (`NP_CAPTION_LINE_MAX`): the first line |
| 11 | line2_len | 0..200 bytes: the second line, 0 = one line |
| 12.. | text | speaker, line 1, line 2, back to back, no NUL |

Rules (`np_caption_list_check()`; the hub refuses an upload that breaks one, the error names are in the vectors):
- **Size:** at least 16 bytes, at most `NP_CAPTION_LIST_MAX`, and exactly the header plus its `count` cues: nothing
  after the last cue (`trailing`), no cue cut off (`truncated`).
- **Header:** the magic and version 1, a lang of three letters a-z, kind 1, 2 or 4 (4 since 2026-10-29), film not 0
  (`header`).
- **Times:** `end_ms > start_ms` (`times`), and the cues in order: each start_ms at or after the one before (`order`).
  Cues may overlap (two speakers at once); a smartphone shows every cue whose time it is, the latest one last.
- **Kind** 0..2, and 3 in an `ad` list only (`kind`), lengths within their limits and line 1 not empty (`text`).
- **Text** (`text`): well-formed UTF-8 (no overlong forms, no surrogates, nothing above U+10FFFF) without control
  characters: none of U+0000-U+001F, U+007F-U+009F, U+2028, U+2029 (a line break is the second line; the converters
  turn tags like `<i>` into plain text and leave styling out).
- **The list's hash:** SipHash-2-4 (`np_siphash24`, the direct copies' function) with **16 zero bytes as the key** over
  the whole list, as a 64-bit number, 0 written as 1 (`np_caption_list_hash()`). It names the list in the SAP and in
  every piece: the same bytes give the same hash, so a smartphone that has a list keeps it when the player uploads it
  again. (Not a secret and not a signature: it only tells lists apart.)

The player may also read and write it as JSON for its own preview; only these bytes go to the hub and the smartphones.

### Caption sessions: the SAP announcement

Each list the hub sends is a **caption session**, numbered 1..8 (`NP_CAPTION_MAX_SESSIONS`; one per language and
kind: Greek subtitles and Greek SDH are two sessions), on its own multicast group, announced every 2 s by SAP to the
same SAP group as the audio streams, with its own SDP:

```
v=0
o=- 1101 1 IN IP4 192.168.50.10
s=Ελληνικά
c=IN IP4 239.255.10.17/1
t=0 0
a=recvonly
a=lang:el
a=x-direct:5000
a=x-cc:subtitles ell 7 1f2e3d4c5b6a7980 85320 87
m=text 5036 UDP/ACC acc
```

- `o=`: session id `NP_CAPTION_SESSION_ID_BASE` (1100) + the session number: **1101..1108** (the audio streams use
  1001..1016); the version starts at 1 and goes up by 1 whenever the SDP changes (a new list, a new label).
- `s=`: the label shown in the smartphone's caption menu, from the player (e.g. "Ελληνικά", "English SDH"): 1 to 64 bytes
  (`NP_CAPTION_LABEL_MAX`), a string `np_title_ok()` accepts.
- `c=`: the session's group, TTL 1. Defaults `np_default_caption_sessions[]`: session c on **239.255.10.(16 + c)**,
  port **5034 + 2c**: C1 239.255.10.17:5036 .. C8 239.255.10.24:5050, after the sixteen audio defaults; the 24
  defaults together are one valid plan (`np_mcast_check_plan`).
- `a=lang:`: the BCP 47 tag when `np_lang_bcp47()` knows the language, else no line (the `a=x-cc` line always has the
  ISO 639-3 code).
- `a=x-direct:<port>`: as in the audio SDPs, when the hub offers direct copies (the caption push, below).
- **`a=x-cc:<kind> <lang> <film> <hash> <size> <pieces>`**, session level, exactly these six tokens (later tokens are
  reserved and ignored):
  - `<kind>`: `subtitles`, `sdh`, `ad` (a list; `ad` added 2026-10-29), or `live` (no list: only live cues, e.g. a
    Q&A in a language without film captions); lowercase, exactly these names: a reader ignores a session of a kind it
    does not know (the rule in "Audio description as text");
  - `<lang>`: the ISO 639-3 code of the list (or of the live text);
  - `<film>`: the list's film number, decimal (`live`: 0);
  - `<hash>`: the list's hash, 16 lowercase hex digits (`live`: 16 zeros);
  - `<size>`: the list's bytes, decimal (`live`: 0);
  - `<pieces>`: `ceil(size / 992)`, decimal (`live`: 0).
- **`m=text <port> UDP/ACC acc`**: the port of the session's messages; `UDP/ACC` is not RTP: the messages below,
  one per UDP datagram. (VLC lists only `RTP/...` and `udp` media; this one it skips: not checked on VLC yet.)
- `np_caption_sdp_build()` writes exactly these lines in this order; `np_caption_sdp_parse()` reads a caption SDP
  (`NP_ERR_MALFORMED` without `v=0`, `o=`, `c=`, a valid `a=x-cc` at session level, or `m=text <port> UDP/ACC`); an
  audio SDP is never a caption SDP and the reverse.
- **Size:** the largest caption SDP (a 64-byte label, `a=x-direct:65535`, every number at its maximum) is 282 bytes, its
  SAP packet 306: far under `NP_SAP_MAX_LEN` (a host test builds it).
- **The session ends** (the list removed, the film over without a next one): three SAP deletions, as for a paused
  stream ("Live profile changes"); its messages stop.

### Messages on a caption group (`ACC`, version 1)

UDP datagrams from the hub to the session's group and port (`m=`), all numbers big-endian. A smartphone joins the group of
the one session it shows and takes messages **only from the SAP origin's address** (as for the catalogue: anyone on
the open audience Wi-Fi could send to the group). Every message ends in a **4-byte check**: the CRC-32 of zlib
(IEEE 802.3, reflected, polynomial 0xEDB88320, initial value and final XOR 0xFFFFFFFF; `"123456789"` gives 0xCBF43926;
`np_crc32()`) over all the bytes before it. A message whose check, magic, type or length is wrong is dropped
(`NP_ERR_MALFORMED`); a version other than 1 is read with the version-1 layout and the reader decides (a version-1
reader drops it).

| Bytes | Field | Value |
|---|---|---|
| 0-2 | magic | `41 43 43` ("ACC") |
| 3 | version | 1 |
| 4 | type | 1 `PIECE`, 2 `TIMELINE`, 3 `LIVE` |
| 5 | session | 1..8: the caption session (its `o=` id − 1100) |

**PIECE** (24 bytes + data + 4; at most 1 020 bytes, `NP_CAPTION_PIECE_MAX_LEN`): one piece of the session's list.

| Bytes | Field | Value |
|---|---|---|
| 6-7 | | 0 (reserved) |
| 8-15 | hash | the list's hash (the same as `a=x-cc`) |
| 16-19 | size | the list's bytes (16..204 800) |
| 20-21 | index | the piece, 0..count−1 |
| 22-23 | count | `ceil(size / 992)`, at most 207 (`NP_CAPTION_PIECES_MAX`) |
| 24.. | data | bytes `index × 992` up to the next 992 or the end of the list: 992 bytes (`NP_CAPTION_PIECE_DATA`) in every piece but the last, which has the rest |
| last 4 | check | CRC-32 |

**TIMELINE** (32 bytes + 8 per stream + 4; at most 164 bytes, `NP_CAPTION_TIMELINE_MAX_LEN`): the film clock.

| Bytes | Field | Value |
|---|---|---|
| 6 | state | 0 `stopped` (no film: show nothing), 1 `playing`, 2 `paused` |
| 7 | flags | bit 0 `approx`: the hub placed the position by its arrival, not by USB position (tens of ms off); bit 1 `stale`: no report from the player for more than 5 s; other bits 0 |
| 8 | reason | why it was sent: 0 `tick` (the periodic one), 1 `seek`, 2 `pause`, 3 `play`, 4 `film` (another film), 5 `play_now`, 6 `stop`; for the smartphone's log and to clear the screen at once on a seek |
| 9 | n | stream entries, 0..16 |
| 10-11 | | 0 (reserved) |
| 12-15 | film | the film playing (as in the lists; 0 when stopped) |
| 16-19 | seq | +1 for every new timeline (a report or an event); its repeats keep it. Starts at a random value |
| 20-23 | position_ms | film position X (ms) |
| 24-27 | rate | film ms per ms of sound, 16.16 fixed point: 65 536 = normal speed (`NP_CAPTION_RATE_ONE`), at most 8.0 |
| 28-31 | | 0 (reserved) |
| 32 + 8i | stream | the hub's stream number 1..16 (its SDP's `o=` id − 1000), ascending, each once |
| 33 + 8i .. 35 + 8i | | 0 (reserved) |
| 36 + 8i .. 39 + 8i | rtp_ts | R: the RTP timestamp of that stream at which **the sound of film position X** is played |
| last 4 | check | CRC-32 |

**LIVE** (20 bytes + text + 4; at most 456 bytes, `NP_CAPTION_LIVE_MAX_LEN`): one live cue.

| Bytes | Field | Value |
|---|---|---|
| 6 | kind | the cue's kind: 0 `dialogue`, 1 `sound`, 2 `music` (never 3 `description`: a live cue goes to every session of its language, read by smartphones of 2026-10-07) |
| 7 | flags | bit 0 `clear`: remove the live cue now (no text: all lengths 0); other bits 0 |
| 8-11 | id | the live cue's number, not 0, +1 per new live cue (its repeats keep it) |
| 12-15 | show_ms | how long to show it: 1..600 000 ms, 0 = until the next live cue or a clear |
| 16 | speaker_len | 0..32 |
| 17 | line1_len | 1..200 (0 only with `clear`) |
| 18 | line2_len | 0..200 |
| 19 | | 0 (reserved) |
| 20.. | text | speaker, line 1, line 2, the cue list's text rules |
| last 4 | check | CRC-32 |

`np_caption_msg_build(m, out, cap)` writes any of the three (`NP_ERR_INVALID` for a field outside its rules,
`NP_ERR_NOSPACE`); `np_caption_msg_parse(in, len, m)` reads one (`NP_ERR_MALFORMED`: short, another magic, an unknown
type, a session not 1..8, a length that does not match, a bad check, a field outside its rules); the data and text
point into the input.

### The timeline: one film clock for every smartphone

1. **The player reports** about once a second and at once on a seek, a pause, a resume, PLAY NOW, a film change and a
   stop: the film, its position **X** (the media time of the audio sample, in ms), the state, the rate, the reason and
   **where that sample went on the hub's USB card**: the card stream's epoch **E** and the USB position **N** of that
   sample, the positions of ADR-0023 ("Positions and epochs": the PCM tap counts the frames written to the card).
   2.
**The hub places N** on its own tap as it places a laptop frame ("How the hub places a frame", step 2-3): tap index
   `i(N)`. Each stream s stamps its frame whose first input sample is tap index `i` with `i + off_s` (its random
   offset, ADR-0023 point 6), and the decoder's output starts the encoder's lookahead L (312 samples) before that
   sample; so the sound of tap index `i` is played at RTP timestamp `i + off_s + L`. The hub writes
   **R_s = i(N) + off_s + L** for every stream it sends (laptop streams included: their frames carry the same rule;
   a laptop encoder with another lookahead is at most 4 ms off) into the timeline, with X, the state and the rate.
   A hub that cannot place E (no USB positions, another card stream) places the report by its arrival instead: the tap
   index of the newest block, and sets `approx`.
3. **The hub sends** the timeline on every caption session's group about once a second (`NP_CAPTION_TIMELINE_MS`,
   1000) with the newest report, and **at once** on a new report whose reason is not `tick`, twice more 100 ms apart
   (`NP_CAPTION_REPEAT_MS`, the same bytes). Without a report for more than 5 s it goes on sending the last one with
   `stale` set.
4. **The smartphone** plays RTP timestamp r of its stream at its anchor + P (ADR-0015, "What P means"). With the timeline's
   entry R for its stream (`o=` id − 1000; a direct copy of 2 or 3 frames has the multicast's timestamps):
   - `playing`: the film position of the sound it plays now is
     **film_ms(r) = X + floor((r − R) × rate / 3 145 728)** (r − R as a signed 32-bit difference, 3 145 728 = 48 ×
     65 536; `np_caption_film_ms()`); it shows each cue with `start_ms ≤ film_ms < end_ms`;
   - `paused`: film_ms = X (the cue at the pause stays);
   - `stopped`: nothing; a film number other than the list's: nothing from that list (the list of the next film).
   It keeps the newest timeline (by seq, 32-bit serial arithmetic as for RTP sequence numbers; after 5 s without a
   newer one it takes any, a hub restart) and **runs on through Wi-Fi gaps**: the formula needs no new message while
   the film plays on. A smartphone that plays no stream of the hub (captions only) uses the hub's first stream it can
   receive; one that receives none shows the cues by its own clock from the timeline's arrival (tens of ms off).

The picture plays T after the sound reaches the hub (ADR-0015), and the smartphone plays each sound at T: so the cue is on
the smartphone's screen with the picture and the sound, whatever P, the Wi-Fi and the smartphone's buffer are.

### Live cues

Text that is not in a list (an introduction, a Q&A, an operator's message, ADR-0026 point 1) goes as `LIVE` to the
session of its language (a `live` session when the language has no list), **three times, 100 ms apart, the same bytes**
(the repeats survive a lost multicast packet). A smartphone shows a live cue at once, for `show_ms` (or until the next one or
a `clear`), each id once, apart from the film cues (e.g. above them). Live cues are not stored: a smartphone that joins
later does not see the earlier ones.

### How often: the carousel and its airtime

- **Pieces:** the hub sends each session's pieces in order, 0..count−1, then again from 0, as long as the session
  exists; **25 pieces per second for all sessions together** (`NP_CAPTION_PIECES_PER_S`, a hub setting), shared in
  turn by the sessions with a list. One list of 85 KB (87 pieces): the whole list in 3.5 s; two languages: 7 s; two
  of 200 KB: 17 s. A smartphone that joins in the middle of a round keeps the pieces from there and completes the list
  with the next round; a lost piece comes again one round later.
- **Airtime** at the 6 Mbit/s basic rate (the model of "The airtime guard"): a full piece is about 1.6 ms, so 25 per
  second take **about 4 %** of the channel, whatever the number of languages; the timelines (one 0.4 ms packet per
  session per second) and live cues add almost nothing. The airtime guard of the audio plan does not count them: its
  30 % limit leaves the room.
- **The smartphone has the list** when every piece of the announced hash has arrived; it checks the hash and the list's
  rules (`np_caption_asm_*` does both) and keeps the list (by hash) for the whole film; it may leave the pieces then
  (a smartphone stays in the group for the timelines and live cues).

### On direct copies: the caption push

A smartphone whose screen is off may receive no multicast at all (ADR-0014): the smartphone's own voice reading the captions
(ADR-0026 point 3) runs exactly then. So a smartphone may ask for its caption session **on its direct copy**, as it asks for
its stream's announcements ("Film title", "On direct copies"):

- **The ask:** in `REQUEST` / `RENEW`, `flags` (byte 15) bit 1 `NP_DIRECT_FLAG_CC` (0x02): "send me caption session
  `cc`'s timelines and live cues", bit 2 `NP_DIRECT_FLAG_CC_PIECES` (0x04): "... and its pieces" (the smartphone clears it
  when it has the list), bit 3 `NP_DIRECT_FLAG_NO_AUDIO` (0x08): "no RTP on this copy: captions only" (a deaf viewer's
  smartphone; it still names a stream the hub sends, any one); and **byte 34 `cc`**: the caption session 1..8 (0 = none;
  until now reserved 0). Bits 2 and 3 count only with bit 1.
- **The answer:** `ACCEPTED` echoes the bits it grants in `flags` and the session in **its byte 34** (reserved so far):
  granted when the hub pushes captions (`np_direct_hub_t.cc_mask`, bit c−1 = session c exists and is pushed) and
  session `cc` exists; else the bits are 0 and byte 34 is 0, and the copy is the audio copy it always was (a
  `NO_AUDIO` that is not granted is not taken either: the copy carries its audio). Granted bits follow the smartphone's
  latest `REQUEST` / `RENEW` and the sessions of the moment.
- **What the hub pushes**, from its direct port to the copy's address and port, byte for byte the multicast messages:
  every `TIMELINE` and every `LIVE` of the session as it sends them to the group (repeats included); and with bit 2 the
  session's pieces, in order and looping (each copy its own round), **at most 10 per second per copy**
  (`NP_CAPTION_PUSH_PER_S`) and at most 200 per second for all copies together (a hub setting, in turn), until the smartphone
  clears the bit or the copy ends. An 85 KB list reaches a locked smartphone in about 9 s.
- **The smartphone** tells the hub's datagrams on its stream socket apart by their first bytes: `41 43 44` ("ACD") a hub
  message, `41 43 43` ("ACC") a caption message, `0x80`-`0xBF` RTP, `0x20` a SAP announcement.
- **No amplification:** `ACCEPTED` stays 36 bytes; the pushes are not answers but go only to a copy, which exists only
  for an address that proved it receives there (the cookie) and renews every 2 s; they stop 8 s after the last renew,
  at once on `STOP`, and with the bits cleared. Per copy they are at most about 10 KB/s, less than its audio.
- net_proto: `np_direct_msg_t.cc` (**at the end**: byte 34 of every message, 0 = the bytes as before),
  `np_direct_sub_t.cc_flags` and `.cc` (**at the end**: the caption bits and the session asked; `flags` keeps only the announcement bit), `np_direct_hub_t.cc_mask` (**at the end**; 0, what
  `np_direct_hub_init()` sets = no caption bit is ever granted: the hub as before), and
  `np_direct_hub_captions(h, session, need, fn, ctx)`: calls `fn(ctx, ip, port, slot)` for each copy granted session
  `session` whose asked flags hold `need` (`NP_DIRECT_FLAG_CC` for timelines and live cues, plus
  `NP_DIRECT_FLAG_CC_PIECES` for pieces), `slot` its table index (for the caller's per-copy pace); returns how many;
  `np_direct_hub_copy_audio(h, sub)`: false for a copy with `NO_AUDIO` granted (the hub sends it no RTP).

### What a smartphone does (advice to the listener)

1. Read caption SDPs with `np_caption_sdp_parse()` next to the audio ones (an SDP is one or the other); list a session
   when its `<film>` is the film of the audio it plays (the timeline's), or the `live` sessions.
2. On the viewer's choice: join the session's group and port; keep `PIECE`s of the announced hash (`np_caption_asm_*`)
   until the list is complete; take `TIMELINE` and `LIVE` from the hub's address only.
3. With a direct copy (or for a locked smartphone reading aloud): set `NP_DIRECT_FLAG_CC` and `cc` in every `RENEW`, and
   `NP_DIRECT_FLAG_CC_PIECES` until the list is complete; captions only: `NP_DIRECT_FLAG_NO_AUDIO` too.
4. Show the cues of `film_ms` (step 4 of the timeline), the live cues at once.
5. A new hash in the SDP (the player uploaded another list): fetch the new list; keep showing the old one until the new
   one is complete when the film is the same.

### Old and new apps and hubs

| App | Hub | What happens |
|---|---|---|
| older (no captions) | any | it skips the caption SDPs (no `m=audio`: `np_sdp_parse` refuses them) and never joins a caption group; its direct copies never set the new bits: nothing changes |
| VLC and other SDP readers | captions on | the caption sessions use neither RTP nor `udp`: not listed (VLC not checked yet) |
| new | older, or captions off | no caption SDP: the app offers no captions; `ACCEPTED` never has the caption bits |
| new | captions on | as above; the screen-off smartphone gets its session on its copy |
| of 2026-10-07..28 (no `ad`) | an `ad` session | `a=x-cc:ad` is an unknown kind: `np_caption_sdp_parse` refuses the SDP, so the app never lists, joins or fetches it (never shown as subtitles); its other sessions as before |
| new (knows `ad`) | older | no `ad` session ever: the app offers AD as text only when one is announced |

### net_proto API (`np_caption_*`)

- `np_caption_list_build(hdr, cues, n, out, cap)` (the player's twin and the tests), `np_caption_list_check(list,
  len, info)` (header fields, count, hash, pieces, first start and last end, or the error and its byte offset),
  `np_caption_cue_next(list, len, &off, cue)` (cue by cue; the text points into the list), `np_caption_list_hash()`,
  `np_caption_pieces(size)`.
- `np_caption_sdp_build(params, out, cap)`, `np_caption_sdp_parse(sdp, len, desc)`, `np_default_caption_sessions[]`.
- `np_caption_msg_build()`, `np_caption_msg_parse()`, `np_crc32()`, `np_caption_film_ms(timeline, stream, ts,
  &film_ms)`.
- `np_caption_asm_init(a, buf, cap)` / `np_caption_asm_piece(a, piece)`: a smartphone's assembler (a list of another hash
  starts again; the complete list is checked by its hash and `np_caption_list_check`).
- Names for the logs and the vectors: `np_caption_type_name()`, `np_caption_kind_name()` (`subtitles`, `sdh`, `live`,
  `ad`), `np_caption_cue_kind_name()` (`dialogue`, `sound`, `music`, `description`), `np_caption_state_name()`,
  `np_caption_reason_name()`, `np_caption_error_name()`.
- Since 2026-10-29: `NP_CAPTION_KIND_AD` (4), `NP_CAPTION_CUE_DESCRIPTION` (3) and `#define NP_CAPTION_HAS_AD 1` (a
  consumer that builds against an older net_proto too tests `#ifdef NP_CAPTION_HAS_AD`; enum values cannot be tested
  with `#ifdef`).

### The hub's side: captions (Kconfig `HUB_MCAST_CAPTIONS`, off)

- **Kconfig:** `CONFIG_HUB_MCAST_CAPTIONS` (n), `_CAPTION_PIECES_PER_S` (25: the carousel for all
  sessions together), `_CAPTION_PUSH_PER_S` (10: pieces a second to one direct copy that asks), `_CAPTION_PUSH_ALL_PER_S`
  (200: to all copies together). Bench variant `mcastcaptions`:
  `-Variant mcast,mcastdirect,usbauto,mcastcaptions,rev_lt_v3`. Off: nothing below exists, the three calls return
  `ESP_ERR_NOT_SUPPORTED`, no byte on the wire changes.
- **API** (`net_mcast.h`; any task, before or after `net_mcast_start()`, RAM only; hub_ctl calls them from the
  control API):
  - `net_mcast_caption_set(session, label, list, len, &info)`: session 1..8 sends that cue list. The list is checked
    in the caller's task (`np_caption_list_check`: a refused list returns `ESP_ERR_INVALID_ARG` and `info.error` /
    `info.offset` say which rule and where, for the player's message) and copied into PSRAM; the sender task takes it
    with the next 20 ms frame. The same list again (same hash) changes nothing on the wire (only a new label makes a new
    version); another one is announced at once (version + 1) and the carousel starts at its first piece. `list` NULL or
    `len` 0 ends the session (three SAP deletions). The label is cleaned like a title and cut to 64 bytes; empty:
    `EL subtitles`, `EN SDH`, `EL AD` (since 2026-10-29), `POR live` (the BCP 47 tag in capitals when `np_lang_bcp47`
    knows the language, else the ISO 639-3 code).
  - `net_mcast_caption_position(&report)`: the player's position report (`film`, `position_ms`, `state`, `reason`,
    `rate`, `epoch`, `usb_pos`). The newest wins; an event (any reason but `tick`) not yet taken keeps its reason when a
    tick follows it. A report whose film or state differs from the last one is an event even when the player calls it
    a tick (reason `film`, `play`, `pause` or `stop`). `stopped` clears the film and the position.
  - `net_mcast_caption_live(lang, label, kind, speaker, line1, line2, show_ms)`: a live cue to every session of that
    language, or to a new live session in the first free slot (a slot whose deletions are still going out is not
    free); `line1` NULL or "" clears. Checked in the caller's task (`ESP_ERR_INVALID_ARG`); 4 may wait for the sender
    task (`ESP_ERR_NO_MEM` above). A live session ends 10 minutes after its last live cue.
- **The timeline's numbers:** the report's USB position is placed on the tap index with the same map as the laptop's
  frames (`mcast_laptop_map_*`, fed from the tap stamps, which carry audio_hub's USB positions when either the laptop
  input or the captions are built; a map of its own, so the captions never move the laptop's binding). Each stream's
  offset (RTP timestamp minus the tap index of the frame's first sample) is `lx.ts_off[i]` with the laptop input built,
  else `rtp.next_ts - frames_out`; `R = idx + offset + 312` (120 with `CONFIG_HUB_MCAST_OPUS_LOWDELAY`). Not placed
  (epoch 0, another card stream, no `AUDIO_HUB_BLOCK_POS`): `idx` is the newest tap stamp's end and the timeline says
  `approx`.
- **Each 20 ms frame** (`captions_cycle()`, after the frame's audio and the SAP tick): takes what the callers left;
  ends live sessions that are due; sets the direct hub's `cc_mask`; and, with the link up, sends the sessions' SAP (at
  the SAP tick, at once after a change; the deletions at once and at the next two ticks; with `[multicast] sap` on, as
  for the audio), the carousel's pieces earned (25 a second, at most 2 in one frame), the timeline when due (every
  session announced; 1 s, or the event's three sends), the live sends due, and the pieces pushed to direct copies.
  Messages go from the multicast socket (TTL 1, DSCP EF); pushes from the direct port.
- **The push** (`np_direct_hub_captions`): timelines and live cues to every copy granted its session; pieces to the
  copies that also ask for them, each in its own round (`push_next` per table slot), at most one per
  `mcast_cc_push_interval()` cycles: 5 (10 a second) while few ask, longer when many ask so that 200 a second are shared
  in turn (250 copies: one each per 63 cycles, about 8 in 10 s each; host test `test_push_budget`: none starved). A copy
  granted `NO_AUDIO` gets no RTP (`np_direct_hub_copy_audio`, in both send paths).
- **Memory:** the lists in PSRAM (8 x 200 KB at most), two arrays per direct-copy slot (6 bytes x
  `CONFIG_HUB_MCAST_DIRECT_MAX_COPIES`) and about 7 KB of static state, only in a captions build.
- **Stats** (`net_mcast_stats_t`, at the end): `cc_on`, `cc_sessions`, `cc_lists`, `cc_list_bytes`, `cc_pieces`,
  `cc_timelines`, `cc_live`, `cc_push`, `cc_send_errors`, and the last report: `cc_report`, `cc_approx`, `cc_stale`,
  `cc_state`, `cc_film`, `cc_position_ms`. **Log:** at the start `captions: on (ADR-0026): up to 8 sessions on
  239.255.10.17..24 : 5036..5050, 25 pieces/s in all, pushed to copies that ask 10/s each (200/s in all)`; per list
  `captions: session 1 "Ελληνικά" subtitles ell, film 7: 1500 cues, 85320 B in 87 pieces, hash ..., version 1`; per
  event `captions: timeline seek: film 7 at 754.3 s playing (usb), seq ..., report 0 ms ago`; with the stats
  `captions: sessions 0x03 (lists 0x03, ... B) | pieces N timelines N live N | push N (N copies asking for pieces) |
  errors N | film 7 at ...`.
- **The pure part** is `src/mcast_captions.c` (host tests `test_mcast_captions.c`: labels, a list set, replaced, the same
  list in a new buffer, ended with its deletions, the SDP a smartphone reads; the carousel's pace, order and the lists
  re-assembled from its pieces; a copy's own round and the push budget with 250 copies; live cues to one and two
  sessions, live sessions made, refused, full and ended; the timeline's events, repeats, periodic sends, stale flag, and
  R giving X at the sound of the reported sample).

### Audio description as text (contract addition, 2026-10-29)

Our subtitle-reader work (2026-10-28): a film's **audio description script** (e.g.
Tyflomiga's `.ad.srt`, 92 Greek cues) goes to the smartphones as text, like a cue list. The smartphone's own voice reads each
description in the listener's chosen voice and speed, in the gaps of the dialogue; a blind or deaf-blind listener
reads it with the screen reader on a braille display. Later, cloud translation gives AD in any language without
recording a describer. An AD version (2026-10-29) may come as a subtitle file, as audio, or both, so a smartphone must also
tell from the SAP alone which audio version is AD and which text session goes with it ([The version's
role](#the-versions-role-contract-addition-2026-10-29)). **Additions only**, and nothing changes in what the show image
sends: an `ad` session exists only when the player uploads an `ad` list to a captions build (`HUB_MCAST_CAPTIONS`, off by
default).

**The list:** kind **4 `ad`** in header byte 7 (`NP_CAPTION_KIND_AD`). Everything else is a cue list as above: the
same header, cue layout, text rules, hash, pieces, carousel, timeline, push and limits. (Why 4, not 3: 3 is the session
kind `live` in the same enum, compiled into the listener and mcastsim since 2026-10-07; renumbering it would break
them.)
- Its cues are **3 `description`** (`NP_CAPTION_CUE_DESCRIPTION`): one cue = one description, timed when it is to be
  spoken (`start_ms`), `end_ms` the end of the gap it fits in; at most two lines; plain text. A plain `.ad.srt` becomes
  a list whose cues are all `description`.
- An `ad` list may also carry cues of kinds 0..2 (`dialogue`, `sound`, `music`): the **full text for deaf-blind
  listeners**, the dialogue with the descriptions in one list, for braille. The smartphone's voice reads only the
  `description` cues by default (the film's own dialogue is heard); a braille reader shows every cue, in order.
- The **speaker** field works as in every list (the speaker's name, or none): per-speaker voices need nothing new; a
  description usually has none.
- **`description` is refused outside an `ad` list** (`kind`; the hub refuses such an upload). Smartphones from 2026-10-07 to
  2026-10-28 check each list with their own `np_caption_list_check`, which refuses any cue kind above 2: a `subtitles`
  or `sdh` list with a description would never complete on them. They never fetch an `ad` list (below), so a
  description reaches no reader that would refuse it.

**The session:** an `ad` list is a caption session like any other (session 1..8, its own group and port), announced
`a=x-cc:ad <lang> <film> <hash> <size> <pieces>`; the hub's default label is `EL AD` (the player usually gives one, e.g.
"Ελληνικά, περιγραφή"). Example (the vectors' `ad.session`):

```
v=0
o=- 1103 1 IN IP4 192.168.50.10
s=EL AD
c=IN IP4 239.255.10.19/1
t=0 0
a=recvonly
a=lang:el
a=x-direct:5000
a=x-cc:ad ell 7 fdd486d2004368b7 278 1
m=text 5040 UDP/ACC acc
```

**The rule for unknown kinds** (holds for every kind added later, too):
1. **A list or session kind a receiver does not know:** it ignores that whole session (its SAP announcement and its
   group): it does not list it, join it, fetch its pieces or show it as subtitles. `np_caption_sdp_parse` does this by
   construction: an `a=x-cc` with an unknown `<kind>` is not valid, and an SDP without a valid `a=x-cc` is refused
   (`malformed`). The kind names are case-sensitive (`AD` is unknown).
2. **A cue kind a receiver does not know** (one that reaches it without `np_caption_list_check`, e.g. a reader of its
   own): it **skips that cue**: it neither shows it nor reads it aloud, and shows the rest. Why skip and not "as
   dialogue": a new cue kind carries text meant for another use (a description, a reading hint). Shown as a subtitle
   or read by the voice over the film, it would mislead a viewer and talk over the dialogue; one missing line is the
   lesser harm. In practice no receiver meets one: **a new cue kind comes only with a new list kind** (as
   `description` came with `ad`), so a receiver that knows the list kind knows all its cue kinds, and one that does
   not ignores the whole session (rule 1).
3. **The hub** refuses an upload with a list kind or a cue kind it does not know (`np_caption_list_check`: `header`,
   `kind`), so it never announces one that a smartphone of its own version could not read.

**What a smartphone does with AD** (advice to the listener; consumers below):
1. List the `ad` sessions of the film playing apart from the subtitles, e.g. "Audio description (text)".
2. **Read aloud:** each `description` cue when the sound it belongs to plays (`film_ms` reaches `start_ms`, as any
   cue), with the smartphone's voice at the listener's voice and speed (the app may lower the film's sound while it reads); a description still being read at
   the next one's start is cut short or queued, at the app's choice. With the screen off, on the direct copy (the
   caption push), as for spoken subtitles.
3. **Screen reader and braille:** the same cues as an accessible live region (TalkBack announces them; a braille
   display shows them); the mixed list's dialogue too.
4. **AD as sound and as text together:** when the hub also sends an AD audio version of the same language
   (`a=x-role:ad`), the app offers "AD as sound" (that version), "AD read by your smartphone / on braille" (the `ad`
   session over the version the listener plays) or both for braille. Reading the text aloud over the AD audio version
   would say every description twice: the app advises against that pairing (braille only). How it finds the pair: [The
   version's role](#the-versions-role-contract-addition-2026-10-29), "Finding the AD pair".

**net_proto:** `np_caption_list_build` / `_check` / `np_caption_cue_next` take kind 4 and cue kind 3 by the rules
above; `np_caption_sdp_build` / `_parse` take `ad` (a list's film, hash and size, as `subtitles`); the names `ad` and
`description`; `NP_CAPTION_HAS_AD`. **net_mcast:** `net_mcast_caption_set()` takes an `ad` list unchanged (the label
`EL AD` when none is given); `net_mcast_caption_live()` is unchanged (live cues stay 0..2 and live sessions stay
`live`; a live describer is a later addition).

**Consumers**:
- **p4-ctl** (`contract/p4-ctl-captions-ad`): the caption upload accepts and reports kind `ad`, and its status shows
  it.
- **player**: uploads the film's AD script (`.ad.srt`, media's kind `ad`) as an `ad` list, cue kind `description`
  (dialogue cues only for a deaf-blind full text).
- **listener**: lists `ad` sessions, reads the descriptions aloud (voice and speed of the listener's choice), shows
  every cue to TalkBack and braille, skips an unknown cue kind, and pairs with an AD audio version (`a=x-role:ad`).
- **mcastsim**: announces and carries an `ad` session (vectors `ad`).
- **media**: already classifies `.ad.srt` / `-ad.srt` as kind `ad` (media/subtitle-reader).

**Choices made (p4-mcast, 2026-10-29):**
1. **A list kind, not only a cue kind:** today's smartphones ignore the whole session (they cannot mistake AD for
   subtitles), the menu can list AD apart, and the smartphone voice knows the whole list is for reading aloud.
2. **The cue kind `description` kept as well:** needed for the mixed deaf-blind list (dialogue + descriptions in one
   list, for braille), where the voice must tell the descriptions from the dialogue. Only in an `ad` list, so no older
   reader ever meets it.
3. **Value 4:** the next free value of the one kind enum shared by lists and sessions; `live` keeps 3.
4. **Unknown cue kinds are skipped**, not shown as dialogue (rule 2 above).

## Encode only what sounds: shared encoders, sleeping streams, the load governor (contract addition, 2026-10-08, ADR-0028)

ADR-0028 (accepted 2026-10-08) points 4-6: the hub encodes a
smartphone stream only when it has sound of its own. A stream that carries the same channel(s) as an earlier stream
**shares** that stream's encoder, a stream whose source is digital silence **sleeps**, and a **load governor** keeps the
sender's cycle within a margin. This section is the contract for what that does on the wire (nothing new), what each
stream does, and the status fields hub_ctl reads.

**Additions only, and no wire format change:** no byte a smartphone, the listener app, VLC, mcastsim or the laptop reads
changes meaning. Every stream keeps its SSRC, its sequence numbers and timestamps, its 20 ms timing, its packet size
(Opus CBR at the stream's bitrate) and its SDP; the payload of a shared or sleeping stream is an ordinary Opus packet
that every decoder plays. A stream the governor sheds goes off the air as a paused stream does ("Live profile changes").
Auracast is unchanged (the S31s encode LC3 themselves). The measurement this rests on is ADR-0028 I3:
`fw-p4-hub/components/net_mcast/test/budget/share-sleep-2026-10-08.md` (for `measurements/`), tool
`run_budget.ps1 -Share`.

**Off until the bench passes** (ADR-0028 "Not changed"): the Kconfig switch
`CONFIG_HUB_MCAST_SHARE_SLEEP` (default `n`) turns on sharing, sleeping and the governor together; off, every stream
encodes as before and the overload guard of ADR-0025 is the one in force ("The overload guard"). The bench variant
`mcastshare` turns it on. A profile key for it may follow, so a hub can be
switched without a new image.

### What a smartphone sees

| A stream that is ... | Its packets (every 20 ms, as always) | Its announcement and copies |
|---|---|---|
| **active**: its own encoder | today's | unchanged |
| **shared**: it carries exactly what an earlier stream carries | its own RTP header (SSRC, sequence, timestamp), then **the same Opus frame** as that stream's packet of this frame | unchanged; its direct copies are its own packets |
| **asleep**: its source is digital silence | its own RTP header, then **the pre-encoded Opus silence frame** for its bitrate: CELT full band 20 ms mono (TOC `0xf8`), the CBR size (160 / 240 / 320 bytes at 64 / 96 / 128 kbit/s) | unchanged |
| **not sent**: shed by the governor | none | as a paused stream: three SAP deletions, its direct copies end with `STOPPED unknown_stream`; announced again (version + 1) with the next plan |

A smartphone cannot tell a shared or sleeping stream from an active one: the silence frame is byte for byte what the
stream's own encoder sends for digital silence (measured: the same bytes from a fresh encoder and from one that coded
10 s of music, from its 10th frame of silence on), and a shared frame is what the follower's own encoder would have sent
(two encoders with different pasts send the same bytes after 21-22 frames of the same input).

### Sharing: one encode for streams with the same source

- **The same source** (ADR-0028 point 4: a slot carrying the original under another name) is found by the sound, not by
  the routing: in each 20 ms frame the hub compares each hub-encoded stream's mono frame with those of the earlier
  hub-encoded streams (stream order, broadcasts 1..4 first). The same USB channel(s) through the same route give
  bit-identical frames; a route change, a 20 ms crossfade, a routing-test tone or a mix that differs in one sample is
  never shared wrongly.
- **Joining:** a stream whose frames have been bit-identical to the same earlier stream's for **2 s** (100 frames;
  `MCAST_SOUND_SHARE_FRAMES`) follows it: the **leader** (the first earlier stream with those frames, never itself a
  follower) encodes once, the **follower** writes its own RTP header and sends the leader's Opus frame. A leader may have
  several followers; each is sent right after its leader. Measured: the follower's smartphones decode exactly what the
  follower's own encoder would have given.
- **Leaving:** the first frame that is not bit-identical (or the leader paused, shed, handed to the laptop): the
  follower's own encoder first encodes **the previous frame** (thrown away, so its state catches up with what its smartphones
  decoded), then its own frame, in the same cycle (one extra encode, once). Measured: 22-34 dB below the signal and below
  the codec's own noise; without that step its stale encoder would click loudly (+14 dB).
- Followers count for nothing in the encoder budget: about 0.1 ms on the P4 (compare, copy, send) instead of about 2 ms.

### Sleeping: digital silence is not encoded

- **Silence** (ADR-0028 point 5: "every sample below about −100 dBFS"): every sample of the 20 ms frame within **±1 in
  the tap's 16 bits** (`MCAST_SOUND_SILENT_MAX`; peak −90.3 dBFS). That is digital zero, and a 24-bit source below about
  −100 dBFS, which the 16-bit stream tap turns into 0 and −1. Quiet film sound (room tone at −60..−70 dBFS, 30-100 in 16
  bits) never sleeps; an AD or commentary track that is digital zero between its lines sleeps there.
- **Falling asleep:** after **2 s** of silent frames (100; `MCAST_SOUND_SLEEP_FRAMES`) the stream's encoder is no longer
  run; each frame sends the pre-encoded silence frame of the bitrate in force. The hub makes the silence frames once at
  the start (its own encoder settings, digital zero, one per step it can use) and logs them.
- **Waking:** the first frame with a sample beyond ±1 is encoded by the stream's own encoder **in the same 20 ms cycle**;
  nothing is lost or late. **No fade-in** (a choice against ADR-0028's "5 ms fade-in"):
  measured, waking from digital zero is bit-identical to an encoder that never slept, after ±1 LSB noise it is
  40-44 dB below the signal, while a 5 ms fade-in cut the first 5 ms of a loud onset (−13 dB). The encoder's state after
  silence is the same whether it ran or not.
- A follower whose leader sleeps sends the leader's silence frame (it follows); a stream sleeps by itself only while it
  is not a follower. A bitrate change (a new plan, the governor's step) applies to a sleeping stream's silence frame at
  once and to its encoder when it wakes.
- Costs: an asleep stream about 0.1 ms on the P4 (the check of 960 samples, a copy, the send) instead of about 1.1 ms
  (silence encoded) or 2 ms (music).

### The load governor

Replaces the overload guard's trigger ("The overload guard") while the switch is on; the quality steps, the airtime guard
and the plan are unchanged.

- **Load:** each second (50 cycles) the average of the sender's whole cycle (encoders, sends, direct copies; the
  core-0 encoder's wait included) over 20 ms, in % (`load_cycle_pct`).
- **Short:** a second whose load is above the **margin**, `CONFIG_HUB_MCAST_LOAD_MARGIN_PCT` (default **70 %**, i.e.
  14 ms of 20), or with 3 or more cycles over 20 ms (the overload guard's old trip, kept: deadlines missed are real).
  A single stall (e.g. ADR-0028's 116 ms) adds about 2 ms to its second's average: the governor does not shed for one.
- **Each short second pulls one lever, the first one available, in this order** (ADR-0028 point 6):
  1. **quality step:** the hub encoders one step down (128 → 96 → 64 kbit/s, reason `cpu`), as the overload guard does;
  2. **laptop:** at 64 kbit/s, one hub stream to the laptop's stand-by encoder (ADR-0023, the rules of "The overload
     guard": only a stream the laptop already sends in stand-by);
  3. **shed one stream:** of the streams that run their own encoder now (not asleep, not a follower, without
     followers), the one with the **fewest listeners** (its direct copies; multicast-only smartphones cannot be counted),
     ties to the highest stream number (smartphone-only streams are planned last); **never a broadcast (1..4) with a
     listener**. It is **not sent** (above), log `governor: stream 7 "Cinema KIDS" not sent: load 82 % > 70 %, 64 kbit/s,
     no laptop stand-by, 0 listeners (until the next plan)`, status `not_sent`, alarm `hub_overload`;
  4. **shed frames:** nothing left to shed: the overload guard's frame shedding (a frame the sender is a whole frame
     behind on is skipped for every hub stream), the last resort so core 1 never runs flat out; alarm `hub_overload`.
- **Nothing is undone during a film** (as the overload guard's step): a shed stream comes back with the **next plan**
  (a profile that changes the streams sent, K, `quality` or `double_send`), resumed with version + 1 and announced at
  once; the same plan again (only names, T or the title changed) keeps it shed. A second that is not short pulls
  nothing and clears the alarm; frame shedding stops with it.
- The laptop's streams are not counted (its CPU is not the hub's).
- **Changed 2026-10-09** (our Lab test, below): a lever waits for a sustained overload, the shed lever for 3
  seconds above the margin in a row, none during a hold after a wake or a new plan, and a shed stream **comes back by
  itself** once the load stays low: "Transients and recovery". The quality steps and the laptop hand-off still last
  until the next plan.
- **Changed 2026-10-09 (evening)**: a shed stream comes back when the load **predicted with it** stays 5 points under
  the margin, the hub's encodes are split between the cores by what they cost, and a new plan steps the bitrate down
  or hands streams to the laptop before the film if its streams would not fit: "Sixteen channels: what an encode
  costs, where it runs, when a stream comes back".

### Transients and recovery (addition 2026-10-09)

**What went wrong** (our Lab test, 2026-10-09 about 05:00, image d1d7c914 with `mcastshare`): `status.load` read
"Kit load 6 %: 0 streams with sound, 0 shared, 2 asleep; 2 not sent; 0 lost", and broadcast 3, the only stream with
sound (USB channel 2, −23 dBFS), was `not_sent` with `short` false: the governor had shed two streams on a start-up
spike when the film started (streams waking together, before sharing joins them after 2 s, and the encoders' first
frames: we saw a single 23.5 ms frame at a film start on 2026-10-08), and a shed stream stayed off "until the next
plan", so the film's sound never reached the smartphones while the kit idled at 6 %. The 2026-10-08 18:31 load line
`s1 act s2 shed s3 act s4 shed` was the same. Four rules fix it (`src/mcast_governor.c`, host-tested in
`test/test_mcast_sound.c`):

1. **No lever on a transient.** A lever is pulled only after **2 short seconds in a row** (`MCAST_GOV_ACT_RUN`): the
   quality step first, then the laptop hand-off, as before. The **shed lever** needs more: **3 seconds in a row whose
   average is above the margin** (`MCAST_GOV_SHED_RUN`), and only once the quality steps and the laptop hand-off have
   nothing left. A short second that is not yet enough pulls nothing: the governor **waits** (status
   `governor_waiting`, log `governor: ... waiting`). Seconds short only by the old trip (3 cycles over 20 ms, the
   average under the margin) never shed a stream; after 2 of them in a row, with no step and no laptop left, frame
   shedding (lever 4) runs as before.
2. **A hold after a wake or a new plan.** For **3 seconds** after a stream wakes from sleep, leaves its leader (one
   priming encode) or comes back from being shed (`MCAST_GOV_HOLD_WAKE_S`), and for **5 seconds** after a new plan
   starts (`MCAST_GOV_HOLD_PLAN_S`; the hub's start is one), no lever is pulled and those seconds do not count toward
   the runs of rule 1. A load that stays above the margin for **8 seconds in a row** (`MCAST_GOV_HOLD_CAP_S`) ends the
   hold, so streams that keep waking cannot keep a real overload from being handled. A shed therefore comes at the
   earliest 6 seconds after the last wake (3 held, 3 above the margin).
3. **Never the only stream with sound, never under the margin.** The shed choice skips a stream that is the only one
   sent with sound of its own (status `active`, the hub's or the laptop's), and sheds nothing in a second whose average
   is not above the margin (a second short only by the trip).
4. **Recovery, one stream at a time.** When the load has stayed **15 points under the margin** (55 % with the default
   70 %; `MCAST_GOV_BACK_BELOW`) with no short second for **5 seconds in a row** (`MCAST_GOV_BACK_S`) and no hold is
   running, the governor sends **one** shed stream again: the one that had the **most listeners** (direct copies)
   when it was shed, ties to the lowest stream number (broadcasts first). It is resumed as with a new plan (version + 1,
   SAP at once, copies may ask again), a 3 s hold starts (its encoder's first frames) and the 5 seconds start over for
   the next one. A stream shed again within **60 s** of a return doubles the wait (10, 20, ... at most 300 s;
   `MCAST_GOV_RESHED_S`, `MCAST_GOV_BACK_MAX_S`), so a load near the margin does not toggle a stream every few seconds;
   a new plan sets it back to 5 s. A new plan still sends every shed stream again at once.

The arithmetic: one hub stream with sound costs about 2 ms of 20 (10 %), so a stream comes back only when there is room
for it under the margin (55 % + 10 % < 70 %).

**Log lines** (only with the switch):

```
W (61324) net_mcast: governor: stream 3 "Cinema EN 2" not sent: load 82 % > 70 % for 3 s in a row, 64 kbit/s, no laptop stand-by, 0 listeners with a copy (back by itself after 5 s under 55 %, or with the next plan)
I (61840) net_mcast: governor: load 85 % > 70 %: waiting - hold after a wake, a return or a new plan (2 s left)
I (98124) net_mcast: governor: stream 3 "Cinema EN 2" sent again: load 6 % under 55 % for 5 s (shed 36 s ago at 82 %, 0 listeners then; o= version 3)
I (98124) net_mcast: governor: stream 3 "Cinema EN 2" sent again (a new plan; o= version 3)
```

Once the governor has shed a stream since the start, a second line follows the `load:` line every stats period:
`load: governor: sheds 1 returns 1, last s3 back 12 s ago at 6 %, back after 5 s under 55 %, hold 0 s` (`, waiting`
when the last second was short and nothing was pulled). The `waiting` lines come once per short second without a
lever.

**Status** (`net_mcast_stats_t` additions at the end, after `leaves`; only with the switch):

| Field | Meaning | For p4-ctl's status (optional) |
|---|---|---|
| `governor_returns` | shed streams the governor sent again by itself since the start (not those of a new plan) | `load.returns` |
| `governor_last_stream` | the stream (1..16) of the governor's last shed or return, 0 none yet | `load.last.stream` |
| `governor_last_event` | 1 shed, 2 sent again by itself, 3 sent again by a new plan (`net_mcast_gov_event_t`) | `load.last.event`: "shed", "back", "plan" |
| `governor_last_load_pct` | the load of the second that decided it | `load.last.load_pct` |
| `governor_last_secs` | shed: the seconds above the margin in a row; back: the seconds under the return level; plan: 0 | `load.last.secs` |
| `governor_last_ms` | when, ms since the hub started | `load.last.age_s` (now − it) |
| `governor_back_after_s` | the calm seconds a shed stream waits for now (5, doubled after a quick re-shed, at most 300) | `load.back_after_s` |
| `governor_hold_s` | seconds left in the hold (rule 2), 0 none | `load.hold_s` |
| `governor_waiting` | the last second was short and the governor pulled nothing (rules 1-2) | `load.waiting` |

`streams_not_sent` and `sound_all[]` `not_sent` keep their meaning: shed by the governor now (no longer "until the
next plan": until the governor sends it again or the next plan). The Show Player's line is unchanged.

### Status: load and sound (`net_mcast_stats_t` additions at the end)

| Field | Meaning | For p4-ctl's status |
|---|---|---|
| `share_sleep` | the switch is on in this build | `load.saving` (optional) |
| `sound_all[16]` | per stream 1..16 (`net_mcast_sound_t`): 0 `off` (not sent by the plan: not set up, paused), 1 `active` (its own encoder, the hub's or the laptop's), 2 `shared`, 3 `asleep`, 4 `not_sent` (shed by the governor) | per stream `sound`: "active", "shared", "asleep", "not_sent" (none for `off`) |
| `share_leader_all[16]` | for a `shared` stream the stream number it follows, else 0 | per stream `shared_with` |
| `load_cycle_pct` | the last second's load, % of 20 ms (also without the switch) | `load.cycle_pct` |
| `load_margin_pct` | the governor's margin (70) | `load.margin_pct` (optional) |
| `streams_with_sound`, `streams_shared`, `streams_asleep`, `streams_not_sent` | streams sent and `active` / `shared` / `asleep`, and streams `not_sent`, at the last frame (the first three add up to the streams sent) | `load.streams_with_sound`, `load.shared`, `load.asleep`, `load.not_sent` |
| `frames_lost` | 20 ms stream frames the hub should have sent and did not, since the start: the sender late by more than 100 ms, the core-0 encoder late, frames shed, encode errors (not paused, not shed, not while the link is down) | `load.lost` |
| `governor_short`, `governor_sheds` | the last second was short; streams shed since the start | (`load.short`, optional) |
| `sleeps`, `wakes`, `joins`, `leaves` | since the start | |

The Show Player's line of ADR-0028 point 7 reads them: "Kit load 35 %: 2 streams with sound, 1 shared, 1 asleep; 0
lost" (`load_cycle_pct`, `streams_with_sound`, `streams_shared`, `streams_asleep`, `frames_lost`).

The sender also logs a line every `CONFIG_HUB_MCAST_STATS_PERIOD_S` while the switch is on (never while it is off):

```
I (60124) net_mcast: load: 23 % of 20 ms (margin 70 %) | sound s1 act s2 =s1 s3 zzz s4 act | with sound 2, shared 1, asleep 1, not sent 0 | lost 0 | sleeps 3 wakes 2 joins 1 leaves 0
```

### The hub's side (Kconfig `HUB_MCAST_SHARE_SLEEP`, off)

- **Pure parts, host-tested:** `src/mcast_sound.c` (the silence check and the bit-identical compare on the tap's
  interleaved block, the per-frame decision: encode, prime, follow, sleep) and `src/mcast_governor.c` (the load per
  second, short or not, the shed choice), `test/test_mcast_sound.c`; the levers are `mcast_quality_lower()` (one step
  down) and `mcast_laptop_handoff()` (the hand-off of "The overload guard", taken out of `mcast_laptop_cycle()`).
- **Each frame** (`process_frame`): pass 1 writes every stream's RTP header as before; then each hub-encoded stream's
  channel is checked for silence and compared with the earlier ones (`sound_inputs`), `mcast_sound_frame()` decides,
  and only the streams that encode go to core 1 or to the core-0 helper (followers and sleeping streams never do, a
  stream that leaves its leader primes and encodes on core 1). Pass 2 sends in stream order: own encodes, silence
  frames, followers of a leader done here; pass 3 the core-0 job and then its streams' followers. A follower's frame is
  kept (PSRAM, 1.9 KB a stream) for the priming encode when it leaves.
- **The silence frames** are encoded at the sender task's start for 64, 96 and 128 kbit/s and the build's bitrate
  (boot log `silence frame 64 kbit/s: 160 bytes, TOC 0xf8`); a bitrate without one never sleeps.
- **The governor** runs in `gov_cycle()` once a second from the same cycle times as `over`; without the switch it only
  measures (`load_cycle_pct`) and the overload guard of ADR-0025 pulls its levers as before. A shed stream is
  `paused` with `shed` set: everything a pause does on the wire; `net_mcast_apply_profile()` with the same plan keeps it
  shed, a new plan (`quality_replan`) sends it again; a profile that disables it makes it an ordinary pause.
- **Log** (only with the switch): the boot lines above and `encode only what sounds (ADR-0028): ...`, the `load:` line
  every stats period (`act`, `=sN` shared with stream N, `zzz` asleep, `shed` not sent), and the `governor:` lines.

### Sixteen channels: what an encode costs, where it runs, when a stream comes back (addition 2026-10-09)

**What the bench showed** (our step benchmark, kit main
b82c5fe2 `mcast,mcastdirect,usb16,mcastlaptop,noui,mcastshare,mcastbr128,rev_lt_v3`, Opus c2, the Lab film with sound
on 1..16 USB channels in turn): 1 stream with sound 36-38 % of the 20 ms cycle, 2 streams 60-64 %, and from 3 channels
on the governor stepped to 64 kbit/s and shed (`load 84 % ... 64 kbit/s`), i.e. **about 5-6 ms per encode** at either
bitrate, against about 2.0 ms per 64 kbit/s encode on core 1 on the 8-channel image (bench test 1, 2026-10-06). And
our film of the afternoon: a steady 63 % with three streams kept stream 4 "Cinema ZH" off for the whole film,
because a shed stream came back only at 55 %.

**Why an encode costs three times more** (p4-mcast with p4-audio, 2026-10-09; from the image, the map and the kit's
boot log, not measured on the kit stage by stage):

- **Not the bitrate:** libopus 1.5.2 at complexity 2 on the PC: 128 kbit/s costs 1.18-1.22 x 64 kbit/s; the kit's
  shed line was at 64 kbit/s already.
- **Not the sharing and sleeping checks:** per frame at most 8 channels x 960 samples read from internal RAM for the
  silence check plus the compares (one full compare only for two identical channels), about 0.1 ms; the stream tap's
  copy is 3.8 KB per 5 ms block on the audio task.
- **Cache contention** (both cores share one 128 KB L2 cache for flash and PSRAM, `CONFIG_CACHE_L2_CACHE_128KB`): the
  Opus encoder runs from flash (the CELT path about 75-85 KB of code and tables in `libesp_audio_codec.a`), each
  encoder's state is about 37 KB **in PSRAM** (esp_audio_codec allocates through `malloc`, above
  `SPIRAM_MALLOC_ALWAYSINTERNAL` 16 KB), and the 16-channel audio path streams about 10 MB/s through PSRAM on core 0
  (p4-audio's count: per 5 ms block about 30 KB through the USB ring, 11.5 KB through the delay line, 3.8 KB into the
  stream ring): about 200 KB of new cache lines every 20 ms, so the encoders' code and state are fetched again for
  almost every encode. The audio task's own load rises the same way when the hub encodes (step benchmark: 18 % idle,
  41-44 % with one stream encoding, 51-59 % with two). On the 8-channel image the audio path moved about a third of it.
- **Internal RAM cannot take it:** the kit's b82c5fe2 boot log shows about 145-149 KB of internal heap free while
  running, 106-109 KB DMA-capable, the largest DMA-capable block 45 KB and its lowest 61 KB; one encoder state (37 KB)
  would take the largest block, the Opus code (75-85 KB) does not fit at all, and the 256 KB L2 cache would cost 128 KB.
  So the encoders stay where they are; the cure for the contention is on the audio side (p4-audio/core16: the block
  path in IRAM, quiet channels skipped, the delay line's copies by GDMA past the cache; p4-usb: the USB ring), and the
  multicast side spreads the encodes over both cores and decides with what they cost.

**What changed on the hub (p4-mcast/core16):**

1. **The split by cost** (`src/mcast_cost.c`, Kconfig `HUB_MCAST_ENC_SPLIT`, on with the switch
   `HUB_MCAST_SHARE_SLEEP` (variant `mcastshare`) until the bench passes; off in show builds):
   the sender times every Opus encode on core 1 and on the core-0 helper (`mcast_enc0`, priority 5, below the audio
   task 23 and TinyUSB 20; unchanged) and keeps a per-encode cost per core at 128 kbit/s-equivalent (64 kbit/s = 0.83,
   96 = 0.915 of it), each second rising at once to a higher second and falling 1/8 of the way to a lower one. Each
   frame core 0 takes the number of the frame's own encodes that gives the shortest cycle (the last ones in stream
   order; core 1 keeps at least one and at most `HUB_MCAST_ENC_CORE1_MAX`, the fewest on core 0 on a tie, never more
   than core 0 can finish within 20 ms). Until core 0 is measured it counts as 1.5 x core 1 (bench test 1). A core-0
   job that misses its cycle (`late`, its frames lost as before) sets core 0 to at least 20 ms / k per encode, so the
   work moves back to core 1; an unused core 0 drifts back to the 1.5 x prior so it is tried again. Before:
   `HUB_MCAST_ENC_CORE1_MAX` = 5 kept the four broadcasts on core 1 in a row: at 6 ms per encode 24 ms, never
   fitting. Examples: two streams with sound go 1 + 1, four go 3 + 1 at a 1.5 x core 0 and 2 + 2 once core 0 is
   measured as cheap as core 1. `HUB_MCAST_ENC_SPLIT=n` gives the old rule.
2. **The return by cost** (`mcast_gov_back_predict`, `mcast_cost_back_pct`): each second with a stream shed the sender
   predicts the load with the next stream to return (the most listeners, then the lowest number, as before): the
   measured load + what that stream's own encode adds to the split cycle (its last encodes, smoothed, as core 1 would
   see them) + one stream's sends (its multicast, double send and direct copies, measured). It comes back after
   **5 seconds in a row** (`MCAST_GOV_BACK_S`, doubled after a quick re-shed as before) that are not short and in which
   the prediction is at least **5 points under the margin** (`MCAST_GOV_BACK_GAP`: 65 % with the default 70 %); a shed
   still needs 3 seconds above 70 %, so the gap and the times are the hysteresis. While the costs or the stream's own
   cost are not known (no encode measured since the start) the old rule applies (15 points under the margin).
   Our case: three streams at a steady 63 %, each encode 3 ms on either core: with the fourth back 2 + 2 instead of
   2 + 1, about 65 %: back after 5 s; with core 0 unavailable the fourth would run after the other three, about 80 %:
   it stays off (host test `test_integ_case_steady_63`).
3. **The plan-time fit** (`plan_fit`, with the switch): when a new plan starts (`quality_replan`, between films), the
   sender predicts the cycle with **every** hub stream of the plan sounding (the rest of the cycle, scaled to the
   streams sent, plus their split encodes) and, above the margin, lowers the bitrate one step at a time and then hands
   streams one at a time to the laptop's stand-by encoder (when it sends stand-by frames), **before the film starts**.
   It never sheds: a film never starts with a language missing; shedding stays the governor's last lever during the
   film, after its own steps and hand-offs. The first plan after the start has no costs yet (log `plan fit: the
   encoders' cost is not measured yet`): there the governor decides during the film as before. A plan-time step lasts
   until the next plan, like the governor's.

**Log lines** (the `cost:` line in every build, the others with the switch):

```
I (60124) net_mcast: cost: c1 5900 c0 7400 us/enc 128k, rest 1400 send 120 us, enc 2 sent 4/cycle, late0 0
I (61002) net_mcast: plan fit: 4 hub streams at 128 kbit/s, all sounding: about 64 % of 20 ms (margin 70 %; c1 ...)
W (61002) net_mcast: plan fit: 4 hub streams at 128 kbit/s would need about 84 % of 20 ms (margin 70 %): 96 kbit/s from the start (until the next plan; c1 ...)
W (61002) net_mcast: plan fit: 4 hub streams at 64 kbit/s would need about 77 % of 20 ms (margin 70 %): stream 4 handed to the laptop from the start
W (61002) net_mcast: plan fit: 4 hub streams at 64 kbit/s would need about 77 % of 20 ms (margin 70 %) if all sound, and nothing is left to lower or hand over: all are sent; the governor sheds one only if the load stays above the margin during the film (c1 ...)
W (62310) net_mcast: governor: stream 4 "Cinema ZH" not sent: load 84 % > 70 % for 3 s in a row, 64 kbit/s, no laptop stand-by, 0 listeners with a copy (back by itself after 5 s with the load predicted with it under 65 %, or with the next plan)
I (98124) net_mcast: governor: stream 4 "Cinema ZH" sent again: load 58 %, with it about 64 %, under 65 % for 5 s (its encode 5800 us at 128k; shed 36 s ago at 84 %, 0 listeners then; o= version 3)
I (12345) net_mcast: core 0 encoder: started (priority 5): each frame's encodes split between the cores by what they cost (core 1 at most 5)
```

In the `cost:` line, `c0 ...?` is the prior (core 0 not measured yet), `rest` the cycle without the encodes (sends,
copies, checks), `send` one stream's sends, `enc` / `sent` per cycle (rounded up), `late0` core-0 jobs that missed their
cycle since the start. The `stats:` line's `core0 N enc us avg/max late` is unchanged. No status field changed: the
status keeps `governor_back_after_s` (the seconds a shed stream waits now) and the rest of "Transients and recovery".

**Bench step for the 16-channel image** (our step benchmark, `step_bench.py` in our scratchpad; no board work by
p4-mcast): image `fw-p4-hub -Variant mcast,mcastdirect,usb16,mcastlaptop,noui,mcastshare,mcastbr128,rev_lt_v3` from the
READY line's commit, the Lab film with sound on 1, 2, 3, 4 USB channels (streams 1..4 at 128 kbit/s). **Target:** 4
streams with sound at 128 kbit/s under 70 % of the cycle, `not sent 0`, `late0 0`, `core0 ... late 0`, no `plan fit:
... would need` line. Record per step the `cost:` line, `core0 N enc us`, `load:` and the audio task's load. If the
target is missed with p4-mcast's change alone, the `cost:` line shows the per-encode cost the audio side must bring
down (four streams fit when `c1` is about 4.5 ms or less at 3 + 1, or about 6 ms with core 0 as cheap as core 1 at
2 + 2); then again with p4-audio/core16 merged.

**The first bench and what followed (p4-mcast/core16b, 2026-10-09 evening).** Our combined image (main +
p4-audio/core16 185ee9f2 + p4-mcast/core16 39f66e52, 5e66c0df, flashed 17:51; steps 1-4 of the step benchmark): the
audio path was fixed (audio load 30-53 %, slowest block 2.0-4.3 ms, no slow-block warnings), the encoders were not.
The `cost:` lines with sound (17:59-18:01): **core 1 4.5-6.5 ms** per 128k-equivalent encode (the governor ran
at 64 kbit/s), **core 0 7-24 ms**, `late0` 12 (core-0 jobs that missed their cycle: lost frames). The values at the
start (`c1 2004 c0 3013`) were the silence encodes of the boot. So an encode with sound still costs about 2.5 x the
8-channel image's on core 1, and core 0, under an audio path at 30-53 %, costs more than it saves. The biggest PSRAM
stream left through the shared L2 is the USB ring (p4-usb/core16: the ring past the cache or in internal RAM, the
interrupt path in IRAM).

1. **Core 0 only with a margin** (`src/mcast_cost.c`): a core-0 job only when core 0's **worst** encode of the last
   seconds (`c0 ... (max N)` in the `cost:` line; until measured 4/3 of its average) times the job's encodes stays
   within **14 ms** (`MCAST_COST_CORE0_LIMIT_US`, 70 % of the 20 ms deadline) and only when it shortens the cycle by
   at least **1 ms** (`MCAST_COST_GAIN_US`); else every encode stays on core 1 (a long cycle on core 1 delays frames,
   a late core-0 job loses them). With the bench's numbers (core 1 5.8 ms, core 0 16 ms, worst 24 ms) nothing goes to
   core 0; the split comes back by itself when core 0 gets cheap (an unused core 0 drifts back towards 1.5 x core 1).
2. **Complexity at 128 kbit/s** (PC, libopus 1.5.2 fixed point as on the P4, `run_budget.ps1 -Modes -Kbps 128`):
   per encode against complexity 2, and the noise-to-mask ratio
   (lower is better):

   | Complexity | film mix | music | speech EL | speech EN | NMR film mix / music / speech EL / speech EN |
   |---|---|---|---|---|---|
   | 2 (today) | 1.00 | 1.00 | 1.00 | 1.00 | -18.3 / -19.3 / -18.1 / -21.1 dB |
   | 1 | 0.89 | 0.93 | 0.93 | 0.91 | -18.2 / -19.3 / -18.1 / -21.0 dB |
   | 0 | 0.77 | 0.85 | 0.82 | 0.82 | -16.2 / -18.6 / -17.6 / -20.3 dB |
   | 2 at 64 kbit/s (2026-10-06) | about 0.83 | | | | -11.3 / -10.8 / -13.7 / -14.8 dB |

   The 1 kHz tone: -43.7 / -43.0 / -42.9 dB THD+N at -38 dBFS for 2 / 1 / 0. **Complexity 1 sounds the same and costs
   7-11 % less; complexity 0 costs 15-23 % less, about what the step to 64 kbit/s saves, and sounds far better than
   64 kbit/s.** esp_audio_codec 2.5 has no complexity setter at run time, so it stays a build setting (an encoder
   reopened during a film would restart its state); the bench variants `mcastopusc1` and (new) `mcastopusc0`.
   Recommendation: `mcastopusc1` in the 16-channel bench and show image (the same sound, free); `mcastopusc0` as the
   A/B if the image still cannot hold its streams; the Kconfig default stays 2 until the bench has measured them.
3. **The arithmetic for our target** (4 streams with sound at 128 kbit/s under 70 % = 14 ms of the 20 ms
   cycle): the rest of the cycle with sound is about 1.6-2.2 ms (`rest` in the bench's `cost:` lines), so four encodes
   in a row on core 1 must cost at most about **3 ms each** (the 8-channel image: about 2.4 ms at 128k). At the bench's
   5.8 ms: four need about 25 ms (125 %), three about 19 ms (95 %); with complexity 0 (x 0.8) 20.6 and 15.9 ms; at
   64 kbit/s complexity 0 (x 0.83 x 0.8) about 17 and 13.4 ms: **three streams fit only at 64 kbit/s with complexity
   0, four not at all**, until an encode costs about half of today's. With core 0 as cheap as core 1 (after p4-usb's
   change, say) two and two would need about 6 ms each. No multicast-side lever closes that gap: it is the cache.
   Until then the governor steps and sheds as designed, without lost frames, and a shed stream comes back when its
   predicted load fits (in the bench, streams 3 and 4 came back during the silent gaps at a predicted 24-28 %).

### Core 1 first (p4-mcast/core1first, 2026-10-10)

**What the bench showed** (our step benchmark after p4-usb's GDMA ring, main ad81172a + `mcastopusc1`):
4 of 4 sounding streams sent at 128 kbit/s, kit 52-68 %,
nothing shed at 4-16 channels, `cost: c1 3048-3067 c0 7907-7974 (max 12936-13356) us/enc 128k, rest 1740-1805 send
330-344 us, enc 4 sent 4/cycle, late0 6`; but from 4 channels on the audio task logged 1-4 `audio block took` (slowest
5.0-5.9 ms) per step. The shortest-cycle rule gave core 0 one encode per frame (3 + 1: 9.2 ms against 12.3 ms in a
row), and a core-0 encode costs 2.6 x a core-1 one and delays the audio path on the same core. **A late core-0 job is
a lost frame** for each of its streams (counted in `frames_lost`, a gap for the direct copies; the stream's next frames
skip until the job ends), so `late0 6` was 6 lost frames per step.

**The rule** (`src/mcast_cost.c`, with `HUB_MCAST_ENC_SPLIT`, i.e. the bench switch `mcastshare`):

1. **Every encode stays on core 1** while (a) the cycle predicted with all of them there, the rest of the cycle + the
   encodes x core 1's per-encode cost, fits the governor's margin (`HUB_MCAST_LOAD_MARGIN_PCT`, 70 % = 14 ms), and
   (b) core 1's **worst** cycle of the recent seconds, the worst rest + the encodes x the worst per-encode cost of a
   cycle (the mean of one cycle's core-1 encodes), stays within **18 ms** (`MCAST_COST_PEAK_LIMIT_US`, 90 %: the
   governor trips at 3 cycles over 20 ms in a second). Both estimates rise at once to a heavier second and fall 1/8
   of the way per second, so a heavy second moves work to core 0 at once and it comes back slowly (no flapping).
2. **Core 0 only as overflow:** above that, core 0 takes the **fewest** encodes that make the cycle fit (still only
   while its worst encode keeps the job within 14 ms); when nothing fits, the shortest cycle as before, and the
   governor acts on the load as before. Core 1's cap (`HUB_MCAST_ENC_CORE1_MAX`) still forces the rest to core 0.
3. **A late core-0 job rests core 0** for 10 s, doubling with each late job up to 320 s (5 minutes without one start
   it at 10 s again); before, an unused core 0 was tried again after about 5 s, hence `late0 6` per step. While it
   rests, only what core 1's cap forces goes there.
4. **The helper is created only when a frame first gives it an encode**: with core 1 first, a kit whose streams fit
   on core 1 never creates it (before costs are measured, a 2 ms guess keeps up to six encodes on core 1).

**The bench's numbers:** four at 128k on core 1 come to 1805 + 4 x 3067 = **14.07 ms, 73 us over** the 70 % margin,
so the default image still gives core 0 one encode (3 + 1, about 11 ms) when that holds on the kit; three or fewer,
or four at 96k (13.0 ms), stay on core 1. For the A/B the bench variant **`mcastgov80`** (the governor's margin 80 %:
16 ms) keeps all four on core 1 at about 14 ms (71 %) and the governor quiet; the core-1-alone cycle stays within the
18 ms worst limit while a cycle's encodes average at most about 3.9 ms with a 2.3 ms worst rest.

**The `cost:` line** now ends with the choice for the last second's encodes at the last bitrate, the cycles with a
core-0 job and the stacks' high-water marks (bytes never used):

```
I (60124) net_mcast: cost: c1 3067 c0 7974 (max 13356) us/enc 128k, rest 1805 send 337 us, enc 4 sent 4/cycle, late0 0, core 1 first: 4 at 128k alone 14.1 ms (worst 15.9) over 14.0/18.0: 1 to core 0, core 0 in 50/50 cycles | stack free sender 8412 enc0 5120 B
I (70124) net_mcast: cost: c1 3000 c0 7974 (max 13356) us/enc 128k, rest 1700 send 330 us, enc 4 sent 4/cycle, late0 1, core 1 first: 4 at 128k alone 13.7 ms (worst 16.4) fits 14.0/18.0: 0 to core 0, core 0 in 0/50 cycles, core 0 resting 30 s | stack free sender 8412 enc0 5120 B
I (12345) net_mcast: core 0 encoder: started (priority 5, stack 28672 B, internal RAM free 151234 B): core 1 encodes alone while it fits the 70 % margin, core 0 takes the overflow (core 1 at most 5)
```

(`enc0` only once the helper exists; the numbers above are examples.)

**Bench step** (our step benchmark, no board work by p4-mcast): images A = `mcast,mcastdirect,usb16,mcastlaptop,
noui,mcastshare,mcastbr128,mcastopusc1,rev_lt_v3` and B = the same + `mcastgov80`, from the READY line's commit.
Record per step the `cost:` line, `late0`, `audio block took` lines and the audio task's load, and at idle the kit's
`dma=` line. Expected: A at 1-3 channels and B at 1-4 channels `0 to core 0, core 0 in 0/50 cycles`, `late0 0`, no
`core 0 encoder: started` line, fewer or no `audio block took`; the idle DMA-capable RAM back by about 32 KB.

### The core-0 helper's stack (2026-10-10)

The helper `mcast_enc0` had the sender's `HUB_MCAST_TASK_STACK` (32 KB of internal, DMA-capable RAM), which took most
of p4-audio's gain (kit idle `dma=76379/47104`, low 50580). **What one encode needs:** esp_audio_codec's Opus for the
P4 is a fixed-point build with C99 variable-size arrays (its disassembly: `silk_*_FIX`, stack frames sized at run time
in `opus_encode_native`, `celt_encode_with_ec`, `quant_all_bands` and others; the fixed frames on the deepest path add
up to 3.3 KB). The PC's libopus 1.5.2 of the encoder budgets is built the same way, so `run_budget.ps1 -Stack`
(`test/budget/opus_stack.c`) paints 256 KB of stack, runs net_mcast's encoder settings over the music, the Greek
speech and the film mix and counts the bytes overwritten:

| Application | c0 | c1 | c2 | c5 |
|---|---|---|---|---|
| AUDIO (net_mcast) | 23032 | 23032 | 23032 | 24140 |
| RESTRICTED_LOWDELAY | 22648 | 22648 | 22648 | 23756 |

Bytes, the same at 64, 96 and 128 kbit/s (the arrays follow the frame size, not the bitrate). x86-64 frames are
larger than the P4's (8-byte pointers, 32-byte shadow space), so the P4 needs a little less. So **not** "well under
16 KB": a 16 KB stack would overflow. The helper now has its own `HUB_MCAST_ENC_CORE0_STACK`, **28 KB** (about 4 KB
over the PC's worst, complexity 5), still in internal RAM; the sender keeps its 32 KB (it also sends, copies and
formats the log lines). The larger saving is not creating the helper at all while core 1 fits (above). The `cost:`
line's `stack free sender N enc0 M B` measures both on the kit (FreeRTOS high-water marks); the stack can go lower
only after a run at the image's highest complexity shows `enc0` above 6 KB unused.

## Encoder-card streams (contract addition, 2026-10-25, ADR-0035)

Our decisions (2026-10-25): **a second P4, the encoder card, encodes all 16 smartphone streams**
(as on our motherboard plan of 2026-10-23: encoding on the encoder card, the hub encodes nothing while it works). On the
bench the card is the second Waveshare kit on the SPI link (p4-enc.md, contract p4-enc-link: 16
channels at 26.67 MHz, bit-exact on 2026-10-25; one encoding-only P4 measured 16 × 128 kbit/s at complexity 1);
later the motherboard's dual-P4 encoder card. **Without the card, or when it fails, the hub encodes its streams 1..8
itself exactly as today** (ADR-0035: one firmware that runs alone and adopts what it detects). A card that appears
during a film takes only idle roles (ADR-0035 point 6).

This replaces, for the encoder, ADR-0035's earlier wording "a detected encoder only adds streams" (2026-10-24):
since 2026-10-25 the card takes every stream while it works.

**Nothing changes on the wire.** The hub wraps the card's frames in its own RTP streams (its SSRC, sequence numbers and
timestamps), sends them at the time its own frames would leave and keeps SAP, P, double send, direct copies, reports,
live renames and the title as they are: smartphones, the listener app and VLC cannot tell a card frame from a hub frame or a
laptop frame. **Off until hub_enc registers**: a hub without hub_enc, or whose hub_enc does not
register, is byte for byte and cycle for cycle as before.

### Who does what

| Part | Side |
|---|---|
| hub_enc (p4-enc, `fw-p4-hub/components/hub_enc`) | registers with net_mcast, puts each 5 ms block on the SPI link (`enc_link` `PCM`, link channel c = stream c+1), reads the card's replies and hands their records to net_mcast; reports the link's state |
| the card (`fw-p4-enc`) | encodes every channel in `active_mask` at `bitrate_kbps` / `complexity`, 20 ms frames aligned to `pos` (docs/p4-enc.md sections 5-7) |
| net_mcast (p4-mcast) | the clock: hands out the blocks with their tap position; places, holds and sends the frames; the source rule; the hub's own encoders as the fallback; the status |

### The timing: the tap position

net_mcast's tap is the one clock. For every 5 ms block it takes from audio_hub it calls hub_enc's block callback
(`net_mcast_enc_block_t`, from the audio task) with:

- `pos`: the **tap position** of the block's first frame, 48 kHz frames net_mcast's tap has taken since it started,
  +240 a block, never a jump (idle and dry blocks count too). It is the RTP timeline: stream s's RTP timestamp of a
  frame is `(uint32_t)pos + offset_s`, the same rule as the hub's own frames. hub_enc writes it into the enc_link block's
  `pos`; the card returns it in each record (the `pos` of the frame's first block); hub_enc hands it back unchanged in
  `net_mcast_enc_frame_t.pos`. So hub_enc never converts a time: positions in, the same positions out.
- `t_us`: when the tap took the block (esp_timer µs), for hub_enc's own logs. The enc_link `pts_us` may stay 0 (the
  card does not use it).
- the samples: 24-bit in 32 bits, interleaved, `channels` wide (16 from audio_hub's wide stream tap in a
  `CONFIG_AUDIO_HUB_WIDE16` build, else 8 from the stream tap, s16 << 16), and `chan[s-1]` = the channel stream s
  reads (its broadcast's output or its smartphone feed, exactly what the hub's own encoder would read; route changes follow
  block by block), `NET_MCAST_ENC_NO_CHANNEL` (0xFF) for a stream without sound in this build;
- `active` (the enc_link `active_mask`): the streams sent from the card now; `kbps`, `complexity`, `frame_blocks` (4).

Opus frames are aligned to `pos` multiples of 960 (the card's session starts at a block whose `pos` is a multiple of
960: hub_enc starts its session there). A card frame with any other `pos` is dropped (`encoder_dropped`).

With hub_enc registered, net_mcast takes its blocks from the **wide stream tap** when audio_hub has one (its own
encoders then read the first 8 channels rounded to 16 bits, sample for sample what the stream tap gives), else from
the 8-wide stream tap as today. One tap, so one position for both the hub's frames and the card's.

### Placing and sending a card frame (as a laptop frame, "How the hub places a frame")

1. **The budget** B (`net_mcast_enc_source_t.budget_us`, default `NET_MCAST_ENC_BUDGET_US` **45 ms**: enc_link's
   40 ms latency limit `ENC_LINK_MAX_LATENCY_BLOCKS` + one 5 ms block): the card's frame of blocks k..k+3 must reach
   net_mcast at most B after the tap took block k+3. On the bench at 26.67 MHz a frame is back about 15-30 ms after its
   last block (the block's transaction, the card's encode of 16 frames, the next reply's transaction); the stats'
   `encoder_lead_min_us` shows the real margin.
2. **One send offset for every stream:** while hub_enc is registered, every stream (card, hub and laptop frames alike)
   leaves at `due = t(pos + 960) + B + (L_hub − L_card) + CONFIG_HUB_MCAST_SEND_WAIT_US + (CONFIG_HUB_USB_TARGET_MS −
   FIFO level)`, so **O = `NET_MCAST_SEND_OFFSET_US` + B** (77 ms with the defaults) and the one announced
   **P = T − O** (`a=x-presentation`) holds whatever the source. A source change (the card goes, comes back) moves
   neither P nor any receiver's anchor. The cost: smartphones get each packet B later than today (inside T: the show's T is
   about 500 ms), and the hub's own frames wait B in a queue before they leave. B is fixed for the boot (registration
   comes before `net_mcast_start()`).
3. **On time** (it came before `due`): held (a queue per stream, PSRAM) and sent at `due`, between the hub's other
   work (an `esp_timer` wakes the sender task, as for laptop frames). **Late** (after `due`): dropped, never sent late
   (`encoder_late`, health `late`; the RTP sequence and timestamp move on, `np_rtp_stream_skip`, so the smartphones conceal
   one frame). **Not after the stream's last frame**, a payload that is not one 20 ms mono Opus frame, longer than 512
   bytes, a stream not from the card now, a position no longer on the tap's map, or the inbox full: dropped and counted
   (`encoder_dropped`).
4. **RTP:** the hub's SSRC and sequence numbers, timestamp = `(uint32_t)pos + offset_s`; double send, direct copies
   (20 ms and combined 40/60 ms), SAP, `a=x-phone-only`, renames, the title, reports: as for the hub's frames.
5. **Restart:** a record with the card's `RESTART` flag is sent normally and counted (the smartphones' decoders take a new
   encoder state without help).

### The source rule (`np_encsrc_rule`, pure, vectors key `encoder`)

Inputs: the streams sent (the plan), the hub's feeds (1..8), the card's feeds (1..16 with the wide tap, else 1..8), K,
the laptop input on / present, the card adopted, the moment, and each stream's source before it.

| Moment | What happens |
|---|---|
| **Plan** (the start, and every `net_mcast_apply_profile()`: hub_ctl gives one between films), the card adopted | **every stream sent that the card has a feed for comes from the card**; the hub's own encoders do not run (their CPU is free, their state stays allocated for a fast fallback); K is not used. Streams the card has no feed for (an 8-wide build) follow the rule below |
| Plan, no card | **today's rule, unchanged** ("The source rule", "Sixteen streams"): the first K streams sent with a hub feed are the hub's, the others the laptop's when its input is on; with the input off the hub sends every stream it has a feed for (1..8) and streams 9..16 are not announced |
| **Lost** (the card went during a film) | each stream from the card: one with a hub feed (1..8) goes back to the **hub's own encoder** (within K, and also beyond K while no laptop is there); one without (9..16) to the **laptop if present**, else **its announcement ends** (three SAP deletions, as a pause: smartphones drop it from their list; `encoder_ended`). Every other stream keeps its source |
| **Back** (the card adopted again during a film) | **idle roles only**: a stream sent that the card has a feed for and that is not on air (ended, or quiet: a laptop stream without packets) comes from the card at once (an ended stream is announced again, version + 1, the same SSRC); streams on air (the hub's, the laptop's with packets) stay where they are until the next plan |

- **When the card counts as gone** (a loss): hub_enc says the link is down (`net_mcast_enc_set_link` up false: absent
  after enc_link's 100 ms, or not started), hub_enc unregisters, or no usable frame of any stream from the card for
  `NET_MCAST_ENC_TIMEOUT_MS` (300 ms) while it should send some. **Only streams that sound count** (fix of
  2026-10-25, bench step B): a card stream sounds while the card is asked to encode it (the block's `active` mask) and
  audio_hub runs a USB stream; the card sends nothing while nothing plays, so then **hub_enc's link alone judges it**
  (up, boot_id). The 300 ms count from the later of the last usable frame and the moment the card's streams began to
  sound (the grace: 15 frames); a stream that begins to sound gets its 300 ms afresh before its health says missing,
  and a stream that falls silent never goes missing. The hub's encoders take streams 1..8 at the next 20 ms
  frame: **a gap of about 0.1-0.4 s** on those smartphones (a short gap is accepted), then sound at the hub's own
  quality step.
- **When it counts as there** (adoption): hub_enc says up. While **nothing plays** (no film title from the player and
  no USB stream from the laptop) that is a plan: every stream at once. Otherwise a film may be playing: BACK at once,
  every stream at the next plan. A card that restarts (a new `boot_id`) and keeps sending within 300 ms keeps its
  streams. A card lost by the timeout while it still says up is adopted again after it reports down, with a new
  `boot_id`, or, **while nothing plays, every 2 s** (`MCAST_ENC_RETRY_MS`; a plan: every stream), never during a film,
  so a card that says up and sends nothing does not come and go in a film.
- **Quality:** the card's streams count as **laptop streams** in `np_quality_plan()` (the same 128 kbit/s auto step and
  the same airtime per packet), but net_mcast counts and names them apart (2026-10-25: the plan line "0 by the hub, 0
  by the laptop, 16 by the encoder card: ... encoder card 64 kbit/s", the stats line `card 16 x 64 kbit/s`,
  `plan_card_streams`; `laptop_kbps` stays 0 without laptop streams). Every plan counts them: the start, a new
  profile, the card adopted (also while nothing plays: before 2026-10-25 that plan was skipped, the guard kept the
  hub's own start plan and the card ran at its default 128 kbit/s), lost or back, and a new multicast rate ("The
  access points' multicast rate": at 24 Mbit/s sixteen card streams stay at 128 kbit/s, 20.6 %).
  `encoder_kbps` = the class's bitrate after the airtime guard; `[multicast] quality` 64 /
  96 forces the card too. Complexity `NET_MCAST_ENC_COMPLEXITY` 1. With the default 30 % airtime limit, **16 streams
  end at 64 kbit/s single send, still over the limit** (35.4 %; vectors `encoder.quality`): the airtime, not the
  card's CPU, limits 16 streams; up to 9 streams stay at 128 kbit/s single send. After a loss the hub's own streams
  get the table's step for what it encodes now (8 streams: 64 kbit/s), from the next frame, without a click.
- **Encode only what sounds** (ADR-0028: sharing, sleeping, the governor) applies to the hub's own encoders only. The
  card encodes every stream it sends (it has the capacity).
- **The laptop** sends only what `STATUS.want` names: with the card adopted that is only the streams the card has no
  feed for (none with the wide tap). On the laptop wire a card stream reads `hub` (`NP_LAPTOP_SRC_ENCODER` is status
  only; `np_laptop_build` writes 1 for it): the laptop protocol keeps its values 0..3 and its 68 bytes.

### The API (`net_mcast.h`, `NET_MCAST_ENCODER`)

| Call | By | When |
|---|---|---|
| `net_mcast_enc_register(src)` | hub_enc, once | at start-up, **before `net_mcast_start()`** (hub_app's order); `src->block` (required), `lookahead` (0 = the hub's), `budget_us` (0 = 45 ms), `name` |
| `net_mcast_enc_set_link(l)` | hub_enc | on every change of up / boot_id / state, and about once a second: `up`, `boot_id`, `state`, `channels`, `load_permille`, `dropped` |
| `net_mcast_enc_frames(f, n)` | hub_enc's link task | with every reply's records: `stream` 1..16, `flags` (`NET_MCAST_ENC_FLAG_RESTART`), `len`, `pos`, `data` (copied) |
| `net_mcast_enc_unregister()` | hub_enc | it stops for good: a loss; the block callback is not called after it returns |
| block callback | net_mcast's tap (audio task) | every 5 ms block once registered: copy and return, never block or log |

Return values in `net_mcast.h`. A net_mcast without the implementation (the contract branch alone) refuses the
registration with `ESP_ERR_NOT_SUPPORTED`, so hub_enc can land before or after it. Memory once registered: about 170 KB
of PSRAM (the inbox of 64 frames and 16 frames held per stream) and the stream ring at 256 KB instead of 128 (it holds
the budget too).

### Status (`net_mcast_stats_t` additions at the end; all 0 until hub_enc registers)

`encoder_registered`, `encoder_up`, `encoder_adopted`, `encoder_state`, `encoder_boot_id`, `encoder_load_permille`,
`encoder_channels`, `encoder_complexity`, `encoder_kbps`, `encoder_all` (bit i: stream i+1 from the card),
`encoder_ended`, `encoder_budget_us`, `encoder_blocks`, `encoder_packets[16]`, `encoder_late[16]`,
`encoder_dropped[16]`, `encoder_lead_min_us`, `encoder_adoptions`, `encoder_losses`, `encoder_last_change_ms`.
Each stream's `source_all[i]` / `stream_source[i]` is **4 `encoder`** (`NP_LAPTOP_SRC_ENCODER`, `np_laptop_source_name`
"encoder") while it comes from the card, with its health in `health_all[i]` (`ok`, `waiting`, `late`, `missing`,
`unmapped`, `overload` with the meanings above). `send_offset_nominal_us` is O with B. In the control API: the stream
source `encoder` (hub_api_stream_source_t 4; today `hub_api_stream_source_name(4)` gives "?") and the card's
fields in the status.

Log: at registration `encoder card: <name> registered, budget 45 ms, send offset 77 ms, 16 channels (wide tap)`; on every
adoption or loss `phone stream sources (encoder lost): s1 hub ... s9 ended ...`; with the stats `encoder: adopted, running,
load 820 permille | 16 streams 64 kbit/s c1 | sent/late/dropped s1 500/0/0 ... | lead min 12.3 ms | losses 0`.

### The hub's side (p4-mcast/encoder-source, 2026-10-25)

- **Code:** `net_mcast.c` (the block feed in the tap, the inbox, the sender's part: `enc_poll`, `enc_moment`,
  `held_send` shared with the laptop's frames), `src/mcast_encsrc.c` (pure: the card's state, each stream's source,
  health and counters, a frame's checks, the tap-time history; host tests `test/test_mcast_encsrc.c`), and the rule
  `np_encsrc_rule` (net_proto, `test_encsrc.c`, vectors key `encoder`).
- **No Kconfig switch:** every build compiles it and nothing of it runs until hub_enc registers (no
  wide tap, no hold, no inbox, every `encoder_*` field 0).
- **The tap:** registered, net_mcast takes audio_hub's **wide stream tap** (`tap32`): channels 0..7 rounded to 16 bits
  for the ring exactly as audio_hub rounds the stream tap (round half up, the top clamped: `hub_feed.c`), the whole
  block for hub_enc; without a free wide-tap slot the 8-wide stream tap as before (the card then gets streams 1..8,
  widened `s16 << 16`). The tap writes each block's tap time (a 64-block history, 320 ms) before the block itself.
- **The hold:** the sender reads a frame from the ring only when its last block's tap time is B old (an `esp_timer`
  wakes it then), so the hub's own frames leave B later and keep the one send offset; the late threshold is 100 ms + B
  and the ring 256 KB (340 ms) while registered.
- **RTP:** every stream's timestamp comes from the tap index of the frame's first sample in every build now (the same
  values as before, also for the hub's own frames). A card frame after a gap of up to 50 frames, and the hub's first
  frame after card frames, move the sequence number on by the frames nobody sent, so smartphones count them as lost (the
  laptop's frames keep their numbering as before).
- **Ended streams:** a pause of their own (`enc_ended`: not the profile's pause, not the governor's shed):
  `net_mcast_apply_profile` keeps them in the plan, and the next plan or the card's return sends them again (SDP version
  + 1, announced at once). A stream 9..16 enabled on air while nobody can send it is set up, never announced, and
  ended.
- **Laptop builds** (`HUB_MCAST_LAPTOP`): the laptop's plan never includes the card's streams (`STATUS.want` names only
  what the card has no feed for); after a loss without the laptop K is lifted until the next plan (the hub takes every
  stream it has a feed for).
- **Log** (examples): `encoder card: encoder P4 (SPI) registered, budget 45 ms, send offset 77.0 ms, 16 streams with
  sound (wide tap); waits for its link`; `encoder card: up (boot 3a7c, 16 channels, load 820 permille)`; `smartphone stream
  sources (encoder link down): s1 hub ... s8 hub s9 ended ... s16 ended` (a warning); with the stats every period
  `encoder: adopted, running, load 820 permille | 16 streams 64 kbit/s c1 | s1 encoder ... | frames sent/late/dropped
  s1 500/0/0 ... | lead min 12.3 ms | inbox dropped 0 | adoptions 1 losses 0 restarts 0 retries 0 | asked 00ff
  sounding 00ff` (asked: the `active` mask handed to hub_enc; sounding: the streams the timeout counts);
  `encoder card: adopted again (still up, boot 3a7c, retry 1)`.
- **Tested on the PC:** the host suites (net_proto: `np_encsrc_rule` with the vectors; net_mcast: adoption, loss by
  the link and by the timeout without flapping, adoption in silence, the wake, a real loss, the retry while nothing
  plays, idle roles, health, frame checks, the history, the due time), the
  `sap_listen.py` twin, and a target syntax check of `net_mcast.c` (`-Wall -Wextra -Werror`) with the default
  configuration and with the laptop, sharing and captions on.

Bench steps once hub_enc registers (the encoder kit on the SPI link, the 16-language film, a smartphone or `sap_listen.py`):
1. Boot both kits: `encoder card: up`, then (nothing playing) every stream from the card: `encoder: adopted ... 16
   streams`, `lead min` positive (the budget's margin), no `late`.
2. Play a film: all 16 streams on the smartphones; `offset:` lines show the same O for every stream (77 ms with the
   defaults, P announced with it).
3. Mid-film, take the encoder kit's power or reset it: within about 0.4 s `phone stream sources (encoder link down)`,
   streams 1..8 from the hub at 64 kbit/s, 9..16 deleted from the smartphones' lists; no change of P.
4. Power it again mid-film: `encoder card adopted: idle roles`: 9..16 back from the card, 1..8 stay with the hub.
5. Between films (a profile from the player): every stream from the card again.

### Encoder-card streams: the tap's work (p4-mcast/card-tap, 2026-10-26)

Bench 2026-10-26 (bench-7d, show16 a7401ce5, the card carrying all 16 streams, T 500): audio_hub's "taps" part
took 2.1-2.5 ms of every 5 ms block, the wide tap (net_mcast's `tap32`) alone avg 0.80-0.96 ms, max 2.0-2.4 ms. What
the tap does per block with the card registered:

| Part (log name) | Work | With the card carrying every stream |
|---|---|---|
| `round` | channels 0..7 of the 32-bit block rounded to 16 bits for the ring (1920 samples) | **skipped** |
| `ring` | the block's tap time for the card, the 16-bit block copied into the ring (3840 bytes, PSRAM) | kept: the ring is the sender's clock (frame count, stamps, SAP, the hold) |
| `card` | hub_enc's block callback (it copies the whole 32-bit block, 15 KB, into its slot) | kept: hub_enc needs it |
| `rest` | the block's stamp, audio_hub's USB position, the sender's wake-up | kept |

- **Only what the hub's own encoders may read is rounded.** After every pass of its loop (after the card's sources)
  the sender computes the ring channels of every stream set up with a hub feed that the card does not carry (paused,
  shed and the laptop's included, as before; bench builds: every channel) and hands the mask to the tap
  (`s_tap_need`, an atomic). A channel that leaves the mask is zeroed once in the tap's 16-bit block and then not
  touched; with the card carrying every stream the tap rounds nothing. `src/mcast_tap.c` (pure, host-tested in
  `test/test_mcast_tap.c`): `mcast_tap_need`, `mcast_tap_round` (the rounding in 32-bit arithmetic, bit-identical to
  audio_hub's, checked on the edges and 200 000 random samples).
- **The fallback:** when the card is lost the sources give streams 1..8 back to the hub in `enc_poll`; the mask
  widens in the same pass and the very next block is rounded again. The frames already in the ring (about the card's
  budget, 60 ms with the defaults, plus part of a frame) carry digital silence for those channels: the hub's first
  frames after the takeover are silence (with sharing on, its pre-encoded silence frame), after the gap of the loss
  itself (about 0.3-0.4 s). Streams the hub encodes keep their sound bit for bit (the silence and bit-identical
  checks of "Encode only what sounds" see the same samples; host test).
- **The cost per part, every 10 s** (cycles of the audio task, 2000 blocks; only with hub_enc registered and the
  stats on): `tap 2000 blocks, us avg/max: round 0.0/0.0 ring 35.2/80.1 card 410.3/1650.0 rest 12.4/30.2 total
  458.9/1702.3 | ring channels rounded 0.0 of 8 (need 0x00) (wide tap)` (example values). `total` is the tap
  callback as audio_hub's watchdog times it, minus the call itself. Compare with audio_hub's `slowest tap wide` and
  the block's `taps` part. Without hub_enc the tap only reads the cycle counter (a few reads per block) and logs
  nothing.
- **Not changed:** the 8-wide tap (no rounding there: audio_hub rounds), hub_enc's block (still the whole 32-bit
  block), the ring, the stamps, the hold and everything the sender does with the frames.

### The hub's fallback load (contract addition, p4-mcast/fallback, 2026-10-26)

Bench-47 (2026-10-26 04:09, hub show16 9d3bb00a with the S31 TDM output, `kit_one_s31_16`, T 500, the card
carrying all 16 streams at 64 kbit/s, a 16-channel film playing): the encoder kit was reset mid-film. The hub took
streams 1..8 back as the Lost row says and encoded all 8 at once: its load went to 107-124 % of 20 ms, `ALARM
(status hub_overload)`, four task watchdogs (three on IDLE0 with the audio task running), the governor shed six
streams one by one. With the S31 TDM path on core 0 the hub carries only about two streams within the 70 % margin
(the bench's costs: 4.2 ms per encode at 128k-equivalent on core 1, 3.6 ms of the rest of the cycle). Since this
addition **the fallback starts only what the hub can carry**:

| After a loss during a film | What the hub does |
|---|---|
| **K** | of the streams it takes back, in stream order (the broadcasts' smartphone copies 1..4 first, then smartphone streams 5..16), only the first K stay with the hub, counting the streams it already sent; **the ones beyond K end** like 9..16 (three SAP deletions, `encoder_ended`). K = the laptop input's hub_encode_max (the profile's `[multicast] hub_encode_max`, else the build's `HUB_MCAST_HUB_ENCODE_MAX`, 4 by default); a build without the laptop input uses the profile's value (0 = no cap). This replaces, for the hub's own load, the Lost row's "and also beyond K while no laptop is there": `np_encsrc_rule` and its vectors are unchanged (they name the source), net_mcast then caps the hub's part |
| **Quality** | the lowest step at once (64 kbit/s), not the table's step for what it encodes (which for 1..4 streams is 128): the governor's first lever pulled before the first frame. The complexity stays the build's (`HUB_MCAST_COMPLEXITY`, 1 in the show builds): esp_opus_enc sets it only when an encoder opens, and reopening encoders during a film needs about 24 KB of internal RAM each (38 KB free on the bench) |
| **Staggered start** | **one stream starts at the next frame** (the lowest number: broadcast 1's smartphone copy; none when the hub already sends a stream); **the others wait**: not sent, off the air as a shed stream (SAP deletions, status sound `not sent`, source `hub`), and come back **one at a time, lowest number first, through the governor's return**: after the plan's hold (5 s) and then at least 5 s apart (the 3 s hold after each return runs inside those 5 s:
five 1-s load windows in a row that fit; corrected 2026-10-26, p4-mcast/hub-address), each only once the load predicted with it stays 5 points under the margin. The prediction for a waiting stream counts its encode **on core 1 alone** (`mcast_cost_alone_add_pct`: the measured load + the dearer of its own and core 1's per-encode cost at the current bitrate + one stream's sends), never a share on core 0, which the audio task fills on these builds (bench-47: the split prediction said "with it about 52 %", the stream then measured 73 %). A stream that never fits waits until the card comes back or the next plan |
| **The card comes back** (BACK, idle roles) | a waiting stream counts as **not on air** (`mcast_enc_rule_off_air`): the card takes it with the ended ones, at once, announced again (version + 1). The hub keeps the streams it sends until the next plan, as before (since p4-mcast/fallback2: except the ones this fallback took, which go back to the card at once, see "The hand-back" below) |
| **A plan** (between films) | the fallback ends: the plan's own rule, every shed stream sent again (`gov_unshed`) |
| **Without the governor** (`HUB_MCAST_SHARE_SLEEP` off) | every stream within K starts at once at the lowest step (no waiting without a return rule) |

On the bench-47 numbers: s1 at once at 64 kbit/s (about 35 % of 20 ms), s2 back after about 5 s (about 56 % predicted),
s3 and s4 waiting (70 % predicted, above 65 %), s5..s16 ended; no task watchdog, no `hub_overload`, no shed.

**The prediction's figures, for a simulator** (written down 2026-10-27 for our mcastsim; `mcast_governor.c`,
`mcast_cost.c`, `gov_back_predict` in net_mcast.c). net_mcast uses **no fixed base or per-stream figure**: everything
is measured on the hub while it runs.

- **The load window:** 50 cycles of 20 ms (1 s). `load %` = the window's average work / 20 ms, rounded to the nearest
  percent. A window is **short** when that average is above the margin (70 %) or 3 or more of its cycles took over
  20 ms.
- **A waiting fallback stream's prediction** (`mcast_cost_alone_add_pct`, core 1 alone): `P = ceil((load % x 200 us +
  enc + send1) x 100 / 20000 us)`, where `enc` = the dearer of that stream's own measured per-encode cost and core 1's,
  at the current bitrate (costs are kept at 128 kbit/s-equivalent and scaled by 0.83 at 64 kbit/s, 0.915 at 96, 1.0 at
  128; each second a cost rises at once to a higher measurement and falls 1/8 of the way to a lower one), and `send1` =
  one stream's measured sends (its multicast, double send and direct copies; before that is measured, the rest of the
  cycle divided by the streams sent). Other shed streams (the governor's own sheds, not the fallback's) use the split
  prediction instead (`mcast_cost_back_pct`: the stream's encode added to the core 1 / core 0 split).
- **The return:** a window **fits** when it is not short and `P + 5 <= 70` (`MCAST_GOV_BACK_GAP`; **65 % inclusive**).
  A stream comes back after **5 fitting windows in a row** (`MCAST_GOV_BACK_S`) **with no hold running**; a short or
  unfitting window starts the count again. The **3 s hold** after each return (`MCAST_GOV_HOLD_WAKE_S`) runs **inside**
  the next 5 windows (the fit count goes on during a hold; a hold only blocks the return itself and the levers), so
  returns come **5 s apart**, not 8. After a plan the 5 s plan hold and the first 5 fitting windows also overlap. A
  stream shed again within 60 s of its return doubles the 5 (10, 20 ... at most 300 s) until the next plan. While
  nothing is measured yet (no encode since the start), the old rule: `load % + 15 <= 70` for 5 windows.
- **The shed:** only after the quality step and the laptop hand-off are used up (the fallback starts at the lowest
  step already), and only after **3 windows in a row above the margin** that are not held (`MCAST_GOV_SHED_RUN`);
  a hold ends after 8 such windows in a row (`MCAST_GOV_HOLD_CAP_S`).
- **mcastsim's model** (14 % base + 21 % per hub-encoded stream, from bench-47's 35 % with one stream and 56 %
  predicted with two) is a fair fixed-cost stand-in for `load + enc + send1` on those numbers; to follow the hub
  exactly it should round P up, take `<= 65` as fitting, restart the count on a short window, let the 3 s hold run
  inside the 5 windows and double the wait after a re-shed within 60 s.

**Log** (warning): `fallback (encoder link down): the hub sends s1 now, s2 s3 s4 wait (back one at a time while the
load allows, or with the card), s5 s6 s7 s8 ended (beyond K 4); the lowest quality step from the next frame`; then
the governor's own `governor: stream 2 "..." sent again: load 35 %, with it about 56 %, ...` followed by `fallback:
stream 2 sent by the hub again, 2 still waiting`. When the plan's step was above 64: `fallback: hub streams 64 kbit/s
from the next frame (the lowest step)`, and the stats line's `q 64 kbit/s cpu`.

**The re-adoption deadlock (bench-47, fixed with this addition).** The card came back 04:09:46 during the film (BACK,
idle roles: streams 9..16) and was asked to encode them (`asked ff00 sounding ff00`); it did (its log: 232 frames, 29
per stream), hub_enc handed them over, but the hub's sender, overloaded by its fallback, never left its frame loop for
about 1.3 s: 160 card frames were dropped in its 64-frame inbox (`inbox dropped 160`) and the 72 it took were older
than the 320 ms tap history (unmapped, `dropped 9` per stream), so the 300 ms timeout called the card gone (`no frames
from the encoder card`) and asked it for nothing (`active=0000` in hub_enc's line from then on); a card lost by the
timeout during a film is retried only while nothing plays, hence its re-adoption at 04:12:35 when the film stopped.
hub_enc and the card did their part. Now:
- the sender takes the card's link reports, frames and sources **after every frame of its loop** too (`enc_poll`
  between frames), so its own encodes never leave the card's frames in the inbox past their time;
- **the hub's own stalls do not count against the card** (`mcast_enc_look`, `mcast_enc_excuse`): a pass of the sender
  more than `MCAST_ENC_LOOK_GAP_MS` (120 ms) after the last one, or frames dropped because the hub's inbox was full,
  start the 300 ms anew from that moment; a card that really sends nothing is still lost 300 ms later;
- the mask asked of the card is `mcast_enc_asked(card, on air, has a channel)` (unchanged in effect, now host-tested
  with the BACK after a fallback: `fffe` when the hub keeps s1).

**Bench check** (a fallback test as bench-47: the encoder kit reset mid-film, then back): within about 0.4 s the
warning `phone stream sources (encoder link down)` and the `fallback (...)` line above; `quality (...)` at 64 kbit/s;
`load:` at most about 60 % with no `task_wdt`, no `hub_overload`, no `governor: ... not sent`; the waiting streams
back one at a time while the load allows; when the card is back mid-film `encoder card adopted: idle roles` with every
ended and waiting stream from the card, `asked` naming them, its frames counted (`frames sent/late/dropped` growing,
`inbox dropped` not growing) and **no** `no frames from the encoder card`. Tested on the PC only (host tests
`test_fallback_plan`, `test_fallback_then_back_asks_the_card`, `test_hub_stall_is_no_card_loss`,
`test_fallback_return_on_core1_alone`; a target syntax check of `net_mcast.c`).

### The hand-back and the adoption's grace (contract addition, p4-mcast/fallback2, 2026-10-26)

Bench-b2 (2026-10-26 04:59-05:21, hub AFTER4 show16 08322e4a = the fallback above, `kit_one_s31_16`,
hub_encode_max 8, T 500, the card carrying all 16 streams;): the fallback itself
passed (s1 at once, s2..s8 waiting, no task watchdog, load 34-36 %, the card back after 2.0 s with every ended and
waiting stream). Two failures remained.

**(A) The hub kept s1 for the rest of the film.** Its encode (about 7.2 ms per frame on core 1) slowed the audio task
on core 0: hub_audio 72 -> 81-84 %, `audio block took` about 30 times a second (was 30 a minute), the largest part
`input` 1.8-2.5 ms, and `audio task behind real time` (the outputs play silence) 18 times in 10 minutes. So the
"idle roles only" rule gets one exception. **When the card comes back during a film (BACK), the streams this fallback
took back from it and the hub still sends go back to the card at once:**

| Step | What happens |
|---|---|
| **Asked** | at the BACK, after the rule (which still gives the card only the idle roles), each stream the fallback took (its `start` and `wait`, `mcast_enc_fallback_taken`) that the hub still sends with its own encode and that the card has a channel for is **asked of the card** (`handing`, added to the mask `asked`) while the hub goes on sending it. Log: `hand-back: s1 asked of the encoder card again; the hub sends it until the card's first frame on time (same SSRC, sequence and timestamps go on)` |
| **Switch** | the stream becomes the card's with the card's **first frame of it that is placed and on time** (`MCAST_LAPTOP_QUEUE_IT`, its position after the hub's last frame; an earlier or late one is ignored): source `encoder` from that frame, the hub's encode of it stops at once (`mcast_enc_handback_frame`). The RTP stream is the same object either way: **same SSRC, the sequence goes on by one, the timestamp is the frame's tap position plus the stream's fixed offset**, so the timestamp jumps over any frame nobody sent. The hub reads its ring the card's budget (60 ms) after the tap and the card's frames come about 25-40 ms after their last sample, so **at most one or two frames** are not sent (smartphones conceal them); no SAP change, no version bump, no gap in the announcement. Log: `hand-back: s1 sent by the encoder card again (a gap of 1 frame at most), the hub encodes 0 streams, 0 still asked`; then `quality (hand-back to the encoder card): 0 by the hub, ...` |
| **No frame** | a stream asked that gets no usable frame within `MCAST_ENC_HANDBACK_MS` (1 s) stays the hub's and is asked no more (`hand-back: no frame of s1 from the encoder card within 1000 ms: the hub keeps sending it (asked again when the card comes back)`; counted in `handback_fails`) |
| **Lost again** | a loss during a hand-back ends it (the hub was sending the stream all along); the stream stays the fallback's, so the next return asks again. The next fallback counts the hub's streams as before: after a completed hand-back the hub sends nothing, so s1 starts at once again |
| **Plan** | ends the fallback: nothing left to hand back |
| **Everything else** | the "idle roles only" rule stays: a stream the hub or the laptop sent before the loss, or that the fallback did not take, stays where it is until the next plan |

The stats line's encoder part ends with `| hand-backs <n> failed <n> handing <mask>`.

**(B) A second reset in the same film lost the card for good.** Link down at 1215020 ms, the card back up and adopted
(idle roles) at 1216617, then `fallback (no frames from the encoder card)` logged at 1216707; from then on `encoder:
up, not adopted (no frames)`, `active=0000`, s9..s16 off and s3..s8 shed until the film stopped (re-adopted at
05:12:07). The 82 ms between the two lines are their UART time (the sender formats its lines into a ring and
`mcast_log` writes them at 115200 baud): both happened in **one pass** of the sender. `enc_poll` read the clock
(`now_ms`), the link report adopted the card, and the BACK moment read the clock **again** and stamped the card's
timeout (`last_ok_ms`) with it; when the two reads fell on either side of a millisecond, the same pass's
`mcast_enc_tick(now_ms)` computed `now_ms - last_ok_ms` = -1 ms as an unsigned number, about 49 days, over the 300 ms
timeout: a false loss at the moment of adoption. The first reset at 05:01:56 did not cross a millisecond. A card
lost by the timeout during a film is retried only while nothing plays, hence the rest of the film without it. Now:
- every time in `mcast_encsrc.c` is compared through one helper: a reference **later than the clock asked counts
  as now** (elapsed 0), never as a wrap; `enc_poll` reads the clock again after the moments before it takes the
  frames and runs the tick;
- **every adoption (the link's or a retry's) restarts the timeout** of the card and of each of its streams
  (`adopted_ms`, a lower bound of every reference; a stream that becomes the card's, or one that begins to sound,
  already started its own), so a newly adopted card gets its full 300 ms for its first frames;
- a card that really sends nothing is still lost 300 ms after its adoption (or its last usable frame).

**Bench check** (bench-b2 again: two resets of the encoder kit in one film, 5 minutes apart): at each reset the
`fallback (encoder link down)` line (`the hub sends s1 now, s2 .. s8 wait`), at each return `encoder card adopted:
idle roles`, `hand-back: s1 asked ...` and, within about 0.1 s, `hand-back: s1 sent by the encoder card again (a gap
of 1 frame at most), the hub encodes 0 streams`; **no** `no frames from the encoder card` after either return; the
encoder line `adopted`, `16 streams`, `asked ffff`, `hand-backs 1` then `2`, `failed 0`, `losses` 1 then 2; after each
hand-back hub_audio back near 72 %, `audio block took` back to about 30 a minute and no `audio task behind real time`.
Tested on the PC only (host tests `test_handback_mid_film`, `test_adoption_restarts_the_timers` (it fails with the old
subtraction), `test_two_resets_in_one_film`, `test_handback_without_frames_fails`; a target syntax check of
`net_mcast.c` and `mcast_encsrc.c` with the bench build's flags).

## Stereo streams (contract addition, 2026-10-28, ADR-0036)

ADR-0036 (proposed; phase S1, the contracts): a version whose film track is stereo
may go to the smartphones as **one Opus stereo stream** when there is room, chosen per film **between films** (the U16 rule),
never during a film. This section is the multicast contract's part: what a smartphone reads, the laptop's stereo frame, the
stereo silence frame, how the plan and the load governor count a stereo stream, the encoder card's stereo streams and
the listener REPORT's version 2. The control API's part (the film plan's `stereo`, status `channels`) is p4-ctl's
contract, the profile's `stereo = 1` the profile's, the router's pair and rule 3 the router's.

**Additions only, defaults = today's mono.** Every new field is 0 / false for mono, and every existing caller writes
and reads the same bytes (vectors: every older entry unchanged; the new ones under the key `stereo`). **Nothing changes
in what the show image sends** until the stereo round S2: net_mcast passes `channels` 0 to `np_sdp_build` (every SDP
says `sprop-stereo=0`), answers a `HELLO` with codec 2 with `bad_codec`, drops an encoder-card frame that is not a mono
frame (`encoder_dropped`, as before), never sets the block's `stereo` bits and counts 0 stereo streams in the plan.
(S2's code, 2026-10-30: "Stereo streams: the hub's side" below, behind Kconfig `HUB_MCAST_STEREO`, off in the show
image until M1 and M5 pass.)

**Mono stays everywhere** (ADR-0036 point 3): a stereo version reaching a mono destination is **(L + R) at -6 dB**. On
this wire that is the hub's own fallback encoder (point 4), the listener's Mono switch and an older receiver's mono
decoder (below).

### The SDP: `sprop-stereo=1`

A stereo stream's SDP differs from its mono SDP **in one byte**: the format line says `sprop-stereo=1`. The `rtpmap`
stays `opus/48000/2` for both (RFC 7587: the Opus rtpmap always names 2 channels; `sprop-stereo` says what the
sender sends; every receiver must be able to decode stereo).

```
m=audio 5006 RTP/AVP 96
a=rtpmap:96 opus/48000/2
a=fmtp:96 sprop-stereo=1; cbr=1
a=ptime:20
```

- **Sender:** `np_sdp_params_t.channels` (**at the end**): 0 or 1 = mono (today's bytes), 2 = stereo, above 2
  `NP_ERR_INVALID`. The SDP's length does not change, so every SAP size of this page still holds.
- **Receiver:** `np_sdp_desc_t.sprop_stereo` (**at the end**): true for `a=fmtp:<pt> ... sprop-stereo=1` in the audio
  section, for the audio format's payload type; false when absent (RFC 7587's default), `sprop-stereo=0`, another
  value, another format's or a session-level `a=fmtp`. Parameters are split at `;` with spaces or tabs around them
  allowed (`cbr=1;sprop-stereo=1` reads the same); the last valid value of the format's `a=fmtp` lines counts;
  `stereo=1` is a receiver's wish (RFC 7587), not the sender's, and is not read. `desc.channels` stays the
  rtpmap's 2 for both.
- **A hint only:** each packet's Opus TOC byte says mono or stereo (the s bit, RFC 6716 3.1;
  `np_opus_channels()`). A stereo stream may carry mono packets (the hub's fallback, below); a mono stream never
  carries stereo packets.
- **When it changes:** only with a new plan between films (`net_mcast_apply_profile`), as any setting: the same `o=`
  session id, version + 1, announced at once (live renames). A listener that treats an SDP whose only change is
  `sprop-stereo` as the same session plays on without a rejoin (ADR-0036 point 4; advice to the listener: open the
  2-channel decoder from the start, then nothing has to change).

**What a receiver that knows only mono does** (an older listener app, a mono decoder):

- It reads the SDP as before (`sprop-stereo` is a format parameter it does not need) and joins the stream.
- Its Opus decoder, created with one channel, decodes a stereo packet into **the mono mix (L + R) / 2**, i.e. rule 3's
  -6 dB mix: libopus does this itself (CELT's stereo-to-mono downmix in `celt_decoder.c`; a SILK or hybrid packet gives
  its mid channel), and RFC 7587 asks every receiver to be able to decode stereo. So an older app plays a stereo stream
  **at once, in mono, at the level of the Mono switch**, with nothing to change. To be measured with `lsn_cli` in M4
  (ADR-0036: the Mono level within 0.3 dB of the source).
- VLC and other RTP players play it in stereo (they read `sprop-stereo` or just decode the packets).

### The laptop's stereo frame: codec 2

`NP_LAPTOP_CODEC_OPUS_STEREO` **2** (byte 6 of `AUDIO` and of `HELLO` / `BYE`):

| Message | codec 1 (today) | codec 2 (added) |
|---|---|---|
| `AUDIO` | one 20 ms Opus frame, **mono** (TOC code 0, s bit 0) | one 20 ms Opus frame, **stereo** (TOC code 0, **s bit 1**): `np_opus_frame_samples_ch(payload, len, 2) == 960`; a mono payload with codec 2, or a stereo one with codec 1, is malformed |
| `HELLO` | the laptop sends mono frames only | the laptop sends its **stereo streams in stereo** (codec-2 `AUDIO`), the others mono (codec 1) |

- **The handshake:** a hub that takes stereo frames answers a codec-2 `HELLO` with `STATUS` `ok`; any other hub
  (every hub up to S2, and every older one) answers `bad_codec`. A laptop that gets `bad_codec` for codec 2 sends its
  `HELLO` with codec 1 and **every stream mono** (its own mix by rule 3). The `STATUS` keeps its 68 bytes (no room for a
  stereo mask: the laptop knows which streams are stereo from the film plan it gives, p4-ctl's contract).
- **The hub (from S2):** takes codec-2 frames only for a stream it announces stereo; a codec-2 frame for a mono stream
  is dropped and counted as a bad laptop frame; a codec-1 frame for a stereo stream is sent (its packets say mono).
  The frame's length limit (512 bytes), lookahead, positions, the send time and P are as for mono frames.
- `np_laptop_parse()` reads the frame by its codec (every other codec value is read with the mono rule, as before);
  `np_laptop_build()` writes what it is given. Vectors `stereo.laptop`.

### The stereo silence frame (ADR-0028)

A sleeping stereo stream sends **the pre-encoded stereo silence frame** of its bitrate: the hub's own stereo encoder
settings fed digital zero on both channels, made once when a plan first has a stereo stream the hub encodes, like the
mono ones ("Sleeping: digital silence is not encoded").

| | mono (today) | stereo (added) |
|---|---|---|
| TOC | `0xf8` (`NP_OPUS_TOC_SILENCE_MONO`: CELT full band 20 ms, config 31, code 0) | `0xfc` (`NP_OPUS_TOC_SILENCE_STEREO`: the same with the s bit) |
| size (CBR) | 160 / 240 / 320 bytes at 64 / 96 / 128 kbit/s | the same (`np_opus_cbr_bytes`) |
| asleep when | every sample within ±1 for 2 s | **both** channels within ±1 for 2 s |

- `np_opus_silence_ok(pkt, len, kbps, channels)` checks the shape (size and TOC); the other bytes are the sender's own
  encoder's output, as for mono (measured for mono: the same bytes from a fresh encoder and one that coded music; the
  stereo bytes are measured in S2 the same way, `run_budget.ps1 -Share`).
- A stereo stream the hub encodes **as mono** (its fallback) sends the mono silence frame. A stream shares an encoder
  only with a stream of the same channels: a stereo stream follows a stereo leader whose two channels are bit-identical
  to its own, never a mono one (and the reverse).
- Waking, bitrate changes and the follower rules are those of mono.

### The plan and the load governor: what a stereo stream costs

- **Airtime: nothing extra.** A CBR packet has the same size mono or stereo, so the airtime guard
  (`np_quality_plan`, "The airtime guard") counts a stereo stream as one stream at its bitrate; the estimate does not
  change (vectors `stereo.plans`: the airtime of 4 streams at 96 kbit/s with or without 2 stereo).
- **The hub's encoder: K mono encodes.** One stereo encode counts as **K** mono encodes, K = `stereo_cost_x10` / 10:
  default **2.0** (`NP_STEREO_COST_X10_DEFAULT` 20, the ADR's upper estimate of 1.5-2) until M1 measures it; allowed
  1.0..4.0 (10..40). `np_encode_units_x10(mono, stereo, cost)` = mono x 10 + stereo x cost.
- **The table's step** of the hub's streams is taken for the encode units rounded up to whole encodes:
  `np_quality_auto_kbps((hub_units_x10 + 9) / 10)`. `np_quality_in_t` gets `hub_stereo` (of `hub_streams`, the stereo
  ones) and `stereo_cost_x10` **at the end**; `np_quality_t` gets `hub_units_x10` and `stereo_cost_x10` (the cost used)
  **at the end**. Example: 4 hub streams of which 2 stereo at K 2.0 = 6 encodes = 96 kbit/s (4 mono = 128). With
  `hub_stereo` 0 every plan is exactly what it was (host test `test_quality_plan_counts_stereo`). `NP_ERR_INVALID` for
  more stereo than hub streams or a cost outside 10..40.
- **The laptop's and the encoder card's streams** cost the hub nothing (as today): their stereo is not counted.
- **The load governor** ("The load governor", "Sixteen channels: what an encode costs") counts a stereo stream the same
  way: its predicted cost before it is measured is K x a mono encode at its bitrate; once it runs, its own measured cost
  (the governor measures each encoder) replaces the prediction. The levers are unchanged: a stereo stream may be
  shed like any other (it frees K encodes), never a broadcast with a listener. A step down is still one step for every
  hub stream; the governor never turns a stereo stream into mono during a film.
- **The hub's fallback** (the card lost, ADR-0035 answer 5) encodes a stereo stream **as mono** by rule 3 (from the
  router's mono mix of the pair): its SDP stays `sprop-stereo=1`, its packets say mono, it counts as **one** mono encode.
  So the fallback load stays as measured (ADR-0036 point 4).
- **Counted, not used until S2:** net_mcast passes `hub_stereo` 0 today.

### The encoder card's stereo streams

The card encodes stereo streams; who sends what (`np_encsrc_rule`) does not change with stereo, only whether the packets
are stereo:

- `np_encsrc_in_t` gets **at the end**: `stereo` (bit i: stream i+1 is stereo in the plan), `enc_stereo` (bit i: the card
  encodes stream i+1 in stereo: it gets both channels of the pair) and `laptop_stereo` (the laptop sends codec 2).
- `np_encsrc_t` gets **at the end**: `stereo_sent` (bit i: a stereo stream whose packets are stereo: from the card with
  `enc_stereo`, or from the laptop with `laptop_stereo`) and `as_mono` (bit i: a stereo stream sent mono: by the hub's
  own encoder, the fallback, or a card / laptop without stereo). The sources are exactly those without stereo (host test
  `test_stereo_streams`, vectors `stereo.encoder`).
- **The block** (`net_mcast_enc_block_t`, net_mcast.h) gets **at the end** `stereo` (bit s-1: encode stream s with 2
  channels) and `chan_r[16]` (its right channel; `chan[s-1]` is its left). 0 = every stream mono: always 0 until S2.
- **The frames** (`net_mcast_enc_frame_t`): a stream whose block `stereo` bit is set sends one 20 ms **stereo** frame
  (TOC s bit 1), the same size limit; until S2 net_mcast drops a stereo frame (`encoder_dropped`).
- **The link** (enc_link, contract p4-enc-link, p4-enc's): the session or the block must carry which link channels are
  stereo and their right channel, the records stereo frames, and the card's load with them (p4-enc.md).
- **Status** (`net_mcast_stats_t`, **at the end**): `stereo_all` (bit i: stream i+1 announced stereo) and `stereo_sent`
  (bit i: its packets are stereo now). A stream's channels for the control API: 2 with its `stereo_sent` bit, else 1
  when it is sent (p4-ctl's status `channels`). Both 0 until S2.

### The REPORT, version 2: channels and the Wi-Fi band

Two bytes **after the 64** ("Reports from the smartphones": "a later report version adds fields at the end"), and one flag:

| Byte | Field | Value |
|---|---|---|
| 16 | report_version | **2** (`NP_DIRECT_REPORT_VERSION_2`) |
| 21 | flags | bit 4 (`NP_DIRECT_REPORT_F_MONO`, any version): the app's **Mono switch** is on (it plays L + R at -6 dB on both sides) |
| 64 | channels | what the packets it decodes now carry, by their TOC: 1 mono, 2 stereo; 0 = not known yet |
| 65 | wifi_band | the band of the smartphone's Wi-Fi connection: 0 `unknown` (not on Wi-Fi, or the smartphone cannot tell), 1 `2.4ghz`, 2 `5ghz`, 3 `6ghz` (`np_wifi_band_t`, `np_wifi_band_name`) |

A version-2 REPORT is **66 bytes** (`NP_DIRECT_REPORT_LEN_V2`).

- **Builder** (`np_direct_report_build`): `report_version` 0 or 1 writes version 1, 64 bytes, as before (the new fields
  not sent); 2 writes the 66 bytes (`NP_ERR_INVALID` for channels above 2 or a band above 3); above 2
  `NP_ERR_INVALID`.
- **Reader** (`np_direct_report_parse`): `channels` and `wifi_band` (**at the end** of `np_direct_report_t`) are read
  when `report_version` is 2 or more and the REPORT has at least 66 bytes, as they are (unknown values stay); otherwise
  0. Bytes after the 66 are ignored.
- **The band from the smartphone:** Android's `WifiInfo.getFrequency()` in MHz through `np_wifi_band_of_mhz()`: 2401..2495
  2.4 GHz, 4900..5900 5 GHz, 5925..7125 6 GHz, anything else unknown (vectors `stereo.wifi_band_of_mhz`). Only the band
  is sent: not the frequency, the channel, the network's name, the access point or the signal.
- **Privacy** (ADR-0034 point 2): the band is the one Wi-Fi fact a REPORT carries. Every smartphone on the same access point's
  radio has it, it identifies no one, and staff need it to tell who is on 2.4 GHz (the Teclast lost 25 % there on
  2026-10-27). The frequency is not sent because a channel can tell which access point, i.e. where in the hall.
- **Old and new:** a hub that reads 64 bytes (today's `direct_poll` buffer) or an older hub reads a version-2 REPORT
  as version 1 (the two bytes not read; vectors `stereo.report_parse`). An older app sends version 1: the hub shows its
  band and channels as unknown. **The hub's side** (reading 66 bytes, each smartphone's channels, Mono switch and band in
  `/api/v1/listeners`, totals per band) follows in the stereo round, after p4-ctl's API addition.

### Old and new apps and hubs

| Receiver / sender | Hub | What happens |
|---|---|---|
| older listener app, VLC, any mono receiver | stereo stream | plays it; a mono decoder gives (L + R) / 2 (rule 3) |
| new listener (2-channel decoder) | a stream that changes mono ↔ stereo between films | plays on (only `sprop-stereo` changed: the same session, no rejoin); a stereo packet plays in stereo, a mono one on both sides |
| new listener, Mono switch on | stereo stream | L + R at -6 dB on both sides; the REPORT says flag bit 4 |
| laptop with codec 2 | hub up to S2, or older | `bad_codec`: the laptop sends codec 1, every stream mono |
| app sending REPORT version 2 | hub up to S2, or older | read as version 1 (channels and band unknown in the staff view) |
| encoder card sending stereo frames | hub up to S2 | dropped (`encoder_dropped`): the card must not send them until the block asks (`stereo` bits) |

### Stereo streams: the hub's side (p4-mcast/stereo-s2, 2026-10-30, ADR-0036 S2)

net_mcast's code for the contract above, **behind Kconfig `HUB_MCAST_STEREO` (off)**: the bench variant
`fw-p4-hub/sdkconfig.variant.mcasts2` (a short name: with `mcaststereo` the show line's build folder name passed
Windows' path limit, CMake's 250-character object paths, and the build failed) turns it on for M1 and M5; it joins the show line only after they pass.
**Off, or on with a profile without `stereo = 1`, the hub sends today's packets, SDPs and load byte
for byte** (host tests `test_mono_profiles_give_the_sdps_of_before`, `test_block_layout_falls_back_to_mono`; the
card's block is the wide stream tap's own block, the same pointer, 16 channels, `stereo` 0).

**Contract additions (at the ends, `NET_MCAST_STEREO`):**

| Where | Field | Meaning |
|---|---|---|
| `net_mcast_enc_link_t` | `stereo_max` | the stereo streams the card encodes in stereo: an encoder without a room, its reply `stereo_max`; an encoder that announces a room, the cap for the frame's streams (see "The encoder's room" below); 0 = none now |
| | `stereo_cost_x10` | the encoder's K x 10; 0 or outside 10..40 = not known |
| | `enc_stereo` | bit s-1: hub_enc set stream s's stereo bit in the current frame (placed, within `stereo_max`; p4-enc's request of 2026-10-30): of the streams net_mcast asks in stereo, only these count as sent stereo |
| `net_mcast_stats_t` | `stereo_build` | this build has `HUB_MCAST_STEREO` |
| | `channels_all[16]` | each stream's channels now (index stream - 1): 0 not sent, 1 mono, 2 stereo (its `stereo_sent` bit). For p4-ctl's status `channels` |
| | `stereo_cap` | stereo smartphone streams the firmware can carry now, **with the streams of the current plan**: the card's `stereo_max` while it is adopted, else 0 (the hub's own encoders are mono). With a room (below) it falls as the plan grows: 8 of 8, 2 of 14, 0 of 16; the hub's limit for a plan with fewer streams comes from `encoder_stereo_room_x10` |
| | `encoder_stereo` | bit i: the card is asked to encode stream i+1 in stereo |
| | `encoder_stereo_max` | the card's `stereo_max` as last reported |
| | `stereo_cost_x10` | K in use: the card's while it gives one, else `HUB_MCAST_STEREO_COST_X10` (20) |

`stereo_all` and `stereo_sent` (2026-10-28) are now filled: `stereo_all` = the streams announced stereo and sent,
`stereo_sent` = those whose packets are stereo.

**What each item does** (code in `net_mcast.c`, the pure parts in `src/mcast_stereo.c` and `src/mcast_live.c`):

1. **The SDP.** A stream's view (`mcast_live_stream_t`) carries `stereo`, `role` and `orig_lang` from the profile
   (`[broadcast.N]` / `[phone.N]` `stereo`, `role`, `[show] original_lang`; show_profile.h `SHOW_HAS_STEREO`,
   `SHOW_HAS_ROLE`); `mcast_live_sdp()` gives `np_sdp_params_t.channels` 2 (`sprop-stereo=1`), `.role` (`a=x-role`) and
   `.orig_lang` (`a=x-orig-lang`). Without `HUB_MCAST_STEREO` the view's `stereo` is cleared (the SDP says
   `sprop-stereo=0`); roles and the original language are announced in every build (a profile without them writes no
   line). A change of any of them is a change of that stream's SDP (`MCAST_LIVE_SDP`: version + 1, announced at once,
   the other streams untouched), with the profile (`net_mcast_apply_profile`, between films). The log line says e.g.
   `stream 5: "Cinema EL", mono -> stereo` / `role unknown -> ad` / `original language (none) -> eng`; a stream's start
   line ends with `stereo` / `role ad`. **`SDP_CAP` is 896** (the largest SDP, 876 bytes with every addition; 832
   refused an SDP with `a=x-report` at 836).
2. **The encoder card.** With `HUB_MCAST_STEREO` the tap registers **audio_hub's stereo stream tap**
   (`audio_hub_add_stereo_stream_tap`, runbook p4-audio-stereo.md 4.1) in place of the wide stream tap: channels 0..15
   are the wide tap's (a stereo version's is its rule-3 mix: the ring and the hub's own encoders read it as before),
   16.. the pairs. The sender asks the card for stereo for the streams announced stereo that the card is asked to
   encode, **at most its `stereo_max`, lowest stream numbers first** (`mcast_stereo_card`, the rule of
   `enc_link_stereo_capped`); 0 while the card says `stereo_max` 0 (every encoder before S2). For each block the tap
   reads audio_hub's pairs of that block (`audio_hub_stereo_stream_feeds()`): a wanted stream whose feed (`chan[s-1]`,
   its broadcast's output or smartphone feed) has a pair gets `chan[s-1]` = the left, `chan_r[s-1]` = the right and its
   `stereo` bit (`mcast_stereo_block`); any other stream keeps its mono channel. A new map between films changes the
   pairs from one block to the next; hub_enc applies a layout change at a frame start (docs/p4-enc.md section 12).
   The card's stereo frames (TOC s bit 1) are taken for a stream announced stereo (`mcast_enc_frame_ok_ch`); a stereo
   frame of any other stream is dropped (`encoder_dropped`); a mono frame of a stereo stream is sent (its packets say
   mono).
3. **The hub's own encoders stay mono** (the fallback after a loss, ADR-0035 answer 5, and every build without the
   card): they read the stream tap's channel of the feed, which for a stereo version is rule 3's mix (ADR-0036 point
   4). The SDP stays `sprop-stereo=1`, the packets say mono (`as_mono`), each counts as one mono encode: the fallback
   load stays as measured.
4. **The laptop's codec 2.** A `HELLO` with codec 2 gets `ok` (codec 1 as always; any other `bad_codec`); without
   `HUB_MCAST_STEREO` codec 2 gets `bad_codec` as before (`mcast_stereo_hello_ok`). A codec-2 `AUDIO` frame is taken
   only for a stream announced stereo; for any other stream it is a refused frame (`laptop_refused`); a codec-1 frame of
   a stereo stream is sent (mono packets) (`mcast_stereo_laptop_frame_ok`). The laptop's last accepted `HELLO` says
   whether its streams are stereo (`stereo_sent`).
5. **The stereo silence frame.** The hub never encodes a stereo stream, so it never sends the stereo silence frame: a
   sleeping stereo stream the hub encodes sends the mono silence frame (as the contract says for the fallback), and
   sharing joins only the hub's own (mono) encodes, as before. The card's and the laptop's streams are not put to
   sleep by the hub (as today).
6. **K, the plan and the load governor.** The airtime guard counts a stereo stream as one stream (a CBR packet has the
   same size): nothing changes. The hub's own step and governor count only the hub's own encodes, all mono:
   `hub_stereo` stays 0 and every plan is exactly what it was. K (`stereo_cost_x10`: the card's, else Kconfig
   `HUB_MCAST_STEREO_COST_X10`, default 20 until M1) is reported in the status and the log; the card's own load with
   stereo is the card's (its `stereo_max` is its build's room, from M1).
7. **The status and the log.** `stereo_all`, `stereo_sent`, `channels_all`, `stereo_cap`, `encoder_stereo`,
   `encoder_stereo_max`, `stereo_cost_x10` (`mcast_stereo_sent`, `mcast_stereo_channels`; the same result as
   `np_encsrc_rule`'s `stereo_sent` for the sources it gives, host test `test_sent_and_as_mono`). One log line after
   the stats line, **only while a stream is announced stereo**: `stereo: s5 s7 (sent stereo s5; mono s7), card room 3,
   K 2.0`; the card's `stereo_max` when it changes: `encoder card: encodes up to 4 streams in stereo, K 2.0 (the
   build's: the card gave none)`; the encoder card's boot line names the tap (`stereo stream tap`).

**The encoder's room and why a stream is sent mono (contract addition, 2026-11-02, `NET_MCAST_STEREO_ROOM`).** From
p4-enc's request of 2026-10-31 (docs/p4-enc.md section 12 "Free right channels and the encoder's room") and our of
2026-11-02: `stereo_cap` is the card's cap **for the streams playing now**, so a plan of 16 streams reads 0 and a
laptop that plans from it would make every version mono, although the same card carries 8 stereo streams in a plan of 8.
hub_ctl needs the room itself to say the hub's limit. Additions at the ends, hub_ctl and hub_enc test the macro with
`#ifdef`:

| Where | Field | Meaning |
|---|---|---|
| `net_mcast_enc_link_t` | `stereo_room_x10` | the card's core room in mono encodes x 10 (reply `stereo_room_x10`, 90 today); 0 = an encoder without the room rule, or the link is down |
| | `enc_mono_cap` | bit s-1: stream s asked in stereo, sent mono by the card's last frame start: over the encoder's room for the frame's streams |
| | `enc_mono_room` | bit s-1: asked in stereo, sent mono: no free link channel for its right side (only with an older encoder) |
| `net_mcast_stats_t` | `encoder_stereo_room_x10` | the link's `stereo_room_x10` while the card is adopted on the stereo tap, else 0 |
| | `mono_reason_all[16]` | why a stream announced stereo is sent mono now (index stream - 1): `net_mcast_mono_reason_t`, 0 for every other stream |

**The hub's limit, for hub_ctl:** with `encoder_stereo_room_x10` R not 0, a plan of n streams can carry
`enc_link_stereo_fit(n, stereo_cost_x10, R, 16)` stereo streams (K 1.8, R 90: 8 of 8, 5 of 11, 4 of 12, 2 of 14, 1 of
15, 0 of 16; never more than n), so the most any plan can carry is that value at n = 8: 8. With R 0 the limit is
`stereo_cap` as before: an encoder without a room has one fixed `stereo_max`. Nothing changes in what is sent: the
sender still asks at most the card's `stereo_max`, lowest stream numbers first.

`net_mcast_mono_reason_t`, each with the word for the control API (p4-ctl's status), first match wins:

| Value | Word | The stream is announced stereo, on air, and ... |
|---|---|---|
| 0 `NET_MCAST_MONO_NONE` | (none) | not mono for a reason: it is sent stereo, or mono by its version, or not sent |
| 1 `NET_MCAST_MONO_HUB_ENCODER` | `hub_encoder` | the hub's own encoders send it (always mono, the fallback: ADR-0036 point 4) |
| 2 `NET_MCAST_MONO_LAPTOP` | `laptop_mono` | the laptop sends it and said codec 1 |
| 4 `NET_MCAST_MONO_CARD_FULL` | `card_full` | the card sends it, over the room: `enc_mono_cap`, or not among the lowest `stereo_max` (with a room, `stereo_max` 0 means this: 16 streams leave no room) |
| 5 `NET_MCAST_MONO_NO_LINK_CHANNEL` | `no_link_channel` | the card sends it: `enc_mono_room` |
| 6 `NET_MCAST_MONO_NO_PAIR` | `no_pair` | the card is asked for stereo, but it sets no stereo bit and names no other reason: its feed has no pair in the block (a new map between films, or a film's channel that is mono) |
| 3 `NET_MCAST_MONO_CARD_NO_STEREO` | `card_no_stereo` | the card sends it, `stereo_max` 0 and no room: an encoder without stereo, or a hub whose stereo tap was refused |

The reasons are read from the card's last report (about once a second, at once on a change), so a reason can lag a
change of plan by that long; they are for the status only and steer nothing. `mcast_stereo_mono_reasons()`, host tests
`test_mono_reasons`, `test_card_told_only_on_the_stereo_tap`, `test_room_contract_at_the_ends`.

**Not in this step:** the hub reading 66-byte REPORTs (each smartphone's channels, Mono switch, Wi-Fi band in
`/api/v1/listeners`) waits for p4-ctl's API addition; a stereo encoder on the hub
itself (not needed: the card encodes the show's streams, the fallback is mono by ADR-0036 point 4).

**Builds that need each other:** the variant `mcasts2` gives hub_enc blocks of up to 32 channels (16 + 2 per
pair) as soon as a profile has a stereo version: hub_enc before p4-enc's S2 code refuses blocks wider than 16 channels
(`ENC_LINK_MAX_CHANNELS`), so the M1 image takes **both** branches (p4-mcast/stereo-s2 and p4-enc/stereo-s2). Without
a stereo version the block stays 16 channels for any hub_enc.

**Host tests** (`test/test_mcast_stereo.c`, 19): the SDPs of mono profiles (4, 8 and 16 streams) byte for byte as
before, a stereo version's SDP one byte apart (parsed back `sprop_stereo`), the role and original-language lines, the
largest SDP within 896, the live step and its lines, the start line, the cap, `mcast_stereo_left` = audio_hub's, the
block layout (the runbook's example, no pair yet, no channel, a broadcast's feed channel), `stereo_sent` / `as_mono`
against `np_encsrc_rule`, the channels, the laptop's codecs, the card's stereo frames, K and the log line.

**Bench (after the merge; M1/M5 of ADR-0036):** the show line + `mcasts2` with p4-enc's S2 hub_enc and
encoder image, a profile with 1-4 `[phone.N] stereo = 1` versions: the boot line `encoder card: ... (stereo stream
tap)`, `encoder card: encodes up to N streams in stereo`, `sap_listen.py` shows `sound: stereo` for them and counts
their stereo packets (`stereo N of M`), the `stereo:` line every stats period, the card's load and `dropped_blocks`;
the same profile without `stereo = 1`: no `stereo:` line and the packets of the show image.

## The version's role (contract addition, 2026-10-29)

(2026-10-29: an AD version may come as a subtitle file, as audio, or both): a smartphone
must tell **from the SAP alone** what each audio version is (e.g. that "EcoFrames AD EN" is audio description) and
which caption session belongs to it, so the app can offer "AD as sound", "AD read by your smartphone / on braille", or
both. The SDP had no machine-readable role, only the name. Two session-level lines, **additions only**:

```
a=x-role:ad
a=x-orig-lang:eng
```

- **`a=x-role:<role>`**: what the version is, one of media's `audio_roles` (`tools/media/tracks_rules.json`, the names
  the player already uses), `np_role_t`:

  | Value | Name | The version |
  |---|---|---|
  | 0 | `unknown` | not said (no line: the hub never writes `unknown`) |
  | 1 | `original` | the film's own sound |
  | 2 | `dub` | dubbed into another language |
  | 3 | `ad` | audio description: the film's sound with the describer |
  | 4 | `hoh` | clear dialogue, for the hard of hearing |
  | 5 | `kids` | for children |
  | 6 | `easy` | easy language |
  | 7 | `commentary` | commentary |
  | 8 | `spoken` | spoken subtitles |

- **`a=x-orig-lang:<lang3>`**: the film's original language (the language of its dialogue), ISO 639-3, three letters
  a-z, on **every** version of the film (absent = unknown). With it the app can say "AD in Greek, but the dialogue is
  in English: turn on the subtitle reader too" (an AD or dub version whose `a=lang` is not the original language).
  ISO 639-3 rather than BCP 47, so that it can name a language `np_lang_bcp47` does not map (no `a=lang` then).
- Both at session level, after `a=x-title` and before `m=audio`, in this order; each only when known. A stream with
  neither writes **the SDP of today, byte for byte**.
- **The sender** (`np_sdp_build`): `np_sdp_params_t.role` (`np_role_t`, 0 = no line; above `NP_ROLE_MAX` (8):
  `NP_ERR_INVALID`) and `.orig_lang` (NULL or "" = no line; not three letters a-z: `NP_ERR_INVALID`), both **at the
  end**. `np_role_name(role)` gives the name (`unknown` for 0, NULL above 8).
- **Reading** (`np_sdp_parse`): `np_sdp_desc_t.role` and `.orig_lang[4]`, **at the end**. Session level only (media
  level is ignored). `x-role:` + the first token: a name of the table (case-sensitive), **anything else = 0
  (`unknown`)**: a name added later reads as unknown on an older reader. Later tokens are reserved and ignored. Two
  lines: the last says. `x-orig-lang:` + the first token: three letters a-z, else `""`. The rest of the SDP is read as
  always.
- **Older receivers** (every app, VLC, sap_listen before 2026-10-29) ignore both lines: an unknown `a=` attribute is
  skipped by every SDP reader (RFC 4566), `np_sdp_parse` included. They show the version by its name as before.
- **Size:** at most 40 bytes (`a=x-role:commentary` 21 and `a=x-orig-lang:ell` 19, each with CRLF). The largest audio
  SDP with every addition (a smartphone-only stereo stream with the venue, copies, reports, P, title, role and original
  language) is **876 bytes, its SAP packet 900**, under `NP_SAP_MAX_LEN` (1024) (vector `ad.audio.largest`, host test
  `test_role_largest_sap_fits`). net_mcast's SDP buffer (`SDP_CAP`, 832) is raised to at least 896 with the
  implementation step below (with `a=x-report` the largest SDP is already 836 bytes: refused as too long today).

### Finding the AD pair (advice to the listener)

An **AD audio version** is an audio SDP with `a=x-role:ad`; an **AD text session** is a caption SDP with
`a=x-cc:ad`. They belong together when both are of **the film playing** (the caption session's `<film>` is the
timeline's film) and **the same language**: the audio's `a=lang` tag equals the caption session's `a=lang` tag (both
written by `np_lang_bcp47`, so one language gives one tag). Without `a=lang` on either (a language outside the map),
they are not paired: the app lists both on their own. Two AD versions of one language (rare) both pair with its text
session. Then the app offers:
- **AD as sound:** play the AD version (the describer is in the sound).
- **AD read by your smartphone / on braille:** play the version the listener chose (the original or a dub) and read or show
  the `ad` session; the default when there is no AD audio version.
- **Both:** the AD version with the text on braille only (reading it aloud too would say every description twice).
- With `a=x-orig-lang`: when the AD (or dub) version's language is not the film's original, the app suggests the
  subtitle reader for the dialogue (a `subtitles` session in the listener's language) as well.

### What sends it (later: not in this contract)

Nothing yet: `np_sdp_params_t.role` and `.orig_lang` stay 0 / NULL in net_mcast, so **the show image sends the SDPs
it sends today**. The implementation step (the S2 round): p4-ctl's plan fields (the role and the
film's original language per version, `contract/p4-ctl-captions-ad`, set by the player from media's recogniser) reach
net_mcast with the profile; `build_sdp()` fills them; a change re-announces the stream (version + 1, as a name
change); `SDP_CAP` 896.

**Done (p4-mcast/stereo-s2, 2026-10-30):** net_mcast reads them from the profile it is given (`[broadcast.N]` /
`[phone.N]` `role`, `[show] original_lang`: contract/profile-roles; no call into hub_ctl), in every build;
a profile without them writes the SDP of before (host tests in "Stereo streams: the hub's side").

### Old and new apps and hubs

| App | Hub | What happens |
|---|---|---|
| older (any) | sends `a=x-role` / `a=x-orig-lang` | lines ignored: the version is listed by its name as before |
| new | older (no lines) | role `unknown`, original language unknown: the app falls back to the name; no AD pair offered |
| new | sends a role it does not know (a later name) | `unknown`: as without the line |

## Byte vectors

`common/components/net_proto/vectors/vectors.json` holds the wire formats as bytes, written from the C
implementation itself (`vectors/regen.ps1`, or `regen.sh` in WSL). Other senders and receivers
(mcastsim, the listener app, sap_listen) check themselves against it instead of copying examples from this
page. The host test `net_proto` fails when the file and the implementation differ, so the file is always
what the P4 sends. The file grows by addition only (new keys, new entries at the end of a list); a changed
entry is a breaking change of this contract.

Conventions: bytes are lowercase hex strings, IPv4 addresses dotted quads, numbers decimal, SDP text a JSON
string (UTF-8, `\r\n` line ends as sent). Error cases carry `"ok": false` and the net_proto error
(`"malformed"`, `"invalid"`).

| Key | Contents | Check in a receiver / sender |
|---|---|---|
| `rtp_header` | header fields → the 12 bytes (`np_rtp_pack`) | a sender writes the same bytes |
| `rtp_parse` | packets → fields and payload offset, or `malformed` (version, length, CSRC count, header extension) | a receiver's parser |
| `rtp_seq_newer` | `a`, `b` → is `a` newer (16-bit serial arithmetic; exactly half apart is "not newer" both ways) | duplicate / reorder logic |
| `rtp_stream` | one stream as net_mcast sends it with double send: every packet in send order with its send time, copy (1 or 2), seq, timestamp, marker and bytes; the sequence number and timestamp wrap; period 6 is skipped by the sender (timestamp +1920, sequence +1, the packet before the skip is sent once). `receive`: which packets never arrive → distinct packets, duplicates, lost (RFC 3550: expected − distinct) | a receiver's duplicate dropping and loss counters; note that the repeat of the first packet carries the marker bit again (same bytes) |
| `sdp` | `np_sdp_build` parameters → SDP text and its SAP message-id hash: the study p.35 example, the four SDPs of the built-in default profile (`show_profile_default`, venue "Cinema", session ids 1001-1004, as net_mcast announces them from 192.168.50.10), a version bump, a minimal SDP | a sender's SDP byte for byte; a receiver's SDP reader |
| `sdp_build_errors` | parameters a sender must refuse (unknown language, CR/LF in a text field, empty name, port 0, payload type > 127) | sender input checks |
| `lang_bcp47` | ISO 639-3 → the `a=lang` tag, `null` = omitted | the language map |
| `sap_hash` | CRC-16/CCITT-FALSE check value; a CRC of 0 is sent as 1 | a sender's message-id hash |
| `sap` | complete SAP packets (announce and delete) of SDPs in `sdp` (by name) | a sender's SAP bytes; a receiver's SAP reader |
| `sap_parse` | SAP packets → origin, hash, delete flag, SDP offset and text, or `malformed` (no payload type, authentication data, IPv6, encrypted, compressed, version 2, another payload type, no NUL, too short) | a receiver's SAP reader |
| `default_streams`, `sap_group` | the default plan with each group's Ethernet MAC; the SAP group and port | |
| `stream_checks`, `plan_checks` | group/port and whole plans → `np_mcast_status_t` as a name (`ok`, `not_multicast`, `mac_collision`, `not_local_scope`, `reserved_sap`, `odd_port`, `duplicate`) | a sender's or profile editor's plan check |
| `sdp_parse` (added with `np_sdp_parse`) | SDP texts → the `np_sdp_desc_t` fields in `desc` (session ids can exceed 2^53), or `malformed`: every SDP of `sdp`, plus LF line ends, media-level `c=`/`a=lang`, a video section first, a second audio section, `RTP/SAVP`, a 64-bit session id, rtpmap without channels, and the malformed cases | a receiver's SDP reader (the listener; sap_listen's `parse_sdp`) |
| `venue` (added with the venue details) | `defaults` and `limits` (`wifi_max`, `name_max`, `url_max`, `sap_max`); `checks`: bytes (`hex`, and `text` when it is valid UTF-8) → `np_venue_ok` per field; `sdp`: `np_sdp_build` parameters with venue details → SDP text, SAP hash and the whole `np_sdp_desc_t` in `desc` (the venue fields included), among them the default profile's four SDPs with the three defaults and the largest SDP net_mcast can write; `sap`: complete SAP packets with their length `len` (≤ `sap_max`) of the default profile's EL SDP and of the largest SDP (`sdp` names an entry of `venue.sdp`); `sdp_build_errors`: venue values a sender must refuse; `sdp_parse`: SDP texts → `venue_wifi`, `venue_name`, `venue_url` as read (media level, empty, too long, another scheme, uppercase scheme, a later line) | a receiver's venue reading and value check (the listener's remembered details and "Venue website" button; sap_listen); a sender's venue lines (mcastsim) |
| `direct` (added with the direct copies, ADR-0014) | `constants` (version, lengths, default port, renew, expiry, epoch, rates, codes and types by name); `messages`: `np_direct_msg_t` fields → the bytes (`np_direct_build`), every type and code; `parse`: bytes → fields or `malformed` (short, magic, unknown type, a hub message where a smartphone message is expected and the reverse, extra bytes, version 2); `siphash`: the SipHash-2-4 reference vectors (key 00..0f, messages 00, 00 01, ...) → the 64-bit value; `cookies`: key, address, port, epoch → the cookie; `source_checks`: source address and port, hub address and netmask → `np_direct_source_ok`; `opus_combine`: Opus frames → the combined packet or `invalid`; `sdp`: SDPs with `a=x-direct` (default profile EL) and `sdp_parse` cases → `direct_port`; `session`: a scripted hub (key, address, netmask, cap 2, one copy per address, frames 3, the four default streams with their SSRCs) and steps in time: a message from an address and port (or `tick`, `off`, `on`, `streams`), the answers the hub sends (to whom, bytes) and the copies afterwards | a receiver's and sender's message reader and writer (the listener, mcastsim); a hub's answers step by step (mcastsim); an Opus packer (mcastsim's `frames` 2-3) |
| `presentation` (added with the presentation time, ADR-0015) | `constants` (`max_ms` 5000); `sdp`: `np_sdp_build` parameters with `presentation_ms` → SDP text, SAP hash and the whole `np_sdp_desc_t` in `desc` (the default profile's EL SDP with the default venue and P 468, the same with `a=x-direct`, P 1 and 5000, and the largest SDP net_mcast can write); `sap`: the SAP packet of the largest SDP with its length `len`; `sdp_build_errors`: P 5001 and 65535 (`invalid`); `sdp_parse`: SDP texts → `presentation_ms` as read (absent, media level, 0, 5001, not a number, a sign, a unit, reserved tokens, another case, a later line) | a receiver's reading of P (the listener; sap_listen); a sender's line (mcastsim) |
| `title` (added with the film title, 2026-10-02) | `constants` (`max` 160, `flag_announce` 1, `ellipsis` and `replacement` hex); `clean`: bytes (`hex`, and `text` when valid UTF-8) → `np_title_clean` (`text`, `len`; `""` / 0 = no title) and `np_title_ok` of the input (`ok`): replacements, control characters, CR/LF/NUL/TAB, U+2028/9, spaces, broken UTF-8 of every kind, cuts at 160 bytes before a 1-, 2-, 3- and 4-byte character, a space before the cut; `sdp`: `np_sdp_build` parameters with `title` → SDP text, SAP hash and the whole `np_sdp_desc_t` in `desc` (`title` and the earlier additions' fields): the default profile's four SDPs with the default venue and a Greek title, the EL SDP as the title is set (version 2), changed (3) and cleared (4), with `a=x-direct` and `a=x-presentation`, and the largest SDP net_mcast can write; `sap`: the SAP packet of the largest SDP with its length `len`, and of the EL SDP with a title; `sdp_build_errors`: titles failing `np_title_ok` (`invalid`; the default profile's EL `params` and the title as `title_hex`); `sdp_parse`: SDP texts (`hex`, and `text` when valid UTF-8) → `title` as read (absent, media level, untidy, too long, broken UTF-8, a NUL, empty, another case, after the first colon, a later line, a later empty line); `direct_messages`: `REQUEST`, `RENEW` and `ACCEPTED` with flag bit 0 (`flags` in `msg`, only where not 0); `direct_parse`: a `RENEW` with flags 0x81 (reserved bits read as sent); `direct_session`: a scripted hub with `announce` on (as in `direct.session`, plus `"do": "announce"` steps with `cycle` and `period` and the copies that get an announcement in `out`, as `to`, `port`, `stream`) | a receiver's title reading and cleaning (the listener; sap_listen's `parse_sdp(sdp, title=True)` and `title_clean`); a sender's line and cleaning (mcastsim); a direct-copy client's flag and a hub's announcement schedule (mcastsim) |
| `phone_streams` (added with the smartphone-only streams, 2026-10-05, ADR-0019) | `default_streams`: the four smartphone-only defaults (`np_default_phone_streams`, tags `P1`..`P4`) with each group's MAC; `plan_checks`: plans → `np_mcast_check_plan` status (the eight defaults as one plan `ok`; a smartphone stream on a broadcast's group, on a broadcast's port, outside 239.255/16, on the SAP group, on an odd port); `sdp`: `np_sdp_build` parameters with `phone_only` → SDP text, SAP hash and the whole `np_sdp_desc_t` in `desc` (`phone_only` and the earlier additions' fields): four smartphone-only streams 5..8 (session ids 1005..1008, the default groups) with the default venue, stream 5 with `a=x-direct`, P 468 and a title, stream 5 renamed (version 2), stream 5 without a language, the default profile's EL SDP as before (`phone_only` false, no line), and the largest SDP net_mcast can write with the line; `sap`: the SAP packets of stream 5 and of the largest SDP with their length `len` (≤ 1024); `sdp_parse`: SDP texts → `phone_only` as read (absent, session level, with a value, without `a=lang`, media level, another case, a longer name, a space, LF line ends) | a receiver's smartphone-only mark (the listener; sap_listen's `parse_sdp(sdp, phone_only=True)`); a sender's line and the eight-stream plan (mcastsim) |
| `laptop` (added with the laptop-encoded streams, 2026-10-06, ADR-0023) | `constants` (version, magic, port, lengths, limits, timers, codec, flag, the type / code / source / health numbers by name, and `key`: the 16-byte key every tag below is made with, 00..0f); `messages`: `np_laptop_msg_t` fields → the bytes with their tag (`np_laptop_build`): `AUDIO` of stream 5 at positions 0 and 960 and of stream 16 two hours in (positions as 16 hex digits), `HELLO` with and without standby, `BYE`, `STATUS` `ok` (K 4, 5..7 from the laptop, 8 missing, capacity 6), `off`, `bad_key` (no tag), `bad_codec`; `parse`: bytes and whether the vector key or another one reads them (`vector_key`) → fields and `authentic`, or the error (`tag`, `malformed`): another key, a changed tag or position, a byte short or more, stream 0 / 17, epoch 0, a stereo, two-frame, 10 ms or 60 ms payload (malformed) and SILK / hybrid 20 ms (read), a longer `HELLO`, version 2, another magic, another type, the untagged `bad_key` with any key, an untagged `ok`; `opus_frame_samples`: TOC bytes → samples (0 = not one mono frame) | a laptop sender's messages and tags (the player's encoder service); a test hub's reader (a PC fake hub) |
| `plan` (added with the film audio plan, 2026-10-07, ADR-0025) | `constants` (`max_streams` 16, `session_id_base` 1000, the steps `kbps_high` / `kbps_mid` / `kbps_low` 128 / 96 / 64, `high_max` 4, `mid_max` 6, `laptop_kbps` 128, `limit_default` 300 ‰, `cycle_us` 20000, the reason numbers by name); `default_streams`: the twelve smartphone-only defaults (`np_default_phone_streams_all`, tags `P1`..`P12`) with each group's MAC; `plan_checks`: the sixteen defaults as one plan `ok`, P9 on a broadcast's port, P12 on P5's group; `auto_kbps`: hub-encoded streams 0..16 → kbit/s (`np_quality_auto_kbps`); `step_down`: kbit/s → the next step; `airtime_us`: kbit/s → µs of one packet (`np_airtime_packet_us`: 64, 96, 128, and 32, 160, 510, 0, 511); `plans`: `np_quality_in_t` → `np_quality_t` (every example of "The airtime guard", the guard off, single send off in the profile, no streams, and the refused inputs: `invalid`); `sdp`: the SDPs of streams 9 and 16 (session ids 1009 and 1016, the default groups, `a=x-phone-only`) with their SAP packets in `sap`; added 2026-10-25 ("The access points' multicast rate"): `constants.air_rate_default` 6, `air_rates`: Mbit/s → `ok` (`np_air_rate_ok`), `airtime_us_at`: kbit/s and `rate_mbps` → µs (`np_airtime_packet_us_at`), `rate_plans`: as `plans` with `in.air_rate_mbps` (the kit's sixteen card streams at 6 / 12 / 18 / 24 Mbit/s, mixed plans, a refused rate); `plans` stays at 6 Mbit/s without the new field | a sender's and a plan tool's quality step and airtime estimate (mcastsim, the player's tools, sap_listen's `quality_plan`); a receiver's list of sixteen streams (the listener) |
| `captions` (added with the captions, 2026-10-07, ADR-0026) | `constants` (version, magics, every limit and length, the timers and rates, the kind / cue kind / type / state / reason / error numbers by name, the direct-copy bits); `default_sessions`: the eight caption-session defaults (`C1`..`C8`) with each group's MAC, and the 16 audio + 8 caption defaults as one plan (`np_mcast_check_plan`); `crc32`: bytes → CRC-32; `lists`: cue lists by their fields → the bytes, length, hash and pieces (`np_caption_list_build`, `np_caption_list_hash`); `list_checks`: bytes → `np_caption_list_check` (`ok`, or the error name and byte offset); `sdp`: `np_caption_sdp_build` parameters → SDP text, SAP hash, SAP packet and the whole `np_caption_desc_t` (`desc`), and `np_sdp_parse` of it (`malformed`: older readers skip it); `sdp_parse`: caption SDP texts → `desc` or `malformed`; `messages`: `PIECE`, `TIMELINE` and `LIVE` by their fields → the bytes (`np_caption_msg_build`), among them every piece of one list; `parse`: bytes → fields or `malformed`; `film_ms`: a timeline, a stream and an RTP timestamp → `np_caption_film_ms`; `direct`: smartphone and hub messages with the caption bits and byte 34, and a scripted hub (`cc_mask`) granting, refusing and pushing (`np_direct_hub_captions`) | a sender's lists, SDPs and messages byte for byte; a receiver's readers, the film-clock formula and the push bits |
| `report` (added with the smartphones' reports, 2026-10-18, ADR-0034) | `constants` (type 4, `len` 64, `report_version`, the timers `report_ms` / `gap_ms` / `silent_ms` / `forget_ms` / `id_idle_ms`, `app_max`, `ppm_unknown`, the flag bits, and the path / reason / timing / clock numbers by name); `messages`: `np_direct_report_t` fields → the 64 bytes (`np_direct_report_build`): a direct copy, the screen off with captions and late on the Wi-Fi, each multicast reason kind, no P / output / clock measured, the hub's clock off, the last REPORT, the largest values, no app version; `parse`: bytes → fields or `malformed` (64 bytes, 16 more read, 63 and 48 bytes, version 2 and `report_version` 2 read, `report_version` 0, `show_id` 0, type 2, another magic, a 16-byte app version cut to 15, control and UTF-8 bytes as `?`, unknown values read as they are); `build_errors`; `sdp`: the EL SDP with `a=x-report` (with and without `a=x-direct`) and its `report_port`; `sdp_parse`: the `a=x-report` reading rules; `older_hub`: a hub without the report callback (malformed, no answer); `session`: the scripted hub with it (handed on with stream and has_copy, another subnet and version 2 dropped, an unknown stream as -1, 63 bytes malformed, taken with copies off, the rate limit) and its counters | a smartphone's REPORT bytes; the hub's checks (mcastsim); a reader of `a=x-report` |
| `encoder` (added with the encoder-card streams, 2026-10-25, ADR-0035) | `constants` (`source_encoder` 4, every source by name incl. `encoder`, the moments `plan` / `lost` / `back`); `rules`: `np_encsrc_rule` inputs (`sent`, `hub_feeds`, `enc_feeds`, `k`, `laptop_on`, `laptop_present`, `encoder`, `moment`, `now` by name) -> `source` per stream by name and the masks `encoder` / `hub` / `laptop` / `ended` / `changed`, or `invalid`; `quality`: `np_quality_plan` with the card's streams as laptop streams (`card_kbps`, `single_send`, `over`, airtime) | mcastsim's and the control fakes' source rule; `sap_listen.py --selftest` (`encsrc_rule`) |
| `stereo` (added with the stereo streams, 2026-10-28, ADR-0036) | `constants` (laptop codecs 1 / 2, the TOC s bit and the two silence TOCs, the stereo cost default / min / max, `report_version_2`, `report_len_v2` 66, the Mono flag, the Wi-Fi bands by name); `sdp`: the study's EL SDP with `channels` 0, 1, 2 (text, SAP hash, `desc` with `sprop_stereo`) and 3 (`invalid`); `sdp_parse`: `a=fmtp` texts → `sprop_stereo` (the hub's stereo and mono lines, none, another order, spaces and tabs, another format, `stereo=1`, a bad value, two lines); `laptop`: codec-2 `AUDIO` messages (stereo FB and NB 20 ms read; a mono frame, a 10 ms one, two frames, and a stereo frame with codec 1: malformed) and a codec-2 `HELLO`; `toc`: TOC bytes → channels and samples as mono and as stereo; `silence`: kbit/s and channels → the silence frame's TOC and size; `plans`: `np_quality_plan` with `hub_stereo` and `stereo_cost_x10` → the encode units, the step and the airtime (and two `invalid`); `encoder`: `np_encsrc_rule` with `stereo`, `enc_stereo`, `laptop_stereo` → the sources and `stereo_sent` / `as_mono`; `report_messages`: version-2 REPORTs (66 bytes) with their `channels` and `wifi_band`; `report_parse`: 66, 64, 65 and 68 bytes and `report_version` 1 / 3 → what is read; `wifi_band_of_mhz`: MHz → the band name | a stereo sender's SDP (mcastsim), a receiver's `sprop-stereo` and TOC reading and its REPORT version 2 (the listener); the player's codec 2; `sap_listen.py --selftest` (`selftest_stereo`) |
| `hub_address` (added with the hub's address, 2026-10-26) | `about`; `checks`: `ip`, `netmask`, `gateway` (dotted quads, `0.0.0.0` = none) -> `ok` and `fault` (`ok`, `ip`, `netmask`, `gateway`: the first rule broken, `np_hub_addr_fault`): sdstore's `test_hub_addr_rules` cases (usable and refused addresses in a /24, the subnet's network and broadcast addresses, refused masks, /30, /8, /16, every gateway case, a gateway in a refused range) and the order of the checks; `prefixes`: 10.0.0.1 with every prefix length 0..32 -> `ok` (/8../30 only) | the admin app's and the control fakes' check of a hub address before it is sent (p4-ctl's API writes it through `hub_storage_set_hub_address`, the same rule); `sap_listen.py --selftest` (`hub_addr_fault`) |
| `ad` (added with audio description as text and the version's role, 2026-10-29) | `constants` (`kind_ad` 4, `cue_description` 3, `role_max` 8, and the whole `kinds`, `cue_kinds` and `roles` by name); `lists`: a Greek AD list of three descriptions (an `.ad.srt`) and an English AD list mixed with the dialogue and a sound (deaf-blind), with their cues, bytes, hash and pieces; `list_checks`: both lists, list kind 5, an AD cue of kind 4 (`kind`) and of kind 0 (allowed), a description in the SDH list of `captions.lists` and in the mixed list read as subtitles (`kind`); `session`: session 3 "EL AD" of the Greek list (SDP text, SAP hash and packet, `desc`, `np_sdp_parse` → `malformed`) and its one `piece`; `sdp_parse`: `a=x-cc:ad` texts → `desc` or `malformed` (AD, `AD` in capitals, film 0, no list); `audio.sdp`: the study's EL SDP with each role and original language → text, SAP hash and `desc` with `role` / `orig_lang` (no role but a language; role 9 and three bad languages `invalid`); `audio.sdp_parse`: `a=x-role` / `a=x-orig-lang` texts → `role` and `orig_lang` as read (absent, capitals, an unknown name, reserved tokens, two lines, media level, bad languages, longer attribute names); `audio.largest`: the largest audio SDP with every addition → `len` 876, `sap_len` 900 | an AD sender (the player, mcastsim) and reader (the listener: kind, cue kind, the unknown-kind rule); a sender's and reader's role lines; `sap_listen.py --selftest` (`selftest_ad`) |

In the older keys (`sdp`, `sdp_parse`) the entries stay as they were: no venue parameters, no venue fields in
`desc` (reading those SDPs gives `""` for all three). The same holds for `direct_port`: the older keys have no
`direct_port` (it is 0, the line absent), and the `venue` key is unchanged. Likewise `presentation_ms` appears only in the `presentation` key
(everywhere else it is 0, the line absent), and `title` and the message `flags` only in the `title` key (everywhere
else `""` and 0). `phone_only` appears only in the `phone_streams` key (everywhere else false, the line absent).
The `laptop` key uses its own messages only (no SDP changes: laptop-encoded streams change nothing a smartphone reads) and
the error name `tag` (`NP_ERR_TAG`), which no other key has.
The `plan` key adds no field to any older entry: its SDPs are smartphone-only SDPs as in `phone_streams`, for streams 9..16.
The `captions` key adds no field to any older entry: the direct messages of older keys keep `cc` 0 and print no `cc`; the caption bits and byte 34 appear only in the `captions` key.
The `report` key adds no field to any older entry: `report_port` appears only there (everywhere else 0, the line absent).
The `encoder` key adds no field to any older entry, and `laptop.constants.sources` keeps the wire's four values: `encoder` (4) is status only and appears only in the `encoder` key.
The `hub_address` key adds no field to any older entry (no wire format: a rule the apps share with the hub).
The `stereo` key adds no field to any older entry: `channels` in `params`, `sprop_stereo` in `desc`, the version-2
REPORT fields and the stereo bits of the plan and the encoder rule appear only there (everywhere else mono: 0 / false).
The `ad` key adds no field to any older entry: `role` and `orig_lang` appear only there (in `params` only when set,
in `desc` always there); `captions.constants.kinds` and `.cue_kinds` keep their values of 2026-10-07 (the `ad` and
`description` names are in `ad.constants`), and the older entries "kind 3 (live) in a list" and "cue 2: kind 3" stay
true (a list of kind 3 and a description outside an `ad` list are still refused).
The older `direct.parse` entry "type 4: malformed" stays true: `np_direct_parse` still refuses type 4 (a REPORT is read
by `np_direct_report_parse`).

The RTP payload in `rtp_parse` and `rtp_stream` is an opaque 4-byte stand-in (`f8` `N` `P` period), not a
real Opus frame: receivers pass payloads through unchanged; an Opus decoder conceals or decodes noise.

Checked by: the host test `net_proto` (the file equals the implementation's output);
`tools/sim/sap_listen.py --selftest` (its SAP reader on `sap` / `sap_parse`, its SDP reader on `sdp` and
`sdp_parse`, its counters on `rtp_stream.receive`, its venue reading and value check on `venue`, its twins of the
`np_direct_*` functions on `direct` (`direct_build`, `direct_parse`, `siphash24`, `direct_cookie`, `direct_source_ok`,
`opus_combine`, `parse_sdp(sdp, direct=True)`, the cookies in the scripted hub's answers), its reading of P on
`presentation` (`parse_sdp(sdp, presentation=True)`), its title reading and cleaning on `title`
(`parse_sdp(sdp, title=True)`, `title_clean`, `title_ok`, the flagged messages, the announcement schedule), its
smartphone-only mark and eight-stream plan on `phone_streams` (`parse_sdp(sdp, phone_only=True)`, `PHONE_STREAMS`,
`check_plan`), its caption twins on `captions` (`cc_list_check`, `cc_msg_parse`, `cc_film_ms`, `cc_sdp_parse`, the
CRC-32 of `zlib`, the direct-copy bits and byte 34, and the `--captions` watcher on the messages), its REPORT twins
on `report` (`report_build`, `report_parse`, `parse_sdp(sdp, report=True)`, no answer to a REPORT in either scripted
hub), its twin of the hub address rule on `hub_address` (`hub_addr_fault`), its stereo twins on `stereo`
(`parse_sdp(sdp, stereo=True)`, `opus_channels`, `opus_frame_samples`, `opus_cbr_bytes`, `quality_plan(...,
hub_stereo, stereo_cost_x10)`, `encsrc_rule(..., stereo, enc_stereo, laptop_stereo)`, `report_build` / `report_parse`
of version 2, `wifi_band_of_mhz`), its AD and role twins on `ad` (`cc_list_check` and `cc_sdp_parse` with kind `ad`,
the `--captions` watcher on the AD piece, `parse_sdp(sdp, role=True)`, `role_line`), and that no JSON object repeats
a key).

## Verification status

- **Verified:** the SDP output is identical to the study example (unit test).
- **Verified:** CRC-16/CCITT-FALSE check value 0x29B1.
- **Verified:** RTP/SAP bit layouts follow RFC 3550 / RFC 2974.
- **Verified on a home router (L1, 2026-09-28, dev kit with chip v1.3, hand-off `mcast,rev_lt_v3` 31eba6a):**
  IP101 found at PHY address 1, DHCP address, the four SAP announcements read by `sap_listen`, `lsn_cli` and
  the listener app on a smartphone; 120 s on 5 GHz Wi-Fi: 0 lost, 0.01 % copies lost, jitter below 1 ms, longest
  gap 119 ms. The P4 sent 49.1 instead of 50 packets per second per stream (its audio clock, 1.8 % slow;
  p4-audio): the stats line now shows that rate ("The stats line").
- **To be checked on the network:** VLC "Network streams (SAP)" lists the four streams (runbook step in H6).
- **Direct copies (ADR-0014):** host-tested (net_proto: messages, SipHash reference values, the hub's checks
  with 450 smartphones for 45 simulated minutes, 250 and 255 copies at one address with the load build's message
  rate; sap_listen's twins and its `--direct` client on made-up answers).
  **On the kit (bench, 2026-09-30, measurements/direct-2026-09-30.md):** one copy to the laptop for 60 s: lost 0
  of 2923, send errors 0, `STOP` ends it; a smartphone (listener app) played a copy for more than 12 minutes
  with the screen locked; the OFF build: no `a=x-direct`, nothing on UDP 5000. The load test held only 12-18
  copies (the per-address message rate, fixed in the `mcastload` build since): with those, 0 send errors, about
  55 µs of sending per copy, the multicast untouched. **The capacity is not measured yet** ("Direct copies on
  the bench", step 3).
- **Film title (2026-10-02):** host-tested only (net_proto: cleaning, the line written and read, version and hash on
  a change, the largest SDP in one SAP packet, the flag and the announcement schedule with 250 copies; net_mcast:
  `mcast_title_*`; sap_listen's twins and its `--direct` client against a local fake hub). Not yet on the kit and not
  in the listener app (REQUEST lines of 2026-10-02).
- **Live profile changes (2026-10-05, U16):** host-tested (net_mcast: `mcast_live_*`: what applies live and what waits
  for a restart, a sequence of films where only the renamed stream's SDP bytes and version change, pause and resume,
  the log lines; sap_listen's `change_line`); the kit image `mcast,mcastdirect,usbauto,rev_lt_v3` compiles. Not yet
  on the kit and not yet called by hub_ctl.
- **Smartphone-only streams (contract, 2026-10-05, ADR-0019):** host-tested (net_proto: the line written right after `a=lang`
  and read by its rules, the broadcasts' SDPs unchanged, the largest SDP (818 bytes) in one SAP packet, the eight
  defaults as one plan; sap_listen's `parse_sdp(sdp, phone_only=True)`, `check_plan` and the `phone only:` line on the
  vectors). Not yet shown by the listener app.
- **Smartphone-only streams, the hub's side (2026-10-05):** host-tested (net_mcast: `mcast_live_*` over eight streams:
  the view of `[phone.N]`, groups and defaults, which streams start on air and which wait for a restart, a sequence
  of films over eight streams where only the changed stream's SDP bytes and version change, the start lines); the
  kit image `mcast,mcastdirect,usbauto,rev_lt_v3` compiles with 0 warnings; the encoder budget measured on the PC
  and estimated for the P4 ("Encoder budget for eight streams"). Not yet on the kit, not yet in
  hub_ctl's status.
- **Encoder complexity (2026-10-02):** the `over` counter is host-tested (net_mcast: `mcast_load_*`); the
  `mcastopusc5` build compiles without warnings. Complexity 5 is not yet measured on the kit (pass rule in "Encoder
  complexity").
- **Laptop-encoded streams (contract, 2026-10-06, ADR-0023):** host-tested only (net_proto: the messages and their tags,
  every malformed case, the untagged `bad_key`, no amplification, the Opus TOC check, the `laptop` vectors; net_mcast:
  `mcast_laptop_*`: the source rule with K 4 and 8, laptop on and off, films moving streams between sources, the laptop
  stopping mid-film, late and unmapped frames, the overload hand-off and the alarm, the capacity, placing frames on the
  tap's clock with a measured rate, dry and trimmed blocks, a new card stream, the due time giving the nominal O, the
  held frames, the `STATUS`); the kit image `mcast,mcastdirect,usbauto,mcastlaptop,rev_lt_v3` and the default image
  compile. Not on the kit: it needs audio_hub's USB positions, the key in the control API
  and the player's sender. sap_listen has no twin of these messages (smartphones never see them).
- **Captions (contract, 2026-10-07, ADR-0026):** host-tested only (net_proto: the cue list and every rule with its
  error and offset, the largest list of 204 800 bytes, pieces of every size, the assembler (out of order, repeats, a
  new list, a bad hash), the timeline with 0..16 streams and the film clock (floor, the 32-bit wrap, rates, paused,
  stopped), live cues, the caption SDP of this page byte for byte and the largest one in one SAP packet, older audio
  readers refusing it, the 24 defaults as one plan, the direct-copy bits granted and refused and the push lists;
  sap_listen's independent Python twins agree with every `captions` vector). The hub's side (p4-mcast/captions-impl):
  host-tested (`mcast_captions_*`); the images `mcast,mcastdirect,usbauto,mcastcaptions,rev_lt_v3` and the same with
  `mcastlaptop` compile with 0 warnings (45 % of the app partition free); not on the network, not in hub_ctl, the
  player or the listener yet; VLC's handling of `m=text ... UDP/ACC` not checked.
- **Presentation time (ADR-0015):** host-tested only (net_proto: the line written and read, its limits, the
  largest SDP in one SAP packet; sap_listen's reading). Not yet heard on a smartphone: the listener's anchor + P and
  the bench's flash/beep measurement (ADR-0015 "Measurement plan") are to come.

## Firmware implementation (fw-p4-hub/components/net_mcast, stage 3)

| Item | Implementation |
|---|---|
| Input | `audio_hub_add_stream_tap()` (since 2026-10-05, ADR-0019; before: `audio_hub_add_feed_tap()`, ADR-0009): every 5 ms block of the 8-wide stream feed is copied into a 128 KB SPSC `audio_ring` (170 ms) in PSRAM (allocated at start; internal RAM only on a build without PSRAM; the P4's two cores share one cache). Channels 0..3 are the four router outputs exactly as they go to the S31s (routing, stereo->mono mixes, 20 ms crossfades and routing-test tones included, before the Auracast extra delay), the samples the feed tap gave before; 4..7 are the smartphone feeds of `[phone.1..4]` (silence while one is off), from the same USB input frames. 8 channels in both the 4- and the 8-channel USB build, so the ring size does not depend on the USB card. The tap never waits; a full ring counts `dropped_blocks`. |
| Source of a stream | Broadcast *i* is encoded from feed channel `(board - 'A') * 2 + slot`, not from its `usb_channel`: smartphones hear the same mono mix as the Auracast listeners. Smartphone-only stream *k* (the hub's stream 5 + *k*) from channel 4 + *k*, the router's smartphone feed of `[phone.(k+1)]` (its `usb_channel` / `mix_with` are the router's: a change crossfades there, net_mcast sees nothing). A route change on air (`audio_hub_set_map`) reaches the smartphones with the same 20 ms crossfade; nothing restarts (same SSRC, same SDP). A broadcast whose board/slot is not an output is not streamed (log line). With 4-slot TDM buses (p4-audio's s31tdm, `audio_hub_bus_slots()` 4; 2026-10-25, the one-S31 kit's `kit_one_s31_16.ini`) board A slots 2 and 3 are feed channels 2 and 3 too (audio_hub adds bus 0 slots 2-3 to them, `hub_tdm_feed()`), so they stream from the hub's encoders and the encoder card like slots 0-1; board B slots 2-3 are on the TDM bus only and are not streamed (`board B slots 2-3 have no phone feed`). A stereo build refuses slot 2 as before (`mcast_live_feed_ch()`). A new board/slot or a broadcast disabled on air follows with the next frame (`net_mcast_apply_profile()`, "Live profile changes"). |
| Pacing | The sender task wakes on each tap notification and encodes whenever 20 ms (960 frames) are buffered, so the streams follow the P4 audio clock, not a timer (study p.33). If more than 100 ms is buffered (sender late), the oldest whole frames are skipped, RTP timestamps are advanced by the same amount, and `dropped_blocks` grows. |
| Encoder | `esp_opus_enc_*` per stream (broadcast or smartphone-only; about 39 KB each, in PSRAM): 48 kHz mono, `CONFIG_HUB_MCAST_BITRATE` (64 kbps) CBR, 20 ms, application AUDIO, FEC and DTX off, complexity `CONFIG_HUB_MCAST_COMPLEXITY` (2; the bench variant `mcastopusc5` builds 5, "Encoder complexity"). USB idle → the feed carries silence (or the routing-test tones) → encoded silence keeps apps connected. |
| RTP | `np_rtp_stream_*`: PT 96, +960 per packet, random SSRC and initial seq/ts per boot (`esp_random`). |
| Double send | `mcast.double_send`: each cycle sends the new packet plus the previous one again (i.e. every packet twice, 20 ms apart, same seq). `packets_sent` counts both copies. |
| Destinations | Broadcast *i* → `mcast.group[i]` (a zeroed entry falls back to `np_default_streams[i]`); the plan is checked with `np_mcast_check_plan()` (local scope, no 224.0.0.x MAC collision, even ports, no duplicates) — a bad plan disables multicast with a log line. |
| Socket | One UDP socket: `IP_MULTICAST_TTL` 1, `IP_MULTICAST_LOOP` 0, `IP_TOS` 0xB8, `IP_MULTICAST_IF` = the Ethernet address (set when the link comes up), `sendto(MSG_DONTWAIT)`; errors are counted per stream, never retried. |
| SAP | One SDP per stream (`o=` session id 1000+*n*, its own version: 1 at boot, +1 for every stream on a change every SDP carries (venue, P, title, `a=x-direct`), +1 for that stream alone on a change of its name, program info or language or on a resume ("Live profile changes"); `s=` Broadcast_Name, `i=` Program_Info, `a=lang` BCP-47 or omitted if unmapped, the three venue lines) to 239.255.255.255:9875 every `CONFIG_HUB_MCAST_SAP_PERIOD_S` (2 s), and immediately after every (re)connect/boot and change (only the changed stream's on a live name change). A stream paused on air sends a deletion (`0x24`) at once and with the next 2 ticks, then nothing. SDP buffer 832 bytes, SAP packet at most 856 bytes (`_Static_assert` against `NP_SAP_MAX_LEN`; 768 / 792 before the film title). |
| Venue details | `net_mcast_set_venue(wifi_name, venue_name, venue_url)` (ADR-0012, "Venue details" above), from the hub's settings (control.ini, read by p4-core at boot): NULL or `""` = the default ("Cinema Wi-Fi", "EcoFrames", "http://ecoframes.gr"), which is also what the hub announces when nobody calls it; a page's scheme in any case is sent in lowercase; a value `np_venue_ok()` refuses is replaced by its default with a warning in the log and the call returns `ESP_ERR_INVALID_ARG`. Any task, before or after `net_mcast_start()`: on air the sender task rebuilds the SDPs with the version + 1 and announces them with the next 20 ms frame. The boot log line `venue: Wi-Fi "...", name "...", page ...` shows what is announced. Not the show profile's venue (`CONFIG_HUB_VENUE_NAME`, "Cinema", the prefix of the Broadcast Names "Cinema EL" ...). |
| Ethernet | Internal EMAC + IP101 (`espressif/ip101`), pins = `ETH_ESP32_EMAC_DEFAULT_CONFIG()` (MDC 31, MDIO 52, REF_CLK in 50, TX_EN 49, TXD0/1 34/35, CRS_DV 28, RXD0/1 29/30), PHY address `CONFIG_HUB_ETH_PHY_ADDR` (1), reset `CONFIG_HUB_ETH_PHY_RST_GPIO` (51). Static IP `CONFIG_HUB_MCAST_STATIC_IP` (192.168.50.10/24, no gateway) or DHCP (`CONFIG_HUB_MCAST_USE_DHCP`). Driver installed from the core-1 task with `ETH_MAC_FLAG_PIN_TO_CORE`. The boot log names the PHY address found (`-1` = scan), the MAC (to find the P4 in a router's client list), the link speed and the IPv4 address, netmask and gateway. |
| Link loss | Link down → nothing is encoded or sent (RTP clock still advances); link up → SAP immediately, streams resume with the same SSRC. Auracast is never affected. |
| Live profile | `net_mcast_apply_profile(profile)` (hub_ctl, with every profile it makes live): names, program info, language, board/slot, a stream disabled or enabled again, a stream enabled that was not streamed (it starts), double send and SAP apply on air, touching only the streams concerned; `[multicast] enabled`, the groups of streams sent and a stream to start whose group collides wait for a restart (warning, `ESP_ERR_INVALID_STATE`, `profile_restart`). See "Live profile changes" and "Smartphone-only streams: the hub's side". |
| Enable | Profile `[multicast] enabled = true` (microSD), or `CONFIG_HUB_MCAST_FORCE_ENABLE` for bench tests. The bench variant `mcast` (`sdkconfig.variant.mcast`) sets it with DHCP and PHY address scan; without a microSD the built-in default profile streams its four broadcasts with SAP and double send on. |
| Stats | `net_mcast_get_stats()`: link/IP, packets and send errors per stream, dropped blocks, SAP count, encoded frames, encode errors, encoder µs per 20 ms cycle (avg/max), cycles over 20 ms (`cycles_over`, "Encoder complexity"), the presentation time (T, P) and the send offset (nominal, per stream, highest). The sender task also logs them every `CONFIG_HUB_MCAST_STATS_PERIOD_S` (10 s, 0 = off), with the frame (packet) rate measured against `esp_timer`: see "The stats line". With direct copies on, the `direct_*` fields at the end of `net_mcast_stats_t` (copies now, peak, cap, per stream, copy packets and send errors, messages, accepted, refused, full, expired, rate-limited, send µs per cycle) and a second log line. Smartphone-only streams 5..8 (2026-10-05): `phone_on`, `start_failed`, `phone_packets_sent`, `phone_send_errors`, `phone_direct_per_stream`, `phone_send_offset_us` at the end; `paused_streams` bits 4..7 and `streams` count them ("Smartphone-only streams: the hub's side"). |
| Direct copies (ADR-0014) | **Off by default** (`CONFIG_HUB_MCAST_DIRECT=n` and ADR-0014 point 7): then nothing changes, the same SDP, no port, no unicast. The kit setting `net_mcast_set_direct(on, max_copies, frames)` (any task, at boot or on air; 0 = the Kconfig default) turns them on: the sender task opens UDP `CONFIG_HUB_MCAST_DIRECT_PORT` (5000) on any address, adds `a=x-direct:5000` to every SDP (version + 1, announced with the next frame) and answers smartphones with net_proto's `np_direct_hub_*` ("What the hub checks"), reading at most 16 messages each time it wakes (every 5 ms) and checking expiries every 0.5 s. Each copy of 20 ms is the multicast packet itself, sent once right after it with `sendto(MSG_DONTWAIT)` from the direct port, DSCP EF; copies of 40 / 60 ms (`CONFIG_HUB_MCAST_DIRECT_FRAMES` 2 / 3, default 1) combine the last 2 / 3 frames with `np_opus_combine()` under their own SSRC and sequence numbers, and a lost frame sends the waiting ones early. Turned off on air: `STOPPED off` to every smartphone, the port closes, the SDPs lose the line (version + 1). The cookie key is random at every start (`esp_fill_random`). Limits: `CONFIG_HUB_MCAST_DIRECT_MAX_COPIES` (250 since the bench's load re-run of 2026-09-30, also the table size, allocated when first turned on), `CONFIG_HUB_MCAST_DIRECT_PER_ADDRESS` (1), `CONFIG_HUB_MCAST_DIRECT_RATE_SOURCE` (5 messages/s from one address, bursts of twice that: net_proto's `rate_source` / `burst_source`; only the load build raises it). **Sending:** `CONFIG_HUB_MCAST_DIRECT_BATCH` (on by default since the bench's comparison, 2026-09-30: 17 µs a copy) sends the copies of a packet in one call into lwIP's task; off, one `sendto()` per copy (54 µs) ("What a copy costs on the P4"). When the Ethernet send queue is full (the copies go out faster than the wire takes them) the sender waits 20 µs and tries again, for at most 4 ms per 20 ms cycle (`waited` in the stats line); after that the copy counts as a send error. **ARP:** a copy per smartphone needs an lwIP ARP entry per smartphone; lwIP's table holds 10 by default (`ARP_TABLE_SIZE`, not a Kconfig option), which would make every copy beyond 10 smartphones send an ARP broadcast first. net_mcast's `CMakeLists.txt` therefore sets `ARP_TABLE_SIZE` = the cap + 32 **for the whole build** (282 by default, about 7 KB), and `net_mcast.c` checks it at compile time. Bench builds: `-Variant mcast,mcastdirect,rev_lt_v3` (on, as in a show otherwise) and `-Variant mcast,mcastload,rev_lt_v3` (the load test: 400 copies, 255 of them to one address, 500 messages/s from one address, a receive queue of 32 messages on the direct port instead of lwIP's 6); added to the load build for the comparison: `mcastbatch` (the batch path with 30 Ethernet send buffers, as compared) and `mcastlock` (lwIP core locking, 30 send buffers). |
| Presentation time (ADR-0015) | **Not announced by default** (ADR-0015 point 7: the SDPs as before). `net_mcast_set_presentation(t_ms)` (any task, at boot or on air; p4-core passes the show profile's T) makes every SDP carry `a=x-presentation:P` with P = T − O rounded to ms, O = `NET_MCAST_SEND_OFFSET_US` (net_mcast.h: 6.5 ms Opus lookahead + 20 ms frame + `CONFIG_HUB_USB_TARGET_MS` − 5 ms + `CONFIG_HUB_MCAST_SEND_WAIT_US`, 32 ms with the defaults, so T 500 announces P 468; 40 ms with the 8-channel card's
16 ms FIFO cushion, `usbauto` and `usb8`, so T 500 announces **P 460**). A changed P rebuilds the SDPs (version + 1) and announces them with the next frame; T 0 removes the line; T at or below O announces nothing (a warning); T above 5000 is refused. Boot log: `presentation time: not announced (...)` or `presentation time: T 500 ms, announced P 468 ms (...)`. **Measured:** the tap stamps every 5 ms block (frame count and `esp_timer` time, a 64-entry ring); the sender finds the stamp of the block holding each frame's last sample and times each stream's `sendto()` from it; O per stream = 21.5 ms + the USB FIFO level (`audio_hub_get_stats().fifo_us`, read once a second) + that time (the `offset:` line, `net_mcast_stats_t.send_offset_us[]`). Not in the measurement: the audio task's work before the feed tap (router, a few hundred µs). The four streams are encoded and sent one after another, so the later streams leave a few ms later; with direct copies each stream's copies go out before the next stream is encoded, so later streams (and the last copies of a stream) leave later by the copies' sending time too (batch path: about 17 µs a copy). The hub's own outputs (Auracast, local output) are held to T by audio_hub's delay line (p4-audio), not by net_mcast. |
| Film title | **None by default** (no line, the SDPs as before). `net_mcast_set_title(title)` (any task, at boot or on air; hub_ctl passes the film of the player's now-playing report, NULL or `""` = none) cleans the title in the caller's task (`mcast_title_prepare()`: `np_title_clean()`, at most 160 bytes) and copies it under a spinlock; the sender task takes it with the next 20 ms frame (`mcast_title_follow()`): a changed title rebuilds the SDPs with `a=x-title` (version + 1) and announces them at once. RAM only. With direct copies on, `np_direct_hub_t.announce` is set: copies that ask (flag bit 0) get their stream's SAP packet from the direct port, `np_direct_hub_announce()` once per 20 ms frame with the SAP period as its period (at most 3 copies per frame at the cap of 250), only while SAP is on. SDP buffer 832 bytes (the largest SDP is 802), SAP packet at most 856. |
| Laptop-encoded streams (ADR-0023) | **Off by default** (`CONFIG_HUB_MCAST_LAPTOP=n`): no port, every stream encoded by the hub, the same packets. On: the hub encodes the first K streams sent and takes the rest from the laptop's frames on UDP 5100, placed on the tap's clock and sent with the nominal send offset ("Laptop-encoded streams") |
| Film audio plan (ADR-0025) | **Quality steps on** (`CONFIG_HUB_MCAST_QUALITY_STEPS`, our ADR): per plan the hub encoders' bitrate by the streams the hub encodes (128 / 96 / 64 kbit/s) or `[multicast] quality`, the airtime guard (`CONFIG_HUB_MCAST_AIRTIME_LIMIT_PCT` 30: single send first, then one step down), the overload guard during a film (one step per overloaded second, then shedding at 64), `esp_opus_enc_set_bitrate()` at a frame boundary (`src/mcast_quality.c`). Up to sixteen streams (`STREAMS` 16): 9..16 have no hub feed and are set up only with the laptop input (else `start_failed`, "no hub feed"). The stream buffers (about 3.5 KB each) live in PSRAM. Above `CONFIG_HUB_MCAST_ENC_CORE1_MAX` (5) hub-encoded streams, the later ones are encoded by the task `mcast_enc0` on core 0 at `CONFIG_HUB_MCAST_ENC_CORE0_PRIO` (5, below the audio path; created when first needed), the sender sends them after its own; a job not done within the cycle loses those frames (`core0 ... late`). Stats additions `enc_kbps` ... `send_offset_all_us[16]` ("Status: what hub_ctl reads") |
| Captions (ADR-0026) | **Off by default** (`CONFIG_HUB_MCAST_CAPTIONS=n`). On: up to 8 caption sessions from `net_mcast_caption_set()`, their SAP, the carousel (25 pieces/s), the timeline from `net_mcast_caption_position()` placed on the tap index, live cues, and the push to direct copies that ask ("The hub's side: captions"); `src/mcast_captions.c` |
| Encode only what sounds (ADR-0028) | **Off by default** (`CONFIG_HUB_MCAST_SHARE_SLEEP=n`). On: streams with bit-identical frames share one encoder, digital silence sleeps (the pre-encoded silence frame), the load governor (margin `CONFIG_HUB_MCAST_LOAD_MARGIN_PCT` 70) replaces the overload guard's trigger ("Encode only what sounds", "The hub's side" there); `src/mcast_sound.c`, `src/mcast_governor.c`. The load (`load_cycle_pct`), every stream's `sound_all` and `frames_lost` in every build |
| Chip revision | `idf_component.yml` selects esp_audio_codec `~2.6.2` for P4 ≥ v3.0 and `~2.5.0` when `CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y` (component-manager `matches` with `$CONFIG{}`), because ≥ 2.6 refuses older P4 chips. |

Required sdkconfig lines (fw-p4-hub): `CONFIG_LWIP_TCPIP_TASK_AFFINITY_CPU1=y` (lwIP on core 1, study p.34).

## The DHCP guard

p4-mcast/dhcp-guard, 2026-10-26; DHCP builds only (`CONFIG_HUB_MCAST_USE_DHCP`, the bench's `mcast` variant). Static
builds have nothing to wait for and are unchanged. `src/mcast_dhcp.c` (pure, `test/test_mcast_dhcp.c`), the glue in
`net_mcast.c` (`dhcp_guard`, once per pass of the sender's loop, at least every 100 ms).

**What the bench saw** (step 4 part B2, cycle 8): after a reset of
all three boards the link came up (100 Mbps full duplex, 4.44 s after boot) but no address came in the 27 s watched
(`stats: link up, no IP yet` at 14 and 24 s); 34 other boots had the router's address 3.1-3.2 s after link up (one
1.1 s), 15 hub-only resets 2.9 s. No E or W line from esp_netif or lwIP in that boot.

**What ESP-IDF's DHCP client does** (ESP-IDF 188e3e55, read only):

- The Ethernet glue starts it at link up (`esp_netif_action_connected`: `esp_netif_up`, then `esp_netif_dhcpc_start`
  -> `dhcp_start` -> the first DISCOVER at once, while the switch port may still be settling).
- DISCOVER repeats (`DHCP_REQUEST_BACKOFF_SEQUENCE`, `components/lwip/port/include/lwipopts.h`): after 0.5, 1, 2, 4 s,
  then every 4 s for ever; a REQUEST without an answer is sent again up to 5 times, then the client starts over. The
  usual 3.1 s fits the DISCOVER at 1.5 s answered, plus the ARP check below (2 probes, 0.5 s each); the 1.1 s boot had
  the first DISCOVER answered. So a client that sends and hears cannot stay 27 s without an address unless the server
  stays silent or its answers never arrive.
- **One way to stop for good:** the bench builds use `CONFIG_LWIP_DHCP_DOES_ARP_CHECK`. After the ACK the client is in
  state `checking` and ESP-IDF's `port/acd_dhcp_check.c` sends an ARP probe for the offered address; when
  `etharp_query()` fails (no buffer, or the EMAC refuses the frame) `send_probe_once()` returns **without arming its
  500 ms timer**: no timer, no state change, no further DHCP packet. The client then sits in `checking` until it is
  stopped.
- **One way to lose the news:** esp_netif posts `IP_EVENT_ETH_GOT_IP` with a zero timeout; with the default event
  queue (32) full it is dropped (`E esp_netif_lwip: dhcpc cb: failed to post got ip event`), the interface has the
  address, net_mcast and hub_web wait for ever, and lease renewals never post it again. Not cycle 8 (no E line).
- Left over: the router not answering, or our receive path deaf after this link-up. The new lines tell these apart.

**The guard:** with the link up and no address for `CONFIG_HUB_MCAST_DHCP_GUARD_S` (8 s) since the link came up, the
address was lost or the last restart, net_mcast first looks at the interface: an address there (the lost event) is
taken, never restarted (`W DHCP: the interface has a.b.c.d but its 'got address' event never came: address taken, no
restart`). Otherwise the client is stopped and started again (`esp_netif_dhcpc_stop` + `esp_netif_dhcpc_start`: a fresh
DISCOVER, out of a stuck `checking`), at most `CONFIG_HUB_MCAST_DHCP_GUARD_MAX` (15) times per wait (2 minutes); then
one line says so and lwIP's own DISCOVER every 4 s goes on until the link goes down and up or an address comes. A link
with its address is never touched; a link down stops the wait (no restart without a link), a new link-up starts a new
wait with its own timer and cap. A long stall of the sender gives one restart, timed again from it. Times are
ms of `esp_timer` taken as signed differences: an event stamped just after the sender read the time counts 0 ms.

**The lines** (W unless noted):

```
I net_mcast: stats: link up, no IP yet (dhcp selecting, tries 7, 23.4 s since link up, restarts 2) | pkts/err ...
W net_mcast: DHCP: no address 8.0 s after link up (client checking, tries 2): DHCP client restarted (restart 1 of at most 15 in this wait, 1 since boot)
W net_mcast: DHCP: still no address 128.0 s after link up, 15 restarts (client selecting, tries 9): no more restarts in this wait, the client keeps asking every 4 s
I net_mcast: DHCP: address 3.1 s after link up (0 restart(s) in this wait, 0 since boot)
I net_mcast: DHCP: address 9.5 s after the address was lost (1 restart(s) in this wait, 1 since boot)
```

The "address after" line follows the `IPv4 address ...` line in every DHCP boot. `dhcp <state>` and
`tries` are lwIP's (`struct dhcp`, read in lwIP's task, only while there is no address): `selecting` with tries
climbing = DISCOVERs go out and no OFFER comes back (router, cable, or our receive side); `requesting` = offers come,
no ACK; `checking` with tries frozen at 1-2 = the ARP check hole above; `none` = no client (not started). After a
restart without an address esp_netif's IP-lost timer (120 s after the last restart) may log `IPv4 address lost`
although there was none: harmless.

**Provoking a miss on the bench:** boot the hub with the Ethernet cable out and plug it in after 20 s (the wait starts
at link up: the address 3 s later, `DHCP: address ... (0 restart(s)`); turn the router's DHCP server off (or block
UDP 67/68 on the switch) during a hub reset and back on after 20 s: `stats` shows `selecting` with tries climbing,
restart lines every 8 s, and `DHCP: address ... after link up (2 restart(s) ...)` within about 3 s of the server
coming back; pull the cable for 2 s: esp_netif drops the address at link down and asks again at link up, so a new
wait, the address about 3 s after link up, no restart. The `checking` hole cannot be provoked from outside; if a bench boot shows `client checking` in a
restart line, the guard fixed that boot.

**Not done, on purpose:** `CONFIG_LWIP_DHCP_RESTORE_LAST_IP` stays off. It would write the address to NVS (flash)
whenever a new one arrives and erase it at every `esp_netif_dhcpc_stop` (each guard restart), against the rule of no
flash writes on air, and it only asks the server for the old address (INIT-REBOOT): with a silent server it gives
nothing, with an answering one it saves about one DISCOVER round (under a second). For shows the answer is an address
that does not depend on a server: a static one from the venue's settings, asked of sdstore as `control.ini`
`[venue]` keys; not read until that contract lands. (Landed the
same day: "The hub's address" below.)

## The hub's address

Contract addition, p4-mcast/hub-address 2026-10-26 (decision about 19:40 "fixed hub address to settings";
stacked on sdstore's contract/microsd-venue-hub-address). The operator chooses a fixed hub address in the admin app's
settings; sdstore keeps it in `control.ini` `[venue]` (`hub_address`, `hub_netmask`, `hub_gateway`, `hub_dhcp`,
`hub_dhcp_wait`: docs/storage.md "The hub's address", read once at mount, never written on air); p4-core hands it to
net_mcast at boot; net_mcast brings Ethernet up with it. **With nothing set the hub behaves exactly as before**: a DHCP
build asks DHCP with "The DHCP guard", a static build takes `CONFIG_HUB_MCAST_STATIC_IP` (192.168.50.10/24). Pure part
`src/mcast_addr.c` (`test/test_mcast_addr.c`), the glue in `net_mcast.c` (`eth_init`, `eth_event`, `addr_tick` once per
pass of the sender before `dhcp_guard`).

**The rule (net_proto, `np_hub_addr_ok` / `np_hub_addr_fault`, vectors key `hub_address`)**, the same as sdstore's
`hub_storage_hub_addr_ok()` (checked: 20 million random and structured triples, no difference): the address not
`0.x.x.x`, `127.x.x.x`, `169.254.x.x`, `224.0.0.0` and above, nor the subnet's network or broadcast address; the mask
contiguous, `255.0.0.0` to `255.255.255.252` (/8 to /30); the gateway `0.0.0.0` (none) or, with the same range rule, an
address of the subnet that is not its network or broadcast address and not the hub's. Checked in this order: the
address's range (`ip`), the mask (`netmask`), the address against the mask (`ip`), the gateway (`gateway`). net_proto
takes addresses in its host order (`NP_IPV4`); hub_storage and esp_netif in network byte order. An app that offers the
setting checks the same rule with the vectors (sap_listen's twin `hub_addr_fault()`).

**The API (`net_mcast.h`, `NET_MCAST_HUB_ADDRESS`):**

- `net_mcast_set_address(ip, netmask, gw, dhcp, dhcp_wait_s)`: the five values as `hub_storage_venue_t` carries them
  (`hub_ip`, `hub_netmask`, `hub_gw` in network byte order, `hub_dhcp` `NET_MCAST_ADDR_DHCP_OFF` 0 / `_FIRST` 1,
  `hub_dhcp_wait_s`), called once at boot after the microSD mount and before `net_mcast_start()` (Ethernet starts in
  the sender task right after it), only when `hub_addr_src` is SET. `ip` 0 = not set (ESP_OK, the build's way). A
  refused setting (the rule above, `dhcp` not 0/1, `first` with a wait outside 2..120 s): the build's way, one W line
  naming the key, `ESP_ERR_INVALID_ARG`, status `refused`. After Ethernet started: `ESP_ERR_INVALID_STATE`, nothing
  changes. Any task, never blocks, never writes flash.
- `net_mcast_get_address(&a)` for the control API's `status.network` (p4-ctl): `net_mcast_addr_t` with `mode`
  (`build` | `dhcp` | `fixed` | `dhcp_first`, `net_mcast_addr_mode_name`), `from` (where the address in use came
  from: `none` | `dhcp` (a lease) | `setting` (the fixed address) | `build`, `net_mcast_addr_from_name`), `fell_back`,
  `ip` / `netmask` / `gw` in use (host order, as `net_mcast_stats_t.ip_addr`; 0 with `from` none; `gw` 0 = none),
  `since_ms` (when that address came into use, ms since boot), the setting `set_ip` / `set_netmask` / `set_gw` (or the
  build's static address in `build`), `dhcp_wait_s`, `fallbacks` and `late_leases` (since boot), `refused`. Any task,
  never blocks.

**The modes:**

| Mode | At boot | Link up | No lease | Link down |
|---|---|---|---|---|
| `build` (nothing set, static build) | DHCP client stopped, the build's address set | the address in use at once (`from` build) | (none asked) | no address; the same one at the next link-up |
| `dhcp` (nothing set, DHCP build) | DHCP client left to the Ethernet glue | DHCP; "The DHCP guard" | the guard restarts the client | esp_netif drops the lease and asks again at the next link-up |
| `fixed` (`hub_dhcp = off`) | DHCP client stopped, the set address set | in use at once (`from` setting); the guard never runs | (none asked) | no address; the same one at the next link-up (esp_netif keeps a static address over link changes) |
| `dhcp_first` (`hub_dhcp = first`) | DHCP client left to the glue (also in a static build) | DHCP first, the guard runs while DHCP is wanted | **`hub_dhcp_wait` s** (default 8) after the link came up, or after a lease was lost with the link up: the interface checked once more (a lease whose event was lost is taken), then the DHCP client stopped and the set address taken (`from` setting, `fell_back`) **until the next link-up**: no guard, no restart; a lease that still arrives (its event queued before the stop) is ignored with one line; an "address lost" event keeps the fixed address | after a fallback the client is started again (it re-inits on the down interface), so **the next link-up asks DHCP first again**, with a new wait |

At the same moment the fallback comes before the guard (with the defaults both are due 8 s after link up: the
fallback wins, no restart). With a longer wait the guard restarts the client every 8 s until the fallback (wait 20 s:
restarts at 8 and 16 s, the fallback at 20 s). The wait counts signed ms of `esp_timer` like the guard. The sender's
fallback and the event handler's link-down run one after the other (a mutex), so a link-down between the decision and
the calls cannot leave the client stopped at the next link-up.

**The lines** (net_mcast; W unless noted):

```
I net_mcast: IP101 at PHY address 1, MAC .., address fixed 192.168.50.10 (setting)          (nothing set: "address DHCP" / "address static 192.168.50.10" as before)
I net_mcast: hub address: fixed 192.168.50.10 netmask 255.255.255.0 gateway none (setting), no DHCP
I net_mcast: hub address: DHCP first, then 192.168.50.10 netmask 255.255.255.0 gateway none (setting) after 8 s without a lease
I net_mcast: hub address: DHCP (build)                                                     (nothing set, DHCP build)
I net_mcast: hub address: 192.168.50.10 netmask 255.255.255.0 gateway none (build)         (nothing set, static build)
W net_mcast: hub address: no DHCP lease 8.0 s after link up: fixed address 192.168.50.10 netmask 255.255.255.0 gateway none (setting) until the next link-up (fallback 1 since boot)
W net_mcast: hub address: DHCP lease 192.168.1.37 came after the fallback: ignored, the fixed address 192.168.50.10 stays until the next link-up
I net_mcast: hub address: link down: DHCP first again at the next link-up (the fixed address after 8 s without a lease)
W net_mcast: hub address 192.168.50.0 netmask 255.255.255.0 gateway 0.0.0.0, dhcp 0 wait 0 s: hub_address refused (docs/multicast.md "The hub's address"): the build's address used
I net_mcast: stats: link up, no IP yet (dhcp selecting, tries 3, 4.0 s since link up, restarts 0); fixed address in 4.0 s | ...
I net_mcast: stats: link up, ip 192.168.50.10 (setting) | ...                              (fixed / dhcp_first only; nothing set: "link up, ip a.b.c.d" as before)
```

**The boot call (p4-core's hub_app):** after `hub_storage_start()` and
`hub_storage_get_venue(&v)`, before `net_mcast_start()`: `if (v.hub_addr_src == HUB_STORAGE_VENUE_SET)
net_mcast_set_address(v.hub_ip, v.hub_netmask, v.hub_gw, v.hub_dhcp, v.hub_dhcp_wait_s);` (both behind
`#if defined(HUB_STORAGE_VENUE_HUB_ADDRESS) && defined(NET_MCAST_HUB_ADDRESS)`). hub_storage mounts at about 1.7 s,
Ethernet starts at about 2.8 s.

**Bench check** (only with our go-ahead in the bench window; a DHCP bench build and a router): (1) nothing set:
the boot log as before plus `hub address: DHCP (build)`; (2) `hub_address = 192.168.50.10`, `hub_dhcp = off` with the
router on another subnet: `hub address: fixed ...`, `stats: link up, ip 192.168.50.10 (setting)` at once after link up,
a smartphone on the same subnet hears the streams, no `DHCP:` line ever; cable out and in: the same address within 1 s;
(3) `hub_dhcp = first`: with the router's DHCP on, its lease about 3 s after link up and no fallback line; with the
router's DHCP off, `hub address: no DHCP lease 8.0 s ...` and the streams from the set address; cable out and in with
the DHCP back on: `link down: DHCP first again ...` then the lease. Tested on the PC only: host tests
`test_mcast_addr` (15 tests: every mode, link down and up in each, a lease after the fallback, the guard quiet in fixed
mode and after the fallback, a long wait with guard restarts first, a lost lease, a lost event, the rule's cases, the
clock's wrap, the lines) against a model of ESP-IDF 188e3e55's DHCP client (esp_netif_lwip.c, esp_netif_handlers.c);
`net_proto` `test_hub_addr_rule` and the vectors; -fsyntax-only of `net_mcast.c` with a DHCP and a static sdkconfig.

## The stats line

With `CONFIG_HUB_MCAST_STATS_PERIOD_S` = 10 (default) the sender task logs on the console (H1 "Type-C UART"):

```
I (60123) net_mcast: stats: link up, ip 192.168.1.37 | pkts/err s1 1000/0 s2 1000/0 s3 1000/0 s4 1000/0 | rate 50.00/s, avg 50.000/s = 48000.1 Hz | dropped 0 | sap 20 | enc_err 0 | enc us avg 5020 max 5500 (max since boot 7560) | over 0 (since boot 0, longest 5512 us)
```

A P4 whose audio clock runs 1.8 % slow (as at L1) shows `rate 49.10/s, avg 49.099/s = 47135.3 Hz RATE!`.

| Field | Meaning | Healthy |
|---|---|---|
| `link up, ip ...` | Ethernet link and the P4's IPv4 address. Other states: `Ethernet not started` (driver or PHY failed: see the boot log), `link down` (cable, router port), `link up, no IP yet` (DHCP not answered; DHCP builds since 2026-10-26 add `(dhcp <state>, tries n, s s since link up, restarts r)`: "The DHCP guard"; `dhcp_first` adds `; fixed address in s s`, "The hub's address"). With a hub address set (`fixed`, `dhcp_first`) the address is followed by where it came from: `link up, ip 192.168.50.10 (setting)` or `(dhcp)` | link up with an address |
| `pkts/err sN a/b` | RTP packets handed to lwIP / `sendto()` failures of stream N since boot, both copies counted; ` paused` after a stream whose broadcast was disabled on air ("Live profile changes") | `a` grows by 1000 per line with double send (50 frames/s × 2 × 10 s), 500 without; `b` stays 0 |
| `rate r/s, avg a/s = f Hz` | 20 ms frames taken from the broadcast feed per second, timed by `esp_timer` (the P4's crystal): `r` since the last line, `a` since the first frame, `f` the audio clock that `a` implies (`a` × 960). One frame is one packet per stream, so while the link is up `r` is the distinct packet rate a smartphone gets (`sap_listen`'s and `lsn_cli`'s `pkt/s`). Frames also count while the link is down: `r` measures the P4's audio clock, not the network. `RATE!` when `r` is off 50 by more than 0.5 % | `rate 50.00/s` (± 0.01), `avg` 50.000 ± 0.005 and `f` 48000 ± 5 Hz after a few minutes (100 ppm: the P4's and the laptop's crystals), no `RATE!`. A slow or fast clock (USB sound card clock recovery, APLL or I2S settings) goes to p4-audio / p4-usb with the line; listeners then run out of or pile up audio (`late`, buffer steps) |
| `dropped` | 5 ms blocks not streamed (tap ring full or sender more than 100 ms late; `net_mcast_stats_t.tap_overruns` and `late_blocks` hold the two parts since 2026-10-08). The tap accepts audio only once the sender task runs, so Ethernet bring-up (PHY scan, several seconds) is not counted (it was: 804 at L1). Until 2026-10-08 it grew by 16-20 with every stats line, idle or playing: the sender wrote these lines to the 115200-baud console itself and waited 77-211 ms for them (ADR-0028 I2, finding 3); since then the task `mcast_log` writes them (below) | 0, and constant |
| `sap` | SAP announcements sent since boot | grows by 5 per stream per line (20 with four streams, 40 with eight; every 2 s) |
| `enc_err` | Opus encode failures (each one loses a sequence number) | 0 |
| `enc us avg / max` | time to encode and send all streams per 20 ms cycle, on core 1: average of the last second, maximum since the last line, maximum since boot | the budget is 20000 µs; record the numbers (Opus load). Average above 10000 µs: lower `CONFIG_HUB_MCAST_COMPLEXITY`. **Measured at L1** (4 streams of silence, complexity 2, chip v1.3 with esp_audio_codec 2.5, 2026-09-28): avg 5020-5054 µs, max per line 5500-5541 µs, max since boot 7565 µs, i.e. about 25 % of core 1; programme audio (voice, music) still to be measured |
| `over n (since boot m, longest x us)` | 20 ms cycles whose whole work (encode and send every stream, plus the direct copies) took longer than 20 ms: since the last line, since boot (`net_mcast_stats_t.cycles_over`); the longest cycle since the last line (`enc us` + `send us` of the same cycle). Wall-clock time, so time taken by higher-priority tasks on core 1 (lwIP, the Ethernet receive task) counts (added 2026-10-02, "Encoder complexity") | `over 0`; `longest` well below 20000 |
| `q k kbit/s reason air a %` | the hub encoders' Opus bitrate now and why (`cpu`: the plan's step or the overload guard; `airtime`: the airtime guard lowered it; `forced`: `[multicast] quality`; `build`: no quality steps), the plan's multicast airtime estimate; ` single` when the airtime guard sends each packet once, ` OVER` when the plan stays above the limit at 64 kbit/s, ` shed n` frames shed by the overload guard since boot (added 2026-10-07, ADR-0025, "Film audio plan"); before `air` ` card n x k kbit/s` (the plan's streams from the encoder card and the bitrate asked of it) and after the percentage ` at r Mbit/s` (the venue's multicast rate, when not 6) (added 2026-10-25) | `q 128 kbit/s cpu air 26.2 %` with the four broadcasts; never `shed`; the kit's sixteen card streams at 24 Mbit/s: `q 128 kbit/s cpu card 16 x 128 kbit/s air 20.6 % at 24 Mbit/s single` |
| `core0 n enc us avg a max m late l` | only once the core-0 encoder ran: the streams it encoded in the last frame, its encode time per frame (average and maximum since the last line) and the frames it did not finish within the cycle since boot (added 2026-10-07) | `late 0`; `max` well below 20000 |

**The IGMP querier's line (2026-10-29, ADR-0038; only in a build with `CONFIG_HUB_NET_IGMP_QUERIER`, variant
`querier`):** after the `cost:` line, `querier: active (sent 14) | heard 0` / `querier: standby (heard 192.168.1.1, 12 s
ago) | heard 3` / `querier: standby (none heard yet, 240 s) | heard 0` / `querier: off | heard 0`. net_mcast starts the
querier (hub_net, network.md "The IGMP querier") once, when it applies its first address. Healthy on a
network without a querier: `active`, `sent` grows by one every 125 s; on one with a querier: `standby` with that
querier's address and `heard` growing.

**Who writes the lines (2026-10-08, ADR-0028 I2):** the console is a UART at 115200 baud (about 11.5 bytes per ms) and
ESP_LOG waits until a line is out, so the sender task only formats its periodic lines (`stats:`, `offset:`, `direct:`,
`laptop:`, `bench:`, `captions:`, and the `quality`, `overload`, hand-off, alarm, live-profile and caption lines it
logs while running) into an 8 KB ring; the task `mcast_log` (core 1, priority 1, below everything) writes them. A full
ring drops a line instead of waiting (`log_lines_lost`). The lines look as before; their timestamps are when they were
written, up to a few hundred ms after the sender made them.

Once frames are encoded an `offset:` line follows (ADR-0015, "Presentation time"):

```
I (60123) net_mcast: offset: ms s1 31.4 s2 32.6 s3 33.9 s4 35.1 (lowest, last second; highest since the last line 38.2) | fifo 8.0 ms | nominal 32.0 ms | P 468 ms (T 500)
```

| Field | Meaning | Healthy |
|---|---|---|
| `sN o` | the hub's send offset O of stream N: from a sample entering over USB to its packet leaving (Opus lookahead 6.5 ms + the 20 ms frame + the FIFO level − 5 ms + the measured time from the feed tap of the frame's last block to `sendto()`), the lowest of the last second (the fastest packets, which set the smartphones' anchor); `-` if no packet of that stream was timed | about 30-36 ms, s1 lowest, each later stream about 1.3 ms more (one Opus encode), plus the copies' sending time with direct copies |
| `highest ... since the last line` | the highest O of any stream since the last line | a few ms above the `sN` values; far above: the sender task was late (see `enc us max`) |
| `fifo` | audio_hub's USB FIFO level at the last reading (it holds `CONFIG_HUB_USB_TARGET_MS`, 8 ms); 0 while the laptop sends no audio (then O is not meaningful) | near 8 while the laptop plays |
| `nominal` | the O used to compute P (`NET_MCAST_SEND_OFFSET_US`) | within about 2 ms of the middle streams' `sN`; else set `CONFIG_HUB_MCAST_SEND_WAIT_US` from the measurement |
| `P p ms (T t)` | the announced presentation time and the T it came from; `P not announced` without a T (the default), `(T too small)` for a T at or below O | as the show profile says |

With direct copies on (ADR-0014) a further line follows (never while they are off):

```
I (60124) net_mcast: direct: copies 3 (peak 4, cap 250) s1 1 s2 2 s3 0 s4 0 | pkts/err 1500/0 | msgs 40 ok 5 refused 0 (full 0) expired 1 limited 0 | send us avg 90 max 160 (max since on 410) | per copy 30 us | waited 0 | sap 15
```

| Field | Meaning | Healthy |
|---|---|---|
| `copies n (peak p, cap c) sN k` | smartphones with a copy now, the most at once since they were turned on, the cap; copies per stream | as many as smartphones listening; `peak` below `cap` (else smartphones got `full` and play the multicast) |
| `pkts/err a/b` | copy packets handed to lwIP / `sendto()` failures since they were turned on | `a` grows by 50 per copy per second (20 ms packets), `b` stays 0. Errors: the Ethernet send queue was full (the bench load test finds the limit) |
| `msgs`, `ok`, `refused (full)`, `expired`, `limited` | messages received on the direct port, new copies, refusals (of them `full`), copies stopped without `STOP` (8 s without a renew), messages dropped by the rate limits | `msgs` grows by one per smartphone every 2 s; `limited` 0; `expired` only when smartphones leave without `STOP` (or lose the Wi-Fi) |
| `send us avg / max` | time to send all copies per 20 ms cycle on core 1 (not included in `enc us`): average of the last second, maximum since the last line, maximum since turned on | the encoders take about 5000 µs of the 20000 µs budget (L1): the copies may take up to about 10000 µs |
| `per copy n us` | `send us avg` / copies now (0 without copies) | **measured on the kit (2026-09-30, load re-run, 250 copies): 17 µs with the batch path (the default), 54 µs with one `sendto()` per copy, 37 µs with lwIP core locking** |
| `sap n` | SAP announcements sent to copies that asked for them (flag bit 0, "Film title") since boot | grows by one per such copy every 2 s; 0 when no app asks (older apps) |
| `waited n` | times the Ethernet send queue was full and the sender waited 20 µs for it, since turned on | 0 with one `sendto()` per copy (it is slower than the wire). With `mcastbatch` / `mcastlock` it grows when more copies of one stream go out than the send queue holds (30 frames) plus what the wire takes meanwhile; send errors stay 0 |

## Encoder complexity

`CONFIG_HUB_MCAST_COMPLEXITY` (Opus, 0-10) is 2. With the USB input fixed (p4-usb, bench round 2 on 233ff16) the
smartphone stream is as clean as the encoder allows. A 1 kHz tone at -38 dBFS measures THD+N **-39.1 dB** on the kit's EL
stream. ffmpeg's libopus on the PC (64 kbit/s CBR, 20 ms frames; 2026-10-02) gives **-39.6 dB at 2**, -39.2
at 3, -39.2 at 4, **-45.5 at 5** and -51.3 at 10. So 3 and 4 buy nothing, and 5 is the step.

**Why 5, from the code.** At 64 kbit/s mono the encoder runs CELT only. libopus 1.5.2 (`celt/celt_encoder.c`)
turns on CELT's pitch prefilter only when `st->complexity >= 5`. The prefilter is a comb filter on the pitch period:
`run_prefilter()` with `pitch_downsample()`, `pitch_search()` and `remove_doubling()`. Complexity 4 adds only the
two-pass coarse energy, and 3 only the spreading decision. The hub does not build libopus from source. It links
Espressif's prebuilt `esp_audio_codec`, a fixed-point libopus (`opus_get_version_string()` = "libopus
unknown-fixed"). Its P4 library makes the same check. In `celt_encode_with_ec()`, the prefilter's `enabled` ends in
`lw a5,24(st); slti a5,a5,5`: `complexity` sits at offset 24 of the encoder state, after `disable_pf` at 20 (read
with `riscv32-esp-elf-objdump` from `esp_audio_codec` 2.6.2 and 2.5.0 `lib/esp32p4/libesp_audio_codec.a`, p4-mcast,
2026-10-02; the kit, chip v1.3 with `rev_lt_v3`, links 2.5.0).

**What it costs (estimated, not measured).** The pitch search adds about 85 000 multiply-adds per stream and 20 ms
frame: a 240 × 244 correlation at a quarter of the rate, a few lags at half the rate and the doubling check. That
code is plain C (`celt_pitch_xcorr_c`), so it costs roughly 0.5-1 ms per stream on the P4, which is **2-4 ms per
20 ms for four streams**. Today at 2: `enc us avg` about 5800 and `max` about 8400 (four streams, programme audio,
kit, 2026-10-02). Expected at 5: avg about 8000-10000, max about 10500-12500.

**What shares core 1** (read from the code, 2026-10-02):

| Task | Priority | What it does |
|---|---|---|
| lwIP `tcpip` | 18 (`CONFIG_LWIP_TCPIP_TASK_AFFINITY_CPU1`) | every packet in and out; with `CONFIG_HUB_MCAST_DIRECT_BATCH` (the default) it writes the direct copies while the sender waits (`send us`) |
| Ethernet receive (EMAC) | 15 (pinned to the sender's core) | incoming frames: smartphones' renewals, ARP, the laptop |
| **net_mcast sender** | **8** (`CONFIG_HUB_MCAST_TASK_PRIO`) | every 20 ms, for each stream: encode, send (twice with double send), its copies; SAP every 2 s; the direct port's messages |
| kit speaker `mon_out` | 4 | the monitor speaker's playback (I2S DMA 20 ms + a 10 ms cushion) |
| touchscreen UI (LVGL) | 3 (`CONFIG_HUB_UI_TASK_PRIORITY`) | drawing, touch, the meters |
| `sd_log` | 3 | the microSD log writer |
| console, hub_web, `hub_mon` (hub_ctl: either core) | 2 | UART console, web app, audio monitor, control |

Core 0 has USB audio, the audio task (23), I2S and the UART links to the S31s (study p.34).

So the UI **cannot make the encoders late**. It runs below the sender and only gets the time the sender leaves.
A higher complexity makes the UI (and the kit speaker's task) wait longer. Only lwIP and the Ethernet receive task
can stretch a sender cycle. The touchscreen still matters for the measurement: LVGL draws into frame buffers in
PSRAM, which competes with the encoders for the cache and PSRAM, so `enc us` must be read with the screen busy.

**How an overrun shows.** A cycle whose work takes more than 20 ms makes the next frame start late. The waiting
frames stay in the ring and are sent back to back, so packets leave late but none is lost. This shows as `over` in
the stats line (counted since 2026-10-02, "The stats line"), as `longest` above 20000, and on the `offset:` line as
a `highest since the last line` more than the usual few ms above `sN`. Whole frames are dropped only when the sender
falls more than 100 ms behind: `dropped` then grows by 4 per frame, and every stream loses that frame (receivers
conceal it).

**Bench build:** `tools\idf.ps1 fw-p4-hub -Variant mcast,mcastdirect,usbauto,mcastopusc5,rev_lt_v3 build`.
`sdkconfig.variant.mcastopusc5` sets complexity 5; everything else is the kit's bench build. Never a show build
until it passes; the Kconfig default stays 2 until a READY changes it.

**Pass rule** (all of the following, in one run of at least 10 minutes):

1. Four streams on air, with the laptop playing programme audio (a film with speech and music; silence encodes
   faster), double send as in the show profile, direct copies on with every device the bench has
   (`sap_listen --direct`, the two smartphones), and the kit speaker playing a broadcast.
2. The touchscreen in use the whole time, if the kit has a panel: switch tabs every few seconds with the meters
   moving. Without a panel (the kit had none on 2026-10-02) the UI's share is not measured. The limits below must
   then hold with 1000 µs to spare, and a panel run follows when the hub has its screen.
3. `over 0` on every line and `since boot 0` at the end; `dropped` and `enc_err` unchanged; `rate 50.00/s`.
4. `enc us max` at most **12000 µs** on every line, `enc us avg` at most **10000 µs**. Why: at the cap of 250
   copies, the copies add about 4250 µs per cycle (17 µs each, measured 2026-09-30). A cycle then stays below
   about 16 ms, which leaves 4 ms of every 20 ms for bursts of lwIP and the Ethernet task. On average the sender
   then takes at most half of core 1 plus the copies, so the UI keeps about a third of core 1 at the cap, and more
   with fewer smartphones.
5. Send timing, on the `offset:` line compared with the complexity-2 image: each `sN` at most 2 ms higher (each
   later stream adds one encode: about 1.3 ms at 2, expected 1.8-2.3 ms at 5), and `highest since the last line` at
   most 3 ms higher. s2 and s3 also stay within 2 ms of `nominal`; if not, set `CONFIG_HUB_MCAST_SEND_WAIT_US` from
   the measurement (ADR-0015).
6. The kit speaker plays without clicks (monitor_out's underrun count unchanged). If there is a UI, it answers
   touches without a visible delay.
7. our tone test (1 kHz at -38 dBFS through the laptop, recorded from the kit's EL stream): **THD+N -44 dB or
   better**. Expected about -45: the PC's -45.5, less the 0.5 dB the kit showed at complexity 2.

Record for each line: `enc us avg / max`, `over`, `longest`, the `offset:` line and, with copies on, the `direct:`
line's `send us`. If it passes, p4-mcast sets the Kconfig default to 5 (a READY of its own, with the bench's numbers
in "Verification status"). If only rule 7 fails, keep 2 (5 is no better on the kit). If any of rules 3-6 fails,
keep 2 and see the next paragraph.

**If 5 does not fit** (p4-mcast's proposal, 2026-10-02; step (a) came later, with `HUB_MCAST_ENC_CORE0`): split the work rather than lower the quality.
(a) Move the encoders of two streams to a task on **core 0, below the audio path** (priority 5-7, under the audio
task, USB and the links, so those always come first). It uses core 0's idle time and halves the encoder load on
core 1. It needs each frame read from the ring once and handed to both tasks, and a bench check that USB and I2S
keep 0 underruns. (b) A smaller step on core 1 alone: one encoder task per pair of streams, with the sending left to
the sender task. That saves no CPU, but a slow encode of one pair no longer delays the other pair's packets.
Complexity 5 on only some streams is not proposed: every stream reaches smartphones.

## Encoder budget for eight streams

ADR-0019 (smartphone-only streams, 2026-10-05) lets the hub encode up to eight streams instead of four. The encoders run one
after the other in the sender task on core 1, so the work per 20 ms cycle grows with the number of streams. Measured
on the PC, estimated for the P4 from the kit's four-stream numbers; **the bench measures it** (2026-10-05;
the pass rule below).

**Measured on the PC** (p4-mcast, 2026-10-05; `fw-p4-hub/components/net_mcast/test/budget/run_budget.ps1`):
libopus 1.5.2 built in **fixed point with the plain C code** (no SIMD), as the P4's `esp_audio_codec` is a
fixed-point libopus; net_mcast's settings (48 kHz mono, 64 kbit/s CBR, 20 ms, AUDIO, FEC and DTX off); 120 s of
programme audio (Elephants Dream with its audio description: dialogue, music, effects, the describer's voice), each
stream from its own point in the film; Intel i7-6700HQ, w64devkit GCC -O2, other sessions busy on the PC. Encoding
time per 20 ms cycle, the lower of two runs, each the best of three:

| Streams | Complexity 2 | 3 | 4 | 5 | 5 / 2 |
|---|---|---|---|---|---|
| 1 | 44 µs | 52 | 47 | 67 | 1.5 |
| 4 | 202 µs | 196 | 184 | 287 | 1.4 |
| 6 | 315 µs | 306 | 277 | 429 | 1.4 |
| 8 | 404 µs | 382 | 413 | 606 | 1.5 |

- **Linear in the streams:** 8 streams take 2.00 times 4 (complexity 2): each encoder costs the same whatever the
  others do (each has its own state, about 39 KB).
- **Complexity 5 costs about 1.4-1.5 times complexity 2**; 3 and 4 cost about what 2 does (they add nothing
  audible either, "Encoder complexity").
- Every packet is 160 bytes (CBR), whatever the complexity.

**Estimated for the P4** (core 1 at 360 MHz). The kit measured four streams of programme audio at complexity 2:
`enc us avg` about 5800, `max` about 8400 (2026-10-02). That holds four encodes and eight `sendto()` (double send,
about 50 µs each), so one encode takes about **1350 µs** on the P4, about 27 times the PC. With the PC's ratios:

| On core 1 per 20 ms cycle | 4 streams (today) | 6 streams | 8 streams |
|---|---|---|---|
| complexity 2, `enc us avg` | 5800 µs (measured) | about 8700 µs | **about 11 600 µs** |
| complexity 2, `enc us max` | 8400 µs (measured) | about 11 300 µs | **about 14 000-17 000 µs** |
| complexity 5, `enc us avg` | about 8200 µs | about 12 400 µs | about 16 500 µs |
| + direct copies at the cap (250 × 17 µs, batch path) | + 4250 µs | + 4250 µs | + 4250 µs |

(`max` = avg + the 2600 µs of other work the kit showed on top of four streams: lwIP, the Ethernet receive task, the
PSRAM cache; the upper end assumes that disturbance doubles with twice the encoders. The copies do not grow with the
streams: each smartphone has one copy, whichever stream.)

- **Complexity stays 2 with smartphone-only streams.** Eight streams at 2 take about 58 % of core 1 on average, 80 % with
  250 copies, and the worst cycles come near the 20 ms (17 000 + 4250 µs at the cap). That fits by the numbers, with
  little room for more.
- **Complexity 5 does not fit eight streams:** about 16 500 µs on average plus the copies is more than the 20 ms
  cycle. Under the pass rule of "Encoder complexity" (`enc us avg` at most 10 000 µs) complexity 5 fits **at most
  four streams**: the `mcastopusc5` bench test stays a four-stream test, and a show with smartphone-only streams keeps 2.
  To have both, the encoders of streams 5..8 would move to a task on core 0 below the audio path (the proposal (a)
  above; it came later, with `HUB_MCAST_ENC_CORE0`).
- **What else waits on core 1.** The UI (LVGL, priority 3) and the kit speaker (`mon_out`, 4) run below the sender
  (8) and get what it leaves: about 40 % of core 1 with eight streams, 20 % at the cap of copies (four streams:
  about 70 % and 50 %). The kit speaker's I2S DMA holds 20 ms (4 × 5 ms blocks), so it plays on through sender bursts
  shorter than about 20 ms; a cycle near the limit at the cap of copies can make it click. If the bench hears that,
  `mon_out` above the sender's priority fixes it (its work is a copy per 5 ms block; p4-monout's
  `CONFIG_MONITOR_OUT_TASK_PRIORITY`). The touchscreen on a panel build gets less time: it may draw slower with
  eight streams and many copies.
- **Memory:** each encoder about 39 KB (libopus 1.5.2, mono; `opus_encoder_get_size(1)` = 38 628 bytes), in PSRAM
  (above `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL`, 16 KB): +155 KB of PSRAM for four smartphone-only streams, allocated when
  one starts. The stream ring is 128 KB in PSRAM; net_mcast's internal RAM went down by about 42 KB (the 64 KB ring
  left it; four more stream slots of about 3.6 KB and the 8-wide frame buffer, +7.5 KB, came in; the kit image's
  net_mcast: 56.7 KB of internal RAM).

**Pass rule on the kit** (bench, with our go-ahead; the image with this change, a profile with
`input_channels = 8` and four `[phone.N]` enabled, the laptop playing an eight-version film on the 8-channel card),
in one run of at least 10 minutes:

1. Eight streams on air (`stats:` line `s1` .. `s8`), double send on, direct copies on with every device at hand.
2. `over 0` on every line and `since boot 0`; `dropped` and `enc_err` unchanged; `rate 50.00/s`.
3. `enc us avg` at most **13 000 µs**, `enc us max` at most **17 000 µs** on every line (the estimate above with
   about 10 % to spare).
4. `offset:` line: `s5` .. `s8` each about one encode (about 1.4 ms) above the stream before; `s8` within 10 ms of
   `s1`.
5. `sap_listen --all` for 5 minutes: eight streams, `phone only:` lines for 5..8, lost 0 on a cable, `ssrc 0`.
6. The kit speaker plays without clicks (`mon_out` underruns unchanged); a panel build answers touches.

If 2 or 3 fails: keep four smartphone-only streams out of shows (the profile allows fewer), and p4-mcast builds the
core-0 encoder task (proposal (a) of "Encoder complexity") for streams 5..8.

## Encoder budget for sixteen streams

ADR-0020 point 5 allows up to sixteen smartphone streams (the eight Auracast versions plus up to eight smartphone-only
ones); point 6 leaves the CPU question to bench test 1. a request of 2026-10-06 proposed a per-role setting
(full mixes `OPUS_APPLICATION_AUDIO` full band, pure speech `OPUS_APPLICATION_VOIP` with the bandwidth capped at
wideband or super-wideband). This section is the **PC measurement** that comes before the bench: which Opus mode
costs what and sounds how, and an estimate for the P4 (p4-mcast, 2026-10-06; nothing ran on a board).

**How it was measured.** `run_budget.ps1 -Modes` (`fw-p4-hub/components/net_mcast/test/budget/opus_modes.c`), the
same libopus 1.5.2 as the eight-stream budget, fixed point and plain C (as the P4's `esp_audio_codec`), net_mcast's
fixed settings (mono, 64 kbit/s CBR, 20 ms, FEC and DTX off), decoded at 48 kHz as smartphones do. Material: the film mix
with the describer (Elephants Dream AD, 120 s), the film's credit music (83 s), Greek and English read speech
(LibriVox, 70 s each; MP3 sources, so almost nothing above 15 kHz), and a 1 kHz tone. For each setting:

- **Mode:** the TOC byte of every packet (RFC 6716 3.1): CELT, hybrid or SILK, and the bandwidth.
- **Delay:** `OPUS_GET_LOOKAHEAD`, checked by cross-correlation of the decoded sound with the input (300-4000 Hz).
- **Quality:** THD+N of the tone (our method: −38 dBFS, plus a louder −12 dBFS). On programme audio a simple
  noise-to-mask ratio after PEAQ's FFT model: the noise is the difference of the magnitude spectra, the mask the
  spread band energy less PEAQ's offset, on 25 critical bands. It reports the "total NMR" (lower is better, below
  0 dB the noise sits under the mask) and the "distorted frames" (frames with a band more than 1.5 dB over the
  mask). It is **not PEAQ** (no outer ear, no level-dependent spreading, no ODG): use it to compare settings, not as
  a grade. Also the waveform SNR below 4 kHz and the level kept per frequency range.
- **Cost:** 16 encoders one after the other per 20 ms cycle, each stream from its own point in the material. The
  settings take turns within each of three repeats and the best repeat counts, so the PC's other load hits them
  alike. Only the **ratio to today's setting** carries over to the P4.

The settings: **A** = AUDIO (today), **L** = `OPUS_APPLICATION_RESTRICTED_LOWDELAY`, **V** = VOIP; the digit is the
complexity; **VW** / **VS** = VOIP with `OPUS_SET_MAX_BANDWIDTH` wideband / super-wideband; **AS2** = AUDIO c2 capped
at super-wideband; **R24** = AUDIO c2 fed at 24 kHz (ADR-0020 point 6 (b)); **R16** = VOIP c2 fed at 16 kHz.

### What Opus does today: already CELT

At 64 kbit/s mono the AUDIO application codes **every packet with CELT, full band**: 100 % of the packets on all
four materials and on the tone. On the hub it is even fixed: `esp_audio_codec`'s `esp_opus_enc_open()` calls
`OPUS_SET_SIGNAL(OPUS_SIGNAL_MUSIC)` for the AUDIO and LOWDELAY applications (and `OPUS_SIGNAL_VOICE` for VOIP),
and `ESP_OPUS_ENC_APPLICATION_LOWDELAY` creates the encoder with 2051 = `OPUS_APPLICATION_RESTRICTED_LOWDELAY`
(read with `riscv32-esp-elf-objdump` from `esp_audio_codec` 2.5.0, `lib/esp32p4`). Its wrapper has no max-bandwidth
setting, but the library exports libopus's own `opus_encoder_create()` / `opus_encoder_ctl()`, so a cap would be
possible on the P4 without a new codec. VOIP at 64 kbit/s switches to **hybrid** (SILK below 8 kHz, CELT above);
capped at wideband it is **SILK only**.

### Quality

| Setting | Mode | Tone THD+N −38 / −12 dBFS | Film mix NMR / distorted | Music | Greek speech | English speech | SNR < 4 kHz (mix / speech) |
|---|---|---|---|---|---|---|---|
| **A2** (today) | CELT FB | −38.3 / −38.4 dB | −11.3 dB / 3.6 % | −10.8 / 38 % | −13.7 / 2.1 % | −14.8 / 0.1 % | 17.1 / 22.1 dB |
| A1 | CELT FB | −38.3 / −36.5 | −11.2 / 3.9 % | −10.8 / 38 % | −13.6 / 2.3 % | −14.8 / 0.1 % | 16.8 / 21.8 |
| A5 | CELT FB | **−45.5** / −38.2 | −11.3 / 3.3 % | −11.0 / 32 % | −13.3 / 3.6 % | −14.6 / 0.1 % | 17.8 / 23.6 |
| **L2** | CELT FB | −38.3 / −38.4 | −11.3 / 3.2 % | −10.9 / 37 % | −13.7 / 2.1 % | −14.8 / 0.1 % | 17.0 / 22.0 |
| L1 | CELT FB | −38.3 / −36.5 | −11.2 / 3.3 % | −10.8 / 37 % | −13.6 / 2.3 % | −14.8 / 0.1 % | 16.8 / 21.8 |
| L5 | CELT FB | −45.5 / −38.2 | −11.2 / 3.2 % | −11.0 / 30 % | −13.3 / 4.0 % | −14.6 / 0.0 % | 17.8 / 23.5 |
| V2 | hybrid FB | −26.3 / −35.2 | −9.7 / 15 % | −6.7 / 12 % | −10.7 / 17 % | −11.7 / 0.1 % | 5.2 / 8.3 |
| VS2 | hybrid SWB | −26.3 / −35.4 | −7.8 / 60 % | −5.3 / 77 % | −11.1 / 4.5 % | −11.9 / 0.1 % | 5.2 / 8.3 |
| VW2 | SILK WB | −33.0 / −40.3 | −5.9 / 94 % | −4.4 / 95 % | −8.0 / 71 % | −9.9 / 42 % | 5.2 / 8.3 |
| AS2 | CELT SWB | −38.1 / −38.8 | −9.0 / 58 % | −8.4 / 77 % | **−14.6 / 0.1 %** | **−15.9 / 0.0 %** | 18.3 / 23.5 |
| R24 | CELT SWB | −39.1 / −41.0 | −8.5 / 60 % | −8.0 / 77 % | −14.3 / 0.3 % | −15.4 / 0.1 % | 18.7 / 23.4 |

(VS1 and VW1 measure like VS2 and VW2; R16 like VW2. The full table, with the level per range, is the tool's output.)

- **The method agrees with our tone test:** A2 −38.3 dB and A5 −45.5 dB here, −39.6 and −45.5 with ffmpeg's
  floating-point libopus, −39.1 on the kit.
- **RESTRICTED_LOWDELAY sounds exactly like AUDIO:** the same CELT frames, every figure within 0.1 dB.
- **VOIP is worse at 64 kbit/s, on speech too.** SILK and hybrid follow the waveform less well (SNR below 4 kHz
  5-9 dB against 17-22 dB with CELT), the low band of a mix loses about 1 dB and 4-8 kHz about 2.5 dB, and the tone
  measures −26 to −33 dB. A wideband cap removes everything above 8 kHz (−13 to −15 dB at 8-12 kHz), which the
  distorted-frame count shows on every material. At this bitrate CELT is the better speech coder; SILK pays off
  only below about 32 kbit/s.
- **Complexity 1** sounds like 2 on programme audio and on the quiet tone; a loud tone measures 2 dB more THD+N
  (CELT's time-frequency analysis is off below 2, so sharp transients may pre-echo a little more).
- **A super-wideband cap helps pure speech a little** (NMR −14.6 against −13.7 and −15.9 against −14.8: the bits go
  below 12 kHz, where speech is) and **hurts mixes and music** (everything above 12 kHz gone: 58-77 % distorted
  frames). A per-role setting worth having would be CELT with a super-wideband cap for speech, not VOIP.

### Cost

16 streams per 20 ms cycle on the PC (i7-6700HQ, other sessions busy), ratio to A2. **Film mix:** 120 s, best of
three repeats, A2 = 730 µs per cycle = 45.6 µs per stream. **Speech:** a 12 s check of the Greek reading, one run
only (the full speech and music runs were stopped: the PC ran out of memory), so ±15 %.

| Setting | A2 | A1 | A5 | **L2** | L1 | L5 | V2 | VS1 | VS2 | VW1 | VW2 | AS2 | R24 | R16 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| Film mix | 1.00 | 0.88 | 1.46 | **0.95** | 0.99 | 1.52 | 3.62 | 2.23 | 3.30 | 2.59 | 4.63 | 0.75 | 1.10 | 5.19 |
| Speech (indicative) | 1.00 | 0.87 | 1.71 | 1.04 | 0.93 | 1.70 | 2.98 | 2.16 | 3.03 | 2.74 | 5.38 | 0.96 | 1.37 | 5.39 |

- **VOIP costs 2.2-5.4 times today's encoder**, the wideband cap at complexity 2 the most (SILK's analysis is far
  heavier than CELT's). On the P4 that is 3-7 ms per stream instead of 1.35 ms: four speech streams in VOIP would
  cost as much as 9-21 streams in CELT. **The per-role VOIP proposal is not recommended:** more CPU and worse sound.
- **24 kHz input (ADR-0020 point 6 (b)) saves nothing:** CELT works at 48 kHz internally and upsamples a 24 kHz
  input, so the encoder costs the same and the decimator adds 10-37 %. The "about 40 % cheaper" of point 6 (b)
  holds for SILK, not for CELT; drop 6 (b).
- **RESTRICTED_LOWDELAY costs the same as AUDIO** (0.95 and 1.04: within the PC's noise).
- **Complexity 1 saves about 12 %**; 5 costs 1.5-1.7 times 2 (the eight-stream budget measured 1.4-1.5).
- **The super-wideband cap** saved 25 % on the film mix (CELT codes fewer bands) but only about 4 % on speech, the
  material it would be used for.

### Latency: what RESTRICTED_LOWDELAY changes for ADR-0015

`OPUS_GET_LOOKAHEAD` is 312 samples (6.5 ms) in AUDIO and VOIP, and **120 samples (2.5 ms) in RESTRICTED_LOWDELAY**;
the cross-correlation finds the decoded sound exactly that far behind (SILK modes about 0.1 ms earlier).
RESTRICTED_LOWDELAY does **not** remove the 2.5 ms: that is CELT's MDCT overlap and stays. It removes the extra
4 ms (`delay_compensation`, Fs / 250) that the other applications keep so they can switch to SILK, which they never
do at 64 kbit/s on this hub.

For the presentation time: O (from a sample entering over USB to its packet leaving, "How the hub computes P") is
4 ms shorter, nominal **28 ms instead of 32 ms**. The hub announces P = T − O, so for the same T **P grows by 4 ms**.
The sound still reaches the ear at T + `d_min`; the smartphones only get 4 ms more for their buffer and network bursts.
Nothing changes for the smartphones (they read P, and the packets are ordinary CELT packets every decoder plays), the
laptop or T. The listener's own fallback figure for coding delay (`LSN_OPUS_LOOKAHEAD_US` 6500, used only without P)
would be 4 ms high. It is a small gain, which is why it stays a
Kconfig option until the bench and a smartphone have checked it.

### Recommendation

| Role (Show Player's recogniser) | Mode | Complexity | Bandwidth | Why |
|---|---|---|---|---|
| Film mixes: original, dubs, AD (mix + describer), HI clear dialogue, kids, easy | CELT: AUDIO today, RESTRICTED_LOWDELAY once the bench passes | 2 (1 only if bench test 1 is short of time) | full band | already CELT; LOWDELAY gives 4 ms of P for free |
| Pure speech: live interpretation, describer only, commentary | the same | 2 | full band | VOIP costs 2-5× and sounds worse at 64 kbit/s |
| Pure speech, if a few % of CPU are missing | CELT with a super-wideband cap (raw `opus_encoder_ctl`) | 2 | super-wideband | 1 dB better NMR, about 4 % cheaper on speech: not worth a profile key now |

So **one setting for every stream**: no `content = mix | speech` key is needed in the show profile.
ADR-0020 point 6 keeps (a) (a second encoder task on core 0) as the way to sixteen streams, with
complexity 1 as the reserve lever; (b) is dropped; (c) LC3 was not measured here.

### Estimate for the P4: sixteen streams, 8 + 8 over both cores

From the kit's 1.35 ms per stream at complexity 2 (four streams, `enc us avg` about 5800, 2026-10-02) and the
ratios above (A2 / L2 alike; complexity 1 × 0.88):

| Per 20 ms cycle | Core 1: sender, 8 streams + sends | + 250 direct copies (17 µs each) | Core 0: 8 encoders, nothing sent |
|---|---|---|---|
| complexity 2, avg | 8 × 1.35 + 16 sends × 0.05 = **about 11.6 ms** (58 %) | about 15.9 ms (80 %) | 8 × 1.35 = **about 10.8 ms** (54 %) + core 0's own load |
| complexity 2, max | 14-17 ms | 18-21 ms: **at the limit** | 13-16 ms + core 0's own load |
| complexity 1, avg | about 10.3 ms | about 14.6 ms | about 9.5 ms |
| complexity 1, max | 13-15.5 ms | 17-20 ms | 12-14.5 ms |

(max = avg + 2.6 ms, the kit's disturbance on four streams, up to twice that for twice the encoders; core 0's own
load: the audio task at 23, TinyUSB at 20, the S31 links at 8, about 0.3 ms per 20 ms of router work, all above the
encoder task, so the bench reads it in the core-0 time.)

- **Sixteen streams at complexity 2 fit by the numbers when split 8 + 8,** about 55-60 % of each core on average.
- **The tight spot is core 1 at the cap of direct copies:** 18-21 ms in the worst cycles. Either cap the copies
  lower with sixteen streams (about 120, ADR-0020 point 6 (a)) or use complexity 1 (−1.3 ms on average).
- **One core is not enough:** 16 × 1.35 = 21.6 ms of encoding alone. ADR-0020's 78-119 % for core 1 was this case.
- The extra encoders' state: 16 × 39 KB = about 620 KB of PSRAM.
- Not counted: the P4's two cores share the cache and PSRAM, so eight encoders on each may slow each other. The
  bench measures that.

