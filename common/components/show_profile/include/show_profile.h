/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * show_profile — per-screening settings stored as INI text on the P4's microSD card.
 *
 * One profile describes a screening: the four Auracast broadcasts (name, language,
 * Program_Info, LC3 preset, which S31 board/slot sends it, which USB channel feeds it, or which
 * two USB channels the P4 mixes to mono for it), the global delay/power/mode, and the optional
 * Wi-Fi multicast groups.
 * Format reference: docs/show-profile.md (its "Applies" columns say what a change of each key
 * interrupts, for p4-ctl's on-air guard).
 *
 * Contract "show-profile-format": additions only. Added 2026-09-26 (routing,
 * ADR-0009): show_broadcast_t.mix/mix_with (key mix_with), show_profile_default_ch(). Added
 * 2026-09-27 (card): show_profile_check_card(). Added 2026-09-29 (both cards, ADR-0011):
 * show_route_t, show_other_card_t, show_profile_t.other (section [routes.<n>ch]),
 * show_profile_for_card(), show_profile_set_other_card(). Added 2026-09-30 (presentation time,
 * ADR-0015): show_profile_t.presentation_ms (key [show] presentation_ms), SHOW_PRESENTATION_*_MS.
 * Added 2026-10-05 (phone-only streams, ADR-0019): SHOW_MAX_PHONE_STREAMS, show_phone_stream_t,
 * show_profile_t.phone (sections [phone.1..4], keys [multicast] group.p1..p4) and .other_phone
 * ([routes.<n>ch] usb_channel.p1..p4 / mix_with.p1..p4), show_profile_default_mono8(),
 * show_profile_phone_in_use().
 * Added 2026-10-06 (the film audio plan, ADR-0025 / ADR-0023 / ADR-0020 / ADR-0022): sixteen versions on
 * phones, SHOW_MAX_PHONE_STREAMS_ALL 12 phone-only streams ([phone.1..12], group.p1..p12,
 * usb_channel.p1..p12 / mix_with.p1..p12; show_profile_t.phone and .other_phone hold 12, while
 * SHOW_MAX_PHONE_STREAMS stays 4 for the consumers written before), USB channels up to 16
 * (SHOW_INPUT_CH_MAX 16, [routes.16ch]), show_profile_default_mono16(); show_profile_t.mcast_hub_encode_max
 * ([multicast] hub_encode_max), .mcast_quality_kbps ([multicast] quality), show_profile_mcast_kbps(),
 * show_profile_auto_kbps(); show_profile_t.ui_lang ([show] ui_lang), SHOW_UI_LANG_MAX.
 * Added 2026-10-24 (Option A, four slots per board; Auracast language codes): [broadcast.N] slot 0..3
 * (SHOW_SLOT_MAX; 4..5 reserved, SHOW_SLOT_RESERVED_MAX), show_profile_check_slots(),
 * show_profile_onto_one_board(); lang accepts ISO 639-2/B, ISO 639-1 and BCP 47 tags and stores ISO
 * 639-3 (show_lang_to_639_3(), show_lang_result_t), reported in show_parse_result_t.lang_normalised
 * and .notes.
 * Added 2026-10-29 (stereo versions, ADR-0036 phase S1): SHOW_HAS_STEREO; show_broadcast_t.stereo and
 * show_phone_stream_t.stereo (key stereo: the pair usb_channel + mix_with = usb_channel + 1 kept apart);
 * show_profile_t.auracast_layout ([show] auracast_layout, SHOW_AURACAST_LAYOUT_A / _S, the slots
 * SHOW_LAYOUT_S_SLOT_*); show_stereo_pair_ok(), show_profile_bcast_air_stereo(), show_mono_copy_name(),
 * show_mono_copy_info() (SHOW_MONO_COPY_INFO_MAX), show_mono_copy_preset(); show_profile_check_slots()
 * also checks the layout "S".
 * Added 2026-10-30 (each version's role and the film's original language, ADR-0036 S2): SHOW_HAS_ROLE;
 * show_role_t (SHOW_ROLE_*, the numbers of hub_api_role_t / net_proto's np_role_t), SHOW_ROLE_RULE,
 * show_role_name(), show_role_parse(); show_broadcast_t.role and show_phone_stream_t.role (key role),
 * show_profile_t.original_lang ([show] original_lang); show_profile_phone_in_use() also counts a role.
 * Added 2026-11-04 (the hall's own pair on the analog line out, docs/runbooks/p4-audio-dac5122.md section 9):
 * SHOW_HAS_LINE_OUT; section [line_out] (source, stream, usb_channel, usb_channel_r, mono, level_db) and the
 * [routes.<n>ch] keys line_out.usb_channel / line_out.usb_channel_r: show_line_out_t, show_profile_t.line_out
 * (at the end), SHOW_LINE_SRC_* (the numbers of audio_hub_line_src_t), SHOW_LINE_NONE, SHOW_LINE_SAME,
 * SHOW_LINE_LEVEL_*, show_line_src_name(), show_line_out_is_default(). No section (and a zero-filled
 * line_out) = stream 1 at the build's level, as before.
 *
 * Pure C: no allocation, parses from and serialises to caller-provided buffers.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SHOW_MAX_BROADCASTS    4
#define SHOW_MAX_PHONE_STREAMS 4  /* phone-only streams [phone.1..4] (ADR-0019; added 2026-10-05): the ones every
                                     consumer written before 2026-10-06 handles (hub streams 5..8) */
#define SHOW_MAX_PHONE_STREAMS_ALL 12 /* phone-only streams the profile holds, [phone.1..12] (hub streams 5..16;
                                         added 2026-10-06): loop to this one to see them all */
#define SHOW_MAX_STREAMS (SHOW_MAX_BROADCASTS + SHOW_MAX_PHONE_STREAMS_ALL) /* 16 versions (ADR-0020) */
#define SHOW_MAX_MCAST_GROUPS  4
#define SHOW_NAME_MAX          64 /* show name: up to 63 bytes + NUL */
#define SHOW_BCAST_NAME_MAX    33 /* Broadcast Name: 4..32 UTF-8 bytes + NUL */
#define SHOW_LANG_MAX          4  /* ISO 639-3, 3 lowercase letters + NUL */
#define SHOW_PROGRAM_INFO_MAX  64 /* up to 63 bytes + NUL */
#define SHOW_PRESET_MAX        8  /* "441_2_2" + NUL */
#define SHOW_BCAST_CODE_MAX    17 /* 4..16 bytes + NUL */

#define SHOW_DELAY_MAX_MS      500
#define SHOW_TX_POWER_MIN_DBM  (-30)
#define SHOW_TX_POWER_MAX_DBM  20
#define SHOW_INPUT_CH_MIN      2
#define SHOW_INPUT_CH_MAX      16 /* 8 until 2026-10-06 (the 16-channel card, ADR-0020) */
#define SHOW_PRESENTATION_MIN_MS 100  /* presentation_ms: 0 = off, else MIN..MAX (ADR-0015) */
#define SHOW_PRESENTATION_MAX_MS 2000
#define SHOW_HUB_ENCODE_MAX    8  /* [multicast] hub_encode_max: 0 = the build default, else 1..8 (2026-10-06) */
#define SHOW_UI_LANG_MAX       12 /* [show] ui_lang: up to 11 bytes + NUL, e.g. "ell", "el", "pt-BR" (2026-10-06) */
#define SHOW_MCAST_QUALITY_AUTO 0 /* [multicast] quality = auto (mcast_quality_kbps; 2026-10-06) */
#define SHOW_SLOT_MAX          4  /* [broadcast.N] slot 0..SHOW_SLOT_MAX-1 on a board (2 until 2026-10-24, Option A) */
#define SHOW_SLOT_RESERVED_MAX 6  /* slots 4..5 reserved for Option B (six BISes at 24 kHz); refused today */
#define SHOW_LANG_CODE_MAX     15 /* longest lang value the parser takes, e.g. "sr-Latn-RS" (2026-10-24) */

/* Stereo versions (ADR-0036, added 2026-10-29). Consumers read the fields below under #ifdef SHOW_HAS_STEREO. */
#define SHOW_HAS_STEREO 1
#define SHOW_AURACAST_LAYOUT_A 0 /* [show] auracast_layout = A (default, zero-filled): every broadcast is one mono slot */
#define SHOW_AURACAST_LAYOUT_S 1 /* = S: a stereo broadcast takes its board's slots 0..2 (left, right, mono copy) */
#define SHOW_LAYOUT_S_SLOT_LEFT      0 /* layout S on a board with a stereo broadcast: its left channel (FL) */
#define SHOW_LAYOUT_S_SLOT_RIGHT     1 /* its right channel (FR) */
#define SHOW_LAYOUT_S_SLOT_MONO_COPY 2 /* its mono copy, (L + R) at -6 dB (ADR-0036 points 3 and 6) */
#define SHOW_LAYOUT_S_SLOT_MONO      3 /* the board's one other (mono) broadcast */
#define SHOW_MONO_COPY_INFO_MAX 41     /* the mono copy's Program_Info: up to 40 bytes (what the S31 sends) + NUL */

/* Each version's role and the film's original language (ADR-0036 S2, added 2026-10-30). Consumers read
 * show_broadcast_t.role, show_phone_stream_t.role and show_profile_t.original_lang under #ifdef SHOW_HAS_ROLE. */
#define SHOW_HAS_ROLE 1

/* What a version is (control-api.md "Each version's role and the film's original language"): the names are
 * the key's values, the numbers those of hub_api_role_t and net_proto's np_role_t (a=x-role). The list grows
 * only by addition. */
typedef enum {
    SHOW_ROLE_UNKNOWN = 0, /* "unknown": not said (empty, no key; zero-filled) */
    SHOW_ROLE_ORIGINAL,    /* "original": the film's own sound */
    SHOW_ROLE_DUB,         /* "dub": dubbed into another language */
    SHOW_ROLE_AD,          /* "ad": audio description (the film mix with the describer) */
    SHOW_ROLE_HOH,         /* "hoh": for the hard of hearing (clear dialogue) */
    SHOW_ROLE_KIDS,        /* "kids" */
    SHOW_ROLE_EASY,        /* "easy": easy to understand */
    SHOW_ROLE_COMMENTARY,  /* "commentary" */
    SHOW_ROLE_SPOKEN,      /* "spoken": spoken subtitles over the film mix (ADR-0026 point 3) */
    SHOW_ROLES,
} show_role_t;

/* The role values in the parser's and validate()'s messages, the same text as HUB_API_ROLE_RULE. */
#define SHOW_ROLE_RULE "original, dub, ad, hoh, kids, easy, commentary, spoken or unknown"

/* The analog line out's source and level ([line_out], added 2026-11-04, the hall's own pair). Consumers read
 * show_profile_t.line_out under #ifdef SHOW_HAS_LINE_OUT; p4-ctl hands it to audio_hub_set_line_out(). */
#define SHOW_HAS_LINE_OUT 1
#define SHOW_LINE_SRC_STREAM 0 /* source = stream: a hub stream 1..16 (AUDIO_HUB_LINE_SRC_STREAM), the default */
#define SHOW_LINE_SRC_USB    1 /* source = usb: USB channels as they come, before any route (AUDIO_HUB_LINE_SRC_USB) */
#define SHOW_LINE_SRC_OFF    2 /* source = off: silence (AUDIO_HUB_LINE_SRC_OFF) */
#define SHOW_LINE_SRCS       3
#define SHOW_LINE_STREAM_MAX SHOW_MAX_STREAMS /* stream 1..16 */
#define SHOW_LINE_NONE  (-1) /* usb_channel: not set; usb_channel_r: usb_channel on both sides (audio_hub's -1) */
#define SHOW_LINE_SAME  (-2) /* other_usb_channel(_r): no such key in [routes.<n>ch], so [line_out]'s value */
#define SHOW_LINE_LEVEL_MIN_DB (-60)
#define SHOW_LINE_LEVEL_MAX_DB 0

typedef enum { SHOW_MODE_NORMAL = 0, SHOW_MODE_SHOW = 1 } show_mode_t;

typedef struct {
    bool enabled;
    char name[SHOW_BCAST_NAME_MAX];
    char lang[SHOW_LANG_MAX];
    char program_info[SHOW_PROGRAM_INFO_MAX];
    char preset[SHOW_PRESET_MAX]; /* BAP broadcast preset, e.g. "24_2_1" */
    uint8_t rtn;                  /* 0 = preset default, else 1..15 */
    char board;                   /* 'A' or 'B' */
    uint8_t slot;                 /* 0..SHOW_SLOT_MAX-1 on that board (0 or 1 until 2026-10-24) */
    uint8_t usb_channel;          /* 0-based, < input_channels */
    bool encrypted;
    char broadcast_code[SHOW_BCAST_CODE_MAX];
    uint32_t broadcast_id; /* 24-bit; 0 = automatic (transmitter keeps a stable random id) */

    /* routing (2026-09-26, ADR-0009). Zero-filled = mono from usb_channel alone, as before. */
    bool mix;         /* true: the P4 sends the mono mix (usb_channel + mix_with) / 2, i.e. -6 dB */
    uint8_t mix_with; /* second USB channel of the mix (0-based, < input_channels, != usb_channel);
                         ignored while mix is false */

    /* stereo (2026-10-29, ADR-0036). false (zero-filled) = mono, as before. true: the version is the
     * pair usb_channel (left, 0-based even: USB 1, 3, ... 15) + mix_with = usb_channel + 1 (right), with
     * mix true (show_stereo_pair_ok()), kept apart for every stereo destination; every mono destination
     * plays the mix above. On Auracast it is stereo only under SHOW_AURACAST_LAYOUT_S
     * (show_profile_bcast_air_stereo()). */
    bool stereo;

    /* role (2026-10-30, ADR-0036 S2): show_role_t; SHOW_ROLE_UNKNOWN (zero-filled) = not said, as before.
     * Announced on its phone stream (a=x-role); the Auracast broadcast does not carry it. */
    uint8_t role;
} show_broadcast_t;

typedef struct {
    uint8_t ip[4];
    uint16_t port;
} show_mcast_group_t;

typedef struct {
    bool enabled;
    show_mcast_group_t group[SHOW_MAX_MCAST_GROUPS]; /* group[i] carries broadcast i+1 */
    bool sap;                                        /* announce the streams with SAP */
    bool double_send;                                /* send every RTP packet twice, 20 ms apart */
} show_multicast_t;

/* One broadcast's USB route: the fields of show_broadcast_t with the same names. Added 2026-09-29. */
typedef struct {
    uint8_t usb_channel;
    bool mix;
    uint8_t mix_with; /* ignored while mix is false */
} show_route_t;

/* The routes for the other USB card (section [routes.<n>ch], docs/show-profile.md "One microSD card
 * for both ports"): used instead of the [broadcast.N] routes when the hub has a card with
 * input_channels channels. input_channels 0 = no such section (zero-filled). Added 2026-09-29. */
typedef struct {
    uint8_t input_channels;                  /* 0 = none; else 2..8 and != show_profile_t.input_channels */
    show_route_t route[SHOW_MAX_BROADCASTS]; /* route[i] replaces bcast[i]'s usb_channel/mix/mix_with */
} show_other_card_t;

/* A phone-only stream (section [phone.<i+1>], ADR-0019; added 2026-10-05): a version sent to phones
 * (Wi-Fi multicast and direct copies) but not on Auracast, so it has no preset, board, slot or code.
 * Zero-filled = disabled (no such stream), so a profile built before it has no phone-only streams. */
typedef struct {
    bool enabled;
    char name[SHOW_BCAST_NAME_MAX];           /* 4..32 UTF-8 bytes, unique across broadcasts and phone streams */
    char lang[SHOW_LANG_MAX];                 /* ISO 639-3, as show_broadcast_t.lang */
    char program_info[SHOW_PROGRAM_INFO_MAX]; /* up to 63 bytes */
    uint8_t usb_channel;                      /* 0-based, < input_channels; blank: 4 + i (the mono8 layout) */
    bool mix;                                 /* as show_broadcast_t.mix: (usb_channel + mix_with) / 2 */
    uint8_t mix_with;                         /* ignored while mix is false */
    show_mcast_group_t group;                 /* [multicast] group.p<i+1>; blank (and all zero): 239.255.10.(5+i):(5012+2i) */
    bool stereo; /* as show_broadcast_t.stereo (2026-10-29, ADR-0036): the pair kept apart; false = mono */
    uint8_t role; /* as show_broadcast_t.role (2026-10-30): show_role_t, SHOW_ROLE_UNKNOWN = not said */
} show_phone_stream_t;

/* The analog line out ([line_out], added 2026-11-04; docs/show-profile.md "The hall's line out"): what the hall's
 * speakers play, independent of the broadcasts and phone streams (any USB channels, also ones a version reads).
 * show_profile_blank() sets the defaults below; zero-filled is the default too (stream 1 at the build's level, as
 * before), so a caller that memsets a profile and fills the older fields gets today's behaviour. */
typedef struct {
    uint8_t source;      /* SHOW_LINE_SRC_STREAM (default, 0), _USB or _OFF */
    uint8_t stream;      /* with STREAM: the hub stream 1..16 (1..4 the broadcasts, 5..16 the phone streams);
                            default 1; 0 (zero-filled) = 1 */
    int8_t usb_channel;  /* with USB: the left channel, 0-based, < input_channels; SHOW_LINE_NONE (blank) = not set */
    int8_t usb_channel_r; /* with USB: the right channel, 0-based, != usb_channel; SHOW_LINE_NONE (blank) = usb_channel
                             on both sides */
    bool mono;           /* with USB and usb_channel_r: both sides (L + R) / 2 (ADR-0036 rule 3); else no effect */
    bool level_set;      /* false (default, zero-filled) = the build's level (AUDIO_HUB_LINE_LEVEL_DEFAULT, -6 dB) */
    int8_t level_db;     /* with level_set: SHOW_LINE_LEVEL_MIN_DB..0 whole dB below the DAC's full scale */
    /* [routes.<n>ch] line_out.usb_channel / line_out.usb_channel_r: the values on the other card (used only while
     * show_profile_t.other.input_channels != 0); SHOW_LINE_SAME (default) = the value above on that card too.
     * show_profile_for_card() swaps each one that is not SHOW_LINE_SAME with the value above. */
    int8_t other_usb_channel;
    int8_t other_usb_channel_r;
} show_line_out_t;

typedef struct {
    char name[SHOW_NAME_MAX];
    uint16_t extra_delay_ms;
    int8_t tx_power_dbm;
    show_mode_t mode;
    uint8_t input_channels;
    show_broadcast_t bcast[SHOW_MAX_BROADCASTS]; /* bcast[i] is section [broadcast.<i+1>] */
    show_multicast_t mcast;

    /* both cards (2026-09-29, ADR-0011). Zero-filled = the profile is for input_channels only. */
    show_other_card_t other;

    /* presentation time T (2026-09-30, ADR-0015): ms from the sound leaving the laptop to every
     * listener hearing it (phones, Auracast, the local output). 0 = off (zero-filled): every path
     * plays as before; else SHOW_PRESENTATION_MIN_MS..SHOW_PRESENTATION_MAX_MS, and extra_delay_ms
     * must then be 0. */
    uint16_t presentation_ms;

    /* phone-only streams (2026-10-05, ADR-0019). Zero-filled = none: the profile behaves as before.
     * The hub's streams are numbered 1..16: broadcasts 1..4, then phone streams 1..12 as 5..16.
     * 12 since 2026-10-06 (ADR-0020's sixteen versions): consumers that loop to SHOW_MAX_PHONE_STREAMS
     * (4) see [phone.1..4] exactly as before and ignore [phone.5..12] until they are ported. */
    show_phone_stream_t phone[SHOW_MAX_PHONE_STREAMS_ALL]; /* phone[i] is section [phone.<i+1>] */
    show_route_t other_phone[SHOW_MAX_PHONE_STREAMS_ALL];  /* phone[i]'s route on the card of other (used
                                                              only while other.input_channels != 0) */

    /* the film audio plan (2026-10-06, ADR-0025 / ADR-0023). Zero-filled = as before: the build's
     * number of hub-encoded streams and ADR-0025's bitrate table. */
    uint8_t mcast_hub_encode_max; /* [multicast] hub_encode_max: phone streams the hub encodes itself (the
                                     first ones sent, in stream order), the laptop the rest; 0 = the
                                     build default (CONFIG_HUB_MCAST_HUB_ENCODE_MAX), else 1..8 */
    uint8_t mcast_quality_kbps;   /* [multicast] quality: 0 = auto (show_profile_auto_kbps()), else the
                                     Opus bitrate of every phone stream: 64, 96 or 128 kbit/s */

    /* the touchscreen's language (2026-10-06, ADR-0022 point 4): "" = the build's CONFIG_HUB_UI_LANG,
     * else ISO 639-3 ("ell") as the Show Player's festival language, ISO 639-1 ("el") or with a region
     * ("pt-BR"): 2..3 letters, then '-' or '_' groups of 1..8 letters or digits. */
    char ui_lang[SHOW_UI_LANG_MAX];

    /* the Auracast layout (2026-10-29, ADR-0036 point 5): SHOW_AURACAST_LAYOUT_A (0, zero-filled: as
     * before) or SHOW_AURACAST_LAYOUT_S ([show] auracast_layout = S). Under S a board that carries a
     * stereo broadcast sends it on slots 0 (left) and 1 (right) with its mono copy on slot 2, and one
     * mono broadcast on slot 3; a board without one is as under A. The firmware sends A until the
     * layout round (ADR-0036 S3). */
    uint8_t auracast_layout;

    /* the film's original language (2026-10-30, ADR-0036 S2; [show] original_lang): ISO 639-3 ("ell"), or ""
     * (zero-filled) = unknown, as before. The parser rewrites other forms as for lang (show_lang_to_639_3()). */
    char original_lang[SHOW_LANG_MAX];

    /* the analog line out (2026-11-04, the hall's own pair; section [line_out]): see show_line_out_t. The
     * defaults (show_profile_blank()) play stream 1 at the build's level, as before the section existed. */
    show_line_out_t line_out;
} show_profile_t;

typedef struct {
    int line;           /* 1-based line of the error; 0 = no error or a cross-field (validation) error */
    unsigned warnings;  /* unknown sections/keys that were ignored */
    char message[96];   /* human-readable error, empty on success */

    /* language codes (2026-10-24): lang values the parser rewrote to ISO 639-3 (show_lang_to_639_3()).
     * Zero/empty when none; set on success too, for the operator to see. */
    unsigned lang_normalised; /* how many lang values were rewritten */
    char notes[128];          /* "broadcast.2.lang gre -> ell; phone.1.lang pt-BR -> por", "..." at the end
                                 when more did not fit */
} show_parse_result_t;

/* show_lang_to_639_3()'s result (2026-10-24). */
typedef enum {
    SHOW_LANG_BAD = 0,        /* not a language code it knows; out is "" */
    SHOW_LANG_KEPT = 1,       /* already ISO 639-3 (stored lowercase) */
    SHOW_LANG_NORMALISED = 2, /* rewritten: ISO 639-2/B, ISO 639-1 or a BCP 47 tag's subtags dropped */
} show_lang_result_t;

/**
 * Blank profile used as the parse starting point: all broadcasts disabled with preset 24_2_1,
 * board/slot/usb_channel following the default layout, multicast disabled with the default groups.
 */
void show_profile_blank(show_profile_t *p);

/**
 * The study's default layout (p.12, p.25): "<venue> INT/EL/AD/KIDS", languages eng/ell/ell/ell,
 * board A slots 0/1 = INT/EL, board B slots 0/1 = AD/KIDS, USB channels 0..3, preset 24_2_1,
 * multicast groups 239.255.10.1..4 : 5004..5010 (disabled). venue NULL/empty -> "Cinema";
 * long venue names are cut on a UTF-8 boundary so every broadcast name fits in 32 bytes.
 */
void show_profile_default(show_profile_t *p, const char *venue);

/**
 * The default layout for a USB sound card with input_channels channels (usb_audio_channels()):
 *  - 8 channels: four stereo pairs mixed to mono, broadcast N = USB channels 2N-2 and 2N-1
 *    (INT = USB 1+2, EL = 3+4, AD = 5+6, KIDS = 7+8, 1-based as on the screen);
 *  - 4..7 channels: show_profile_default() (mono, USB channels 0..3) with input_channels set;
 *  - 2..3 channels: the same, with the broadcasts whose channel does not exist disabled;
 *  - 9..16 channels (2026-10-06): the mono layout, show_profile_default() with input_channels set (16:
 *    show_profile_default_mono16(); the blank phone streams on USB 5..16 stay disabled).
 * input_channels is clamped to SHOW_INPUT_CH_MIN..SHOW_INPUT_CH_MAX (2..8 until 2026-10-06, when no
 * hub passed more than 8). The result always passes show_profile_validate().
 * show_profile_default(p, venue) == show_profile_default_ch(p, venue, 4). Added 2026-09-26 (routing).
 */
void show_profile_default_ch(show_profile_t *p, const char *venue, uint8_t input_channels);

/**
 * The mono 8-channel layout (ADR-0019 point 3, prepare_film -Layout mono8): eight mono versions, one
 * USB channel each. Broadcasts 1..4 = USB 1..4 (usb_channel 0..3), exactly show_profile_default()'s
 * broadcasts, and phone streams 1..4 = USB 5..8 (usb_channel 4..7), left disabled and unnamed: the
 * film plan or the operator names and enables those that carry a version. input_channels = 8.
 * Serialised, it differs from show_profile_default() only in input_channels. Added 2026-10-05.
 */
void show_profile_default_mono8(show_profile_t *p, const char *venue);

/**
 * The mono 16-channel layout (the 16-channel card, ADR-0020): sixteen mono versions, one USB channel
 * each. Broadcasts 1..4 = USB 1..4 as show_profile_default(), phone streams 1..12 = USB 5..16
 * (usb_channel 4..15), left disabled and unnamed. input_channels = 16. The same as
 * show_profile_default_ch(p, venue, 16). Added 2026-10-06.
 */
void show_profile_default_mono16(show_profile_t *p, const char *venue);

/**
 * True if phone stream i (0-based, 0..SHOW_MAX_PHONE_STREAMS_ALL-1) is in use: enabled, or with a name,
 * lang, program_info or (since 2026-10-30) a role. Only such streams are written by show_profile_serialize()
 * (with their group.pN and usb_channel.pN lines), so a profile without phone streams is written exactly as
 * before. Added 2026-10-05 (0..3; 0..11 since 2026-10-06).
 */
bool show_profile_phone_in_use(const show_profile_t *p, int i);

/**
 * ADR-0025's quality table: the Opus bitrate (kbit/s) of the phone streams the hub encodes itself when
 * it encodes hub_encoded of them: 1..4 -> 128, 5..6 -> 96, 7 or more -> 64 (0 -> 128). Added 2026-10-06.
 */
uint8_t show_profile_auto_kbps(unsigned hub_encoded);

/**
 * The Opus bitrate (kbit/s) of a phone stream under p's [multicast] quality, before p4-mcast's airtime
 * guard (which may lower it, never raise it): a forced quality (mcast_quality_kbps 64/96/128) for every
 * stream; auto: show_profile_auto_kbps(hub_encoded) for a hub-encoded stream, 128 for a laptop-encoded
 * one (ADR-0023, ADR-0025 point 5). Added 2026-10-06.
 */
uint8_t show_profile_mcast_kbps(const show_profile_t *p, unsigned hub_encoded, bool laptop_encoded);

/**
 * Parse INI text (need not be NUL-terminated). Starts from show_profile_blank(); a [broadcast.N]
 * section that is present is enabled unless it says "enabled = false". Stops at the first error.
 * On success also runs show_profile_validate(). res may be NULL.
 */
bool show_profile_parse(const char *text, size_t len, show_profile_t *out, show_parse_result_t *res);

/**
 * Cross-field checks (ranges, uniqueness of board/slot and of the USB channels, multicast groups).
 * Every USB channel an enabled broadcast reads (usb_channel, and mix_with when mix is set) must be
 * below input_channels and read by no other enabled broadcast. The same rules for p->other's routes
 * against p->other.input_channels, when it is set (and it must differ from input_channels).
 * presentation_ms is 0 or SHOW_PRESENTATION_MIN_MS..SHOW_PRESENTATION_MAX_MS, and while it is set
 * extra_delay_ms must be 0.
 * Phone-only streams (2026-10-05): an enabled one needs a name (4..32 bytes) and a lang; names are
 * unique and no USB channel is read twice across the enabled broadcasts AND phone streams (also in
 * p->other_phone against p->other); with multicast enabled its group.pN is a multicast group distinct
 * from group.1..4 and from the other enabled phone streams' groups. At least one broadcast must still
 * be enabled.
 * The film plan (2026-10-06): mcast_hub_encode_max 0..SHOW_HUB_ENCODE_MAX, mcast_quality_kbps 0 (auto),
 * 64, 96 or 128, ui_lang empty or a language code (show_profile_t.ui_lang). Checked whether or not
 * multicast is enabled.
 * Stereo (2026-10-29): an enabled broadcast or phone stream with stereo set must be a pair
 * (show_stereo_pair_ok(), also its [routes.<n>ch] route), else "broadcast.2 stereo: USB 4+5 is not a
 * pair; use usb_channel = 2, mix_with = 3 (USB 3+4)": never silently mono. auracast_layout is A or S;
 * under S each board has at most one enabled stereo broadcast, on slot 0, no other enabled broadcast on
 * its slots 1-2, and its mono copy's name (show_mono_copy_name()) is unique among the enabled names.
 * Roles (2026-10-30): every broadcast's and phone stream's role (enabled or not) is below SHOW_ROLES
 * ("broadcast.2.role: original, dub, ..."); original_lang is "" or 3 lowercase letters.
 * Line out (2026-11-04): source below SHOW_LINE_SRCS, stream 0..16 (0 = 1), level_db -60..0 with level_set;
 * with source usb: usb_channel set ("line_out: source usb needs usb_channel"), both channels below input_channels
 * ("line_out.usb_channel: USB 1..8 on this 8-channel profile") and usb_channel_r != usb_channel; the same for the
 * other card's values against p->other.input_channels. The line out may read any USB channel, also one a
 * broadcast or phone stream reads (no uniqueness rule).
 */
bool show_profile_validate(const show_profile_t *p, char *err, size_t err_len);

/**
 * The USB card check (decided 2026-09-26; show-profile.md "The USB card"): p->input_channels says
 * which card the profile was written for (a file without the key: 4) and must equal this hub's
 * card_channels (usb_audio_channels()). Callers check it after parsing instead of overwriting
 * input_channels. The same rule and text as hub_api_card_check(). It ignores p->other: the hub
 * uses show_profile_for_card(), which also takes a file's [routes.<n>ch] section for this card.
 * @return false with "profile for the 4-channel USB card; this Inclusia has the 8-channel card" in err
 *         (at most 76 bytes + NUL, so show_parse_result_t.message holds it); err may be NULL and is
 *         left as it is on success. Added 2026-09-27 (card).
 */
bool show_profile_check_card(const show_profile_t *p, uint8_t card_channels, char *err, size_t err_len);

/**
 * The USB card check for a profile that may hold routes for both cards (ADR-0011: the card depends
 * on the port and is fixed for a boot). Callers use it instead of show_profile_check_card():
 *  - p->input_channels == card_channels: true, p unchanged;
 *  - p->other.input_channels == card_channels (the file has a [routes.<n>ch] section for this card):
 *    true, and p is turned into the profile for this card: input_channels and every broadcast's
 *    usb_channel/mix/mix_with are swapped with p->other (and every phone stream's with
 *    p->other_phone, 2026-10-05), so p->other now holds the routes of the card
 *    the file was written for and show_profile_serialize() still writes a file for both cards;
 *    calling it again with the other count swaps back;
 *  - otherwise false with show_profile_check_card()'s message, p unchanged.
 * A profile that passed show_profile_validate() still passes it after a swap.
 * Added 2026-09-29 (both cards).
 */
bool show_profile_for_card(show_profile_t *p, uint8_t card_channels, char *err, size_t err_len);

/**
 * Gives p routes for another card: p->other = the routes of show_profile_default_ch(.., card_channels)
 * (8: USB pairs 1+2 ... 7+8 mixed; 4 or 16: USB 1..4 mono), and p->other_phone the phone streams' blank
 * routes (USB 5..16 mono, which an enabled phone stream may have to change). card_channels 0 removes
 * them. Returns false and leaves p unchanged if card_channels is p->input_channels or outside
 * 2..SHOW_INPUT_CH_MAX (other than 0).
 * Added 2026-09-29 (both cards).
 */
bool show_profile_set_other_card(show_profile_t *p, uint8_t card_channels);

/**
 * The slot check of a hub build (docs/show-profile.md "Four slots per board"): every enabled
 * broadcast's slot must be below bus_slots, the slots per board the P4 build sends
 * (audio_hub_bus_slots(): 2 on the stereo I2S builds, 4 on the TDM builds; 0 counts as 2). The hub
 * calls it after show_profile_for_card(); the parser and show_profile_validate() accept 0..3 anywhere.
 * @return false with e.g. "broadcast.3: board A slot 2, but this Inclusia sends slots 0..1 per board"
 *         in err (at most 80 bytes + NUL); err may be NULL and is left as it is on success.
 * Added 2026-10-24 (Option A). Since 2026-10-29 (ADR-0036): a broadcast in Auracast stereo
 * (show_profile_bcast_air_stereo()) needs slots 0..2 of its board: "broadcast.2 stereo needs slots 0..2;
 * this Inclusia sends slots 0..1 per board".
 */
bool show_profile_check_slots(const show_profile_t *p, uint8_t bus_slots, char *err, size_t err_len);

/**
 * Puts every broadcast (enabled or not) on one board: bcast[i] gets board and slot i, so the four
 * broadcasts are slots 0..3 of that board (the dev kit's one S31, Option A). Nothing else changes; a
 * profile that passed show_profile_validate() still passes it. Returns false and leaves p unchanged if
 * board is not 'A' or 'B'. Added 2026-10-24.
 */
bool show_profile_onto_one_board(show_profile_t *p, char board);

/**
 * A language code to ISO 639-3, Auracast's Language LTV (docs/show-profile.md "Language codes"):
 * code is len bytes (no NUL needed, any case): ISO 639-3 (kept), one of the twenty ISO 639-2/B codes
 * (gre -> ell), ISO 639-1 (el -> ell; also iw, in, ji, mo, sh), or either followed by BCP 47 subtags
 * after '-' or '_' (pt-BR -> por), at most SHOW_LANG_CODE_MAX bytes. out gets 3 lowercase letters + NUL
 * ("" when SHOW_LANG_BAD). The parser uses it for [broadcast.N] lang and [phone.N] lang.
 * Added 2026-10-24.
 */
show_lang_result_t show_lang_to_639_3(const char *code, size_t len, char out[SHOW_LANG_MAX]);

/**
 * True if a route is a stereo pair (ADR-0036 point 2): mix set, usb_channel even (0-based: USB 1, 3, ...
 * 15 on the screen) and mix_with == usb_channel + 1. The rule show_profile_validate() applies to every
 * enabled version with stereo set, and hub_api_version_right()'s. Added 2026-10-29.
 */
bool show_stereo_pair_ok(uint8_t usb_channel, bool mix, uint8_t mix_with);

/**
 * True if broadcast i (0-based) goes out on Auracast in stereo: enabled, stereo, and the profile's
 * auracast_layout is SHOW_AURACAST_LAYOUT_S. Its board then sends SHOW_LAYOUT_S_SLOT_LEFT/_RIGHT and the
 * mono copy on SHOW_LAYOUT_S_SLOT_MONO_COPY. Under layout A a stereo broadcast is one mono slot (the mix).
 * Added 2026-10-29.
 */
bool show_profile_bcast_air_stereo(const show_profile_t *p, int i);

/**
 * The mono copy's Broadcast Name (ADR-0036 point 6): name + " mono" ("Cinema EL" -> "Cinema EL mono"),
 * name cut on a UTF-8 boundary (and trailing spaces dropped) so the whole fits in 32 bytes. The word
 * "mono" is the same in every language. Added 2026-10-29.
 */
void show_mono_copy_name(const char *name, char out[SHOW_BCAST_NAME_MAX]);

/**
 * The mono copy's Program_Info: program_info + " - mono", program_info cut on a UTF-8 boundary (and
 * trailing spaces dropped) so the whole fits in 40 bytes, the S31's limit; an empty program_info gives
 * "mono". Added 2026-10-29.
 */
void show_mono_copy_info(const char *program_info, char out[SHOW_MONO_COPY_INFO_MAX]);

/**
 * The mono copy's BAP preset (standard quality, ADR-0036 point 6): the version's own preset when it is
 * already 16 or 24 kHz ("16_*", "24_*"), else "24_2_" with the version's reliability digit ("48_2_2" ->
 * "24_2_2", "48_4_1" -> "24_2_1"). Added 2026-10-29.
 */
void show_mono_copy_preset(const char *preset, char out[SHOW_PRESET_MAX]);

/**
 * The role's key value ("unknown", "original", "dub", "ad", "hoh", "kids", "easy", "commentary", "spoken"),
 * as hub_api_role_name(); "?" outside 0..SHOW_ROLES-1. Added 2026-10-30.
 */
const char *show_role_name(int role);

/**
 * A role value of len bytes (no NUL needed; any case, as the profile's other words) to its show_role_t:
 * empty (len 0 or s NULL) = SHOW_ROLE_UNKNOWN; a text not in SHOW_ROLE_RULE = -1. Added 2026-10-30.
 */
int show_role_parse(const char *s, size_t len);

/**
 * The line out source's key value: "stream", "usb", "off"; "?" outside 0..SHOW_LINE_SRCS-1 (for status texts and
 * JSON). Added 2026-11-04.
 */
const char *show_line_src_name(int source);

/**
 * True if lo plays the default: source stream, stream 1 (or 0), the build's level (the channels and mono are not
 * used then). The writer then leaves the [line_out] section out. Added 2026-11-04.
 */
bool show_line_out_is_default(const show_line_out_t *lo);

/** Write canonical INI. Returns the length written (NUL-terminated), or -1 if cap is too small.
 *  Optional parts are written only when set ([broadcast.N] mix_with, [routes.<n>ch], [show]
 *  presentation_ms and ui_lang, the [phone.N] in use with their group.pN / usb_channel.pN lines,
 *  [multicast] hub_encode_max and quality; since 2026-10-29 stereo = 1 and [show] auracast_layout = S;
 *  since 2026-10-30 role and [show] original_lang; since 2026-11-04 [line_out] when not the default, last,
 *  and [routes.<n>ch] line_out.usb_channel(_r) when set), so a profile without them is written exactly as
 *  before they existed. */
int show_profile_serialize(const show_profile_t *p, char *out, size_t cap);

/* Helpers shared with the firmware. */
bool show_preset_valid(const char *preset);
bool show_utf8_valid(const char *s, size_t len);

#ifdef __cplusplus
}
#endif
