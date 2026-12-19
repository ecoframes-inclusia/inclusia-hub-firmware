/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * tx_events — EVENT (0x30) codes fw-s31-tx sends to the P4 (docs/link-protocol.md, "Event codes").
 * The text says the details in English; the code (and slot_mask / value) is for the P4 and tools to
 * act on. Codes are only ever added.
 *
 * Since 2026-10-24 (contract link-wire-protocol, chain additions) the codes the firmwares share are
 * link_event_code_t in link_proto.h (LINK_EVC_*: INPUT_LOST/BACK, ENCODER_LATE, BIG_RESTART,
 * BIG_START_FAILED, CHAN_MAP_APPLIED/FAILED, IMAGE_CONFIRMED/ROLLED_BACK), sent with the slot_mask and
 * value of the doc's table. The codes below are this firmware's own, in the range 0x8000..0xFFFF the
 * contract leaves free (the P4 logs them with their text). The first bench images (musthaves
 * 47b1b37c, chain be39a31c) sent their own numbers 0x0100..0x0400 for all of them; those clash with
 * the shared table and are gone.
 *
 * Events raised while the link is down are kept (the newest TX_EVENT_PENDING_MAX) and sent when it
 * comes up; the boot event is sent again at every link up, so the P4 always learns why and with
 * which image the board last started.
 */
#pragma once

#define TX_EVENT_PENDING_MAX 8

typedef enum {
    /* Start and image */
    TX_EVT_BOOT = 0x8100,               /* info (warn after a crash): reset reason, firmware version */
    TX_EVT_IMAGE_PENDING = 0x8101,      /* info: a new image runs unconfirmed until it is on air */
    TX_EVT_IMAGE_ROLLBACK_NOW = 0x8102, /* error: a new image did not get on air in time: back to the old one */
    TX_EVT_BT_ASSERT = 0x8103,          /* error (2026-10-26): the last reset was a failed Bluetooth controller
                                         * check; value = its id (e.g. 2841), text: id, parameters, count since
                                         * power-on; sent with the boot event at every link up */

    /* Broadcast */
    TX_EVT_ON_AIR = 0x8200,             /* info: every slot on air (after a start or a restart); text: preset, power */
    TX_EVT_TX_POWER = 0x8201,           /* info; warn when cut to the ceiling; error when not set or read back other */
    TX_EVT_PRESET = 0x8202,             /* warn: the P4 asked another preset than the build's (not taken) */

    /* Audio input */
    TX_EVT_ROUTE = 0x8300,              /* info: a broadcast slot takes another TDM slot */

    /* Settings */
    TX_EVT_LANG_MAPPED = 0x8400,        /* info: a language code was changed to ISO 639-3 (e.g. gre -> ell) */
} tx_event_code_t;

/* STATUS slot[i].error_code */
typedef enum {
    TX_SLOT_ERR_NONE = 0,
    TX_SLOT_ERR_START = 1,            /* the broadcast did not start (self-healing retries every 5 s) */
    TX_SLOT_ERR_ENCODER_LATE = 2,     /* silence frames in the last second (no encoded frame ready) */
    TX_SLOT_ERR_NOT_FED = 3,          /* TDM build: no TDM slot feeds this broadcast slot (silence) */
} tx_slot_error_t;
