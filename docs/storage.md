# microSD storage (fw-p4-hub `hub_storage`)

The P4 hub uses the kit's microSD card for screening profiles, the operator's PIN, and two logs
(study p.23 and p.37). Nothing here writes the P4's internal flash, so it is safe while a film plays.

1. **Screening profiles.** `/sdcard/profile.ini` (format: [show-profile.md](show-profile.md)) replaces
   the built-in default at boot, and again when the operator reloads it. A library of profiles lives
   in `/sdcard/profiles/`; applying one copies it to `profile.ini` ([Profile library](#profile-library)).
2. **The PIN** for changes over the LAN, **the venue details** (audience Wi-Fi name, venue name,
   web page, the access points' multicast rate, the hub's own network address) and **the direct-copies
   setting**: `/sdcard/control.ini`, written by the operator; the hub writes only the five lines of its
   address, when the operator sets it from an app ([control.ini](#controlini-the-pin),
   [its venue details](#controlini-the-venue-details), [the hub's address](#the-hubs-address),
   [direct copies](#controlini-direct-copies)).
   The card must be **FAT32**: the hub cannot read exFAT, which is how cards over 32 GB are sold
   ([The card: FAT32 only](#the-card-fat32-only)).
3. **Black-box log.** Every 5 s, `hub_app` writes one CSV line (USB FIFO, feedback, underruns, and per
   S31 the ring level, drift and late SDUs). The log goes to `/sdcard/logs/NNNNN.csv`, where NNNNN is
   the boot counter. Use it after a screening to find out what happened.
4. **Journal.** Every change request (touchscreen, cable, LAN), accepted or refused, as one line in
   `/sdcard/journal/NNNNN.txt` ([Journal](#journal)).
5. **Log tap.** Not on the card: a copy of this boot's ESP-IDF log in RAM for `GET /api/v1/log` and
   `/api/v1/log.txt` ([Log tap](#log-tap), component `hub_logtap`).

## Card layout

| Path | Written by | Read by | What |
|---|---|---|---|
| `profile.ini` | the operator (PC); the hub when a library profile is applied (atomic copy) | the hub at boot and on reload | the live profile |
| `profile.example.ini` | the hub, once, if missing (`profexam.ini` without long file names) | the operator | the built-in default, to copy and edit |
| `profiles/<name>.ini` | the operator (PC); the hub on save and delete | the hub (list, read, apply) | the profile library |
| `control.ini` | the operator; **the hub only its five `[venue] hub_*` lines**, when an app sets the hub's address (atomic, never on air: [The hub's address](#the-hubs-address)) | the hub, once at start; the seat card tool (PC) | `[control] pin`; `[venue] wifi_name`, `name`, `url`, `multicast_rate`, `hub_address`, `hub_netmask`, `hub_gateway`, `hub_dhcp`, `hub_dhcp_wait`; `[direct] on`, `max_copies`, `frames` |
| `kit.ini` | **the hub**, when a kit setting changes (atomic); the operator may edit it with the hub off | the hub, once at start | `[auracast] path_latency_us`, `[radio] avoid_wifi`: format and rules are `docs/control-api.md` "The settings the hub writes: kit.ini"; [kit.ini](#kitini-the-settings-the-hub-writes) here |
| `logs/boot.cnt` | the hub, at every mount | the hub | number of the last boot (text) |
| `logs/NNNNN.csv` | the hub, every 5 s | analysis, the operator | black-box metrics of boot NNNNN |
| `journal/NNNNN.txt` | the hub | analysis, the operator | the journal of boot NNNNN |
| `update/` | reserved for p4-ota | | not defined yet |
| `profile.tmp`, `profile.new`, `kit.tmp`, `kit.new`, `control.tmp`, `control.new`, `profiles/*.tmp`, `profiles/*.new` | the hub during an atomic write | the hub, at mount | leftovers of an interrupted write ([Atomic writes](#atomic-writes)) |

All paths are relative to the mount point `/sdcard` (`CONFIG_HUB_STORAGE_MOUNT_POINT`). The hub
creates `logs/`, `profiles/` and `journal/` at mount when they are missing. It never creates, changes
or deletes anything else on the card. The same NNNNN pairs a boot's CSV with its journal.

## Hardware (Waveshare ESP32-P4-Module-DEV-KIT)
| Item | Value |
|---|---|
| Host | SDMMC **slot 0**, IO-MUX pins D0 39, D1 40, D2 41, D3 42, CLK 43, CMD 44, 4-bit |
| IO supply | on-chip **LDO channel 4** (`sd_pwr_ctrl_new_on_chip_ldo`) |
| Card VDD | P-MOSFET, gate **GPIO45**: low = on (10 k pull-down, so it is on by default); the firmware drives it low |
| Card detect | none: "no card" is detected when the mount fails |
| Clock | 40 MHz (`HUB_STORAGE_SD_FREQ_KHZ`). Set 20000 if a card misbehaves |

## The card: FAT32 only

**The hub reads FAT32 and nothing else a big card comes with: not exFAT, not NTFS.** ESP-IDF builds
its FAT driver without exFAT (`FF_FS_EXFAT 0` in `components/fatfs/src/ffconf.h`), and the hub never
formats a card (`format_if_mount_failed = false`), so the card must be FAT32 before it goes into the
kit. (FAT16, on cards of 2 GB and less, is read too.)

- **Cards up to 32 GB** (SDHC) are sold as FAT32: nothing to do. To format one again on Windows:
  right-click the drive, Format, File system **FAT32**, Quick Format.
- **Cards of 64 GB and more** (SDXC) are sold as **exFAT**, and Windows 10 does not offer FAT32 for
  them: its Format dialog lists only exFAT and NTFS, and `format /FS:FAT32` refuses a volume over
  32 GB. Such a card has to be made FAT32 once, in one of the ways below. The SD Association's "SD
  Memory Card Formatter" does not help: it formats these cards as exFAT again.
- **What the hub logs for an exFAT card** (or any card it finds but cannot read), then it runs as
  without a card:

  ```
  W (1890) hub_storage: microSD card found, but no FAT32 file system on it (exFAT, or a faulty card? the hub reads FAT32 only: docs/storage.md): built-in profile, no PIN, no black-box log, no journal
  ```

  Without a card, or with one that does not answer, the line is
  `I (...) hub_storage: no microSD card (ESP_ERR_TIMEOUT): built-in profile, no PIN, no black-box log, no journal`.
- **Partition table:** the usual MBR with one primary partition (or no partition table at all). Not
  GPT: the FAT driver is built without it (`FF_LBA64 0`).
- **Check a new card on a PC first** (fake and faulty cards are common: the kit's first two cards
  were dead, measurements/sdcard-2026-09-29.md), as the screening checklist says ("microSD card":
  a known brand, H2testw or f3).

### FAT32 on a card over 32 GB

Everything on the card is erased. The hub needs little room (a show's log and journal stay well under 1 MB), so
the first way, which leaves part of the card unused, is as good as the others.

1. **Windows alone, nothing to download: one 32 GB FAT32 partition.** Windows formats FAT32 up to
   32 GB, so make a partition of that size and leave the rest of the card empty. Open **PowerShell as
   administrator** (Start, type PowerShell, right-click, "Run as administrator") with the card in the
   reader, and type `diskpart`. In diskpart:

   ```
   list disk
   select disk 3
   detail disk
   clean
   convert mbr
   create partition primary size=32000
   format fs=fat32 quick label=AURACAST
   assign
   exit
   ```

   `list disk` shows every drive with its size: take the number of the card (3 is only an example).
   **`clean` erases the selected disk at once, without asking**: read `detail disk` first and go on
   only if it names the card reader and the card's size. `convert mbr` may answer that the disk is
   already MBR; that is fine.
2. **Windows, the whole card as FAT32: a free formatting tool.** Two that are known for this are
   Ridgecrop's "FAT32 Format" (`guiformat.exe`: choose the drive, Quick Format, Start) and Rufus
   (Boot selection "Non bootable", File system "Large FAT32"). Neither has been tried in this
   project; check the drive letter twice before starting either.
3. **Ubuntu (WSL)**, as the bench did it for the kit's 64 GB card (measurements/sdcard-2026-09-29.md,
   "A new 64 GB card"): the card reader is handed to Ubuntu with usbipd-win
   (`usbipd bind`, `usbipd attach --wsl`), then, with the card as `/dev/sdX` (`lsblk` shows which;
   **a wrong letter erases another disk**):

   ```bash
   sudo wipefs -a /dev/sdX
   printf 'label: dos\nstart=8192, type=c\n' | sudo sfdisk /dev/sdX   # MBR, one FAT32 partition from 4 MiB
   sudo mkfs.vfat -F 32 -n AURACAST -s 64 /dev/sdX1                       # FAT32, 32 KB clusters
   sudo fsck.vfat -n /dev/sdX1
   ```

   This needs the root password of Ubuntu and is the longest way; use it when the PC at hand has
   Ubuntu set up already.

Only the third way has been used in this project (the kit's card; its `sfdisk` and `mkfs.vfat` lines
were checked again on a disk image). The diskpart commands of the first way are Windows' standard
ones, but they have not been run on a card here yet: the first person to use them should note the
result in measurements/.

Afterwards Windows shows the card as FAT32 (right-click the drive, Properties). Copy `control.ini`
and `profile.ini` onto it; the hub makes `logs/`, `profiles/` and `journal/` itself. The kit's card
made the third way mounts as `microSD mounted at /sdcard: SD   , 59200 MB`.

## Behaviour
- **No card:** `hub_storage_start()` returns `ESP_ERR_NOT_FOUND`. The SD driver's own error messages
  are silenced during the probe. The hub runs with the built-in profile, no PIN, the default venue
  details, no black box and no journal. There is no card detect, so a card inserted later is used only after a restart.
- **A card that is not FAT32** (exFAT, NTFS, not formatted) counts as no card, with its own log
  line ([The card: FAT32 only](#the-card-fat32-only)). The hub **never formats** a card
  (`format_if_mount_failed = false`).
- **A card that cannot be written** is read, not written
  ([A card that cannot be written](#a-card-that-cannot-be-written)).
- **First mount:** writes `profile.example.ini` (the default profile, serialised) if it is missing.
  Copy it to `profile.ini` and edit. With `CONFIG_FATFS_LFN_NONE` (not the default) the file is
  called `profexam.ini`. Since 2026-09-29 the example works with either USB card of the usbauto
  build (ADR-0011): it is the 4-channel default (`input_channels = 4`, USB 1..4 mono) plus a
  `[routes.8ch]` section after `[broadcast.4]` with the 8-channel default (pairs 1+2 ... 7+8 mixed),
  146 bytes more (1313 bytes with the venue "EcoFrames"; `sf_example_profile()`, show-profile.md
  "One microSD card for both ports"). The hub never rewrites an existing example: delete the old
  `profile.example.ini` on a card to get the new one at the next boot.
  **Older firmware** (before contract/show-profile-both-cards) reading such a file (the example, or a
  `profile.ini` copied from it) ignores `[routes.8ch]` with a warning (an unknown section, counted
  in the parse warnings) and loads it as a 4-channel profile, as before: fine on the 4-channel card;
  on the 8-channel card it is refused by the card check like any 4-channel profile.
- **Boot counter:** `logs/boot.cnt` (text) on the card, incremented at every mount.
- **Log writer:** `hub_storage_log_line()` copies the line (max 255 bytes) into a queue of
  `HUB_STORAGE_LOG_QUEUE_LEN` entries and returns at once. If the queue is full the line is dropped
  and counted, and a `# N line(s) dropped` comment goes into the file. A task on **core 1**, priority 3,
  appends to the file and runs `fflush` + `fsync` every 10 lines, or after 1 s without new lines. After
  a write error (card pulled, read-only card) logging stops for this boot, and the audio is never
  affected. The same task writes the journal (below). Every flush is checked; a card that fails one
  is not written again ([A card that cannot be written](#a-card-that-cannot-be-written)).
- **Profile errors** come back with the line number: `profile.ini line 12: …`. Files larger than 8 KB
  (8192 bytes) are refused.

## A card that cannot be written

Addition of 2026-09-30, after the kit's faulty card (measurements/sdcard-2026-09-29.md): it mounted
and could be read, but no write ever finished. The first write cost about 5 s (the SD driver waits
that long for the card), and the hub then tried 15 more writes, each with its own error lines.

Now **the first write the card itself fails makes the card read-only for this boot**:

- The hub logs one line and writes nothing more to the card until the next start:

  ```
  W (6780) hub_storage: microSD card cannot be written (faulty card?): mkdir /sdcard/logs failed (errno 5); nothing more is written this boot: no black-box log, no journal, no profile saves
  ```

  It names the first write that failed (`mkdir`, `open`, `write`, `sync`, `close`, `rename` or
  `remove`, and the path) and its `errno`.
- **What counts:** an error of the card or its driver: `EIO` (5: the write failed or timed out),
  `ENODEV`, `ENXIO`, `EROFS`. Not a missing file or folder, a name that exists, a full card
  (`ENOSPC`) or a refused name (`EACCES`): those fail that one write, as before, with their own line.
- **At mount** the hub reads first (`control.ini`, the boot counter) and writes afterwards: the three
  folders, `logs/boot.cnt`, `profile.example.ini`, then the log and journal files. On a card that
  cannot write, the first of these fails and the rest are not tried. The wait for that first write
  (about 5 s in the SD driver, once) cannot be avoided; nothing is added to it.
- **Still read:** `control.ini` (read before the first write), the profiles and `kit.ini`. A card that failed
  a write may stop answering reads too; then `profile.ini` is reported as not found or not readable
  and the hub uses the built-in profile.
- **Later in the boot** (the card dies or is pulled during a show) the same happens at the first
  failed flush of the log or journal, or the first failed profile save: one line, both files stop,
  `hub_storage_log_line()` does nothing, `hub_storage_journal_line()` returns `false`, and
  profile save, delete and apply return `HUB_STORAGE_ERR_IO` at once, without touching the card.
- `hub_storage_get_stats()` reports it as `card_read_only` (with `log_failed` and
  `journal_failed`); `hub_storage_ready()` stays `true` (the card is mounted and read).
- The card is not marked or changed: the next start tries again. A card that shows this line
  belongs in the bin; check the replacement on a PC before it goes into the kit
  ([The card: FAT32 only](#the-card-fat32-only)).

## Profile library

The library is `/sdcard/profiles/*.ini`, as [control-api.md](control-api.md) "Profiles" describes it.

- **Names:** `[A-Za-z0-9_-]{1,32}.ini` (lowercase `.ini`), and not `profile.ini` (that name means the
  live file). `hub_storage_profile_name_ok()` checks it. Files in `profiles/` with other names (a PC
  may add `Notes.txt` or `My Show.INI`) are not listed and cannot be read through the API; rename them
  on a PC. FAT does not tell capitals from small letters: `Cinema.ini` and `cinema.ini` are one file.
  With `CONFIG_FATFS_LFN_NONE` only names of up to 8 characters before `.ini` work.
- **List** (`hub_storage_profile_list`): every file with a valid name and its size in bytes, sorted by
  name (byte order, as `strcmp`). Files over 8 KB are listed; reading them is refused.
- **Read** (`hub_storage_profile_read`): the file's text as it is on the card. The name `profile.ini`
  reads the live file `/sdcard/profile.ini`. **Load** (`hub_storage_profile_load`) reads and parses one
  (show_profile's message and line on a bad file); it does not check the USB card
  (the caller's: `show_profile_for_card()` at boot, `show_profile_check_card()` in `hub_ctl`).
- **Save** (`hub_storage_profile_save`): parses the text with `show_profile_parse()` first and refuses
  a bad file with show_profile's message and line (the USB card is not checked: a library may hold
  profiles for both cards). Then writes it atomically; an existing file of that name is replaced.
- **Delete** (`hub_storage_profile_delete`): removes one library file. Deleting the file the live
  profile was copied from is allowed: `profile.ini` is a copy.
- **Apply** (`hub_storage_profile_select`): copies one library file to `/sdcard/profile.ini`,
  atomically, byte for byte. It does not parse: the caller (`hub_ctl`) loads and checks the file first
  (`hub_storage_profile_load`, `show_profile_check_card()`, the on-air guards), then copies it, then
  makes the parsed profile live.
- The hub does not record which library file `profile.ini` came from; after a restart the live
  profile's source is `profile.ini`.

## Atomic writes

FAT has no atomic rename-over, so a file is replaced in four steps. A power cut at any point leaves
either the old file or the complete new one under the real name, once the next mount has run the
recovery:

1. write `<stem>.tmp` in the same folder, `fflush` + `fsync`, close;
2. rename it to `<stem>.new` (from here on the new text is complete on the card);
3. delete `<stem>.ini`;
4. rename `<stem>.new` to `<stem>.ini`.

At mount the hub deletes `profile.tmp`, `kit.tmp`, `control.tmp` and `profiles/*.tmp` (a write that never finished:
the old file is still there) and finishes `profile.new`, `kit.new`, `control.new` and `profiles/*.new` (steps 3
and 4). Only names with a valid stem are touched in `profiles/`, only `profile.*`, `kit.*` and `control.*` in the
card's root. `control.ini` is read before that pass (reads come first at mount): when it is missing and
`control.new` is there (a cut between steps 3 and 4), the hub reads `control.new`, the complete new text, so the
PIN and the venue details never fall back to their defaults because of a cut (added 2026-10-26). A write error (card full,
read-only, removed) returns `HUB_STORAGE_ERR_IO`: in steps 1 to 3 it leaves the old file as it was;
in step 4 the new text stays in `<stem>.new`, and the next mount puts it in place. When the card
itself fails step 3 it is not written again ([A card that cannot be written](#a-card-that-cannot-be-written)),
so `<stem>.new` stays there too, as after a power cut: the old file or the whole new one, never neither.

## control.ini (the PIN)

The operator writes `/sdcard/control.ini` on a PC; the hub reads it **once**, at mount, and never
writes it, except the five lines of [the hub's address](#the-hubs-address) when an app sets it (every
other line, the PIN's too, stays byte for byte). It holds the PIN for changes over the LAN (ADR-0006,
control-api.md "Authentication"). Nothing in the repo holds a PIN, and `profile.example.ini` never has
one.

```ini
[control]
pin = <your 6 to 12 digits>
```

- Section `[control]`, key `pin` (both lowercase), **6 to 12 digits** (0-9), nothing else on the
  line (no comment after the value). Spaces around `=` and CRLF line ends are fine; a UTF-8 BOM
  (Windows Notepad) is skipped. Lines starting with `;` or `#` are comments. Other sections and other
  keys are ignored (they are for later additions).
- `hub_storage_get_pin()` answers `HUB_STORAGE_PIN_SET` (and the digits), `HUB_STORAGE_PIN_NONE` (no
  card, no file, or no `pin` in `[control]`) or `HUB_STORAGE_PIN_INVALID` (a `pin` that is not 6 to 12
  digits, a second `pin`, or a file over 4 KB). INVALID counts as no PIN (the LAN can read but not
  change, `PIN_NOT_SET`); the hub logs `control.ini line N: pin must be 6 to 12 digits, set once (no
  PIN set)`.
- The hub never logs, journals or shows the PIN, not even its length. A build PIN
  (`CONFIG_HUB_CTL_PIN`, `hub_ctl`) wins over the file; that choice is `hub_ctl`'s.
- **Not used when the control is open:** with `CONFIG_HUB_CTL_LAN_OPEN` (a build option of `hub_ctl`,
  default off, ADR-0013) the LAN needs no PIN and `hub_ctl` does
  not use this one (control-api.md "Open to the LAN"). `hub_storage` still reads and checks the line,
  and a build with the option off uses it. Opening the LAN is not a `control.ini` key.
- A changed file counts after a restart.

## control.ini: the venue details

Contract addition of 2026-09-29 (ADR-0012 point 2). Three
venue details are kit settings in the same file, section `[venue]`, each with a default used when it
is not set. The hub announces them with its streams ([multicast.md](multicast.md) "Venue details",
p4-mcast), the control API reports them (p4-ctl), and the seat card tool prints the Wi-Fi name and the
venue name from the same file (seatcard, seatcards.md), so the router, the app and the
cards all say the same thing.

```ini
[venue]
wifi_name = Cinema Wi-Fi
name = EcoFrames
url = http://ecoframes.gr
```

| Key | What | Limit | Default | C names |
|---|---|---|---|---|
| `wifi_name` | the audience Wi-Fi's name (SSID), exactly as the router sends it: on the seat cards and in the app's help texts | 1 to 32 bytes | `Cinema Wi-Fi` | `HUB_STORAGE_VENUE_WIFI_MAX`, `HUB_STORAGE_VENUE_WIFI_DEFAULT` |
| `name` | the venue name the app shows (and the seat cards' title) | 1 to 64 bytes | `EcoFrames` | `HUB_STORAGE_VENUE_NAME_MAX`, `HUB_STORAGE_VENUE_NAME_DEFAULT` |
| `url` | the venue's web page: the app's "Venue website" button | 1 to 128 bytes | `http://ecoframes.gr` | `HUB_STORAGE_VENUE_URL_MAX`, `HUB_STORAGE_VENUE_URL_DEFAULT` |

- **File rules as for `[control]`:** UTF-8, a BOM is skipped, CRLF is fine, lines starting with `;`
  or `#` are comments, section and key names are lowercase (`[Venue]` or `Name` are not read), spaces
  and tabs around `=` and at the end of the line are removed. There is no comment after a value and
  no quoting: `name = "EcoFrames" ; ours` is the value `"EcoFrames" ; ours`. Other keys in `[venue]`,
  other sections and lines without `=` are ignored (they are for later additions). Read once at mount,
  never written by the hub (except the `hub_*` lines of [the hub's address](#the-hubs-address)); a
  changed file counts after a restart. The `[control]` PIN rules above do not change.
- **Limits are bytes, not letters:** a Greek letter takes 2 bytes, so a Greek Wi-Fi name has at most
  16 letters (the 802.11 limit of 32 bytes) and a Greek venue name at most 32.
- **Wi-Fi name and venue name:** well-formed UTF-8 (no overlong forms, no surrogates, nothing above
  U+10FFFF) and no control characters (U+0000-U+001F, U+007F-U+009F, a tab too). A Wi-Fi name that
  starts or ends with a space cannot be written here (the spaces are removed): give the router a name
  without one.
- **Web page:** `http://` or `https://` in lowercase, then at least one character of the host (not
  `/`, `?` or `#`), and only the characters RFC 3986 allows in a URI
  (`A-Z a-z 0-9 - . _ ~ : / ? # [ ] @ ! $ & ' ( ) * + , ; = %`): no spaces and no letters outside
  ASCII (a Greek domain goes in its `xn--` form, other characters percent-encoded). Any other scheme
  (`javascript:`, `file:`, `ftp:`, `HTTP://`) is refused.
- These are exactly `np_venue_ok()`'s rules (multicast.md "Venue details"), so every value the hub
  takes can be announced as it is. `hub_storage_venue_ok(field, s, len)` is the same check in
  `hub_storage_types.h`.
- **Not set** (no card, no `control.ini`, no `[venue]`, no key, or an empty value such as `name =`):
  the default, without a warning.
- **Invalid** (a value outside the rules above, or a key set a second time: the second line counts):
  that key takes its default, never a cut or repaired value; the other keys are still read. The hub
  logs `control.ini line N: [venue] <key> ... (default "<default>" used)`. A file over 4 KB is not
  read at all: all three defaults, each counted as invalid (line 0), as the PIN is.
- **Not secret:** the hub logs the three values at mount
  (`control.ini: venue wifi_name "Cinema Wi-Fi" (default), name "..." (control.ini), url "..." (default)`);
  anyone on the open audience Wi-Fi hears them in the announcements anyway. The PIN never goes into
  `[venue]` and never comes out with it.
- **Not the broadcast names:** the Broadcast_Names come from the profile (show-profile.md), and
  `CONFIG_HUB_VENUE_NAME` (`Cinema`) only starts the default ones; `[venue] name` changes neither.
- **Example:** [`fw-p4-hub/components/hub_storage/control.example.ini`](../fw-p4-hub/components/hub_storage/control.example.ini)
  holds the three defaults and a commented-out PIN line; copy it to the card as `control.ini` and
  edit it. The host tests read it, so it always parses to the defaults with no PIN.

**Reading them (C):** `hub_storage_get_venue(&v)` fills a `hub_storage_venue_t`: `wifi_name`, `name`
and `url` (NUL-terminated, always usable: the default where the file does not set a valid value), and
per key (`HUB_STORAGE_VENUE_WIFI_NAME`, `HUB_STORAGE_VENUE_NAME`, `HUB_STORAGE_VENUE_URL`) its source
`v.src[key]` and `v.line[key]`:

| `hub_storage_venue_src_t` | When | `line` |
|---|---|---|
| `HUB_STORAGE_VENUE_DEFAULT` | not set: the default | 0 |
| `HUB_STORAGE_VENUE_SET` | the value from `control.ini` | its line |
| `HUB_STORAGE_VENUE_INVALID` | `control.ini`'s value was refused: the default | the refused line (0 = the whole file) |

It answers from memory (the file was read at mount), never blocks and may be called from any task.
Call it after `hub_storage_start()` has returned (whatever it returned: without a card it gives the
defaults); before that it gives the defaults too.

### The access points' multicast rate

Contract addition of 2026-10-25 (p4-mcast, [multicast.md](multicast.md) "The access points' multicast
rate"). A fourth key in `[venue]` tells the airtime guard how fast the venue's access points send
multicast:

```ini
[venue]
multicast_rate = 12
```

| Key | What | Valid | Default | C names |
|---|---|---|---|---|
| `multicast_rate` | the access points' multicast rate in Mbit/s, for the airtime guard | 6, 9, 12, 18, 24, 36, 48 or 54 (`np_air_rate_ok()`), plain digits | `6` | `HUB_STORAGE_VENUE_RATE_DEFAULT`, `hub_storage_venue_rate_ok()` |

- **File rules as for the other venue keys** (lowercase key, spaces around `=`, no comment after the
  value, second line of the same key = invalid, read once at mount, never written by the hub).
- **Not set** (no key, or an empty value): 6, without a warning.
- **Invalid** (any other number, a unit such as `12M`, a sign, a leading zero, text; or the key set twice,
  or a file over 4 KB): 6, never rounded to a near rate; the hub logs
  `control.ini line N: [venue] multicast_rate must be 6, 9, 12, 18, 24, 36, 48 or 54 (Mbit/s), set once (6 used)`.
  A wrong value would make the guard too lax, so the safe default is the slowest rate.
- **Reading it (C):** `hub_storage_venue_t.multicast_rate` (Mbit/s, always a valid rate, 6 where not set),
  `rate_src` (`HUB_STORAGE_VENUE_DEFAULT`, `_SET`, `_INVALID`) and `rate_line` as `src[]` and `line[]` of
  the other keys; `hub_storage_get_venue()` answers as before. `hub_app` passes it to
  `net_mcast_set_air_rate()` at boot. The new fields come after `line[]`; `HUB_STORAGE_VENUE_FIELDS`
  and the other fields are unchanged. A consumer that needs to know the code has it tests
  `HUB_STORAGE_VENUE_MCAST_RATE` (defined in `hub_storage.h` where the key is read; the field alone
  is present earlier and holds 6).

### The hub's address

Contract addition of 2026-10-26 (decision "fixed hub address to settings"; p4-mcast's request
after bench step 4 B2, where 1 boot in 35 got no DHCP address). Five more keys in `[venue]` give the hub a
fixed network address chosen at run time, so a show hub needs no DHCP server. Until now the address came
from the build only (show builds: `CONFIG_HUB_MCAST_STATIC_IP` 192.168.50.10/24; bench builds: DHCP).
The operator sets them in the admin app's settings (the hub then writes the five lines,
[below](#writing-them-from-an-app)) or on a PC.

```ini
[venue]
hub_address = 192.168.50.10
hub_netmask = 255.255.255.0
hub_gateway = 0.0.0.0
hub_dhcp = off
```

| Key | What | Valid | Default | C names |
|---|---|---|---|---|
| `hub_address` | the hub's IPv4 address | a dotted quad (below), not `0.x.x.x`, `127.x.x.x`, `169.254.x.x`, `224.0.0.0` and above, nor the subnet's network or broadcast address | not set: the build's way | `hub_ip`, `HUB_STORAGE_HUB_KEY_ADDRESS` |
| `hub_netmask` | the subnet mask | a contiguous mask from `255.0.0.0` to `255.255.255.252` | `255.255.255.0` | `hub_netmask`, `HUB_STORAGE_HUB_KEY_NETMASK` |
| `hub_gateway` | the router, if the hub must reach beyond the subnet | `0.0.0.0` (none), or an address of the hub's subnet (with the address rule) that is not `hub_address` | `0.0.0.0`: the streams never leave the LAN | `hub_gw`, `HUB_STORAGE_HUB_KEY_GATEWAY` |
| `hub_dhcp` | `off`: this address at once, no DHCP; `first`: ask DHCP first, this address if none came `hub_dhcp_wait` seconds after the link came up (the DHCP client then stops until the next link-up) | `off` or `first` | `off` | `hub_dhcp`, `HUB_STORAGE_HUB_DHCP_OFF` / `_FIRST`, `HUB_STORAGE_HUB_KEY_DHCP` |
| `hub_dhcp_wait` | seconds to wait for DHCP, read only with `hub_dhcp = first` | `2` to `120`, plain digits | `8` | `hub_dhcp_wait_s`, `HUB_STORAGE_HUB_DHCP_WAIT_DEFAULT`, `HUB_STORAGE_HUB_KEY_DHCP_WAIT` |

- **Dotted quad:** four plain decimal numbers 0 to 255 joined by `.`, no leading zeros (`192.168.050.10` is
  refused: some tools read it as octal), no sign, no spaces inside, nothing else
  (`hub_storage_ipv4_parse()`).
- **File rules as for the other venue keys** (lowercase keys, spaces around `=`, no comment after the
  value, a key's second line = invalid, also after an empty first one).
- **Not set** (no `hub_address`, or `hub_address =` empty; the other four alone do nothing): the build's
  way, exactly as before this addition, without a warning or a new log line. `hub_addr_src` is
  `HUB_STORAGE_VENUE_DEFAULT` and every `hub_*` field 0.
- **All five or none:** when `hub_address` is set, the five are checked in this order: each key once, each
  value by its rule, then the address against the mask and the gateway against the address and mask.
  The first refusal makes **all five ignored** (never half an address): the build's way, `hub_addr_src`
  `HUB_STORAGE_VENUE_INVALID`, `hub_addr_line` its line and `hub_addr_key` the key, and the hub logs
  `control.ini line N: [venue] <key> must be ... (build's address used)` (the rule texts are
  `sf_hub_key_rule()`). A refused mask or gateway names its own line; an address that is the network or
  broadcast address of the subnet names `hub_address`'s line. A file over 4 KB is not read: INVALID, line 0.
- **The same rule as net_proto:** p4-mcast offered `np_hub_addr_ok(ip, mask, gw)`; it is not on main
  yet, so `hub_storage_hub_addr_ok()` implements the rule here, and the host tests (suite `hub_storage`,
  `test_hub_addr_rules`) are the vectors for net_proto's copy.
- **Log at mount** (only when the address is set): `control.ini: hub address 192.168.50.10 netmask
  255.255.255.0 gateway none, no DHCP`, or `..., DHCP first (this address after 8 s)`.

**Reading them (C):** `hub_storage_get_venue(&v)` as before; the fields come after `rate_line`:

| Field | What |
|---|---|
| `hub_ip`, `hub_netmask`, `hub_gw` | `uint32_t` in network byte order, as `esp_ip4_addr_t.addr` (the first byte in memory is the first number); `hub_ip` 0 = not set, use the build's way; `hub_gw` 0 = no gateway |
| `hub_dhcp` | `HUB_STORAGE_HUB_DHCP_OFF` (0) or `HUB_STORAGE_HUB_DHCP_FIRST` (1) |
| `hub_dhcp_wait_s` | with `_FIRST`: 2 to 120 (8 when not set); 0 otherwise |
| `hub_addr_src` | `HUB_STORAGE_VENUE_DEFAULT` (not set), `_SET`, `_INVALID` (all five ignored) |
| `hub_addr_line` | `hub_address`'s line when SET; the refused line when INVALID (0 = the whole file); else 0 |
| `hub_addr_key` | INVALID with a line: the refused key (`hub_storage_hub_key_t`); else 0 |

A consumer that needs the code tests `HUB_STORAGE_VENUE_HUB_ADDRESS` (defined in `hub_storage.h` where
the keys are read and written). p4-core passes the values to p4-mcast at boot (`hub_storage_start()` at
about 1.7 s, Ethernet at about 2.8 s); p4-mcast never reads the file itself.

#### Writing them from an app

The address is set from the admin app's settings, so this is the one place where the hub
writes `control.ini`. `hub_storage_set_hub_address(&addr, no_film_playing, &bad_key)` (p4-ctl's API calls it):

- **Only the five lines:** it removes every `hub_*` key line of `[venue]` (also a second, refused one)
  and writes `hub_address`, `hub_netmask`, `hub_gateway`, `hub_dhcp` and, with `first`, `hub_dhcp_wait`,
  in that order, where the first one was; without one, after the last non-blank line of the first
  `[venue]` section; without a `[venue]`, in a new `[venue]` section at the end of the file (after a blank
  line). Every other line, comment, key, the PIN, the BOM and blank lines stay byte for byte; the new lines
  take the file's line end (CRLF when its first line has one). Comment lines such as `; hub_address = ...`
  are not keys and stay.
- **Clearing:** `addr` NULL or `addr.ip` 0 removes the lines: the build's way again. Nothing else changes
  (a `[venue]` line the hub added for them stays, empty).
- **Values:** `hub_storage_hub_addr_t` (`ip`, `netmask`, `gw` in network byte order, `dhcp`,
  `dhcp_wait_s`) is checked with the reading rules (`hub_storage_hub_addr_check()`), plus `dhcp` must be
  `_OFF` or `_FIRST` and, with `_FIRST`, `dhcp_wait_s` 2 to 120 (`_OFF` ignores it). Nothing is written
  that the next mount would refuse.
- **Crash-safe:** [Atomic writes](#atomic-writes) with `control.tmp`, `control.new`, `control.ini`: a
  power cut leaves the old file or the whole new one, never a broken one (also before the recovery: the
  mount reads `control.new` when `control.ini` is missing). When the file already says exactly this,
  nothing is written.
- **Counts at the next start:** the network is set up once at boot; `hub_storage_get_venue()` keeps
  answering what was read at mount until the hub restarts. The app should say so ("saved: applies when the
  hub restarts").
- **Never on air (the caller's duty):** there are no storage writes while a film plays.
  hub_storage cannot know that, so the caller passes `no_film_playing`: `true` only when it has checked
  that no film plays (p4-ctl: show state not on air); `false` returns `HUB_STORAGE_HUB_ADDR_ON_AIR`
  without touching the card. hub_storage never calls it on its own.
- **Blocks** for tens of milliseconds under the card lock: a control task, never the audio path.

| `hub_storage_hub_addr_err_t` | When | The file |
|---|---|---|
| `HUB_STORAGE_HUB_ADDR_OK` | written, or it already said so | the new text |
| `HUB_STORAGE_HUB_ADDR_ON_AIR` | `no_film_playing` false | untouched (not read) |
| `HUB_STORAGE_HUB_ADDR_INVALID` | a value breaks the rules: `*bad_key` names it (else `HUB_STORAGE_HUB_KEYS`) | untouched |
| `HUB_STORAGE_HUB_ADDR_NO_CARD` | no card mounted | none |
| `HUB_STORAGE_HUB_ADDR_READ_ONLY` | the card failed a write this boot, earlier or in this call ([A card that cannot be written](#a-card-that-cannot-be-written)) | the old one (or the whole new one after the next mount) |
| `HUB_STORAGE_HUB_ADDR_TOO_LARGE` | `control.ini` is over 4 KB, or would be with the new lines | untouched |
| `HUB_STORAGE_HUB_ADDR_IO` | a read or write failed otherwise (card full, removed) | the old one (or the whole new one after the next mount) |
| `HUB_STORAGE_HUB_ADDR_BUSY` | another card operation held the lock for 2 s | untouched |

Its own result type, so `hub_storage_err_t` and every `switch` over it stay as they are;
`hub_storage_hub_addr_err_name()` gives `"OK"`, `"ON_AIR"`, ... for logs and messages. The hub logs
`control.ini: hub address 192.168.50.10 netmask 255.255.255.0 saved (from the next start)`, `control.ini: hub
address cleared (the build's way from the next start)` or `control.ini: hub address not saved (<result>)`.

## control.ini: direct copies

Contract addition of 2026-09-30 (ADR-0014 point 7: direct
copies to each smartphone are a kit setting, **off by default**). Section `[direct]` of the same file holds
the setting; `hub_app` passes it to `net_mcast_set_direct()` at boot
([multicast.md](multicast.md) "Direct copies to each smartphone").

```ini
[direct]
on = true
max_copies = 100
frames = 1
```

| Key | What | Values | Not set | C names |
|---|---|---|---|---|
| `on` | send each smartphone that asks its own copy of its stream | `true`, `yes`, `on`, `1` or `false`, `no`, `off`, `0` | the build's default: off in every show build | `HUB_STORAGE_DIRECT_KEY_ON`, `on` |
| `max_copies` | the most copies at once (a smartphone beyond it plays the shared stream) | 1 to the build's cap (100; never above 500) | the build's cap | `HUB_STORAGE_DIRECT_KEY_MAX_COPIES`, `max_copies`, `HUB_STORAGE_DIRECT_COPIES_MAX` |
| `frames` | 20 ms Opus frames per packet at most (1 = 20 ms, 2 = 40 ms, 3 = 60 ms) | 1 to 3 | the build's default (1) | `HUB_STORAGE_DIRECT_KEY_FRAMES`, `frames`, `HUB_STORAGE_DIRECT_FRAMES_MAX` |

- **File rules as for `[venue]`:** lowercase section and key names, spaces and tabs around `=` and at
  the end of the line removed, no comment after a value, other keys and sections ignored, read once at
  mount, never written by the hub; a changed file counts after a restart. The values are lowercase
  words or plain decimal digits (no sign, no `0x`).
- **Not set** (no card, no `control.ini`, no `[direct]`, no key, or an empty value such as `on =`):
  the build's default. A card without the section changes nothing: direct copies stay off in every
  show build (`CONFIG_HUB_MCAST_DIRECT=n`; only the bench build `mcastdirect` has them on).
- **Invalid** (another word, a number outside the range, or a key set a second time: the second line
  counts): that key is treated as not set, never as a cut or nearest value; the other keys are still
  read. The hub logs `control.ini line N: [direct] <key> ... (the build's default used)`. A file over
  4 KB is not read at all: all three count as invalid (line 0).
- **The build's cap** is `CONFIG_HUB_MCAST_DIRECT_MAX_COPIES` (100 by default, also the size of the
  hub's table); a larger `max_copies` is invalid in that build. No build allows more than 500.
- The hub logs the setting at mount, e.g.
  `control.ini: direct copies on (control.ini), max_copies 100 (control.ini), frames build default`.
- **Example:** `control.example.ini` has the section with its three lines commented out.

**Reading it (C):** `hub_storage_get_direct(&d)` fills a `hub_storage_direct_t`: `d.on` (`false`
unless the file says on), `d.max_copies` and `d.frames` (0 unless the file sets a valid value: 0 is
"the build's default" for `net_mcast_set_direct()`), and per key (`HUB_STORAGE_DIRECT_KEY_ON`,
`_MAX_COPIES`, `_FRAMES`) its source `d.src[key]` and `d.line[key]`, with the three sources and the
line rule of the venue details (`HUB_STORAGE_VENUE_DEFAULT`, `_SET`, `_INVALID`). From memory, never
blocks, any task; before `hub_storage_start()` and without a card: nothing set. `on` has no "build's
default" value of its own, so the caller decides when it is not set:

```c
hub_storage_direct_t d;
hub_storage_get_direct(&d);
bool on = d.src[HUB_STORAGE_DIRECT_KEY_ON] == HUB_STORAGE_VENUE_SET ? d.on : IS_ENABLED(CONFIG_HUB_MCAST_DIRECT);
net_mcast_set_direct(on, d.max_copies, d.frames);
```

## kit.ini: the settings the hub writes

`/sdcard/kit.ini` holds the two kit settings the control API changes at run time: the measured Auracast
path latency and the Wi-Fi channels the Bluetooth channel map avoids. Its keys, values, defaults and the
rules for reading it belong to the control API ([control-api.md](control-api.md) "The settings the hub
writes: `kit.ini`", `hub_api_kit_parse()` / `hub_api_kit_format()`); hub_storage only keeps the **text**
and does not parse it. It is the one file the hub writes that the operator may also edit (with the hub
off), so unlike `control.ini` it is written, and unlike the profiles it is not parsed on write: `hub_ctl`
(the only caller) writes what `hub_api_kit_format()` produced.

- **Read:** `hub_storage_kit_read(buf, cap, &len)` returns the file's text, NUL-terminated, whenever the
  caller asks (the file is read from the card each time, under the card lock). `HUB_STORAGE_ERR_NOT_FOUND`
  when there is no file (a fresh card: nothing is stored), `_NO_CARD`, `_TOO_LARGE` over
  `HUB_STORAGE_KIT_MAX_BYTES` (1024) or over `cap - 1` (`buf` is then `""`), `_IO`, `_BUSY`.
- **Write:** `hub_storage_kit_write(text, len)` replaces the whole file, atomically as the profiles are
  ([Atomic writes](#atomic-writes): `kit.tmp` then `kit.new` then `kit.ini`). `_TOO_LARGE` over 1024 bytes
  (nothing is written), `_NO_CARD`, `_IO` (the card failed a write, full, removed: the old file is still
  there, or the whole new one after the next mount), `_BUSY`. A text of length 0 is a valid (empty) file.
- **Recovery at mount:** `kit.tmp` is deleted, `kit.new` is put in place, before anything reads the file
  (the same pass as `profile.*`).
- **A card that cannot be written:** the rule of [A card that cannot be written](#a-card-that-cannot-be-written)
  applies: after the first write the card itself fails, `hub_storage_kit_write()` returns `HUB_STORAGE_ERR_IO` at
  once without touching the card, and `kit_read()` still reads. `hub_ctl` answers `"stored": false`.
- **On air:** allowed. It is the card, never the P4's internal flash, and one small file; the write can block
  for tens of milliseconds, so call it from the control task, never from the audio path.
- **Log:** the hub logs `kit.ini saved (N bytes)` and, for a failed write, `kit.ini not saved: the card failed the
  write`.

## Journal

`hub_storage_journal_line(text)` appends one line to `/sdcard/journal/NNNNN.txt`. It never blocks: it
copies the line into a queue of `HUB_STORAGE_JOURNAL_QUEUE_LEN` entries (default 16) and returns. The
log writer task writes queued journal lines before metrics lines and runs `fflush` + `fsync` after
each batch, so a line reaches the card within a few tens of milliseconds. It returns `false` when the
line was not queued (no card, the journal file failed, or the queue is full); the caller then keeps it
in the hub's log (`hub_ctl: journal: ...`). A full queue counts the line as dropped and writes a
`# N line(s) dropped` comment, as in the CSV.

What goes into a line is `hub_ctl`'s (control-api.md "Journal": front end, client, action, fields,
result; never a PIN or a profile's text). The file format is sdstore's:

```
# auracast-cinema journal v1, boot 00042: <ms since boot> <entry> per line (docs/storage.md)
15234 state setup -> on_air
98311 touch reload_profile -> CONFIRM_REQUIRED
```

- Line 1 is the header with the format version (`v1`) and the boot number. Lines starting with `#`
  are comments.
- Each entry: the milliseconds since boot when `hub_storage_journal_line()` was called (the clock of
  the hub's log, `I (15234) ...`), one space, the entry. The entry is cut at 240 bytes on a UTF-8
  character boundary; tabs, CR, LF and other control characters become spaces, so one entry is always
  one line.
- UTF-8, LF line ends. A file per boot; the card keeps all of them (delete old ones on a PC).

## C API

`hub_storage.h` (public types in `hub_storage_types.h`, which it includes). The profile functions
may block on the card for tens of milliseconds: call them from a control task (`hub_ctl`, a request
handler), never from the audio path. They are serialised by one lock; one that waits more than 2 s
for it returns `HUB_STORAGE_ERR_BUSY`. `hub_storage_get_pin()` and `hub_storage_get_venue()` answer
from memory (the file was read at mount). `hub_storage_log_line()` and `hub_storage_journal_line()` never block and may be called
from any task (not from an ISR).

| Function | What |
|---|---|
| `hub_storage_start()` | mount, recovery, boot counter, example profile, `control.ini`, log writer |
| `hub_storage_ready()` | the card is mounted |
| `hub_storage_load_profile(name, out, err, len)` | parse `profile.ini` (NULL) or another file on the card; the message names the file |
| `hub_storage_log_line(line)` | one CSV line, non-blocking |
| `hub_storage_set_log_header(header)` | the header of a new CSV file (call before `hub_storage_start()`); `hub_app` sets its own (with `clk_ppm,clk_wire_ppm,clk_warn` after `usb_underruns`), the built-in default is only the fallback |
| `hub_storage_get_stats(out)` | mounted, boot number, CSV and journal lines written/dropped, logging failed, card size, `card_read_only` (added 2026-09-30: the card failed a write this boot); for the UI |
| `hub_storage_profile_name_ok(name)` | the library name rule |
| `hub_storage_profile_list(out, max, &total)` | the library, sorted; `total` may exceed `max` (then the first `max` names) |
| `hub_storage_profile_read(name, buf, cap, &len)` | a library file's text, or the live file for `profile.ini`; NUL-terminated |
| `hub_storage_profile_load(name, out, &line, msg, len)` | read and parse (same names as read) |
| `hub_storage_profile_save(name, text, len, &line, msg, len)` | parse, then write atomically |
| `hub_storage_profile_delete(name)` | remove a library file |
| `hub_storage_profile_select(name)` | copy a library file to `profile.ini`, atomically |
| `hub_storage_get_pin(out, cap)` | the PIN state and digits (`cap` >= `HUB_STORAGE_PIN_MAX + 1`, else NONE) |
| `hub_storage_journal_line(text)` | one journal entry, non-blocking; `false` = not queued |
| `hub_storage_err_name(err)` | `"OK"`, `"NO_CARD"`, ... for logs |
| `hub_storage_get_venue(out)` | the venue details read from `control.ini` at mount, or their defaults, with each one's source (added 2026-09-29) |
| `hub_storage_venue_ok(field, s, len)` | the value rule of one venue detail (`hub_storage_types.h`, added 2026-09-29) |
| `hub_storage_kit_read(buf, cap, &len)` | the text of `/sdcard/kit.ini`, NUL-terminated ([kit.ini](#kitini-the-settings-the-hub-writes), added 2026-10-25) |
| `hub_storage_kit_write(text, len)` | replace `/sdcard/kit.ini` atomically; at most `HUB_STORAGE_KIT_MAX_BYTES` (added 2026-10-25) |
| `hub_storage_get_direct(out)` | the direct-copies setting read from `control.ini` at mount (`[direct]`), with each key's source (added 2026-09-30) |
| `hub_storage_set_hub_address(addr, no_film_playing, &bad_key)` | rewrite the five `[venue] hub_*` lines of `control.ini`, atomically, never on air; counts at the next start ([The hub's address](#the-hubs-address), added 2026-10-26) |
| `hub_storage_hub_addr_check(addr)`, `hub_storage_hub_addr_ok(ip, mask, gw)`, `hub_storage_ipv4_parse(s, len, &ip)`, `hub_storage_hub_key_name(key)`, `hub_storage_hub_addr_err_name(err)` | the address rules, the dotted-quad rule and the names (`hub_storage_types.h`, pure, added 2026-10-26) |

`hub_storage_err_t` and the control API's errors ([control-api.md](control-api.md) "Errors"):

| `hub_storage_err_t` | When | control-api `error` |
|---|---|---|
| `HUB_STORAGE_OK` | done | `ok` |
| `HUB_STORAGE_ERR_NO_CARD` | no card mounted | `NO_CARD` |
| `HUB_STORAGE_ERR_BAD_NAME` | a name that breaks the rule, or `profile.ini` where a library name is needed | `BAD_ARG` (`field` = `name`) |
| `HUB_STORAGE_ERR_NOT_FOUND` | no such file | `NOT_FOUND` |
| `HUB_STORAGE_ERR_TOO_LARGE` | over 8192 bytes (`kit.ini`: 1024), or over the caller's buffer | `INVALID` (`line` 0) |
| `HUB_STORAGE_ERR_INVALID` | show_profile refused the text: its message and line | `INVALID` (`line`) |
| `HUB_STORAGE_ERR_IO` | the card failed a read or write (full, read-only, removed), or failed a write earlier in this boot | `NO_CARD` |
| `HUB_STORAGE_ERR_BUSY` | another card operation held the lock for 2 s | `BUSY` |

The pure file logic (names, list, atomic replace and recovery, `control.ini`'s PIN, venue details and
direct-copies setting, the journal line, the log files, and the rule that stops writing after the
first write the card fails) is in `storage_files.c` and host-tested (suite `hub_storage`,
`tests/host`), with real files in a temporary folder and a fake card that fails writes.

### RAM

Since 2026-11-07 hub_storage keeps its large buffers in PSRAM (`EXT_RAM_BSS_ATTR`), not in the internal
DMA-capable RAM the show line runs short of: the 8 KB text buffer for profiles and `control.ini`, and
two 2.1 KB parsed profiles (the save check and the example written at mount). The text buffer sits on a
128-byte cache line. The reason: `fread()`/`fwrite()` of 128 bytes or more go straight to FatFs (picolibc),
and FatFs reads or writes whole sectors directly from the caller's buffer. The SD driver DMAs such a
PSRAM buffer directly when its start and length are cache-line aligned. Any other buffer goes through a
temporary buffer from the DMA-capable heap, up to 16 sectors (8 KB) per call. The parts of a file shorter
than a sector go through FatFs's per-file buffer, which is also in PSRAM and aligned
(`CONFIG_FATFS_ALLOC_PREFER_EXTRAM`, `_PREFER_ALIGNED_WORK_BUFFERS`). Callers of `hub_storage_profile_read()`,
`_save()` and `hub_storage_kit_*()` pass their own buffers; hub_ctl's are aligned the same way.

## Log tap

Component `hub_logtap` (header `hub_logtap.h`) keeps a copy of this boot's ESP-IDF log in RAM, for
`GET /api/v1/log` and `GET /api/v1/log.txt` ([control-api.md](control-api.md) "HTTP"), which the web
server (`hub_web`) and the laptop cable (`hub_console`) answer. Nothing goes to the card or to flash;
a restart starts an empty log.

- **Start.** `hub_logtap_start()` runs first in `app_main()`, before other components log. It takes
  its memory and puts a hook in front of the log output (`esp_log_set_vprintf`): every line still goes
  to the serial console first, as without the tap. The tap does not see what is printed before the
  call (the bootloader, ESP-IDF's start-up lines) or with `printf()`. Without memory, or with
  `CONFIG_LOG_VERSION_2` (the tap needs log v1, one output call per line), it returns `false`.
  `hub_logtap_started()` is what `info.features.log` reports; without the tap the log requests answer
  `NOT_SUPPORTED`.
- **What is kept.** The first `CONFIG_HUB_LOGTAP_HEAD_KB` of the boot (default 32 KB: versions,
  profile, card, links) stay for the whole boot, and the last `CONFIG_HUB_LOGTAP_RING_KB` (default
  512 KB, about 5000 lines of 100 characters) are kept in PSRAM. When the ring is full, the oldest of
  the later lines are dropped. Without PSRAM the tap takes 4 KB and 16 KB of internal RAM.
- **Lines.** Each `ESP_LOGx` call becomes a line `{seq, ms, level, tag, msg}`, parsed from ESP-IDF's
  format `I (1234) hub_ctl: text`. `seq` numbers this boot's lines from 0. `ms` is the number in
  brackets (ms since boot, the journal's clock). `level` is `E`, `W`, `I`, `D` or `V`. A call that
  prints several lines gives several lines with the level, ms and tag of its first one. A line that is
  not in the format (`esp_log_write()` without a prefix) gets level `I`, an empty tag and the time it
  was taken. Colour codes are dropped, control characters (tabs too) become spaces, empty lines are
  skipped. A message is cut on a UTF-8 character boundary at `HUB_LOGTAP_MSG_MAX` = 255 bytes, a tag at
  `HUB_LOGTAP_TAG_MAX` = 31 bytes; the tap looks at the first 320 bytes of one call's output.
- **Never blocks, safe from every task.** The hook formats a call's output into one of four static
  buffers (no stack beyond what `vsnprintf` needs) and copies each line in under a short critical
  section (one record and a few header reads). If four other tasks are formatting at that moment, the
  output is dropped and counted (`dropped`). Like `ESP_LOGx` itself, not for interrupt handlers.
- **No secrets.** The log is readable over the LAN without a PIN (control-api.md "Authentication"),
  and the tap copies what the log prints: no component logs a PIN or a broadcast code.

Reading is by line number, so an answer can go out in pieces (HTTP chunks, several writes on the
cable) while the hub keeps logging. Each call holds the lock for one line.

```c
uint32_t end = hub_logtap_end_seq();          /* stop here: answering logs too */
uint32_t cur = hub_logtap_tail_seq(n);        /* GET /log?n=...; 0 for GET /log.txt */
hub_logtap_line_t line;
while (cur < end && hub_logtap_read(&cur, &line)) {
    /* /log: {"ms": line.ms, "level": "I", "tag": line.tag, "msg": line.msg}, JSON-escaped
     * /log.txt: hub_logtap_line_text(&line, buf, sizeof buf), then send buf */
}
```

- `hub_logtap_tail_seq(n)`: where the last `n` lines start, never before the oldest line of the ring.
  `GET /log` takes `n` from 1 to `HUB_LOGTAP_N_MAX` = 1000, default `HUB_LOGTAP_N_DEFAULT` = 200.
- `hub_logtap_read(&cursor, &line)`: the line at `cursor`, or the next one the tap still holds, with
  `line.lost` = the lines skipped (0 when none); moves `cursor` past it. `false`: no line there yet.
- `hub_logtap_line_text(&line, buf, cap)`: the line as `log.txt` has it, `I (1234) hub_ctl: text` (a
  line without a tag: the message alone), after this comment when `line.lost` > 0:

  ```
  # 42 line(s) not kept: the hub keeps the first and the last lines of a boot
  ```

  `HUB_LOGTAP_TEXT_MAX` bytes always suffice.
- `hub_logtap_get_stats(&st)`: lines this boot, the oldest line kept, head lines, `dropped`, `cut`,
  memory.
- Sizes for the answering side: a `GET /log` answer of 1000 lines can reach about 350 KB after JSON
  escaping (most lines are well under 150 bytes); `log.txt` is at most the head plus the ring (about
  550 KB by default).

The tap (`logtap.c`: parsing, the head and the ring, reading) is host-tested without ESP-IDF (suite
`hub_logtap`, `tests/host`), also with four writer threads and a reader under ThreadSanitizer.

## sdkconfig
Nothing is required. Long file names (`CONFIG_FATFS_LFN_HEAP`) are the ESP-IDF default at the
pinned commit. If someone switches them off, the example file falls back to `profexam.ini` and
library names are limited to 8 characters. `CONFIG_HUB_STORAGE_JOURNAL_QUEUE_LEN` (4..128, default 16)
sets the journal queue. `CONFIG_HUB_LOGTAP_RING_KB` (4..8192, default 512) and
`CONFIG_HUB_LOGTAP_HEAD_KB` (0..1024, default 32) size the log tap.
