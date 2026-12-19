/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * net_mcast — Opus/RTP multicast + SAP for fw-p4-hub (stage 3). See net_mcast.h.
 *
 * Threading: the audio task only calls tap() (copy into an SPSC ring, notify, return). Everything
 * else — Ethernet bring-up, encoding, sockets — runs in one task pinned to core 1, so the EMAC RX
 * task (ETH_MAC_FLAG_PIN_TO_CORE) also lands on core 1 and core 0 stays free for USB/I2S/UART.
 *
 * Direct copies to each phone (ADR-0014, off by default): the same sender task answers the phones' requests on
 * the direct port (net_proto's np_direct_hub_*) and sends each copy right after the multicast packet.
 *
 * Presentation time (ADR-0015, not announced by default): the SDPs carry a=x-presentation:P, P = the show's T minus
 * the hub's send offset; the tap stamps every block so the sender can measure that offset per stream.
 *
 * Film title (none by default): the SDPs carry a=x-title:<title> (net_mcast_set_title); with direct copies on, each
 * copy that asks (flag bit 0) gets its stream's SAP announcement on the copy once per SAP period.
 *
 * Live profile changes (net_mcast_apply_profile): a stream's name, program info and language change only its own
 * SDP (version + 1, announced at once); a broadcast's board/slot and a stream's enabled flag apply with the next frame;
 * the RTP streams go on untouched (same SSRC, no gap). Each stream has its own o= version.
 *
 * Phone-only streams (ADR-0019; docs/multicast.md "Phone-only streams: the hub's side"): up to eight streams, the
 * four broadcasts (1..4) and the profile's enabled [phone.1..4] (5..8, a=x-phone-only), all from audio_hub's 8-wide
 * stream tap (channels 0..3 the broadcast feed, 4..7 the phone feeds). A stream enabled on air that was not streamed
 * since the start starts on air (its encoder opened by the sender task) when its group fits the plan.
 *
 * Laptop-encoded streams (ADR-0023, CONFIG_HUB_MCAST_LAPTOP, off by default; docs/multicast.md "Laptop-encoded
 * streams"): the same task reads the laptop's frames on its UDP port, places each on the tap's clock (audio_hub's USB
 * positions), holds it and sends it, under the hub's own RTP header, at the time that gives the hub's nominal send
 * offset; the first K streams are always the hub's own encodes (src/mcast_laptop.c has the rules).
 *
 * Film audio plan (ADR-0025; docs/multicast.md "Film audio plan: sixteen streams, quality steps, airtime guard"): up to
 * sixteen streams (phone-only streams 9..16 only from the laptop: the stream tap is 8 wide); the hub encoders' Opus
 * bitrate per plan by the number of streams it encodes, with the airtime guard (single send first), and the overload
 * guard during a film (one step down per overloaded second, then shedding; src/mcast_quality.c); the hub's encodes
 * above CONFIG_HUB_MCAST_ENC_CORE1_MAX run on a helper task on core 0, below the audio path. The streams' buffers live
 * in PSRAM.
 *
 * Encode only what sounds (ADR-0028, CONFIG_HUB_MCAST_SHARE_SLEEP, off by default; docs/multicast.md "Encode only what
 * sounds"): a stream whose frames are bit-identical to an earlier stream's sends that stream's encode under its own RTP
 * header, a stream of digital silence sends a pre-encoded Opus silence frame instead of encoding (src/mcast_sound.c),
 * and the load governor keeps the cycle within its margin (src/mcast_governor.c). The load is measured in every build.
 *
 * The phones' reports (ADR-0034, CONFIG_HUB_MCAST_REPORTS, off by default; docs/multicast.md "Reports from the phones:
 * the hub's side"): the SDPs announce a=x-report, the same task takes the REPORTs on the direct port into a table of up
 * to 500 phones in PSRAM (src/mcast_reports.c) for hub_ctl (net_mcast_get_reports) and writes per-stream totals, no
 * ids, to the log every minute and at the end of a film.
 *
 * Encoder-card streams (ADR-0035; docs/multicast.md "Encoder-card streams"; nothing until hub_enc registers): the tap
 * hands each block to hub_enc (the wide stream tap then feeds the ring too) and keeps the blocks' tap times; the card's
 * frames come back through an inbox and are placed and held like laptop frames; the hub's own frames wait the card's
 * budget too, so every stream keeps one send offset; src/mcast_encsrc.c has the state and np_encsrc_rule the sources.
 * The wide tap rounds into the ring only the channels the hub's own encoders may read (none while the card carries
 * every stream; again from the next block when it is lost), and logs its cost per part every 10 s (src/mcast_tap.c).
 */
#include "net_mcast.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_eth_driver.h"
#include "esp_eth_mac_esp.h"
#include "esp_eth_netif_glue.h"
#include "esp_eth_phy_ip101.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "hub_net.h"
#include "freertos/FreeRTOS.h"
#include "freertos/ringbuf.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/dhcp.h"
#include "lwip/inet.h"
#include "lwip/inet_chksum.h"
#include "lwip/ip4.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/prot/dhcp.h"
#include "lwip/prot/udp.h"
#include "lwip/sockets.h"
#include "lwip/udp.h"
#include "sdkconfig.h"

#include "esp_opus_enc.h"

#include "audio_hub.h"
#include "audio_ring.h"
#include "mcast_live.h"
#include "mcast_bench.h"
#include "mcast_laptop.h"
#include "mcast_captions.h"
#include "mcast_cost.h"
#include "mcast_addr.h"
#include "mcast_dhcp.h"
#include "mcast_encsrc.h"
#include "mcast_load.h"
#include "mcast_quality.h"
#include "mcast_governor.h"
#include "mcast_reports.h"
#include "mcast_sound.h"
#include "mcast_stereo.h"
#include "mcast_tap.h"
#include "mcast_title.h"
#include "net_proto.h"

static const char *TAG = "net_mcast";

#define RATE          48000
#define FRAME         960               /* 20 ms at 48 kHz */
#define TAP_BLOCK     240               /* audio_hub delivers 5 ms blocks */
#define CH            AUDIO_HUB_STREAM_CHANNELS /* stream tap: 4 broadcasts + 4 phone feeds, whatever the USB card */
#define FRAME_BYTES   (CH * sizeof(int16_t))
#define RING_BYTES    131072            /* 8192 frames of 8 ch = 170 ms; in PSRAM (net_mcast_start) */
#define STREAMS       MCAST_LIVE_STREAMS /* 16: broadcasts 1..4, phone-only streams 5..16 (ADR-0025) */
#define LATE_FRAMES   (5 * FRAME)       /* > 100 ms buffered: the sender fell behind */
#define PKT_CAP       (NP_RTP_HEADER_LEN + 512)
#define SDP_CAP       896               /* the largest SDP net_mcast writes is 876 bytes (multicast.md "The version's
                                           role": with a=x-report, a=x-role and a=x-orig-lang; 832 refused 836) */
#define SAP_CAP       (NP_SAP_HEADER_LEN + sizeof NP_SAP_MIME_SDP + SDP_CAP)
#define SESSION_ID0   1000u             /* study p.35: EL (broadcast 2) = 1002 */
#define DSCP_EF_TOS   0xB8
#define RATE_MFPS     (RATE * 1000u / FRAME) /* expected frames (= packets per stream) per 1000 s: 50000 */
#define RATE_TOL_MFPS 250u              /* stats line flags RATE! beyond +-0.5 % */
#define OPUS_MAX      (PKT_CAP - NP_RTP_HEADER_LEN)
#define DPKT_CAP      (NP_RTP_HEADER_LEN + 2 + 2 * NP_DIRECT_MAX_FRAMES + NP_DIRECT_MAX_FRAMES * OPUS_MAX)
#define DIRECT_RX_BATCH 16              /* direct-port messages read per wake-up; the rest wait 5 ms */
#define DIRECT_TICK_MS  500u            /* expiry check */
#define DIRECT_TX_WAIT_US   20u         /* Ethernet send queue full: one copy takes 19 us on a 100 Mbit/s wire */
#define DIRECT_TX_BUDGET_US 4000u       /* ... waited for at most this long per 20 ms cycle, then send errors */
#define DIRECT_BATCH_CHUNK  64u         /* copies per call into lwIP's task: other lwIP work gets in between */
#define STAMPS        64                /* tap blocks stamped: 320 ms, more than the ring holds */
#define OFFSET_FIXED_US (NET_MCAST_OPUS_LOOKAHEAD_US + 20000u - 5000u) /* lookahead + frame - FIFO block (multicast.md) */
#define LIVE_DELETES  3                 /* SAP deletions of a paused stream: at once, then with the next 2 ticks */
#define BENCH_CORE1   CONFIG_HUB_MCAST_BENCH_ENC_CORE1 /* ADR-0020 bench test 1: extra encoders, 0 in shows */
#define BENCH_CORE0   CONFIG_HUB_MCAST_BENCH_ENC_CORE0
#define BENCH         (BENCH_CORE1 > 0 || BENCH_CORE0 > 0)
#if CONFIG_HUB_MCAST_LAPTOP || CONFIG_HUB_MCAST_CAPTIONS
#define USB_POS       1                 /* the tap stamps carry audio_hub's USB positions (ADR-0023, ADR-0026) */
#else
#define USB_POS       0
#endif
#if CONFIG_HUB_MCAST_ENC_CORE0 && CONFIG_HUB_MCAST_ENC_SPLIT
#define ENC_SPLIT     true              /* each frame's encodes split between the cores by their cost (2026-10-09) */
#else
#define ENC_SPLIT     false             /* the first CONFIG_HUB_MCAST_ENC_CORE1_MAX on core 1, the rest on core 0 */
#endif
#if CONFIG_HUB_MCAST_SHARE_SLEEP
#define SHARE_SLEEP   true              /* ADR-0028: sharing, sleeping, the load governor */
#else
#define SHARE_SLEEP   false             /* every stream encodes, the overload guard of ADR-0025 */
#endif
#if CONFIG_HUB_MCAST_STEREO
#define STEREO        true              /* ADR-0036 S2: stereo versions announced and sent in stereo where a source can */
#else
#define STEREO        false             /* every stream mono, whatever the profile says */
#endif
#if CONFIG_HUB_MCAST_STEREO && defined(AUDIO_HUB_MAX_STEREO_STREAM_TAPS)
#define STEREO_TAP    1                 /* the card's blocks from audio_hub's stereo stream tap (the pairs' left/right) */
#else
#define STEREO_TAP    0
#endif
#define SILENCE_STEPS 4                 /* pre-encoded silence frames: 64, 96, 128 kbit/s and the build's bitrate */
#if CONFIG_HUB_MCAST_OPUS_LOWDELAY
#define OPUS_APP      ESP_OPUS_ENC_APPLICATION_LOWDELAY /* RESTRICTED_LOWDELAY: CELT only, 2.5 ms lookahead */
#define OPUS_APP_NAME "RESTRICTED_LOWDELAY"
#else
#define OPUS_APP      ESP_OPUS_ENC_APPLICATION_AUDIO    /* CELT at 64 kbit/s too, 6.5 ms lookahead */
#define OPUS_APP_NAME "AUDIO"
#endif

/* Buses of 4 slots (p4-audio's s31tdm, our Option A): the slots a bus carries in this build, as hub_ctl.c
 * takes them. audio_hub_bus_slots() exists only with s31tdm (router.h ROUTER_TDM_SLOTS); before, 2. */
#ifdef ROUTER_TDM_SLOTS
#define BUS_SLOTS() audio_hub_bus_slots()
#else
#define BUS_SLOTS() ((uint8_t)ROUTER_SIDES)
#endif

_Static_assert(RING_BYTES / FRAME_BYTES >= LATE_FRAMES + 2 * FRAME,
               "the ring must hold more than the late threshold, or it overruns before a late sender is caught");
_Static_assert(SAP_CAP <= NP_SAP_MAX_LEN, "a SAP packet must stay within RFC 2974's 1 KB");
_Static_assert(STREAMS <= NP_DIRECT_MAX_STREAMS, "every stream must fit the direct-copy table");
_Static_assert(AUDIO_HUB_STREAM_CHANNELS == MCAST_LIVE_FEEDS && AUDIO_HUB_STREAM_PHONE_BASE == MCAST_LIVE_PHONE0,
               "stream i < 8 reads stream-tap channel i (phone-only stream k: channel 4 + k); 9..16 have no feed");
_Static_assert(CONFIG_HUB_MCAST_DIRECT_FRAMES <= NP_DIRECT_MAX_FRAMES, "at most 3 frames per packet");
_Static_assert(BENCH_CORE1 <= MCAST_BENCH_MAX && BENCH_CORE0 <= MCAST_BENCH_MAX, "at most 16 extra encoders a core");
_Static_assert(MCAST_STEREO_MONO_NONE == NET_MCAST_MONO_NONE && MCAST_STEREO_MONO_HUB_ENCODER == NET_MCAST_MONO_HUB_ENCODER &&
                   MCAST_STEREO_MONO_LAPTOP == NET_MCAST_MONO_LAPTOP &&
                   MCAST_STEREO_MONO_CARD_NO_STEREO == NET_MCAST_MONO_CARD_NO_STEREO &&
                   MCAST_STEREO_MONO_CARD_FULL == NET_MCAST_MONO_CARD_FULL &&
                   MCAST_STEREO_MONO_NO_LINK_CHANNEL == NET_MCAST_MONO_NO_LINK_CHANNEL &&
                   MCAST_STEREO_MONO_NO_PAIR == NET_MCAST_MONO_NO_PAIR,
               "the pure module's mono reasons are net_mcast_mono_reason_t");
_Static_assert(CONFIG_HUB_MCAST_DIRECT_PER_ADDRESS <= 255, "np_direct_hub_t.per_address is 8 bits");
_Static_assert(CONFIG_HUB_MCAST_DIRECT_RATE_SOURCE >= NP_DIRECT_RATE_SOURCE &&
               CONFIG_HUB_MCAST_DIRECT_RATE_SOURCE <= NP_DIRECT_RATE_ALL,
               "the per-address message rate: from the show's 5/s up to the all-phones rate");
_Static_assert(STAMPS * TAP_BLOCK > RING_BYTES / FRAME_BYTES, "a stamp for every block the ring can hold");
_Static_assert(NET_MCAST_SEND_OFFSET_US == OFFSET_FIXED_US + CONFIG_HUB_USB_TARGET_MS * 1000u + CONFIG_HUB_MCAST_SEND_WAIT_US,
               "net_mcast.h's nominal offset and the measured one have the same parts");
_Static_assert(ARP_TABLE_SIZE >= CONFIG_HUB_MCAST_DIRECT_MAX_COPIES + 8,
               "lwIP needs an ARP entry per direct copy: net_mcast's CMakeLists.txt sets ARP_TABLE_SIZE build-wide");
_Static_assert(NET_MCAST_STREAMS_ALL == STREAMS && MCAST_LAPTOP_STREAMS == STREAMS && NP_MAX_STREAMS == STREAMS &&
                   NET_MCAST_STREAMS == MCAST_LIVE_FEEDS,
               "one stream numbering everywhere; the stats' older arrays are the streams with a feed");
_Static_assert(CONFIG_HUB_MCAST_ENC_CORE1_MAX >= 1, "the sender task encodes at least one stream itself");
_Static_assert(MCAST_SOUND_STREAMS == STREAMS, "a sharing and sleeping state for every stream");
_Static_assert(MCAST_COST_STREAMS == STREAMS, "an encode cost for every stream");
_Static_assert(MCAST_COST_WINDOW == MCAST_GOV_WINDOW, "the costs are new at the governor's window");
_Static_assert(MCAST_REPORTS_STREAMS == STREAMS + 1, "a phone's stream: 0 (not sent by the hub) or 1..16");
_Static_assert(MCAST_REPORTS_MAX <= UINT16_MAX, "the phone table's slots are 16-bit");
_Static_assert(MCAST_STEREO_STREAMS == STREAMS && MCAST_STEREO_NO_CHANNEL == NET_MCAST_ENC_NO_CHANNEL,
               "the stereo layout's streams and channels are net_mcast's");
#ifdef SHOW_HAS_ROLE
_Static_assert((int)SHOW_ROLE_SPOKEN == (int)NP_ROLE_SPOKEN && (int)SHOW_ROLE_AD == (int)NP_ROLE_AD,
               "the profile's roles are a=x-role's numbers (np_role_t)");
#endif
#if STEREO_TAP
_Static_assert(MCAST_STEREO_WIDE == AUDIO_HUB_WIDE_STREAM_CHANNELS &&
                   MCAST_STEREO_PAIRS_MAX == AUDIO_HUB_STEREO_PAIRS_MAX &&
                   MCAST_STEREO_CHANNELS_MAX == AUDIO_HUB_STEREO_STREAM_CHANNELS_MAX,
               "mcast_stereo_left() is audio_hub_stereo_left() of the stereo stream tap");
#endif
_Static_assert((int)NET_MCAST_SOUND_OFF == (int)MCAST_SOUND_STATE_OFF &&
                   (int)NET_MCAST_SOUND_ACTIVE == (int)MCAST_SOUND_STATE_ACTIVE &&
                   (int)NET_MCAST_SOUND_SHARED == (int)MCAST_SOUND_STATE_SHARED &&
                   (int)NET_MCAST_SOUND_ASLEEP == (int)MCAST_SOUND_STATE_ASLEEP &&
                   (int)NET_MCAST_SOUND_NOT_SENT == (int)MCAST_SOUND_STATE_NOT_SENT,
               "net_mcast_sound_t and mcast_sound_state_t have the same numbers");
#if CONFIG_HUB_MCAST_LAPTOP
_Static_assert(OPUS_MAX >= MCAST_LAPTOP_PAYLOAD_MAX, "a laptop frame the hub holds fits its RTP packet");
_Static_assert(CONFIG_LWIP_UDP_RECVMBOX_SIZE >= 2 * STREAMS + 2,
               "the laptop sends a frame of every stream at once: lwIP's UDP receive queue must hold them "
               "(sdkconfig.variant.mcastlaptop sets CONFIG_LWIP_UDP_RECVMBOX_SIZE)");
#endif

typedef struct {                        /* ADR-0012: announced in every SDP */
    char wifi[NP_VENUE_WIFI_MAX + 1];
    char name[NP_VENUE_NAME_MAX + 1];
    char url[NP_VENUE_URL_MAX + 1];
} venue_t;

typedef struct {                        /* direct copies of k frames per packet: own SSRC and numbering */
    uint32_t ssrc;
    uint16_t seq;
    bool first;                         /* marker bit on the first packet */
    uint8_t pending;                    /* frames waiting for the next packet */
} pack_t;

typedef struct {
    bool active;
    uint8_t feed_ch;                    /* stream-tap channel: a broadcast's mcast_live_feed_ch(), phone k: 4 + k */
    mcast_live_stream_t v;              /* name, program info, language as announced; enabled, output (live changes) */
    uint32_t group;                     /* host order */
    uint16_t port;
    void *enc;                          /* NULL for a stream without a feed (9..16: the laptop's) */
    uint16_t kbps;                      /* the encoder's bitrate now (the quality steps set it per frame) */
    np_rtp_stream_t rtp;
    uint8_t pkt[2][PKT_CAP];            /* current + previous packet (double send) */
    uint16_t pkt_len[2];
    uint8_t cur;
    bool have_prev;
    char sdp[SDP_CAP];
    int sdp_len;
    uint32_t sdp_version;               /* o= version: 1, +1 per change of this SDP once built (RFC 4566 5.2) */
    bool paused;                        /* broadcast disabled on air (net_mcast_apply_profile): no packets, no SAP */
    bool shed;                          /* ... paused by the load governor (ADR-0028: not sent until the load falls or
                                           the next plan; docs/multicast.md "Transients and recovery") */
    uint8_t shed_load;                  /* the governor's shed: the load, the seconds above the margin, */
    uint8_t shed_secs;
    uint16_t shed_listeners;            /* ... its direct copies (the return choice: most first) */
    uint32_t shed_ms;                   /* ... and when (ms since the start) */
    uint8_t deletes_left;               /* SAP deletions still to send for the pause */
    bool enc_ended;                     /* ... paused because nobody can send it after the encoder card went
                                           (ADR-0035): back with the card or the next plan */
    bool fb_wait;                       /* ... shed by the hub's fallback after the card went (2026-10-26): back one
                                           at a time while the load allows, lowest number first, or with the card */
    /* Direct copies of 2-3 frames per packet (ADR-0014): the last frames sent, and per packet size its own
     * SSRC and sequence numbers; the timestamp is the multicast one of the packet's first frame. */
    struct {
        uint8_t data[NP_DIRECT_MAX_FRAMES][OPUS_MAX];
        uint16_t len[NP_DIRECT_MAX_FRAMES];
        uint32_t ts[NP_DIRECT_MAX_FRAMES];
        uint8_t next;                   /* slot of the next frame */
    } hist;
    pack_t pack[NP_DIRECT_MAX_FRAMES];  /* [k - 1]: k frames per packet; [0] unused (the multicast packet) */
} stream_t;

static struct {
    show_profile_t prof;
    bool enabled;
    stream_t *s;                        /* STREAMS of them (about 3.5 KB each), in PSRAM: net_mcast_start() */
    audio_ring_t ring;
    atomic_bool accepting;              /* set when the sender loop runs: no backlog from Ethernet bring-up */
    atomic_uint tap_overruns;
    TaskHandle_t task;
    int sock;
    esp_netif_t *netif;
    esp_eth_handle_t eth;
    bool eth_ok;                        /* Ethernet driver started */
    atomic_bool link_up;
    atomic_bool ip_ok;
    uint32_t ip_host;                   /* address the SDPs / IP_MULTICAST_IF were built for */
    uint32_t netmask_host;
    venue_t venue;                      /* sender task's copy of s_venue */
    bool sdps_built;
    uint32_t late_blocks;
    uint64_t enc_us_sum;
    uint32_t enc_cycles;
    uint32_t enc_us_max_win;            /* encoder max since the last stats line */
    mcast_load_t load;                  /* whole cycles (encoders + copies) over 20 ms ("Encoder complexity") */
    mcast_quality_t qual;               /* the hub encoders' bitrate per plan, the airtime and overload guards */
    mcast_gov_t gov;                    /* the load per second; the load governor's levers with SHARE_SLEEP */
    mcast_cost_t cost;                  /* what an encode costs on each core, the split, the predictions (2026-10-09) */
    uint32_t cyc_enc1_us;               /* this cycle: core 1's encodes (the sender task) */
    bool plan_cost_told;                /* the plan-time fit said once that the costs are not measured yet */
    mcast_sound_t snd;                  /* sharing and sleeping per stream (ADR-0028) */
    uint32_t gov_wakes, gov_leaves;     /* snd's wakes and leaves the governor has seen: a new one starts a hold */
    int16_t (*prev)[FRAME];             /* SHARE_SLEEP: a follower's previous frame, to prime its encoder on leaving */
    struct {                            /* SHARE_SLEEP: pre-encoded Opus silence frames, one per bitrate */
        uint16_t kbps;
        uint16_t len;
        uint8_t data[OPUS_MAX];
    } silence[SILENCE_STEPS];
    struct {                            /* 20 ms frames taken from the feed, timed by esp_timer */
        int64_t t0;                     /* time of the first frame (0 = none yet) */
        int64_t t;                      /* time of the latest frame */
        uint64_t frames;                /* frames after the first one, late-skipped ones included */
        int64_t win_t0;                 /* t and frames at the previous stats line */
        uint64_t win_frames;
    } rate;
    uint32_t frames_out;                /* frames taken from the ring (read or skipped), for the tap stamps */
    struct {                            /* the send offset (ADR-0015): feed tap of a frame's last block -> sendto() */
        bool have;                      /* the frame being sent has a stamp */
        uint32_t tap_us;                /* its last block's tap time (esp_timer, low 32 bits) */
        uint32_t min_us[STREAMS];       /* this second: lowest per stream (UINT32_MAX = none) */
        uint32_t max_us;                /* this second: highest of any stream */
        uint32_t max_line_us;           /* since the last stats line */
        uint32_t cycles;
        uint32_t fifo_us;               /* audio_hub's USB FIFO level, read once a second */
    } off;
    uint16_t pres_t;                    /* T as the sender task runs it */
    uint16_t pres_p;                    /* P in the SDPs, 0 = not announced */
    mcast_title_t title;                /* a=x-title as the sender task runs it, "" = none */
    mcast_live_plan_t plan;             /* the streams set up: by net_mcast_start(), then streams started on air (the
                                           sender task, under s_live_lock: net_mcast_apply_profile() reads it) */
    atomic_bool plan_ready;
    net_mcast_stats_t st;
} m = {.sock = -1};

/* net_mcast_set_venue() may run on any task: it writes s_venue under the lock and raises s_venue_new;
 * the sender task takes a copy. */
static portMUX_TYPE s_venue_lock = portMUX_INITIALIZER_UNLOCKED;
static venue_t s_venue = {NP_VENUE_WIFI_DEFAULT, NP_VENUE_NAME_DEFAULT, NP_VENUE_URL_DEFAULT};
static atomic_bool s_venue_new;

/* net_mcast_set_presentation() (any task) leaves T here and raises s_pres_new; the sender task takes it. */
static atomic_uint s_pres_t;
static atomic_bool s_pres_new;

/* net_mcast_set_air_rate() (any task) leaves the access points' multicast rate here (Mbit/s, 0 = the build's
 * CONFIG_HUB_MCAST_AIR_RATE_MBPS) and raises s_air_new; the sender task takes it as a new plan input. */
static atomic_uint s_air_rate;
static atomic_bool s_air_new;

/* net_mcast_set_title() (any task) leaves the cleaned title here under the lock and raises s_title_new; the sender
 * task takes a copy. RAM only. */
static portMUX_TYPE s_title_lock = portMUX_INITIALIZER_UNLOCKED;
static mcast_title_t s_title;
static atomic_bool s_title_new;

/* net_mcast_apply_profile() (any task) leaves the profile here under the lock and raises s_live_new; the sender task
 * takes a copy into s_live_next (its own, static: a profile is about 0.7 KB). */
static portMUX_TYPE s_live_lock = portMUX_INITIALIZER_UNLOCKED;
static show_profile_t s_live;
static show_profile_t s_live_next;
static atomic_bool s_live_new;
static atomic_bool s_live_restart;      /* the last profile given has keys only a restart applies */

/* Tap stamps (ADR-0015): per block the frame count at its end and the tap time. SPSC: the tap writes, the sender
 * task reads; a full ring drops stamps (the sender then measures nothing for those frames). */
static struct {
    uint32_t end;                       /* frames written by the tap up to the end of this block */
    uint32_t n;                         /* frames in this block */
    uint32_t t_us;
#if USB_POS
    mcast_laptop_block_t pos;           /* ADR-0023/0026: the USB stream and position this block carries (audio_hub) */
#endif
} s_stamp[STAMPS];
static atomic_uint s_stamp_w, s_stamp_r;
static uint32_t s_tap_frames;           /* tap only */
static uint64_t s_tap_pos;              /* tap only: s_tap_frames in 64 bits (the card's block positions) */

/* The tap's work with the encoder card (src/mcast_tap.h): the ring channels the hub's own encoders may read (the
 * sender writes them, the tap reads), the channels the tap's 16-bit block holds as zeros, and the cost per part. */
static atomic_uint s_tap_need = MCAST_TAP_ALL;
static uint8_t s_tap_zeroed;            /* tap only */
static uint8_t s_tap_rounded;           /* tap only: channels this block rounded */
static uint32_t s_tap_cyc[MCAST_TAP_PARTS]; /* tap only: this block's parts */
static mcast_tap_cost_t s_tap_cost;     /* tap only */
static struct {                         /* the last closed window: the tap writes (seq odd meanwhile), the sender logs */
    atomic_uint seq;
    mcast_tap_snap_t snap;
} s_tap_pub;

static int16_t s_block[FRAME * CH];
static int16_t s_mono[FRAME];
static uint8_t s_sap[SAP_CAP];

/* Direct copies to each phone (ADR-0014): the kit setting as asked by net_mcast_set_direct() (any task) ... */
typedef struct {
    bool on;
    uint16_t max_copies;                /* 0 = Kconfig */
    uint8_t frames;                     /* 0 = Kconfig */
} direct_cfg_t;

static portMUX_TYPE s_direct_lock = portMUX_INITIALIZER_UNLOCKED;
#if CONFIG_HUB_MCAST_DIRECT
#define DIRECT_AT_BOOT true
#else
#define DIRECT_AT_BOOT false /* off until the bench and phone tests pass */
#endif
#if CONFIG_HUB_MCAST_DIRECT_BATCH
#define DIRECT_BATCH true
#else
#define DIRECT_BATCH false /* one sendto() per copy (54 us a copy on the kit) */
#endif

static direct_cfg_t s_direct = {DIRECT_AT_BOOT, 0, 0};
static atomic_bool s_direct_new;

/* ... and as the sender task runs it. Only the sender task touches dx (the hub table, the socket). */
static struct {
    bool on;
    np_direct_hub_t hub;
    np_direct_sub_t *subs;              /* CONFIG_HUB_MCAST_DIRECT_MAX_COPIES slots, allocated when first on */
    int sock;                           /* bound to CONFIG_HUB_MCAST_DIRECT_PORT while on */
    int8_t hub_index[STREAMS];          /* stream i -> the hub's stream list, -1 = not streamed */
    uint32_t last_tick_ms;
    uint32_t cycle_us;                  /* copies sent in this 20 ms cycle */
    uint64_t us_sum;
    uint32_t cycles;
    uint32_t us_max_win;
    uint32_t cycle_wait_us;             /* waited for the Ethernet send queue in this 20 ms cycle */
    uint32_t tx_waits;                  /* times waited since turned on */
    /* CONFIG_HUB_MCAST_DIRECT_BATCH: the copies of a packet in one call into lwIP's task */
    bool batch;
    struct netif *lwip_netif;
    struct pbuf *pbuf;                  /* one buffer for every copy, used only in lwIP's context */
    uint8_t *pbuf_udp;                  /* where its UDP header starts */
} dx = {.sock = -1};

static uint8_t s_dpkt[DPKT_CAP];

/* The phones' reports (ADR-0034; docs/multicast.md "Reports from the phones: the hub's side"; CONFIG_HUB_MCAST_REPORTS,
 * off by default): every SDP announces a=x-report:<direct port>, the direct port stays open with copies off too, and
 * np_direct_hub's report callback (the sender task) keeps each phone's last REPORT in s_rpt (PSRAM, by its random show
 * id, never an address). net_mcast_get_reports() (any task) copies the table a few phones at a time under
 * s_reports_lock; the sender task changes it under the same lock, one phone at a time. */
#if CONFIG_HUB_MCAST_REPORTS
#define REPORTS true
#if CONFIG_HUB_MCAST_REPORTS_LOG_S > 0
#define REPORTS_LOG_US ((int64_t)CONFIG_HUB_MCAST_REPORTS_LOG_S * 1000000)
#else
#define REPORTS_LOG_US 0
#endif
#else
#define REPORTS false /* no a=x-report, a REPORT is malformed as before */
#define REPORTS_LOG_US 0
#endif

static portMUX_TYPE s_reports_lock = portMUX_INITIALIZER_UNLOCKED;
/* The phones (mcast_reports.h): its arrays and itself (the counters and two sets of per-stream sums, about 860 bytes)
 * in PSRAM, so the report path takes no internal (DMA-capable) RAM; the lock and the flags below stay internal. */
static EXT_RAM_BSS_ATTR mcast_reports_t s_rpt;
static struct {
    atomic_bool ready;                  /* s_rpt is set up: net_mcast_get_reports() may copy it */
    atomic_bool on;                     /* the direct port takes REPORTs now (a=x-report announced) */
    atomic_uint rejected;               /* type-4 messages that did not become a report: malformed, over the rate limit,
                                           another version, not from the hub's network */
    bool sent[MCAST_REPORTS_STREAMS];   /* by stream number: sent now (under s_reports_lock) */
    int64_t next_log_us;                /* the next minute line (sender task) */
} rp;

static void reports_film_end(void);

/* Each stream's RTP clock against the tap (sender task only): the hub's own frames, the laptop's (ADR-0023) and the
 * encoder card's (ADR-0035) all take their timestamp from the tap index of their first sample, so a source change never
 * moves the RTP timeline. */
static struct {
    uint32_t ts_off[STREAMS];           /* RTP timestamp - tap index of the frame's first sample, per stream */
    bool have_last[STREAMS];
    uint32_t last_idx[STREAMS];         /* the tap index of the last frame sent (continuity, double send) */
} ho;

/* Encoder-card streams (ADR-0035; docs/multicast.md "Encoder-card streams"; nothing until hub_enc registers).
 * net_mcast_enc_register() (before net_mcast_start) fills s_enc; the tap (audio task) hands every block to hub_enc and
 * keeps the blocks' tap times; hub_enc's link task leaves its link reports (under the lock) and its frames (an inbox in
 * PSRAM, one writer at a time); the sender task (ex) places, holds and sends the frames and runs the sources. */
#define ENC_INBOX 64u                   /* frames between hub_enc and the sender task: four replies of sixteen */
#define ENC_GAP_SKIP_MAX 50u            /* a gap of up to this many frames moves the RTP sequence on (1 s) */

typedef struct {
    uint8_t stream;
    uint8_t flags;
    uint16_t len;
    uint64_t pos;
    uint8_t data[NET_MCAST_ENC_PAYLOAD_MAX];
} enc_in_t;

static portMUX_TYPE s_enc_lock = portMUX_INITIALIZER_UNLOCKED;
static struct {
    atomic_bool registered;             /* hub_enc registered (before net_mcast_start), for the whole boot */
    net_mcast_enc_block_fn block;
    void *ctx;
    char name[32];
    uint16_t lookahead;                 /* the card's, in samples (the hub's when it gave 0) */
    uint32_t budget_us;
    uint32_t extra_us;                  /* added to every stream's send offset: the budget, for the whole boot */
    bool wide;                          /* net_mcast takes audio_hub's wide stream tap */
    atomic_bool feed;                   /* the tap hands blocks to hub_enc (off again when it unregisters) */
    atomic_uint in_block;               /* a block callback is running (the unregistration waits for it) */
    atomic_uint active;                 /* streams the card encodes now (the sender writes, the tap reads) */
    atomic_uint qual;                   /* kbps << 8 | complexity, as active */
    volatile uint8_t chan[STREAMS];     /* the tap channel each stream reads, as active */
    mcast_enc_hist_t hist;              /* the blocks' tap times: the tap writes, the sender reads */
    enc_in_t *inbox;                    /* ENC_INBOX of them, PSRAM */
    atomic_uint in_w, in_r;
    atomic_bool in_busy;                /* a net_mcast_enc_frames() call is writing */
    atomic_uint in_dropped;             /* frames not taken: the inbox full, or a second writer at once */
    net_mcast_enc_link_t link;          /* the last link report, under s_enc_lock */
    atomic_bool link_new;
    atomic_bool unreg_new;
    atomic_uint blocks;                 /* blocks handed to hub_enc */
    int16_t *b16;                       /* the wide tap's channels 0..7 in 16 bits (PSRAM, with the wide tap) */
    int32_t *w32;                       /* the 8-wide tap's block widened for hub_enc (PSRAM, without it) */
    bool stereo_tap;                    /* (ADR-0036 S2) the wide tap is audio_hub's stereo stream tap */
    atomic_uint stereo;                 /* ... the streams the card encodes in stereo (the sender writes, the tap reads):
                                           each gets its pair's left/right where this block has the pair */
} s_enc;

/* ... and as the sender task runs it. */
static struct {
    bool on;                            /* registered at the sender's start: the card's machinery runs */
    mcast_enc_t e;                      /* sources, health, counters (mcast_encsrc.h) */
    net_mcast_enc_link_t link;          /* the last report taken */
    mcast_laptop_queue_t *q;            /* STREAMS queues of the card's held frames, PSRAM */
    esp_timer_handle_t timer;           /* wakes the sender when the next held frame is due */
    bool armed;
    uint32_t armed_due;
    esp_timer_handle_t ripe;            /* ... and when the next frame of the ring has waited the budget */
    int32_t late_min_us[STREAMS];       /* this second: least (send - due) per stream, INT32_MAX = none */
    int32_t lead_min_us;                /* since the last stats line: least (due - arrival), INT32_MAX = none */
    uint8_t k_override;                 /* 0xFF none; 0 after a loss without the laptop: the hub takes all its feeds */
    uint16_t kbps;                      /* asked of the card */
    bool view;                          /* idle and playing below were taken (every ENC_VIEW_MS) */
    bool idle;                          /* nothing plays: no film title, no USB stream (enc_idle) */
    bool playing;                       /* a USB stream runs: the card's streams sound (mcast_enc_sound) */
    uint32_t view_ms;
    unsigned in_dropped_seen;           /* the inbox's drops already excused (mcast_enc_excuse) */
    uint16_t handed;                    /* streams handed back to the card in this pass (enc_handed logs them) */
    uint8_t handed_gap;                 /* ... the most frames between the hub's last and the card's first */
    uint16_t stereo;                    /* (ADR-0036 S2) the streams the card is asked to encode in stereo */
} ex = {.k_override = 0xFFu};

#define ENC_VIEW_MS 100u                /* audio_hub's state for the card's sound and retries, taken this often */

static atomic_bool s_ripe_armed;        /* ex.ripe runs (its callback clears it) */

static inline bool enc_uses(int i)
{
    return ((ex.e.card >> i) & 1u) != 0;
}

/* The send offset every stream keeps (ADR-0015): the hub's nominal one, plus the encoder card's budget for the whole
 * boot once hub_enc registered (ADR-0035): one P whatever sends a stream. */
static uint32_t send_offset_us(void)
{
    return mcast_enc_send_offset_us(NET_MCAST_SEND_OFFSET_US, s_enc.extra_us);
}

/* The frames the ring holds back for the budget (0 without the card). */
static size_t enc_hold_frames(void)
{
    return (size_t)s_enc.extra_us * (RATE / 1000u) / 1000u;
}

static void enc_sources_stats(void);
static void enc_send_due(void);
static void enc_quality(void);
static void held_send(int i, const mcast_laptop_frame_t *f, uint32_t now_us, int32_t *late_min, bool skip_gaps);

#if CONFIG_HUB_MCAST_LAPTOP
/* Laptop-encoded streams (ADR-0023; docs/multicast.md "Laptop-encoded streams"): net_mcast_set_laptop() (any task)
 * leaves the setting here; the sender task takes it at its start and with the next profile (between films). */
static portMUX_TYPE s_laptop_lock = portMUX_INITIALIZER_UNLOCKED;
static struct {
    bool on;
    uint8_t k;
} s_laptop_cfg = {true, CONFIG_HUB_MCAST_HUB_ENCODE_MAX};
static atomic_bool s_laptop_running;    /* the port is open (net_mcast_get_laptop_input) */
static uint8_t s_laptop_key[16];        /* set once before the port opens */

#define LAPTOP_RX_BATCH  (2 * STREAMS + 2) /* messages read per wake-up: a frame of every stream and a HELLO, twice */
#define LAPTOP_STATUS_MS 50u              /* at most one STATUS answer per 50 ms */

/* ... and as the sender task runs it. Only the sender task touches lx. */
static struct {
    int sock;                           /* bound to CONFIG_HUB_MCAST_LAPTOP_PORT while on */
    mcast_laptop_t l;                   /* roles, health, the laptop (mcast_laptop.h) */
    mcast_laptop_map_t map;             /* laptop positions -> the tap index and time */
    mcast_laptop_queue_t *q;            /* STREAMS queues of held frames, in PSRAM */
    int32_t late_min_us[STREAMS];       /* this second: least (send - due) per stream, INT32_MAX = none */
    int32_t lead_min_us;                /* this second: least (due - arrival), INT32_MAX = none */
    unsigned stamp_seen;                /* tap stamps given to the map */
    esp_timer_handle_t timer;           /* wakes the sender task when the next held frame is due */
    uint32_t armed_due;
    bool armed;
    uint32_t last_status_ms;
    bool plan_on;                       /* the plan in force: input on, K, the streams sent */
    uint8_t plan_k;
    uint16_t plan_sent;
    bool alarm_logged;
    bool stereo;                        /* (ADR-0036 S2) the laptop's last HELLO the hub took said codec 2 */
    uint32_t refused;
    uint8_t rx[NP_LAPTOP_AUDIO_HDR + NP_LAPTOP_PAYLOAD_MAX + NP_LAPTOP_TAG_LEN];
} lx = {.sock = -1};

static void laptop_plan_hook(void);
#endif

#if CONFIG_HUB_MCAST_CAPTIONS
/* Captions on phones (ADR-0026; docs/multicast.md "The hub's side: captions"). The API (any task) checks and copies
 * what it is given and leaves it here under the lock; the sender task takes it with the next 20 ms frame. Lists are
 * copied into PSRAM by the caller's task; the sender task frees the ones no longer used. RAM only. */
#define CC_LIVE_QUEUE 4                 /* live cues waiting for the sender task */
typedef struct {
    bool set;                           /* true: a list (buf), false: end the session */
    uint8_t *buf;
    size_t len;
    char label[NP_TITLE_MAX + 1];
} cc_pending_t;
typedef struct {
    char lang[4];
    char label[NP_TITLE_MAX + 1];
    char speaker[NP_CAPTION_SPEAKER_MAX + 1];
    char line1[NP_CAPTION_LINE_MAX + 1];
    char line2[NP_CAPTION_LINE_MAX + 1];
    uint8_t kind;
    uint32_t show_ms;
    bool clear;
} cc_live_req_t;
static portMUX_TYPE s_cc_lock = portMUX_INITIALIZER_UNLOCKED;
static cc_pending_t s_cc_pending[NP_CAPTION_MAX_SESSIONS];
static uint8_t s_cc_pending_mask;
static net_mcast_caption_report_t s_cc_report;
static bool s_cc_report_new;
static cc_live_req_t s_cc_live[CC_LIVE_QUEUE];
static unsigned s_cc_live_w, s_cc_live_r;
static atomic_bool s_cc_new;

/* ... and as the sender task runs it. Only the sender task touches cx. */
static struct {
    mcast_cc_t c;                       /* sessions, carousel, timeline, live cues (mcast_captions.h) */
    mcast_laptop_map_t map;             /* the player's USB positions -> the tap index */
    unsigned stamp_seen;
    uint32_t *push_last;                /* per direct-copy slot: the cycle of its last piece (+1), 0 = never */
    uint16_t *push_next;                /* ... and the piece it gets next (its own round) */
    uint32_t cycle;
    unsigned wanting;                   /* copies that asked for pieces in the last cycle */
    unsigned budget;                    /* push pieces left in this cycle */
    uint32_t interval;                  /* cycles between two pieces to one copy */
    uint8_t buf[NP_CAPTION_PIECE_MAX_LEN];
    char sdp[384];
    cc_live_req_t live;                 /* the one being taken */
} cx;

static void captions_log(void);
#endif

/* ------------------------------------------------------------------------- */
/* The sender's periodic log lines, written by a task of their own            */
/* ------------------------------------------------------------------------- */

/* The console is a UART at 115200 baud (about 11.5 bytes per ms) and ESP_LOG waits until each line is out: the stats
 * burst every CONFIG_HUB_MCAST_STATS_PERIOD_S (stats, offset, direct, laptop: about 1.2 KB with sixteen streams) held
 * the sender task about 110 ms, longer than the 100 ms it may fall behind (LATE_FRAMES), so every burst dropped 4-5
 * frames of every stream: dropped_blocks grew by about 2 a second with nothing playing (our recorder,
 * 2026-10-08). The sender now only formats the lines (slog) into a ring; the task mcast_log (priority 1, below
 * everything) writes them. A full ring drops lines, never waits (slog_lost). */
#define SLOG_LINE_CAP 768
#define SLOG_RING     8192
#define SLOGI(...)    slog('I', __VA_ARGS__)
#define SLOGW(...)    slog('W', __VA_ARGS__)
static RingbufHandle_t s_slog;
static uint32_t s_slog_lost;

static void slog(char level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void slog(char level, const char *fmt, ...)
{
    static char line[SLOG_LINE_CAP]; /* the sender task only */
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line + 1, sizeof line - 1, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    if (s_slog == NULL) { /* no logger task: as before */
        if (level == 'W') {
            ESP_LOGW(TAG, "%s", line + 1);
        } else {
            ESP_LOGI(TAG, "%s", line + 1);
        }
        return;
    }
    line[0] = level;
    const size_t len = 1 + ((size_t)n < sizeof line - 2 ? (size_t)n : sizeof line - 2) + 1;
    if (xRingbufferSend(s_slog, line, len, 0) != pdTRUE) {
        s_slog_lost++;
    }
}

static void slog_task(void *arg)
{
    (void)arg;
    for (;;) {
        size_t n = 0;
        char *item = xRingbufferReceive(s_slog, &n, portMAX_DELAY);
        if (item == NULL) {
            continue;
        }
        if (item[0] == 'W') {
            ESP_LOGW(TAG, "%s", item + 1);
        } else {
            ESP_LOGI(TAG, "%s", item + 1);
        }
        vRingbufferReturnItem(s_slog, item);
    }
}

/* The logger at the sender task's start (PSRAM for the ring when there is some). */
static void slog_start(void)
{
    s_slog = xRingbufferCreateWithCaps(SLOG_RING, RINGBUF_TYPE_NOSPLIT, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_slog == NULL) {
        s_slog = xRingbufferCreate(SLOG_RING, RINGBUF_TYPE_NOSPLIT);
    }
    if (s_slog == NULL || xTaskCreatePinnedToCore(slog_task, "mcast_log", 4096, NULL, 1, NULL, 1) != pdPASS) {
        ESP_LOGW(TAG, "log task not started: the stats lines are written by the sender (it may drop frames then)");
        s_slog = NULL; /* (a ring without its task is never read: leaked, once) */
    }
}

/* ------------------------------------------------------------------------- */
/* Stream tap (audio task, core 0): copy and return, never wait               */
/* ------------------------------------------------------------------------- */

/* ADR-0035: the block for hub_enc (frames32, or frames16 widened: s16 << 16, the wide tap's format), from the audio
 * task; the unregistration clears feed and then waits for in_block to fall to 0. */
static void enc_feed(const int16_t *frames16, const int32_t *frames32, size_t n_frames, uint8_t width, uint64_t pos,
                     int64_t t_us)
{
    if (!atomic_load_explicit(&s_enc.feed, memory_order_acquire) || n_frames > TAP_BLOCK) {
        return;
    }
    atomic_fetch_add(&s_enc.in_block, 1u);
    if (atomic_load(&s_enc.feed) && (frames32 != NULL || s_enc.w32 != NULL)) {
        if (frames32 == NULL) {
            for (size_t j = 0; j < n_frames * CH; j++) {
                s_enc.w32[j] = (int32_t)((uint32_t)(uint16_t)frames16[j] << 16);
            }
            frames32 = s_enc.w32;
            width = CH;
        }
        const unsigned q = atomic_load_explicit(&s_enc.qual, memory_order_relaxed);
        net_mcast_enc_block_t b = {
            .pos = pos,
            .t_us = t_us,
            .frames = frames32,
            .n_frames = (uint16_t)n_frames,
            .channels = width,
            .active = (uint16_t)atomic_load_explicit(&s_enc.active, memory_order_relaxed),
            .kbps = (uint16_t)(q >> 8),
            .complexity = (uint8_t)q,
            .frame_blocks = NET_MCAST_ENC_FRAME_BLOCKS,
        };
        for (int i = 0; i < STREAMS; i++) {
            b.chan[i] = s_enc.chan[i];
        }
#if STEREO_TAP
        /* ADR-0036 S2: a stereo stream's left/right where this block of the stereo stream tap has its feed's pair
         * (audio_hub's feeds of this block: a new map changes them between two blocks); 0 = the mono block as before */
        const uint16_t want = (uint16_t)(atomic_load_explicit(&s_enc.stereo, memory_order_relaxed) & b.active);
        if (want != 0 && s_enc.stereo_tap) {
            uint8_t mono[STREAMS];
            memcpy(mono, b.chan, sizeof mono);
            b.stereo = mcast_stereo_block(mono, want, audio_hub_stereo_stream_feeds(), width, b.chan, b.chan_r);
        }
#endif
        s_enc.block(s_enc.ctx, &b);
        atomic_fetch_add_explicit(&s_enc.blocks, 1u, memory_order_relaxed);
    }
    atomic_fetch_sub(&s_enc.in_block, 1u);
}

/* The block's cost per part (cycles since c, the part's start), and the window every MCAST_TAP_COST_BLOCKS blocks for
 * the sender's log line. */
static inline uint32_t tap_part(mcast_tap_part_t p, uint32_t c)
{
    const uint32_t now = (uint32_t)esp_cpu_get_cycle_count();
    s_tap_cyc[p] = now - c;
    return now;
}

static void tap_cost_close(void)
{
    mcast_tap_snap_t snap;
    if (mcast_tap_cost_block(&s_tap_cost, s_tap_cyc, s_tap_rounded, &snap)) {
        atomic_fetch_add_explicit(&s_tap_pub.seq, 1u, memory_order_relaxed); /* odd: being written */
        atomic_thread_fence(memory_order_release);
        s_tap_pub.snap = snap;
        atomic_fetch_add_explicit(&s_tap_pub.seq, 1u, memory_order_release);
    }
}

/* The block into the ring and its stamp (and with the encoder card registered its tap time and hub_enc's copy).
 * frames: 8 channels, 16 bits; frames32: the same block 32 bits wide (width channels), or NULL. c: the cycle count
 * where the ring's part begins (the caller's rounding before it). */
static void tap_block(const int16_t *frames, const int32_t *frames32, size_t n_frames, uint8_t width, uint32_t c)
{
    s_tap_cyc[MCAST_TAP_CARD] = 0;
    const int64_t now64 = esp_timer_get_time();
    uint32_t now = (uint32_t)now64;
    const bool card = atomic_load_explicit(&s_enc.registered, memory_order_relaxed);
    if (card) { /* ADR-0035: the block's tap time first (it places the card's frames and holds the ring's) */
        mcast_enc_hist_put(&s_enc.hist, s_tap_frames + (uint32_t)n_frames, now);
        atomic_thread_fence(memory_order_release);
    }
    if (!audio_ring_write_all(&m.ring, frames, n_frames * FRAME_BYTES)) {
        atomic_fetch_add(&m.tap_overruns, 1); /* (its time is taken again by the next block written) */
        c = tap_part(MCAST_TAP_RING, c);
    } else {
        c = tap_part(MCAST_TAP_RING, c);
        const uint64_t pos = s_tap_pos;
        s_tap_pos += n_frames;
        s_tap_frames += (uint32_t)n_frames;
        if (card) {
            enc_feed(frames, frames32, n_frames, width, pos, now64);
            c = tap_part(MCAST_TAP_CARD, c);
        }
        unsigned w = atomic_load_explicit(&s_stamp_w, memory_order_relaxed);
        if (w - atomic_load_explicit(&s_stamp_r, memory_order_acquire) < STAMPS) {
            s_stamp[w % STAMPS].end = s_tap_frames;
            s_stamp[w % STAMPS].n = (uint32_t)n_frames;
            s_stamp[w % STAMPS].t_us = now;
#if USB_POS
#ifdef AUDIO_HUB_BLOCK_POS
            audio_hub_block_pos_t p; /* the block this tap call carries */
            audio_hub_block_pos(&p);
            s_stamp[w % STAMPS].pos = (mcast_laptop_block_t){.running = p.running, .stream = p.stream, .pos = p.pos,
                                                             .read = p.read, .pad = p.pad, .skipped = p.skipped};
#else
            s_stamp[w % STAMPS].pos = (mcast_laptop_block_t){.running = false}; /* no positions: nothing placed */
#endif
#endif
            atomic_store_explicit(&s_stamp_w, w + 1, memory_order_release);
        }
    }
    if (m.task) {
        xTaskNotifyGive(m.task);
    }
    (void)tap_part(MCAST_TAP_REST, c);
    if (card) {
        tap_cost_close();
    }
}

/* Channels 0..3: the four outputs as sent to the S31s (routing, stereo->mono mixes, crossfades and routing-test
 * tones included, before the Auracast extra delay), so phones hear what the Auracast listeners hear; 4..7: the phone
 * feeds of [phone.1..4] (silence while one is off), from the same USB frames (audio_hub.h). */
static void tap(void *ctx, const int16_t *frames, size_t n_frames, uint8_t channels)
{
    (void)ctx;
    if (channels != CH || !atomic_load(&m.accepting)) {
        return; /* not the feed layout this sender was built for, or the sender is still starting */
    }
    const uint32_t c = (uint32_t)esp_cpu_get_cycle_count();
    s_tap_cyc[MCAST_TAP_ROUND] = 0; /* audio_hub rounded it */
    s_tap_rounded = 0;
    tap_block(frames, NULL, n_frames, CH, c);
}

/* ADR-0035, with the encoder card registered: audio_hub's wide stream tap (16 channels, 32 bits): channels 0..7 rounded
 * to 16 bits as the stream tap does (hub_feed.c: round half up, the top clamped) for the ring, only those the hub's
 * own encoders may read (s_tap_need; the others hold zeros), the whole block for hub_enc. (ADR-0036 S2, STEREO_TAP)
 * audio_hub's stereo stream tap instead: the same 16 channels first (a stereo version's is its mono mix by rule 3, what
 * the hub's own encoders read), then the pairs' left/right (16 + 2 per pair) for hub_enc only. */
static void tap32(void *ctx, const int32_t *frames, size_t n_frames, uint8_t channels)
{
    (void)ctx;
    int16_t *b16 = s_enc.b16;
    const bool width_ok = STEREO_TAP && s_enc.stereo_tap
                              ? channels >= AUDIO_HUB_WIDE_STREAM_CHANNELS && channels <= MCAST_STEREO_CHANNELS_MAX
                              : channels == AUDIO_HUB_WIDE_STREAM_CHANNELS;
    if (!width_ok || n_frames > TAP_BLOCK || b16 == NULL || !atomic_load(&m.accepting)) {
        return;
    }
    uint32_t c = (uint32_t)esp_cpu_get_cycle_count();
    const uint8_t need = (uint8_t)atomic_load_explicit(&s_tap_need, memory_order_acquire);
    s_tap_rounded = (uint8_t)mcast_tap_round(frames, channels, b16, n_frames, need, &s_tap_zeroed);
    c = tap_part(MCAST_TAP_ROUND, c);
    tap_block(b16, frames, n_frames, channels, c);
}

/* ------------------------------------------------------------------------- */
/* Ethernet (IP101 on the internal EMAC; pins = ETH_ESP32_EMAC_DEFAULT_CONFIG) */
/* ------------------------------------------------------------------------- */

/* The DHCP guard (docs/multicast.md "The DHCP guard", src/mcast_dhcp.h): eth_event stamps the link and the address
 * (ms of esp_timer), the sender's loop feeds them to the pure guard and restarts the client when it says so. */
static atomic_uint s_link_gen;   /* +1 at every link up: a down and up between two passes is seen */
static atomic_uint s_link_at_ms; /* when the link last came up */
static atomic_uint s_ip_at_ms;   /* when the address last came */

static uint32_t eth_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* The hub's address (2026-10-26, docs/multicast.md "The hub's address", src/mcast_addr.h): the mode and the address in
 * use under s_addr_lock (short copies, any task); s_addr_mtx keeps the sender's fallback and eth_event's link handling,
 * each with its esp_netif calls, one after the other (a link-down between the decision and the calls would otherwise
 * leave the client stopped at the next link-up). */
#if CONFIG_HUB_MCAST_USE_DHCP
#define ADDR_DHCP_BUILD true
#else
#define ADDR_DHCP_BUILD false
#endif
static portMUX_TYPE s_addr_lock = portMUX_INITIALIZER_UNLOCKED;
static mcast_addr_t s_addr;        /* under s_addr_lock */
static mcast_addr_t s_addr_build;  /* the build's way (nothing set) */
static bool s_addr_ready;          /* s_addr_build made */
static bool s_addr_build_bad;      /* a static build's CONFIG_HUB_MCAST_STATIC_IP / NETMASK / GATEWAY do not parse */
static bool s_addr_started;        /* Ethernet started: the setting is fixed */
static bool s_addr_refused;        /* net_mcast_set_address() refused a setting */
static SemaphoreHandle_t s_addr_mtx;

/* s_addr_build and s_addr once (the build's way). */
static void addr_ensure(void)
{
    uint32_t ip = 0, netmask = 0, gw = 0;
    bool bad = false;
#if !CONFIG_HUB_MCAST_USE_DHCP
    esp_ip4_addr_t i = {0}, n = {0}, g = {0};
    bad = esp_netif_str_to_ip4(CONFIG_HUB_MCAST_STATIC_IP, &i) != ESP_OK ||
          esp_netif_str_to_ip4(CONFIG_HUB_MCAST_NETMASK, &n) != ESP_OK ||
          esp_netif_str_to_ip4(CONFIG_HUB_MCAST_GATEWAY, &g) != ESP_OK;
    ip = ntohl(i.addr);
    netmask = ntohl(n.addr);
    gw = ntohl(g.addr);
#endif
    taskENTER_CRITICAL(&s_addr_lock);
    if (!s_addr_ready) {
        mcast_addr_init(&s_addr_build, ADDR_DHCP_BUILD, ip, netmask, gw);
        s_addr = s_addr_build;
        s_addr_build_bad = bad;
        s_addr_ready = true;
    }
    taskEXIT_CRITICAL(&s_addr_lock);
}

static mcast_addr_t addr_copy(void)
{
    taskENTER_CRITICAL(&s_addr_lock);
    const mcast_addr_t a = s_addr;
    taskEXIT_CRITICAL(&s_addr_lock);
    return a;
}

static const char *addr_key_name(uint8_t fault)
{
    static const char *const k[] = {"", "hub_address", "hub_netmask", "hub_gateway", "hub_dhcp", "hub_dhcp_wait"};
    return fault < sizeof k / sizeof k[0] ? k[fault] : "?";
}

esp_err_t net_mcast_set_address(uint32_t ip, uint32_t netmask, uint32_t gw, uint8_t dhcp, uint8_t dhcp_wait_s)
{
    addr_ensure();
    const uint32_t hip = ntohl(ip), hmask = ntohl(netmask), hgw = ntohl(gw);
    uint8_t fault = 0;
    bool started, ok = true;
    taskENTER_CRITICAL(&s_addr_lock);
    started = s_addr_started;
    if (!started) {
        mcast_addr_t next = s_addr_build; /* every call starts from the build's way */
        ok = mcast_addr_set(&next, hip, hmask, hgw, dhcp, dhcp_wait_s, &fault);
        s_addr = ok ? next : s_addr_build;
        s_addr_refused = !ok;
    }
    taskEXIT_CRITICAL(&s_addr_lock);
    if (started) {
        ESP_LOGW(TAG, "hub address: set after Ethernet started: ignored (applies at the next start)");
        return ESP_ERR_INVALID_STATE;
    }
    if (!ok) {
        char i[16] = "?", n[16] = "?", g[16] = "?";
        np_ipv4_format(hip, i, sizeof i);
        np_ipv4_format(hmask, n, sizeof n);
        np_ipv4_format(hgw, g, sizeof g);
        ESP_LOGW(TAG, "hub address %s netmask %s gateway %s, dhcp %u wait %u s: %s refused (docs/multicast.md \"The "
                      "hub's address\"): the build's address used",
                 i, n, g, (unsigned)dhcp, (unsigned)dhcp_wait_s, addr_key_name(fault));
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

void net_mcast_get_address(net_mcast_addr_t *out)
{
    if (out == NULL) {
        return;
    }
    addr_ensure();
    taskENTER_CRITICAL(&s_addr_lock);
    const mcast_addr_t a = s_addr;
    const bool refused = s_addr_refused;
    taskEXIT_CRITICAL(&s_addr_lock);
    memset(out, 0, sizeof *out);
    out->mode = a.mode;
    out->from = a.from;
    out->fell_back = a.fell_back;
    out->ip = a.use_ip;
    out->netmask = a.use_netmask;
    out->gw = a.use_gw;
    out->since_ms = a.since_ms;
    out->set_ip = a.ip;
    out->set_netmask = a.netmask;
    out->set_gw = a.gw;
    out->dhcp_wait_s = a.wait_s;
    out->fallbacks = a.fallbacks;
    out->late_leases = a.late_leases;
    out->refused = refused;
}

const char *net_mcast_addr_mode_name(uint8_t mode)
{
    return mode <= NET_MCAST_ADDR_MODE_DHCP_FIRST ? mcast_addr_mode_name(mode) : NULL;
}

const char *net_mcast_addr_from_name(uint8_t from)
{
    return from <= NET_MCAST_ADDR_FROM_BUILD ? mcast_addr_from_name(from) : NULL;
}

_Static_assert((int)NET_MCAST_ADDR_MODE_BUILD == (int)MCAST_ADDR_MODE_BUILD &&
                   (int)NET_MCAST_ADDR_MODE_DHCP == (int)MCAST_ADDR_MODE_DHCP &&
                   (int)NET_MCAST_ADDR_MODE_FIXED == (int)MCAST_ADDR_MODE_FIXED &&
                   (int)NET_MCAST_ADDR_MODE_DHCP_FIRST == (int)MCAST_ADDR_MODE_DHCP_FIRST &&
                   (int)NET_MCAST_ADDR_FROM_NONE == (int)MCAST_ADDR_FROM_NONE &&
                   (int)NET_MCAST_ADDR_FROM_DHCP == (int)MCAST_ADDR_FROM_DHCP &&
                   (int)NET_MCAST_ADDR_FROM_SETTING == (int)MCAST_ADDR_FROM_SETTING &&
                   (int)NET_MCAST_ADDR_FROM_BUILD == (int)MCAST_ADDR_FROM_BUILD &&
                   NET_MCAST_ADDR_DHCP_OFF == MCAST_ADDR_DHCP_OFF && NET_MCAST_ADDR_DHCP_FIRST == MCAST_ADDR_DHCP_FIRST,
               "mcast_addr.h's numbers are net_mcast.h's");

/* dhcp_first: no lease within the wait -> the DHCP client stopped, the set address until the next link-up. Once per
 * pass of the sender's loop, before dhcp_guard() (at the same moment the fallback wins: no restart then). */
static void addr_tick(void)
{
    if (!m.eth_ok || s_addr_mtx == NULL) {
        return;
    }
    mcast_addr_t a = addr_copy();
    if (!mcast_addr_due(&a, eth_ms())) {
        return;
    }
    xSemaphoreTake(s_addr_mtx, portMAX_DELAY);
    const uint32_t now = eth_ms();
    a = addr_copy();
    if (!mcast_addr_due(&a, now)) { /* the link went down meanwhile, or the lease came */
        xSemaphoreGive(s_addr_mtx);
        return;
    }
    esp_netif_ip_info_t info = {0};
    if (esp_netif_get_ip_info(m.netif, &info) == ESP_OK && info.ip.addr != 0) {
        /* The interface has its lease but the "got address" event never came (a full event queue): take it. */
        taskENTER_CRITICAL(&s_addr_lock);
        mcast_addr_got(&s_addr, ntohl(info.ip.addr), ntohl(info.netmask.addr), ntohl(info.gw.addr), now);
        taskEXIT_CRITICAL(&s_addr_lock);
        xSemaphoreGive(s_addr_mtx);
        SLOGW("hub address: the interface has " IPSTR " but its 'got address' event never came: address taken, no "
              "fallback", IP2STR(&info.ip));
        atomic_store(&s_ip_at_ms, now);
        atomic_store(&m.ip_ok, true);
        return;
    }
    const esp_err_t e_stop = esp_netif_dhcpc_stop(m.netif);
    const esp_netif_ip_info_t fixed = {
        .ip.addr = htonl(a.ip), .netmask.addr = htonl(a.netmask), .gw.addr = htonl(a.gw)};
    const esp_err_t e_set = esp_netif_set_ip_info(m.netif, &fixed);
    taskENTER_CRITICAL(&s_addr_lock);
    mcast_addr_fell_back(&s_addr, now);
    a = s_addr;
    taskEXIT_CRITICAL(&s_addr_lock);
    xSemaphoreGive(s_addr_mtx);
    char line[MCAST_ADDR_LINE_CAP];
    mcast_addr_fallback_line(&a, line, sizeof line);
    if (e_set == ESP_OK) {
        SLOGW("%s", line);
        atomic_store(&s_ip_at_ms, now);
        atomic_store(&m.ip_ok, true);
    } else {
        SLOGW("%s; DHCP stop %s, set address %s: no address", line, esp_err_to_name(e_stop), esp_err_to_name(e_set));
    }
}

/* The DHCP guard's times (Kconfig asks them in DHCP builds only; a static build runs the guard in dhcp_first only). */
#ifdef CONFIG_HUB_MCAST_DHCP_GUARD_S
#define DHCP_GUARD_S   CONFIG_HUB_MCAST_DHCP_GUARD_S
#define DHCP_GUARD_MAX CONFIG_HUB_MCAST_DHCP_GUARD_MAX
#else
#define DHCP_GUARD_S   8
#define DHCP_GUARD_MAX 15
#endif

_Static_assert((int)DHCP_STATE_REQUESTING == (int)MCAST_DHCP_LWIP_REQUESTING &&
                   (int)DHCP_STATE_SELECTING == (int)MCAST_DHCP_LWIP_SELECTING &&
                   (int)DHCP_STATE_CHECKING == (int)MCAST_DHCP_LWIP_CHECKING &&
                   (int)DHCP_STATE_BOUND == (int)MCAST_DHCP_LWIP_BOUND &&
                   (int)DHCP_STATE_BACKING_OFF == (int)MCAST_DHCP_LWIP_BACKING_OFF,
               "mcast_dhcp.h's state numbers are lwIP's");

static mcast_dhcp_t s_dhcp;  /* the sender task's */
static unsigned s_dhcp_gen;  /* s_link_gen as the guard last saw it */

typedef struct {
    int state;      /* DHCP_STATE_*, MCAST_DHCP_LWIP_NONE without client data */
    unsigned tries; /* lwIP's count of the current step's sends */
} dhcp_peek_t;

static esp_err_t dhcp_peek_cb(void *ctx)
{
    dhcp_peek_t *p = ctx;
    struct netif *n = esp_netif_get_netif_impl(m.netif);
    const struct dhcp *d = n != NULL ? netif_dhcp_data(n) : NULL;
    p->state = d != NULL ? (int)d->state : MCAST_DHCP_LWIP_NONE;
    p->tries = d != NULL ? d->tries : 0u;
    return ESP_OK;
}

/* The client's state, read in lwIP's task. Only while there is no address (no stream is sent then). */
static dhcp_peek_t dhcp_peek(void)
{
    dhcp_peek_t p = {.state = MCAST_DHCP_LWIP_NONE, .tries = 0};
    if (m.netif != NULL && esp_netif_tcpip_exec(dhcp_peek_cb, &p) != ESP_OK) {
        p.state = MCAST_DHCP_LWIP_NONE;
    }
    return p;
}

/* Before the sender's loop. */
static void dhcp_guard_start(void)
{
    mcast_dhcp_init(&s_dhcp, (uint32_t)DHCP_GUARD_S * 1000u, (uint16_t)DHCP_GUARD_MAX);
}

/* Once per pass of the sender's loop, after addr_tick(). With the link up and no address for DHCP_GUARD_S, the DHCP
 * client is stopped and started again (at most DHCP_GUARD_MAX times per wait); one line when the address comes. A link
 * with its address is never touched; nothing at all while the address is static (the build's static address, a fixed
 * one, or dhcp_first's fallback: the client stays stopped until the next link-up). */
static void dhcp_guard(void)
{
    if (!m.eth_ok) {
        return;
    }
    const uint32_t now = eth_ms();
    const mcast_addr_t a = addr_copy();
    if (!mcast_addr_dhcp_wanted(&a)) {
        if (s_dhcp.link) {
            mcast_dhcp_link(&s_dhcp, false, now); /* the wait ends without a line: the address is static now */
        }
        return;
    }
    const bool link = atomic_load(&m.link_up);
    const unsigned gen = atomic_load(&s_link_gen);
    if (link && (!s_dhcp.link || gen != s_dhcp_gen)) {
        if (s_dhcp.link) {
            mcast_dhcp_link(&s_dhcp, false, now); /* down and up again between two passes */
        }
        mcast_dhcp_link(&s_dhcp, true, atomic_load(&s_link_at_ms));
        s_dhcp_gen = gen;
    } else if (!link && s_dhcp.link) {
        mcast_dhcp_link(&s_dhcp, false, now);
    }
    char line[MCAST_DHCP_LINE_CAP];
    const bool ip = atomic_load(&m.ip_ok);
    if (mcast_dhcp_addr(&s_dhcp, ip, ip ? atomic_load(&s_ip_at_ms) : now) == MCAST_DHCP_GOT) {
        mcast_dhcp_line(&s_dhcp, MCAST_DHCP_GOT, now, 0, 0, line, sizeof line);
        SLOGI("%s", line);
    }
    if (!mcast_dhcp_due(&s_dhcp, now)) {
        return;
    }
    /* esp_netif posts "got address" without waiting: a full event queue loses it (an E line from esp_netif). The
     * interface then has its address and the client is bound: take it, never restart a client that has one. */
    esp_netif_ip_info_t info = {0};
    if (esp_netif_get_ip_info(m.netif, &info) == ESP_OK && info.ip.addr != 0) {
        SLOGW("DHCP: the interface has " IPSTR " but its 'got address' event never came: address taken, no restart",
              IP2STR(&info.ip));
        taskENTER_CRITICAL(&s_addr_lock);
        mcast_addr_got(&s_addr, ntohl(info.ip.addr), ntohl(info.netmask.addr), ntohl(info.gw.addr), now);
        taskEXIT_CRITICAL(&s_addr_lock);
        atomic_store(&s_ip_at_ms, now);
        atomic_store(&m.ip_ok, true);
        return; /* the next pass logs the "address after" line */
    }
    const dhcp_peek_t pk = dhcp_peek(); /* before the restart: what the client was doing */
    const mcast_dhcp_act_t act = mcast_dhcp_tick(&s_dhcp, now);
    mcast_dhcp_line(&s_dhcp, act, now, pk.state, pk.tries, line, sizeof line);
    if (act != MCAST_DHCP_RESTART) {
        SLOGW("%s", line); /* CAPPED */
        return;
    }
    const esp_err_t e_stop = esp_netif_dhcpc_stop(m.netif);
    const esp_err_t e_start = esp_netif_dhcpc_start(m.netif);
    if ((e_stop == ESP_OK || e_stop == ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) && e_start == ESP_OK) {
        SLOGW("%s", line);
    } else {
        SLOGW("%s; stop %s, start %s", line, esp_err_to_name(e_stop), esp_err_to_name(e_start));
    }
}

static void eth_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == ETH_EVENT) {
        if (id == ETHERNET_EVENT_CONNECTED) {
            const uint32_t at = eth_ms();
            atomic_store(&s_link_at_ms, at); /* before link_up: the guard reads them the other way round */
            atomic_fetch_add(&s_link_gen, 1u);
            eth_speed_t speed = ETH_SPEED_10M;
            eth_duplex_t duplex = ETH_DUPLEX_HALF;
            esp_eth_ioctl(m.eth, ETH_CMD_G_SPEED, &speed);
            esp_eth_ioctl(m.eth, ETH_CMD_G_DUPLEX_MODE, &duplex);
            ESP_LOGI(TAG, "Ethernet link up, %s Mbps %s duplex", speed == ETH_SPEED_100M ? "100" : "10",
                     duplex == ETH_DUPLEX_FULL ? "full" : "half");
            xSemaphoreTake(s_addr_mtx, portMAX_DELAY);
            taskENTER_CRITICAL(&s_addr_lock);
            mcast_addr_link(&s_addr, true, at);
            const bool static_now = mcast_addr_static_now(&s_addr);
            taskEXIT_CRITICAL(&s_addr_lock);
            xSemaphoreGive(s_addr_mtx);
            atomic_store(&m.link_up, true);
            if (static_now) {
                atomic_store(&m.ip_ok, true); /* static address (study p.34: no DHCP dependence) */
            }
        } else if (id == ETHERNET_EVENT_DISCONNECTED) {
            ESP_LOGW(TAG, "Ethernet link down - multicast paused, Auracast unaffected");
            atomic_store(&m.link_up, false);
            atomic_store(&m.ip_ok, false);
            xSemaphoreTake(s_addr_mtx, portMAX_DELAY);
            taskENTER_CRITICAL(&s_addr_lock);
            const mcast_addr_act_t act = mcast_addr_link(&s_addr, false, eth_ms());
            const mcast_addr_t a = s_addr;
            taskEXIT_CRITICAL(&s_addr_lock);
            if (act == MCAST_ADDR_REARM) {
                /* dhcp_first after its fallback: the client again, so the next link-up asks DHCP first (started on a
                 * down interface it only re-inits; on one still up, the glue's link-down handler re-inits it). */
                const esp_err_t e = esp_netif_dhcpc_start(m.netif);
                char line[MCAST_ADDR_LINE_CAP];
                mcast_addr_rearm_line(&a, line, sizeof line);
                if (e == ESP_OK) {
                    ESP_LOGI(TAG, "%s", line);
                } else {
                    ESP_LOGW(TAG, "%s; DHCP start %s", line, esp_err_to_name(e));
                }
            }
            xSemaphoreGive(s_addr_mtx);
        }
    } else if (base == IP_EVENT) {
        if (id == IP_EVENT_ETH_GOT_IP) {
            const ip_event_got_ip_t *e = data;
            ESP_LOGI(TAG, "IPv4 address " IPSTR " netmask " IPSTR " gateway " IPSTR, IP2STR(&e->ip_info.ip),
                     IP2STR(&e->ip_info.netmask), IP2STR(&e->ip_info.gw));
            const uint32_t at = eth_ms();
            taskENTER_CRITICAL(&s_addr_lock);
            const mcast_addr_got_t r = mcast_addr_got(&s_addr, ntohl(e->ip_info.ip.addr),
                                                      ntohl(e->ip_info.netmask.addr), ntohl(e->ip_info.gw.addr), at);
            const mcast_addr_t a = s_addr;
            taskEXIT_CRITICAL(&s_addr_lock);
            if (r == MCAST_ADDR_GOT_LATE) {
                char line[MCAST_ADDR_LINE_CAP];
                mcast_addr_late_line(&a, line, sizeof line);
                ESP_LOGW(TAG, "%s", line);
                return; /* the interface keeps the fixed address (the client was stopped after this lease) */
            }
            atomic_store(&s_ip_at_ms, at);
            atomic_store(&m.ip_ok, true);
        } else if (id == IP_EVENT_ETH_LOST_IP) {
            taskENTER_CRITICAL(&s_addr_lock);
            const bool keep = s_addr.fell_back && s_addr.link; /* dhcp_first's fixed address: not a lease */
            if (!keep) {
                mcast_addr_lost(&s_addr, eth_ms());
            }
            taskEXIT_CRITICAL(&s_addr_lock);
            if (keep) {
                ESP_LOGI(TAG, "IPv4 'address lost' after the fallback: the fixed address stays");
                return;
            }
            ESP_LOGW(TAG, "IPv4 address lost");
            atomic_store(&m.ip_ok, false);
        }
    }
}

static esp_err_t eth_init(void)
{
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    addr_ensure();
    taskENTER_CRITICAL(&s_addr_lock);
    s_addr_started = true; /* net_mcast_set_address() refuses from here on */
    const mcast_addr_t a = s_addr;
    const bool build_bad = s_addr_build_bad;
    taskEXIT_CRITICAL(&s_addr_lock);
    s_addr_mtx = xSemaphoreCreateMutex();
    if (s_addr_mtx == NULL) {
        return ESP_ERR_NO_MEM;
    }
    esp_netif_config_t ncfg = ESP_NETIF_DEFAULT_ETH();
    m.netif = esp_netif_new(&ncfg);
    if (m.netif == NULL) {
        return ESP_ERR_NO_MEM;
    }

    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    mac_cfg.flags |= ETH_MAC_FLAG_PIN_TO_CORE; /* this task runs on core 1 -> EMAC task on core 1 */
    eth_esp32_emac_config_t emac_cfg = ETH_ESP32_EMAC_DEFAULT_CONFIG();
    esp_eth_mac_t *mac = esp_eth_mac_new_esp32(&emac_cfg, &mac_cfg);

    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
    phy_cfg.phy_addr = CONFIG_HUB_ETH_PHY_ADDR;
    phy_cfg.reset_gpio_num = CONFIG_HUB_ETH_PHY_RST_GPIO;
    esp_eth_phy_t *phy = esp_eth_phy_new_ip101(&phy_cfg);
    if (mac == NULL || phy == NULL) {
        return ESP_FAIL;
    }

    esp_eth_config_t cfg = ETH_DEFAULT_CONFIG(mac, phy);
    err = esp_eth_driver_install(&cfg, &m.eth);
    if (err == ESP_OK) {
        uint32_t phy_addr = 0;
        uint8_t mac_addr[6] = {0};
        esp_eth_ioctl(m.eth, ETH_CMD_G_PHY_ADDR, &phy_addr);
        esp_eth_ioctl(m.eth, ETH_CMD_G_MAC_ADDR, mac_addr);
        char set_ip[16] = "?";
        np_ipv4_format(a.ip, set_ip, sizeof set_ip);
        char addr_mode[48];
        if (a.mode == MCAST_ADDR_MODE_FIXED) {
            snprintf(addr_mode, sizeof addr_mode, "fixed %s (setting)", set_ip);
        } else if (a.mode == MCAST_ADDR_MODE_DHCP_FIRST) {
            snprintf(addr_mode, sizeof addr_mode, "DHCP first, then %s (setting)", set_ip);
        } else {
#if CONFIG_HUB_MCAST_USE_DHCP
            snprintf(addr_mode, sizeof addr_mode, "DHCP");
#else
            snprintf(addr_mode, sizeof addr_mode, "static %s", CONFIG_HUB_MCAST_STATIC_IP);
#endif
        }
        /* The MAC finds the P4 in a router's client list (bench, DHCP). */
        ESP_LOGI(TAG, "IP101 at PHY address %" PRIu32 ", MAC %02x:%02x:%02x:%02x:%02x:%02x, address %s", phy_addr,
                 mac_addr[0], mac_addr[1], mac_addr[2], mac_addr[3], mac_addr[4], mac_addr[5], addr_mode);
        err = esp_netif_attach(m.netif, esp_eth_new_netif_glue(m.eth));
    }
    if (err == ESP_OK) {
        err = esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, eth_event, NULL);
    }
    if (err == ESP_OK) {
        err = esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, eth_event, NULL);
    }
    if (err == ESP_OK) {
        err = esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_LOST_IP, eth_event, NULL);
    }
    if (err != ESP_OK) {
        return err;
    }
    char line[MCAST_ADDR_LINE_CAP];
    mcast_addr_boot_line(&a, line, sizeof line);
    ESP_LOGI(TAG, "%s", line); /* the mode, the address and where it comes from (docs/multicast.md "The hub's address") */
    if (!mcast_addr_dhcp_at_start(&a)) {
        if (a.mode == MCAST_ADDR_MODE_BUILD && build_bad) {
            ESP_LOGE(TAG, "invalid static IP configuration");
            return ESP_ERR_INVALID_ARG;
        }
        esp_netif_dhcpc_stop(m.netif); /* may already be stopped */
        const esp_netif_ip_info_t ip = {
            .ip.addr = htonl(a.ip), .netmask.addr = htonl(a.netmask), .gw.addr = htonl(a.gw)};
        err = esp_netif_set_ip_info(m.netif, &ip);
        if (err != ESP_OK) {
            return err;
        }
    }
    return esp_eth_start(m.eth);
}

/* ------------------------------------------------------------------------- */
/* Socket, SDP, SAP                                                           */
/* ------------------------------------------------------------------------- */

static void socket_init(void)
{
    m.sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (m.sock < 0) {
        ESP_LOGE(TAG, "socket() failed: errno %d", errno);
        return;
    }
    uint8_t ttl = 1; /* never leaves the local network (study p.28, p.33) */
    uint8_t loop = 0;
    int tos = DSCP_EF_TOS; /* DSCP EF -> Wi-Fi WMM voice (RFC 8325) */
    if (setsockopt(m.sock, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl) != 0 ||
        setsockopt(m.sock, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof loop) != 0 ||
        setsockopt(m.sock, IPPROTO_IP, IP_TOS, &tos, sizeof tos) != 0) {
        ESP_LOGW(TAG, "setsockopt failed: errno %d", errno);
    }
}

/* Stream i of profile p as the phones see it (mcast_live_view): a build without CONFIG_HUB_MCAST_STEREO sees every
 * version mono (ADR-0036 S2). */
static void live_view(const show_profile_t *p, int i, mcast_live_stream_t *out)
{
    mcast_live_view(p, i, out);
    out->stereo = out->stereo && STEREO;
}

/* (ADR-0036 S2) The plan's stereo streams: set up, and their version stereo (only with CONFIG_HUB_MCAST_STEREO). */
static uint16_t stereo_plan(void)
{
    uint16_t st = 0;
    for (int i = 0; i < STREAMS; i++) {
        st |= (uint16_t)((m.s[i].active && m.s[i].v.stereo) << i);
    }
    return st;
}

/* (ADR-0036 S2) K x 10 of a stereo encode: the card's while it gave one, else the build's. */
static uint8_t stereo_cost(void)
{
    return mcast_stereo_cost_x10(ex.link.stereo_cost_x10, CONFIG_HUB_MCAST_STEREO_COST_X10);
}

static void build_sdp(int i)
{
    stream_t *s = &m.s[i];
    const mcast_live_stream_t *b = &s->v;
    np_sdp_params_t p = {
        .session_id = SESSION_ID0 + (uint32_t)i + 1u, /* 1001..1008 */
        .session_version = s->sdp_version,
        .origin_ip = m.ip_host,
        .group = s->group,
        .ttl = 1,
        .port = s->port,
        .payload_type = NP_RTP_PT_OPUS,
        .ptime_ms = 20,
        .venue_wifi = m.venue.wifi,
        .venue_name = m.venue.name,
        .venue_url = m.venue.url,
        .direct_port = dx.on ? (uint16_t)CONFIG_HUB_MCAST_DIRECT_PORT : 0, /* ADR-0014; off: the SDP as before */
        .presentation_ms = m.pres_p,    /* ADR-0015; 0: the SDP as before */
        .title = m.title.text[0] ? m.title.text : NULL, /* "Film title"; none: the SDP as before */
        .report_port = atomic_load(&rp.on) ? (uint16_t)CONFIG_HUB_MCAST_DIRECT_PORT : 0, /* ADR-0034; off: as before */
    };
    mcast_live_sdp(b, &p); /* names, language, phone-only; (ADR-0036 S2) sprop-stereo, a=x-role, a=x-orig-lang */
    s->sdp_len = np_sdp_build(&p, s->sdp, sizeof s->sdp);
    if (s->sdp_len == NP_ERR_INVALID && p.language) {
        p.language = NULL; /* no BCP-47 mapping for this ISO 639-3 code: omit a=lang */
        s->sdp_len = np_sdp_build(&p, s->sdp, sizeof s->sdp);
    }
    if (s->sdp_len == NP_ERR_INVALID && p.orig_lang) {
        p.orig_lang = NULL; /* not three letters a-z (show_profile_validate refuses it; never the stream for it) */
        s->sdp_len = np_sdp_build(&p, s->sdp, sizeof s->sdp);
    }
    if (s->sdp_len < 0) {
        ESP_LOGW(TAG, "stream %d: SDP not built (%d)", i + 1, s->sdp_len);
    }
}

static void build_sdps(void)
{
    for (int i = 0; i < STREAMS; i++) {
        if (m.s[i].active) {
            build_sdp(i);
        }
    }
    m.sdps_built = true;
}

/* Something every SDP carries changed (venue, P, title, a=x-direct): every stream's version + 1, all rebuilt. */
static void build_sdps_new_version(void)
{
    for (int i = 0; i < STREAMS; i++) {
        m.s[i].sdp_version++;
    }
    build_sdps();
}

/* Sender task: take the venue details net_mcast_set_venue() left (returns true if they changed). */
static bool venue_take(void)
{
    venue_t v;
    taskENTER_CRITICAL(&s_venue_lock);
    v = s_venue;
    taskEXIT_CRITICAL(&s_venue_lock);
    bool changed = strcmp(v.wifi, m.venue.wifi) != 0 || strcmp(v.name, m.venue.name) != 0 ||
                   strcmp(v.url, m.venue.url) != 0;
    if (changed) {
        m.venue = v;
        ESP_LOGI(TAG, "venue: Wi-Fi \"%s\", name \"%s\", page %s", v.wifi, v.name, v.url);
    }
    return changed;
}

/* Sender task: take the title net_mcast_set_title() left (returns true if it changed). */
static bool title_take(void)
{
    mcast_title_t next;
    char log[MCAST_TITLE_LOG_CAP];
    taskENTER_CRITICAL(&s_title_lock);
    next = s_title;
    taskEXIT_CRITICAL(&s_title_lock);
    const bool had_film = m.title.text[0] != '\0';
    if (!mcast_title_follow(&m.title, &next, log, sizeof log)) {
        return false;
    }
    m.st.title_len = (uint16_t)strlen(m.title.text);
    ESP_LOGI(TAG, "%s", log);
    if (had_film) {
        reports_film_end(); /* ADR-0034: the film's totals per stream */
    }
    return true;
}

/* Called when the network becomes usable: bind the egress interface, (re)build the SDPs. */
static void apply_ip(void)
{
    esp_netif_ip_info_t info;
    if (esp_netif_get_ip_info(m.netif, &info) != ESP_OK) {
        return;
    }
    m.ip_host = ntohl(info.ip.addr);
    m.netmask_host = ntohl(info.netmask.addr);
    m.st.ip_addr = m.ip_host;
    if (dx.subs != NULL) {
        np_direct_hub_set_net(&dx.hub, m.ip_host, m.netmask_host); /* "own network only" */
    }
    struct in_addr ifaddr = {.s_addr = info.ip.addr};
    if (m.sock >= 0 && setsockopt(m.sock, IPPROTO_IP, IP_MULTICAST_IF, &ifaddr, sizeof ifaddr) != 0) {
        ESP_LOGW(TAG, "IP_MULTICAST_IF failed: errno %d", errno);
    }
    build_sdps();
    char ip[16];
    np_ipv4_format(m.ip_host, ip, sizeof ip);
    ESP_LOGI(TAG, "streaming from %s", ip);
#if CONFIG_HUB_NET_IGMP_QUERIER
    /* ADR-0038 (2026-10-29): the IGMP querier on this interface, once: the first call wins (docs/network.md) */
    hub_net_querier_start(m.netif, true);
#endif
}

static bool send_to(uint32_t group, uint16_t port, const void *data, size_t len)
{
    struct sockaddr_in to = {
        .sin_family = AF_INET,
        .sin_port = htons(port),
        .sin_addr.s_addr = htonl(group),
    };
    /* MSG_DONTWAIT: a packet that cannot go now is useless later (study p.34) */
    return sendto(m.sock, data, len, MSG_DONTWAIT, (const struct sockaddr *)&to, sizeof to) >= 0;
}

/* The SAP announcement of stream i into s_sap; its length, or <= 0 when there is none. */
static int sap_packet(int i)
{
    stream_t *s = &m.s[i];
    if (!s->active || s->sdp_len <= 0 || (s->paused && s->deletes_left == 0)) {
        return 0;
    }
    np_sap_header_t h = {
        .is_delete = s->paused,         /* a paused stream: the deletion of its last announced SDP */
        .msg_id_hash = np_sap_msg_id_hash(s->sdp, (size_t)s->sdp_len),
        .origin_ip = m.ip_host,
    };
    return np_sap_build(&h, s->sdp, (size_t)s->sdp_len, s_sap, sizeof s_sap);
}

/* Stream i's announcement (or, paused, one of its deletions) to the SAP group. */
static void send_sap_one(int i)
{
    int n = sap_packet(i);
    if (n > 0 && send_to(NP_SAP_GROUP, NP_SAP_PORT, s_sap, (size_t)n)) {
        m.st.sap_sent++;
    }
    if (n > 0 && m.s[i].paused) {
        m.s[i].deletes_left--;
    }
}

static void send_sap(void)
{
    for (int i = 0; i < STREAMS; i++) {
        send_sap_one(i);
    }
}

/* ------------------------------------------------------------------------- */
/* Direct copies to each phone (ADR-0014; docs/multicast.md), sender task only */
/* ------------------------------------------------------------------------- */

/* np_direct_hub's answers go out from the direct port. */
static void direct_send(void *ctx, uint32_t ip, uint16_t port, const uint8_t *msg, size_t len)
{
    (void)ctx;
    if (dx.sock < 0) {
        return;
    }
    struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(ip)};
    sendto(dx.sock, msg, len, MSG_DONTWAIT, (const struct sockaddr *)&to, sizeof to);
}

static bool direct_open(void)
{
    dx.sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (dx.sock < 0) {
        ESP_LOGE(TAG, "direct copies: socket() failed: errno %d - direct copies stay off", errno);
        return false;
    }
    int tos = DSCP_EF_TOS; /* the copies are voice like the multicast (RFC 8325) */
    struct sockaddr_in any = {.sin_family = AF_INET, .sin_port = htons(CONFIG_HUB_MCAST_DIRECT_PORT),
                              .sin_addr.s_addr = htonl(INADDR_ANY)};
    if (setsockopt(dx.sock, IPPROTO_IP, IP_TOS, &tos, sizeof tos) != 0) {
        ESP_LOGW(TAG, "direct copies: IP_TOS failed: errno %d", errno);
    }
    if (bind(dx.sock, (const struct sockaddr *)&any, sizeof any) != 0) {
        ESP_LOGE(TAG, "direct copies: UDP port %d not free: errno %d - direct copies stay off",
                 CONFIG_HUB_MCAST_DIRECT_PORT, errno);
        close(dx.sock);
        dx.sock = -1;
        return false;
    }
    return true;
}

/* The Ethernet send queue is full (lwIP: ERR_MEM, sockets: ENOMEM): the copies go out faster than the wire
 * takes them. Wait for one frame's time; false when this 20 ms cycle has waited long enough (a send error). */
static bool direct_tx_wait(void)
{
    if (dx.cycle_wait_us >= DIRECT_TX_BUDGET_US) {
        return false;
    }
    dx.cycle_wait_us += DIRECT_TX_WAIT_US;
    dx.tx_waits++;
    esp_rom_delay_us(DIRECT_TX_WAIT_US);
    return true;
}

/* The copies of one packet in one call into lwIP (CONFIG_HUB_MCAST_DIRECT_BATCH, the default since the bench
 * compared it: 17 us a copy with 250 copies, 2026-09-30). sendto() costs a switch to lwIP's task and back, a
 * buffer and a copy of the packet for every phone (about 55 us per copy on the kit). Here the sender task makes one call per packet and lwIP's task sends
 * one buffer to every phone of the stream: the UDP header with its checksum per phone, then ip4_output_if().
 * The bytes on the wire are those of the socket: from the direct port, DSCP EF, lwIP's default TTL. The sender
 * task waits in esp_netif_tcpip_exec() meanwhile, so lwIP's task may read dx and the table. */
typedef struct {
    int8_t hi;                          /* the hub's stream */
    uint8_t frames;
    const uint8_t *pkt;
    size_t len;
    uint16_t next;                      /* table slot to go on from */
    unsigned left;                      /* copies of the stream not yet seen */
    bool filled;                        /* dx.pbuf holds pkt */
    uint32_t sent;
    uint32_t errors;
} batch_t;

static esp_err_t batch_cb(void *ctx)
{
    batch_t *b = ctx;
    struct netif *nif = dx.lwip_netif;
    const uint16_t total = (uint16_t)(UDP_HLEN + b->len);
    unsigned done = 0;
    for (; b->left > 0 && b->next < dx.hub.cap && done < DIRECT_BATCH_CHUNK; b->next++) {
        const np_direct_sub_t *c = &dx.subs[b->next];
        if (c->ip == 0 || c->stream != (uint8_t)b->hi) {
            continue;
        }
        b->left--;
        if (c->frames != b->frames || !np_direct_hub_copy_audio(&dx.hub, c)) {
            continue;
        }
        done++;
        ip_addr_t dst = IPADDR4_INIT(lwip_htonl(c->ip));
        err_t err;
        for (;;) {
            if (dx.pbuf == NULL) {
                /* PBUF_IP: with room for the IP and Ethernet headers in front */
                dx.pbuf = pbuf_alloc(PBUF_IP, (u16_t)(UDP_HLEN + DPKT_CAP), PBUF_RAM);
                if (dx.pbuf == NULL) {
                    err = ERR_MEM;
                    break;
                }
                dx.pbuf_udp = dx.pbuf->payload;
                b->filled = false;
            }
            struct pbuf *p = dx.pbuf;
            if (!b->filled) {
                memcpy(dx.pbuf_udp + UDP_HLEN, b->pkt, b->len);
                b->filled = true;
            }
            p->payload = dx.pbuf_udp; /* the last send left it at the Ethernet header */
            p->len = p->tot_len = total;
            struct udp_hdr *u = (struct udp_hdr *)p->payload;
            u->src = lwip_htons(CONFIG_HUB_MCAST_DIRECT_PORT);
            u->dest = lwip_htons(c->port);
            u->len = lwip_htons(total);
            u->chksum = 0;
            uint16_t sum = ip_chksum_pseudo(p, IP_PROTO_UDP, total, &nif->ip_addr, &dst);
            u->chksum = sum != 0 ? sum : 0xffff;
            err = ip4_output_if(p, netif_ip4_addr(nif), ip_2_ip4(&dst), UDP_TTL, DSCP_EF_TOS, IP_PROTO_UDP, nif);
            if (p->ref > 1) {
                /* lwIP kept the buffer to send it once it knows the phone's Ethernet address (ARP): it is
                 * lwIP's now, the next copy gets a new one */
                pbuf_free(p);
                dx.pbuf = NULL;
            }
            if (err != ERR_MEM || !direct_tx_wait()) {
                break;
            }
        }
        if (err == ERR_OK) {
            b->sent++;
        } else {
            b->errors++;
        }
    }
    return ESP_OK;
}

static esp_err_t batch_close_cb(void *ctx)
{
    (void)ctx;
    if (dx.pbuf != NULL) {
        pbuf_free(dx.pbuf);
        dx.pbuf = NULL;
    }
    return ESP_OK;
}

/* ------------------------------------------------------------------------- */
/* The phones' reports (ADR-0034), sender task but net_mcast_get_reports      */
/* ------------------------------------------------------------------------- */

static void reports_lock(void *ctx)
{
    taskENTER_CRITICAL((portMUX_TYPE *)ctx);
}

static void reports_unlock(void *ctx)
{
    taskEXIT_CRITICAL((portMUX_TYPE *)ctx);
}

/* np_direct_hub's report callback (sender task, from direct_poll): the hub's list index -> the stream number. */
static void reports_cb(void *ctx, const np_direct_report_t *r, int hub_index, bool has_copy, uint32_t now_ms)
{
    (void)ctx;
    (void)has_copy; /* the REPORT's path says what the phone plays */
    unsigned stream = 0; /* -1: a group and port the hub does not send */
    for (int i = 0; hub_index >= 0 && i < STREAMS; i++) {
        if (dx.hub_index[i] == hub_index) {
            stream = (unsigned)i + 1u;
            break;
        }
    }
    mcast_reports_take(&s_rpt, r, stream, now_ms);
}

/* The sender task's start: the phone table in PSRAM (31 KB for 500 phones). Off in the build or no memory: no
 * reports (no a=x-report). */
static void reports_start(void)
{
    if (!REPORTS) {
        return;
    }
    const uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    hub_api_lsn_phone_t *ph = heap_caps_calloc(MCAST_REPORTS_MAX, sizeof *ph, caps);
    uint32_t *ids = heap_caps_calloc(MCAST_REPORTS_MAX, sizeof *ids, caps);
    uint16_t *tags = heap_caps_calloc(MCAST_REPORTS_MAX, sizeof *tags, caps);
    if (ph == NULL || ids == NULL || tags == NULL) {
        free(ph);
        free(ids);
        free(tags);
        ESP_LOGE(TAG, "listener reports: no PSRAM for %u phones - reports stay off (no a=x-report)",
                 (unsigned)MCAST_REPORTS_MAX);
        return;
    }
    mcast_reports_init(&s_rpt, ph, ids, tags, MCAST_REPORTS_MAX, reports_lock, reports_unlock, &s_reports_lock);
    rp.next_log_us = esp_timer_get_time() + REPORTS_LOG_US;
    atomic_store(&rp.ready, true);
}

/* The minute's or the film's lines into the log (sender task; no ids), then that set of sums starts again. */
static void reports_log(const char *what, mcast_reports_sum_t sums[MCAST_REPORTS_STREAMS])
{
    mcast_reports_count_t counts[MCAST_REPORTS_STREAMS];
    mcast_reports_count(&s_rpt, (uint32_t)(esp_timer_get_time() / 1000), counts);
    char line[MCAST_REPORTS_LINE_CAP];
    for (unsigned k = 0; mcast_reports_log_line(counts, sums, what, k, line, sizeof line); k++) {
        SLOGI("%s", line);
    }
    mcast_reports_sums_reset(sums);
}

/* Every CONFIG_HUB_MCAST_REPORTS_LOG_S: the lines, while any phone is kept or reported in the minute. */
static void reports_tick(void)
{
    if (REPORTS_LOG_US <= 0 || !atomic_load(&rp.on)) {
        return;
    }
    const int64_t now = esp_timer_get_time();
    if (now < rp.next_log_us) {
        return;
    }
    rp.next_log_us = now - rp.next_log_us < REPORTS_LOG_US ? rp.next_log_us + REPORTS_LOG_US : now + REPORTS_LOG_US;
    if (s_rpt.hi > 0 || mcast_reports_sums_any(s_rpt.win)) {
        char what[24];
        snprintf(what, sizeof what, "last %d s:", (int)(REPORTS_LOG_US / 1000000));
        reports_log(what, s_rpt.win);
    }
}

/* A film ended (its title changed or went): its totals per stream into the log. */
static void reports_film_end(void)
{
    if (atomic_load(&rp.on) && mcast_reports_sums_any(s_rpt.film)) {
        reports_log("film ended:", s_rpt.film);
    }
}

/* The hub's stream list: every active stream (in stream order) with its SSRC per packet size. Copies follow their
 * stream by group and port when the list changes (a stream started or paused on air). */
static void direct_streams(void)
{
    np_direct_stream_t st[STREAMS];
    bool sent[MCAST_REPORTS_STREAMS] = {false};
    uint8_t n = 0;
    for (int i = 0; i < STREAMS; i++) {
        stream_t *s = &m.s[i];
        dx.hub_index[i] = -1;
        if (!s->active || s->paused) {
            continue; /* a paused stream's copies stop with STOPPED unknown_stream */
        }
        st[n] = (np_direct_stream_t){.group = s->group, .port = s->port,
                                     .ssrc = {s->rtp.ssrc, s->pack[1].ssrc, s->pack[2].ssrc}};
        dx.hub_index[i] = (int8_t)n++;
        sent[i + 1] = true;
    }
    np_direct_hub_set_streams(&dx.hub, st, n);
    taskENTER_CRITICAL(&s_reports_lock);
    memcpy(rp.sent, sent, sizeof rp.sent); /* the listeners view's streams (net_mcast_get_reports) */
    taskEXIT_CRITICAL(&s_reports_lock);
}

/* The copies' table and the hub's checks, made once (direct copies or reports first on). */
static bool direct_hub_ready(void)
{
    if (dx.subs != NULL) {
        return true;
    }
    dx.subs = calloc(CONFIG_HUB_MCAST_DIRECT_MAX_COPIES, sizeof *dx.subs);
    if (dx.subs == NULL) {
        ESP_LOGE(TAG, "direct copies: no memory for %d copies - direct copies stay off",
                 CONFIG_HUB_MCAST_DIRECT_MAX_COPIES);
        return false;
    }
    uint8_t key[16];
    esp_fill_random(key, sizeof key); /* the cookie key: new at every start, nobody can guess a cookie */
    np_direct_hub_init(&dx.hub, dx.subs, CONFIG_HUB_MCAST_DIRECT_MAX_COPIES, key, direct_send, NULL);
    /* The build's limits from the first message on: also when reports open the port with copies off (before
     * 2026-10-27 only turning copies on set them, so a reports-only hub kept net_proto's 5 per address). */
    dx.hub.per_address = CONFIG_HUB_MCAST_DIRECT_PER_ADDRESS;
    dx.hub.rate_source = CONFIG_HUB_MCAST_DIRECT_RATE_SOURCE; /* 5 in shows = net_proto's default */
    dx.hub.burst_source = 2 * CONFIG_HUB_MCAST_DIRECT_RATE_SOURCE;
    dx.hub.announce = true; /* copies that ask (flag bit 0) get their stream's SAP announcement ("Film title") */
    if (CONFIG_HUB_MCAST_DIRECT_RATE_SOURCE != NP_DIRECT_RATE_SOURCE) {
        ESP_LOGW(TAG, "direct port: bench load build - %d messages/s accepted from one address, bursts of %d (shows: %u)",
                 CONFIG_HUB_MCAST_DIRECT_RATE_SOURCE, 2 * CONFIG_HUB_MCAST_DIRECT_RATE_SOURCE, NP_DIRECT_RATE_SOURCE);
    }
    if (atomic_load(&rp.ready)) {
        dx.hub.report = reports_cb; /* ADR-0034; NULL: a REPORT is malformed, as before */
    }
    direct_streams();
    np_direct_hub_set_net(&dx.hub, m.ip_host, m.netmask_host);
    return true;
}

/* Reports on (the sender task's start, after the copies' setting): the direct port open with copies off too, where
 * every other message gets REFUSED off. True when a=x-report starts (the SDPs change). */
static bool reports_open(void)
{
    if (!atomic_load(&rp.ready) || atomic_load(&rp.on) || !direct_hub_ready()) {
        return false;
    }
    if (!dx.on) {
        np_direct_hub_set_on(&dx.hub, false); /* np_direct_hub_init leaves it on: copies stay off */
        if (dx.sock < 0 && !direct_open()) {
            ESP_LOGE(TAG, "listener reports: the direct port is not open - reports stay off (no a=x-report)");
            return false;
        }
        dx.last_tick_ms = (uint32_t)(esp_timer_get_time() / 1000);
    }
    atomic_store(&rp.on, true);
    ESP_LOGI(TAG, "listener reports (ADR-0034): on, a=x-report:%d, at most %u phones in RAM (%u bytes each, %u bytes "
                  "PSRAM), forgotten %u s after their last REPORT; per-stream totals to the log every %d s and at the "
                  "end of a film",
             CONFIG_HUB_MCAST_DIRECT_PORT, (unsigned)MCAST_REPORTS_MAX, (unsigned)MCAST_REPORTS_BYTES_PER_PHONE,
             (unsigned)(MCAST_REPORTS_MAX * MCAST_REPORTS_BYTES_PER_PHONE), (unsigned)(HUB_API_LSN_KEEP_MS / 1000u),
             (int)(REPORTS_LOG_US / 1000000));
    return true;
}

/* Apply the kit setting; true when on/off changed (the SDPs change). */
static bool direct_apply(const direct_cfg_t *c)
{
    uint16_t max = c->max_copies != 0 ? c->max_copies : CONFIG_HUB_MCAST_DIRECT_MAX_COPIES;
    uint8_t frames = c->frames != 0 ? c->frames : CONFIG_HUB_MCAST_DIRECT_FRAMES;
    bool was = dx.on;
    if (c->on && !dx.on) {
        if (!direct_hub_ready()) {
            return false;
        }
        if (dx.sock < 0 && !direct_open()) { /* open already while reports are on */
            return false;
        }
        np_direct_hub_set_on(&dx.hub, true);
        dx.last_tick_ms = (uint32_t)(esp_timer_get_time() / 1000);
        dx.tx_waits = 0;
        dx.lwip_netif = m.netif != NULL ? esp_netif_get_netif_impl(m.netif) : NULL;
        dx.batch = DIRECT_BATCH && dx.lwip_netif != NULL;
        dx.on = true;
    } else if (!c->on && dx.on) {
        np_direct_hub_set_on(&dx.hub, false); /* STOPPED off to every phone, while the port is still open */
        if (!atomic_load(&rp.on)) { /* reports keep the port open (ADR-0034) */
            close(dx.sock);
            dx.sock = -1;
        }
        if (dx.batch) {
            esp_netif_tcpip_exec(batch_close_cb, NULL);
            dx.batch = false;
        }
        dx.on = false;
        for (int i = 0; i < STREAMS; i++) {
            for (int k = 0; k < NP_DIRECT_MAX_FRAMES; k++) {
                m.s[i].pack[k].pending = 0;
            }
        }
    }
    if (dx.subs != NULL) {
        dx.hub.max_copies = max; /* the per-address limits: direct_hub_ready */
        dx.hub.frames_max = frames;
    }
    if (dx.on) {
        ESP_LOGI(TAG, "direct copies to phones: on, UDP port %d, at most %u copies (%d per address), up to %u x 20 ms per "
                      "packet (ADR-0014)", CONFIG_HUB_MCAST_DIRECT_PORT, (unsigned)max,
                 CONFIG_HUB_MCAST_DIRECT_PER_ADDRESS, (unsigned)frames);
        if (!was) {
            ESP_LOGI(TAG, "direct copies: sent with %s", dx.batch ? "one call into lwIP per packet (batch)" : "one sendto() per copy");
        }
    } else if (was || c->on) {
        ESP_LOGI(TAG, "direct copies to phones: off");
    }
    return dx.on != was;
}

/* Send one packet to every copy of hub stream hi that takes this many frames per packet. */
static void direct_to_copies(int8_t hi, uint8_t frames, const uint8_t *pkt, size_t len)
{
    if (dx.batch) {
        batch_t b = {.hi = hi, .frames = frames, .pkt = pkt, .len = len, .left = dx.hub.cnt.per_stream[hi]};
        while (b.left > 0 && b.next < dx.hub.cap && esp_netif_tcpip_exec(batch_cb, &b) == ESP_OK) {
        }
        m.st.direct_packets += b.sent;
        m.st.direct_send_errors += b.errors;
        return;
    }
    unsigned left = dx.hub.cnt.per_stream[hi];
    for (uint16_t j = 0; left > 0 && j < dx.hub.cap; j++) {
        const np_direct_sub_t *c = &dx.subs[j];
        if (c->ip == 0 || c->stream != (uint8_t)hi) {
            continue;
        }
        left--;
        if (c->frames != frames || !np_direct_hub_copy_audio(&dx.hub, c)) {
            continue; /* another packet size, or a captions-only copy (ADR-0026) */
        }
        struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons(c->port), .sin_addr.s_addr = htonl(c->ip)};
        bool ok;
        while (!(ok = sendto(dx.sock, pkt, len, MSG_DONTWAIT, (const struct sockaddr *)&to, sizeof to) >= 0) &&
               errno == ENOMEM && direct_tx_wait()) {
        }
        if (ok) {
            m.st.direct_packets++;
        } else {
            m.st.direct_send_errors++;
        }
    }
}

/* The last n frames of stream s as packets of up to k frames: one Opus packet when they combine, else one each. */
static void direct_pack_send(stream_t *s, int8_t hi, uint8_t k, uint8_t n)
{
    const uint8_t *f[NP_DIRECT_MAX_FRAMES];
    uint16_t l[NP_DIRECT_MAX_FRAMES];
    uint32_t ts[NP_DIRECT_MAX_FRAMES];
    for (uint8_t j = 0; j < n; j++) {
        uint8_t slot = (uint8_t)((s->hist.next + NP_DIRECT_MAX_FRAMES - n + j) % NP_DIRECT_MAX_FRAMES);
        f[j] = s->hist.data[slot];
        l[j] = s->hist.len[slot];
        ts[j] = s->hist.ts[slot];
    }
    pack_t *p = &s->pack[k - 1];
    int r = np_opus_combine(f, l, n, s_dpkt + NP_RTP_HEADER_LEN, sizeof s_dpkt - NP_RTP_HEADER_LEN);
    for (uint8_t j = 0; j < n; j++) {
        np_rtp_header_t h = {.marker = p->first, .payload_type = NP_RTP_PT_OPUS, .seq = p->seq++, .timestamp = ts[j],
                             .ssrc = p->ssrc};
        np_rtp_pack(&h, s_dpkt, NP_RTP_HEADER_LEN);
        p->first = false;
        if (r > 0) {
            direct_to_copies(hi, k, s_dpkt, NP_RTP_HEADER_LEN + (size_t)r); /* all n frames in one packet */
            return;
        }
        memcpy(s_dpkt + NP_RTP_HEADER_LEN, f[j], l[j]); /* the frames differ in configuration: one by one */
        direct_to_copies(hi, k, s_dpkt, NP_RTP_HEADER_LEN + l[j]);
    }
}

/* A frame of stream i went out as the multicast packet pkt: the copies of 20 ms get it as it is (once, no double
 * send); the frame is kept for the copies of 40 / 60 ms, which go out when 2 / 3 frames are together. */
static void direct_frame(int i, const uint8_t *pkt, size_t len)
{
    stream_t *s = &m.s[i];
    int8_t hi = dx.hub_index[i];
    if (hi < 0) {
        return;
    }
    int64_t t0 = esp_timer_get_time();
    if (dx.hub.cnt.per_stream[hi] > 0) {
        direct_to_copies(hi, 1, pkt, len);
    }
    uint8_t slot = s->hist.next;
    s->hist.len[slot] = (uint16_t)(len - NP_RTP_HEADER_LEN);
    s->hist.ts[slot] = ((uint32_t)pkt[4] << 24) | ((uint32_t)pkt[5] << 16) | ((uint32_t)pkt[6] << 8) | pkt[7];
    memcpy(s->hist.data[slot], pkt + NP_RTP_HEADER_LEN, len - NP_RTP_HEADER_LEN);
    s->hist.next = (uint8_t)((slot + 1) % NP_DIRECT_MAX_FRAMES);
    for (uint8_t k = 2; k <= NP_DIRECT_MAX_FRAMES; k++) {
        pack_t *p = &s->pack[k - 1];
        if (k > dx.hub.frames_max) {
            p->pending = 0;
            continue;
        }
        if (++p->pending == k) {
            if (dx.hub.cnt.per_stream[hi] > 0) {
                direct_pack_send(s, hi, k, k);
            }
            p->pending = 0;
        }
    }
    dx.cycle_us += (uint32_t)(esp_timer_get_time() - t0);
}

/* Stream i lost frames (encode error, sender late, link down): the waiting frames go out as a shorter packet
 * when send is true, and the next packet starts with the next frame. */
static void direct_gap(int i, bool send)
{
    stream_t *s = &m.s[i];
    int8_t hi = dx.hub_index[i];
    for (uint8_t k = 2; k <= NP_DIRECT_MAX_FRAMES; k++) {
        pack_t *p = &s->pack[k - 1];
        if (send && p->pending > 0 && hi >= 0 && dx.hub.cnt.per_stream[hi] > 0) {
            direct_pack_send(s, hi, k, p->pending);
        }
        p->pending = 0;
    }
}

/* Requests from phones, and the expiry of copies nobody renews. */
static void direct_poll(void)
{
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    for (int k = 0; k < DIRECT_RX_BATCH; k++) {
        uint8_t buf[64]; /* longer messages (a later version's fields) are cut: net_proto reads the first bytes */
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        int n = recvfrom(dx.sock, buf, sizeof buf, MSG_DONTWAIT, (struct sockaddr *)&from, &fl);
        if (n < 0) {
            break;
        }
        if (from.sin_family == AF_INET) {
            const uint32_t taken = dx.hub.cnt.reports;
            np_direct_hub_rx(&dx.hub, buf, (size_t)n, ntohl(from.sin_addr.s_addr), ntohs(from.sin_port), now);
            if (dx.hub.report != NULL && n >= 5 && buf[4] == NP_DIRECT_REPORT && dx.hub.cnt.reports == taken) {
                atomic_fetch_add(&rp.rejected, 1); /* ADR-0034: refused (malformed, rate, version, not local) */
            }
        }
    }
    if (now - dx.last_tick_ms >= DIRECT_TICK_MS) {
        np_direct_hub_tick(&dx.hub, now);
        dx.last_tick_ms = now;
        if (atomic_load(&rp.on)) {
            mcast_reports_sweep(&s_rpt, now); /* a phone is forgotten 10 minutes after its last REPORT */
        }
    }
}

/* np_direct_hub_announce's callback: the SAP announcement of hub stream hi, byte for byte the multicast one, from
 * the direct port to a copy that asked for it ("Film title"). */
static void direct_announce(void *ctx, uint32_t ip, uint16_t port, uint8_t hi)
{
    (void)ctx;
    for (int i = 0; i < STREAMS; i++) {
        if (dx.hub_index[i] == (int8_t)hi) {
            int n = sap_packet(i);
            if (n > 0) {
                direct_send(NULL, ip, port, s_sap, (size_t)n);
                m.st.direct_announcements++;
            }
            return;
        }
    }
}

/* The hub's counters into the stats (sender task). */
static void direct_stats(void)
{
    const np_direct_counters_t *c = &dx.hub.cnt;
    m.st.direct_on = dx.on;
    m.st.direct_port = dx.on ? (uint16_t)CONFIG_HUB_MCAST_DIRECT_PORT : 0;
    if (dx.subs == NULL) {
        return;
    }
    m.st.direct_copies = c->copies;
    m.st.direct_peak = c->peak;
    m.st.direct_max = dx.hub.max_copies;
    for (int i = 0; i < STREAMS; i++) {
        uint16_t n = dx.hub_index[i] >= 0 ? c->per_stream[dx.hub_index[i]] : 0;
        m.st.direct_all[i] = n;
        if (i < MCAST_LIVE_PHONE0) {
            m.st.direct_per_stream[i] = n;
        } else if (i < NET_MCAST_STREAMS) {
            m.st.phone_direct_per_stream[i - MCAST_LIVE_PHONE0] = n;
        }
    }
    m.st.direct_messages = c->rx;
    m.st.direct_accepted = c->accepted;
    m.st.direct_refused = c->refused_version + c->refused_off + c->refused_not_local + c->refused_unknown +
                          c->refused_full;
    m.st.direct_refused_full = c->refused_full;
    m.st.direct_expired = c->expired;
    m.st.direct_rate_limited = c->rate_limited;
}

/* ------------------------------------------------------------------------- */
/* Presentation time and the send offset (ADR-0015), sender task only          */
/* ------------------------------------------------------------------------- */

/* P for T: T minus the nominal send offset in whole ms; 0 (not announced) for T 0 or T at or below the offset. */
static uint16_t presentation_p(uint16_t t_ms)
{
    return mcast_enc_presentation_ms(t_ms, send_offset_us()); /* one P for every stream, card or hub (ADR-0035) */
}

/* Take the T net_mcast_set_presentation() left; true if P (the SDPs) changed. */
static bool presentation_take(void)
{
    uint16_t t = (uint16_t)atomic_load(&s_pres_t);
    uint16_t p = presentation_p(t);
    bool changed = p != m.pres_p;
    if (t != m.pres_t || changed) {
        if (p != 0) {
            ESP_LOGI(TAG, "presentation time: T %u ms, announced P %u ms (a=x-presentation; send offset %" PRIu32
                          ".%" PRIu32 " ms; ADR-0015)", (unsigned)t, (unsigned)p, send_offset_us() / 1000u,
                     (send_offset_us() % 1000u) / 100u);
        } else if (t != 0) {
            ESP_LOGW(TAG, "presentation time: T %u ms is not above the hub's send offset (%" PRIu32 " us): not "
                          "announced", (unsigned)t, send_offset_us());
        } else {
            ESP_LOGI(TAG, "presentation time: not announced (no T; receivers play as before, ADR-0015)");
        }
    }
    m.pres_t = t;
    m.pres_p = p;
    m.st.presentation_t_ms = t;
    m.st.presentation_ms = p;
    return changed;
}

/* The tap time of the block holding the last sample of the frame just read (end = m.frames_out); stamps of
 * earlier blocks are dropped. false when there is none (dropped stamps, or the tap has not stamped it yet). */
static bool stamp_of(uint32_t end, uint32_t *t_us)
{
    unsigned r = atomic_load_explicit(&s_stamp_r, memory_order_relaxed);
    unsigned w = atomic_load_explicit(&s_stamp_w, memory_order_acquire);
    bool found = false;
    for (; r != w; r++) {
        uint32_t e = s_stamp[r % STAMPS].end;
        if ((int32_t)(e - end) < 0) {
            continue; /* a block before this frame's end */
        }
        if ((int32_t)(e - s_stamp[r % STAMPS].n - end) < 0) {
            *t_us = s_stamp[r % STAMPS].t_us; /* this block holds the frame's last sample; keep it for the next */
            found = true;
        }
        break;
    }
    atomic_store_explicit(&s_stamp_r, r, memory_order_release);
    return found;
}

/* One stream's packet left: its offset from the tap of the frame's last block. */
static void offset_sent(int i)
{
    if (!m.off.have) {
        return;
    }
    uint32_t us = (uint32_t)esp_timer_get_time() - m.off.tap_us;
    if (us < m.off.min_us[i]) {
        m.off.min_us[i] = us;
    }
    if (us > m.off.max_us) {
        m.off.max_us = us;
    }
}

/* Once a second (50 cycles): the offsets of that second into the stats, O = fixed parts + FIFO + measured. */
static void offset_cycle(void)
{
    if (++m.off.cycles < 50) {
        return;
    }
    audio_hub_stats_t a;
    audio_hub_get_stats(&a);
    m.off.fifo_us = a.fifo_paced_us; /* not fifo_us: a task that lags reads the FIFO high by the lag, and every frame due that second early */
    uint32_t base = OFFSET_FIXED_US + a.fifo_paced_us;
    uint32_t max = 0;
    for (int i = 0; i < STREAMS; i++) {
        uint32_t o = m.off.min_us[i] != UINT32_MAX ? base + m.off.min_us[i] : 0;
#if CONFIG_HUB_MCAST_LAPTOP
        if (lx.late_min_us[i] != INT32_MAX) { /* laptop frames: O is the nominal one plus how late they left */
            int64_t lo = (int64_t)send_offset_us() + lx.late_min_us[i];
            o = lo > 0 ? (uint32_t)lo : 1;
            lx.late_min_us[i] = INT32_MAX;
        }
#endif
        if (ex.late_min_us[i] != INT32_MAX) { /* the card's frames (ADR-0035): the same */
            int64_t lo = (int64_t)send_offset_us() + ex.late_min_us[i];
            o = lo > 0 ? (uint32_t)lo : 1;
            ex.late_min_us[i] = INT32_MAX;
        }
        m.st.send_offset_all_us[i] = o;
        if (i < MCAST_LIVE_PHONE0) {
            m.st.send_offset_us[i] = o;
        } else if (i < NET_MCAST_STREAMS) {
            m.st.phone_send_offset_us[i - MCAST_LIVE_PHONE0] = o;
        }
        m.off.min_us[i] = UINT32_MAX;
    }
    if (m.off.max_us > 0) {
        max = base + m.off.max_us;
    }
    m.st.send_offset_max_us = max;
    if (max > m.off.max_line_us) {
        m.off.max_line_us = max;
    }
    m.off.max_us = 0;
    m.off.cycles = 0;
}

/* ------------------------------------------------------------------------- */
/* Live profile changes (net_mcast_apply_profile), sender task only           */
/* ------------------------------------------------------------------------- */

static esp_err_t opus_open(void **h, uint16_t kbps);
static uint32_t rng(void *ctx);
static void quality_replan(const char *why);
static void plan_fit(void);
static uint8_t enc0_max(void);
static void gov_unshed(void);
static void enc_moment(uint8_t moment, const char *why);
static void fallback_shed(int i);

/* Streams 9..16 have no feed on the hub (the stream tap is 8 wide): only the laptop sends them, so they are set up only
 * while the laptop input is on (ADR-0025, docs/multicast.md "Sixteen streams"). */
static bool laptop_cfg_on(void)
{
#if CONFIG_HUB_MCAST_LAPTOP
    taskENTER_CRITICAL(&s_laptop_lock);
    const bool on = s_laptop_cfg.on;
    taskEXIT_CRITICAL(&s_laptop_lock);
    return on;
#else
    return false;
#endif
}

static bool feedless_ok(void)
{
    if (atomic_load(&s_enc.registered)) {
        return true; /* the encoder card has sound for them (ADR-0035): set up, ended while nobody sends them */
    }
    return laptop_cfg_on();
}

/* The per-stream counters of the stats: every stream in the *_all arrays (ADR-0025); streams 1..4 also in the
 * broadcast arrays, 5..8 in the phone_* ones (as before). */
static void count_packet(int i, bool sent)
{
    (sent ? m.st.packets_all : m.st.send_errors_all)[i]++;
    if (i < MCAST_LIVE_PHONE0) {
        (sent ? m.st.packets_sent : m.st.send_errors)[i]++;
    } else if (i < NET_MCAST_STREAMS) {
        (sent ? m.st.phone_packets_sent : m.st.phone_send_errors)[i - MCAST_LIVE_PHONE0]++;
    }
}

/* (ADR-0036 S2) stereo_all, stereo_sent and each stream's channels from the plan and the sources: stereo packets only
 * from the card that encodes the stream in stereo or a laptop that said codec 2; the hub's own encoders send mono. */
static void stereo_stats(void)
{
    uint16_t sent = 0, laptop = 0;
    for (int i = 0; i < STREAMS; i++) {
        sent |= (uint16_t)((m.s[i].active && !m.s[i].paused) << i);
#if CONFIG_HUB_MCAST_LAPTOP
        laptop |= (uint16_t)((lx.q != NULL && !enc_uses(i) && mcast_laptop_uses(&lx.l, i)) << i);
#endif
    }
    bool laptop_stereo = false;
#if CONFIG_HUB_MCAST_LAPTOP
    laptop_stereo = lx.stereo;
#endif
    const uint16_t plan = stereo_plan();
    uint16_t as_mono;
    /* the card's: those hub_enc says it set (placed, within stereo_max), of those asked */
    mcast_stereo_sent(plan, sent, ex.e.card, (uint16_t)(ex.stereo & ex.link.enc_stereo), laptop, laptop_stereo,
                      &m.st.stereo_sent, &as_mono);
    m.st.stereo_all = (uint16_t)(plan & sent);
    mcast_stereo_channels(sent, m.st.stereo_sent, m.st.channels_all);
    m.st.stereo_build = STEREO;
    m.st.encoder_stereo = ex.stereo;
    const bool tap = STEREO && s_enc.stereo_tap;
    m.st.stereo_cap = mcast_stereo_card_told(tap, ex.e.adopted, ex.link.stereo_max);
    m.st.encoder_stereo_room_x10 = mcast_stereo_card_told(tap, ex.e.adopted, ex.link.stereo_room_x10);
    m.st.stereo_cost_x10 = stereo_cost();
    const mcast_stereo_why_t why = {.as_mono = as_mono, .card = ex.e.card, .laptop = laptop, .asked = ex.stereo,
                                    .mono_cap = ex.link.enc_mono_cap, .mono_room = ex.link.enc_mono_room,
                                    .stereo_max = m.st.stereo_cap, .room_x10 = m.st.encoder_stereo_room_x10};
    mcast_stereo_mono_reasons(&why, m.st.mono_reason_all);
}

/* streams, paused_streams, phone_on, sent_all, paused_all and the start_failed masks from the streams' state. */
static void streams_stats(void)
{
    uint8_t n = 0, phone_on = 0;
    uint16_t paused = 0, sent = 0;
    for (int i = 0; i < STREAMS; i++) {
        const stream_t *s = &m.s[i];
#if !CONFIG_HUB_MCAST_LAPTOP
        const uint8_t src = s->active && !s->paused ? NP_LAPTOP_SRC_HUB : NP_LAPTOP_SRC_OFF; /* the hub encodes all */
        m.st.source_all[i] = src;
        if (i < NET_MCAST_STREAMS) {
            m.st.stream_source[i] = src;
        }
#endif
        if (!s->active) {
            continue;
        }
        n++;
        if (s->paused) {
            paused |= (uint16_t)(1u << i);
            continue;
        }
        sent |= (uint16_t)(1u << i);
        if (i >= MCAST_LIVE_PHONE0 && i < NET_MCAST_STREAMS) {
            phone_on |= (uint8_t)(1u << (i - MCAST_LIVE_PHONE0));
        }
    }
    m.st.streams = n;
    m.st.paused_streams = (uint8_t)paused;
    m.st.paused_all = paused;
    m.st.sent_all = sent;
    m.st.phone_on = phone_on;
    m.st.start_failed = (uint8_t)m.st.start_failed_all;
    enc_sources_stats();
    stereo_stats();
}

/* Set up stream i (v as the profile has it) on group:port: its encoder, a new random SSRC and sequence (study p.35),
 * SDP version 1. At the start (net_mcast_start) and for a stream enabled on air (the sender task). */
static esp_err_t stream_setup(int i, const mcast_live_stream_t *v, uint32_t group, uint16_t port)
{
    stream_t *s = &m.s[i];
    s->enc = NULL; /* a stream without a feed (9..16) needs none: the laptop encodes it */
    if (v->feed >= 0) {
        esp_err_t err = opus_open(&s->enc, m.qual.kbps);
        if (err != ESP_OK) {
            s->enc = NULL;
            return err;
        }
    }
    s->kbps = m.qual.kbps;
    s->v = *v;
    s->feed_ch = v->feed >= 0 ? (uint8_t)v->feed : 0;
    s->group = group;
    s->port = port;
    s->sdp_version = 1;
    s->paused = false;
    s->shed = false;
    s->enc_ended = false;
    mcast_sound_reset(&m.snd, i); /* ADR-0028: a new encoder starts on its own */
    s->deletes_left = 0;
    s->have_prev = false;
    s->cur = 0;
    np_rtp_stream_init(&s->rtp, NP_RTP_PT_OPUS, NP_OPUS_TS_STEP_20MS, rng, NULL);
    ho.ts_off[i] = s->rtp.next_ts - m.frames_out; /* the next frame starts at tap index frames_out */
    ho.have_last[i] = false;
    for (int k = 1; k < NP_DIRECT_MAX_FRAMES; k++) { /* direct copies of 40 / 60 ms (ADR-0014) */
        s->pack[k] = (pack_t){.ssrc = esp_random(), .seq = (uint16_t)esp_random(), .first = true};
    }
    m.off.min_us[i] = UINT32_MAX;
    s->active = true;
    return ESP_OK;
}

/* A stream enabled on air that was not streamed since the start (net_mcast_apply_profile): it starts with the next
 * frame when its group fits beside the streams set up (np_mcast_check_plan), announced at once. Its RTP clock starts
 * now (a new SSRC); the router has been rendering its feed since the same profile reached audio_hub. */
static bool live_start(int i, const show_profile_t *next, bool net, bool sap)
{
    mcast_live_stream_t v;
    live_view(next, i, &v);
    uint32_t group;
    uint16_t port;
    mcast_live_group(next, i, &group, &port);
    char line[160];
    mcast_live_start_line(i, &v, group, port, line, sizeof line);
    const uint16_t bit = (uint16_t)(1u << i);
    if (v.feed < 0 && !feedless_ok()) {
        if (!(m.st.start_failed_all & bit)) {
            SLOGW("%s: not started (no hub feed: streams 9..16 need the laptop input)", line);
        }
        m.st.start_failed_all |= bit;
        return false;
    }
    np_mcast_status_t fit = mcast_live_fits(&m.plan, i, group, port);
    if (fit != NP_MCAST_OK) {
        if (!(m.st.start_failed_all & bit)) {
            SLOGW("%s: not started (%s; applies at the next restart)", line, np_mcast_status_str(fit));
        }
        m.st.start_failed_all |= bit;
        return false;
    }
    if (stream_setup(i, &v, group, port) != ESP_OK) {
        if (!(m.st.start_failed_all & bit)) {
            ESP_LOGE(TAG, "%s: not started (Opus encoder open failed: no memory?)", line);
        }
        m.st.start_failed_all |= bit;
        return false;
    }
    m.st.start_failed_all &= (uint16_t)~bit;
    taskENTER_CRITICAL(&s_live_lock);
    m.plan.streamed[i] = true;
    m.plan.group[i] = group;
    m.plan.port[i] = port;
    taskEXIT_CRITICAL(&s_live_lock);
    if (m.sdps_built) {
        build_sdp(i);
    }
    const bool nobody = v.feed < 0 && ex.on && !ex.e.adopted && !laptop_cfg_on();
    if (nobody) {
        m.s[i].enc_ended = true; /* ADR-0035: nobody can send it now: set up, never announced, ended until a source */
        m.s[i].paused = true;
    } else if (net && sap) {
        send_sap_one(i);
    }
    m.st.live_changes++;
    SLOGI("%s: started on air (o= version 1%s)", line,
             net && sap ? ", announced" : m.sdps_built ? "" : ", announced when the network is up");
    return true;
}

/* The phones' part of a new profile (docs/multicast.md "Live profile changes"): per stream its names (only a changed
 * SDP gets version + 1 and goes out at once, the other streams are not touched), its output and its pause, and a
 * stream enabled that was not streamed starts; then double send and SAP. Groups and [multicast] enabled wait for a
 * restart (net_mcast_apply_profile() logged them). */
static void live_follow(const show_profile_t *next)
{
    const bool net = m.sdps_built && atomic_load(&m.link_up) && atomic_load(&m.ip_ok) && m.sock >= 0;
    const bool sap = next->mcast.sap; /* announced with the new setting */
    bool streams = false;
    for (int i = 0; i < STREAMS; i++) {
        stream_t *s = &m.s[i];
        mcast_live_stream_t nv;
        live_view(next, i, &nv);
        if (!s->active) {
            if (nv.enabled && (nv.feed >= 0 || nv.phone_only)) {
                streams |= live_start(i, next, net, sap);
            } else {
                m.st.start_failed_all &= (uint16_t)~(1u << i); /* not wanted any more */
            }
            continue;
        }
        char log[MCAST_LIVE_LOG_CAP];
        bool paused = s->paused && !s->shed && !s->enc_ended; /* shed, or ended (ADR-0035): sent, as far as the
                                                                 profile goes */
        unsigned what = mcast_live_take(i, &s->v, &paused, &s->sdp_version, &nv, log, sizeof log);
        if (s->shed) {
            s->shed = !paused; /* disabled by the profile: its pause now; else shed until a new plan */
            paused = true;
            what &= ~(unsigned)MCAST_LIVE_RESUME;
        } else if (s->enc_ended) {
            s->enc_ended = !paused; /* disabled by the profile: its pause now; else the plan below decides */
            paused = true;
            what &= ~(unsigned)MCAST_LIVE_RESUME;
        }
        s->paused = paused;
        if (what != 0) {
            m.st.live_changes++;
            if (what & MCAST_LIVE_FEED) {
                s->feed_ch = (uint8_t)s->v.feed;
            }
            if (what & MCAST_LIVE_PAUSE) {
                s->deletes_left = LIVE_DELETES; /* phones drop it from their list */
                s->have_prev = false;
                streams = true;
                if (net && sap) {
                    send_sap_one(i);
                }
                SLOGI("%s", log);
            } else {
                if (what & MCAST_LIVE_RESUME) {
                    s->deletes_left = 0;
                    streams = true;
                }
                if (what & (MCAST_LIVE_SDP | MCAST_LIVE_RESUME)) {
                    if (m.sdps_built) {
                        build_sdp(i);
                    }
                    if (net && sap) {
                        send_sap_one(i); /* at once; then every SAP period as always */
                    }
                }
                SLOGI("%s (o= version %" PRIu32 "%s)", log, s->sdp_version,
                         net && sap ? ", announced" : m.sdps_built ? "" : ", announced when the network is up");
            }
        }
    }
    if (streams && dx.subs != NULL) {
        direct_streams(); /* a paused stream leaves the copies' list, a resumed or started one comes in */
        direct_stats();
    }
    streams_stats();
    if (next->mcast.double_send != m.prof.mcast.double_send || next->mcast.sap != m.prof.mcast.sap) {
        SLOGI("double send %s, SAP %s (profile)", next->mcast.double_send ? "on" : "off", sap ? "on" : "off");
    }
    m.prof.mcast.double_send = next->mcast.double_send;
    m.prof.mcast.sap = next->mcast.sap;
    m.prof.mcast_quality_kbps = next->mcast_quality_kbps;
    enc_moment(NP_ENCSRC_PLAN, "new profile"); /* ADR-0035: an adopted encoder card takes every stream */
#if CONFIG_HUB_MCAST_LAPTOP
    laptop_plan_hook(); /* ADR-0023: sources move with a new profile (between films), never in a film */
#endif
    quality_replan("new profile"); /* ADR-0025: the step of the new plan (the same plan keeps its step) */
}

/* ------------------------------------------------------------------------- */
/* Bench test 1 of ADR-0020: extra encoders on both cores (bench builds only) */
/* ------------------------------------------------------------------------- */

#if BENCH
/* docs/multicast.md "Encoder budget for sixteen streams": BENCH_CORE1 extra encoders run in the sender task after
 * the streams, BENCH_CORE0 in bench_task on core 0; both code the streams' channels in turn with the streams' Opus
 * settings and throw the packets away. */
static struct {
    void *enc1[MCAST_BENCH_MAX];
    void *enc0[MCAST_BENCH_MAX];
    mcast_bench_core_t c1;              /* sender task only */
    mcast_bench_core_t c0;              /* under lock: bench_task counts, log_stats reads */
    portMUX_TYPE lock;
    int16_t *block0;                    /* core 0's copy of the frame */
    uint8_t on0;                        /* the streams on air when it was copied */
    atomic_bool busy0;
    TaskHandle_t task0;
} bn = {.lock = portMUX_INITIALIZER_UNLOCKED};

static uint8_t s_bench_pkt[OPUS_MAX];

/* Encode one frame for n extra encoders (channels as mcast_bench_channel()); returns the time taken in us. */
static uint32_t bench_encode(void *const *enc, unsigned n, const int16_t *block, uint8_t on, int16_t *mono,
                             uint8_t *pkt)
{
    int64_t t0 = esp_timer_get_time();
    for (unsigned k = 0; k < n; k++) {
        if (enc[k] == NULL) {
            continue;
        }
        const uint8_t ch = mcast_bench_channel(k, on);
        for (int j = 0; j < FRAME; j++) {
            mono[j] = block[j * CH + ch];
        }
        esp_audio_enc_in_frame_t in = {.buffer = (uint8_t *)mono, .len = FRAME * sizeof(int16_t)};
        esp_audio_enc_out_frame_t out = {.buffer = pkt, .len = OPUS_MAX};
        (void)esp_opus_enc_process(enc[k], &in, &out); /* thrown away */
    }
    return (uint32_t)(esp_timer_get_time() - t0);
}

static void bench_task(void *arg)
{
    static int16_t mono[FRAME];
    static uint8_t pkt[OPUS_MAX];
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        uint32_t us = bench_encode(bn.enc0, BENCH_CORE0, bn.block0, bn.on0, mono, pkt);
        taskENTER_CRITICAL(&bn.lock);
        mcast_bench_cycle(&bn.c0, us);
        taskEXIT_CRITICAL(&bn.lock);
        atomic_store(&bn.busy0, false);
    }
}

/* The sender task, once per frame with streams on air: hand the frame to core 0. */
static void bench_kick(uint8_t on)
{
    if (BENCH_CORE0 == 0 || bn.task0 == NULL) {
        return;
    }
    if (atomic_load(&bn.busy0)) { /* core 0 has not finished the frame before: skip this one */
        taskENTER_CRITICAL(&bn.lock);
        mcast_bench_late(&bn.c0);
        taskEXIT_CRITICAL(&bn.lock);
        return;
    }
    memcpy(bn.block0, s_block, sizeof s_block);
    bn.on0 = on;
    atomic_store(&bn.busy0, true);
    xTaskNotifyGive(bn.task0);
}

static void bench_start(void)
{
    unsigned ok1 = 0, ok0 = 0;
    for (int k = 0; k < BENCH_CORE1; k++) {
        if (opus_open(&bn.enc1[k], m.qual.kbps) == ESP_OK) {
            ok1++;
        } else {
            bn.enc1[k] = NULL;
        }
    }
    bn.c1.n = (uint8_t)ok1;
    if (BENCH_CORE0 > 0) {
        bn.block0 = heap_caps_malloc(sizeof s_block, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        for (int k = 0; k < BENCH_CORE0 && bn.block0 != NULL; k++) {
            if (opus_open(&bn.enc0[k], m.qual.kbps) == ESP_OK) {
                ok0++;
            } else {
                bn.enc0[k] = NULL;
            }
        }
        if (ok0 > 0 && xTaskCreatePinnedToCore(bench_task, "mcast_bench", CONFIG_HUB_MCAST_TASK_STACK, NULL,
                                               CONFIG_HUB_MCAST_BENCH_ENC_CORE0_PRIO, &bn.task0, 0) != pdPASS) {
            ok0 = 0;
        }
        bn.c0.n = (uint8_t)ok0;
    }
    ESP_LOGW(TAG, "BENCH build (ADR-0020 bench test 1): %u of %d extra Opus encoders in the sender task (core 1), "
                  "%u of %d on core 0 (priority %d); Opus " OPUS_APP_NAME " complexity %d; their packets are thrown away",
             ok1, BENCH_CORE1, ok0, BENCH_CORE0, CONFIG_HUB_MCAST_BENCH_ENC_CORE0_PRIO, CONFIG_HUB_MCAST_COMPLEXITY);
}

static void bench_log(void)
{
    mcast_bench_core_t c0;
    taskENTER_CRITICAL(&bn.lock);
    c0 = bn.c0;
    bn.c0.us_sum = 0;
    bn.c0.cycles = 0;
    bn.c0.us_max = 0;
    bn.c0.late = 0;
    taskEXIT_CRITICAL(&bn.lock);
    char mode[48], line[MCAST_BENCH_LINE_CAP];
    snprintf(mode, sizeof mode, "Opus " OPUS_APP_NAME " c%d", CONFIG_HUB_MCAST_COMPLEXITY);
    mcast_bench_line(mode, &bn.c1, &c0, line, sizeof line);
    SLOGI("%s", line);
}
#endif

/* ------------------------------------------------------------------------- */
/* Frames encoded elsewhere (the laptop's, ADR-0023; the encoder card's, ADR-0035), sender task only */
/* ------------------------------------------------------------------------- */

/* Send a held frame of stream i (Opus bytes of tap index f->idx): the hub's RTP header (its SSRC, its sequence, the
 * timestamp of the frame's tap index), the multicast, the direct copies and the double send, as for the hub's own
 * frames. *late_min: this second's least (send - due). skip_gaps: frames missing since the last one sent move the RTP
 * sequence on, as the hub's own skipped frames do (the encoder card's; the laptop's keep their numbering as before). */
static void held_send(int i, const mcast_laptop_frame_t *f, uint32_t now_us, int32_t *late_min, bool skip_gaps)
{
    stream_t *s = &m.s[i];
    if (!s->active || s->paused || !(atomic_load(&m.link_up) && atomic_load(&m.ip_ok) && m.sock >= 0)) {
        return; /* the RTP clock follows the tap index anyway */
    }
    const bool cont = ho.have_last[i] && ho.last_idx[i] + FRAME == f->idx;
    if (!cont) {
        s->have_prev = false;
        if (dx.on) {
            direct_gap(i, true);
        }
        const uint32_t gap = ho.have_last[i] ? (f->idx - ho.last_idx[i]) / FRAME : 0u;
        if (skip_gaps && gap > 1u && gap <= ENC_GAP_SKIP_MAX) {
            np_rtp_stream_skip(&s->rtp, gap - 1u); /* the lost frames' sequence numbers: the phones count them */
        }
    }
    uint8_t *pkt = s->pkt[s->cur];
    s->rtp.next_ts = ho.ts_off[i] + f->idx;
    int h = np_rtp_stream_next(&s->rtp, pkt, PKT_CAP);
    if (h < 0) {
        return;
    }
    memcpy(pkt + h, f->data, f->len);
    s->pkt_len[s->cur] = (uint16_t)(h + f->len);
    const bool sent = send_to(s->group, s->port, pkt, s->pkt_len[s->cur]);
    count_packet(i, sent);
    if (sent) {
        int32_t late = (int32_t)(now_us - f->due_us);
        if (late < *late_min) {
            *late_min = late;
        }
    }
    if (dx.on) {
        direct_frame(i, pkt, s->pkt_len[s->cur]);
    }
    if (mcast_quality_double_send(&m.qual, m.prof.mcast.double_send) && s->have_prev) { /* the airtime guard */
        uint8_t prev = s->cur ^ 1u;
        count_packet(i, send_to(s->group, s->port, s->pkt[prev], s->pkt_len[prev]));
    }
    s->have_prev = true;
    s->cur ^= 1u;
    ho.have_last[i] = true;
    ho.last_idx[i] = f->idx;
}

/* ------------------------------------------------------------------------- */
/* Laptop-encoded streams (ADR-0023, off by default), sender task only        */
/* ------------------------------------------------------------------------- */

#if CONFIG_HUB_MCAST_LAPTOP
/* Streams sent now: set up, not paused (the source rule counts these). */
static uint16_t laptop_sent_mask(void)
{
    uint16_t sent = 0;
    for (int i = 0; i < STREAMS; i++) {
        if (m.s[i].active && !m.s[i].paused && !enc_uses(i)) { /* the encoder card's are not the laptop's' */
            sent |= (uint16_t)(1u << i);
        }
    }
    return sent;
}

static void laptop_timer_cb(void *arg)
{
    (void)arg;
    if (m.task) {
        xTaskNotifyGive(m.task); /* a held frame is due */
    }
}

static bool laptop_key_from_kconfig(uint8_t key[16])
{
    const char *hex = CONFIG_HUB_MCAST_LAPTOP_KEY;
    if (strlen(hex) != 32) {
        return false;
    }
    for (int i = 0; i < 16; i++) {
        char two[3] = {hex[2 * i], hex[2 * i + 1], '\0'};
        char *end = NULL;
        unsigned long v = strtoul(two, &end, 16);
        if (end != two + 2) {
            return false;
        }
        key[i] = (uint8_t)v;
    }
    return true;
}

static bool laptop_open(void)
{
    lx.sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (lx.sock < 0) {
        ESP_LOGE(TAG, "laptop input: socket() failed: errno %d - the hub encodes every stream", errno);
        return false;
    }
    struct sockaddr_in any = {.sin_family = AF_INET, .sin_port = htons(CONFIG_HUB_MCAST_LAPTOP_PORT),
                              .sin_addr.s_addr = htonl(INADDR_ANY)};
    if (bind(lx.sock, (const struct sockaddr *)&any, sizeof any) != 0) {
        ESP_LOGE(TAG, "laptop input: UDP port %d not free: errno %d - the hub encodes every stream",
                 CONFIG_HUB_MCAST_LAPTOP_PORT, errno);
        close(lx.sock);
        lx.sock = -1;
        return false;
    }
    atomic_store(&s_laptop_running, true);
    return true;
}

static void laptop_close(void)
{
    atomic_store(&s_laptop_running, false);
    if (lx.sock >= 0) {
        close(lx.sock);
        lx.sock = -1;
    }
}

/* The sources of the streams into the stats. */
static void laptop_stats(void)
{
    const mcast_laptop_t *l = &lx.l;
    m.st.laptop_on = lx.sock >= 0;
    m.st.laptop_present = l->present;
    m.st.laptop_placed = lx.map.bound && lx.map.valid && lx.map.stream == lx.map.epoch_stream;
    m.st.hub_encode_max = l->k;
    m.st.capacity = l->capacity;
    m.st.hub_overload = l->alarm;
    m.st.laptop_handoffs = l->handoffs;
    m.st.laptop_refused = lx.refused;
    uint16_t from = 0, quiet = 0;
    for (int i = 0; i < STREAMS; i++) {
        const mcast_laptop_stream_t *s = &l->s[i];
        m.st.source_all[i] = s->source;
        m.st.health_all[i] = s->health;
        if (i < NET_MCAST_STREAMS) {
            m.st.stream_source[i] = s->source;
            m.st.stream_health[i] = s->health;
            m.st.laptop_packets[i] = s->packets;
            m.st.laptop_late[i] = s->late;
            m.st.laptop_dropped[i] = s->dropped;
        }
        from |= (uint16_t)((s->source == NP_LAPTOP_SRC_LAPTOP) << i);
        quiet |= (uint16_t)((s->source == NP_LAPTOP_SRC_NONE) << i);
    }
    m.st.laptop_streams = (uint8_t)from;
    m.st.quiet_streams = (uint8_t)quiet;
    m.st.laptop_all = from;
    m.st.quiet_all = quiet;
    enc_sources_stats();
    stereo_stats();
}

/* Sources changed (a plan, a failure, a hand-off): one log line; streams that no longer take laptop frames drop the
 * frames they hold. */
static void laptop_sources_changed(const char *why)
{
    for (int i = 0; i < STREAMS; i++) {
        if (!mcast_laptop_uses(&lx.l, i)) {
            mcast_laptop_queue_init(&lx.q[i]);
        }
    }
    char line[MCAST_LAPTOP_LOG_CAP];
    mcast_laptop_line(&lx.l, laptop_sent_mask(), line, sizeof line);
    SLOGI("phone stream sources (%s): %s", why, line);
    laptop_stats();
}

/* The plan (the source rule) again, when the input setting, K or the streams sent changed: at the start and with a
 * new profile (between films). */
static void laptop_plan(bool force)
{
    bool on;
    uint8_t k;
    taskENTER_CRITICAL(&s_laptop_lock);
    on = s_laptop_cfg.on;
    k = s_laptop_cfg.k;
    taskEXIT_CRITICAL(&s_laptop_lock);
    if (ex.k_override != 0xFFu) {
        k = ex.k_override; /* ADR-0035: the encoder card went and no laptop is there: the hub takes all its feeds */
    }
    const uint16_t sent = laptop_sent_mask();
    if (!force && on == lx.plan_on && k == lx.plan_k && sent == lx.plan_sent) {
        return; /* nothing that decides a source changed: no stream moves */
    }
    if (on && lx.sock < 0) {
        on = laptop_open();
    } else if (!on && lx.sock >= 0) {
        laptop_close();
    }
    lx.plan_on = on;
    lx.plan_k = k;
    lx.plan_sent = sent;
    uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    if (mcast_laptop_plan(&lx.l, sent, on, k, now_ms) != 0 || force) {
        laptop_sources_changed(force ? "start" : "new profile");
    }
}

/* The STATUS answer to a HELLO or BYE (or bad_key / version), to its sender; at most one per LAPTOP_STATUS_MS. */
static void laptop_answer(const struct sockaddr_in *to, uint8_t code, uint32_t epoch, uint32_t now_ms)
{
    if (now_ms - lx.last_status_ms < LAPTOP_STATUS_MS) {
        return;
    }
    lx.last_status_ms = now_ms;
    np_laptop_msg_t st;
    mcast_laptop_status(&lx.l, code, epoch, send_offset_us(), &st);
    uint8_t buf[NP_LAPTOP_MSG_LEN];
    int n = np_laptop_build(&st, code == NP_LAPTOP_CODE_BAD_KEY ? NULL : s_laptop_key, buf, sizeof buf);
    if (n > 0) {
        sendto(lx.sock, buf, (size_t)n, MSG_DONTWAIT, (const struct sockaddr *)to, sizeof *to);
    }
}

/* Send a laptop frame of stream i (held_send: as the hub's own frames). */
static void laptop_send(int i, const mcast_laptop_frame_t *f, uint32_t now_us)
{
    held_send(i, f, now_us, &lx.late_min_us[i], false);
}

/* Every held frame that is due, in order; then the timer for the next one. */
static void laptop_send_due(void)
{
    if (lx.q == NULL) {
        return;
    }
    uint32_t now = (uint32_t)esp_timer_get_time();
    bool have_next = false;
    uint32_t next = 0;
    for (int i = 0; i < STREAMS; i++) {
        mcast_laptop_queue_t *q = &lx.q[i];
        const mcast_laptop_frame_t *f;
        while ((f = mcast_laptop_queue_due(q, now)) != NULL) {
            if (mcast_laptop_uses(&lx.l, i)) {
                laptop_send(i, f, now);
            }
            mcast_laptop_queue_pop(q);
        }
        uint32_t d;
        if (mcast_laptop_queue_next(q, &d) && (!have_next || (int32_t)(d - next) < 0)) {
            next = d;
            have_next = true;
        }
    }
    if (have_next && (!lx.armed || next != lx.armed_due)) {
        int32_t wait = (int32_t)(next - now);
        esp_timer_stop(lx.timer); /* ESP_ERR_INVALID_STATE when it is not running: fine */
        esp_timer_start_once(lx.timer, wait > 20 ? (uint64_t)wait : 20u);
        lx.armed = true;
        lx.armed_due = next;
    } else if (!have_next) {
        lx.armed = false;
    }
}

/* A laptop frame: place it on the hub's clock, then hold it until due, send it now (late), or drop it. */
static void laptop_audio(const np_laptop_msg_t *a, bool placed, uint32_t now_us, uint32_t now_ms)
{
    const int i = a->stream - 1;
    if (i >= STREAMS || !m.s[i].active || !mcast_stereo_laptop_frame_ok(a->codec, m.s[i].v.stereo, STEREO)) {
        lx.refused++; /* not a stream of this hub, or a codec the hub does not take (ADR-0036 S2: codec 2 only for a
                         stream announced stereo) */
        return;
    }
    uint32_t end_idx, t_end;
    if (!placed || !mcast_laptop_map_place(&lx.map, a->position + FRAME, &end_idx, &t_end)) {
        mcast_laptop_frame(&lx.l, i, false, false, true, now_ms);
        return;
    }
    const uint32_t due = mcast_laptop_due(t_end, NET_MCAST_OPUS_LOOKAHEAD_US, a->lookahead,
                                          CONFIG_HUB_MCAST_SEND_WAIT_US + s_enc.extra_us, CONFIG_HUB_USB_TARGET_MS * 1000u,
                                          m.off.fifo_us ? m.off.fifo_us : CONFIG_HUB_USB_TARGET_MS * 1000u);
    int32_t lead;
    mcast_laptop_verdict_t v = mcast_laptop_verdict(due, now_us, &lead);
    if (lead < lx.lead_min_us) {
        lx.lead_min_us = lead;
    }
    if (v == MCAST_LAPTOP_DROP_EARLY || v == MCAST_LAPTOP_DROP_LATE) {
        mcast_laptop_frame(&lx.l, i, false, false, false, now_ms);
        return;
    }
    bool ok = true;
    if (mcast_laptop_uses(&lx.l, i)) { /* standby frames of a hub stream: only their health counts */
        ok = mcast_laptop_queue_push(&lx.q[i], end_idx - FRAME, due, a->payload, a->payload_len);
    }
    mcast_laptop_frame(&lx.l, i, ok, v == MCAST_LAPTOP_SEND_NOW, false, now_ms);
}

/* The laptop's messages (at most LAPTOP_RX_BATCH a wake-up), the map's new tap blocks, the health of every stream,
 * and the frames due. */
static void laptop_poll(void)
{
    if (lx.q == NULL) {
        return;
    }
    unsigned r = atomic_load_explicit(&s_stamp_r, memory_order_acquire);
    unsigned w = atomic_load_explicit(&s_stamp_w, memory_order_acquire);
    if ((int)(lx.stamp_seen - r) < 0) {
        lx.stamp_seen = r; /* stamps already taken by the sender (stamp_of) are gone: start at the oldest held */
    }
    for (; lx.stamp_seen != w; lx.stamp_seen++) {
        unsigned k = lx.stamp_seen % STAMPS;
        mcast_laptop_map_block(&lx.map, s_stamp[k].end, s_stamp[k].n, s_stamp[k].t_us, &s_stamp[k].pos);
    }
    const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    for (int n = 0; lx.sock >= 0 && n < LAPTOP_RX_BATCH; n++) {
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        int len = recvfrom(lx.sock, lx.rx, sizeof lx.rx, MSG_DONTWAIT, (struct sockaddr *)&from, &fl);
        if (len < 0) {
            break;
        }
        np_laptop_msg_t msg;
        int err = np_laptop_parse(lx.rx, (size_t)len, s_laptop_key, &msg);
        if (err != 0) {
            lx.refused++;
            if (err == NP_ERR_TAG && (lx.rx[4] == NP_LAPTOP_HELLO || lx.rx[4] == NP_LAPTOP_BYE)) {
                laptop_answer(&from, NP_LAPTOP_CODE_BAD_KEY, 0, now_ms); /* its key is old: fetch it again */
            }
            continue;
        }
        if (msg.type == NP_LAPTOP_STATUS) {
            lx.refused++; /* a hub's message */
            continue;
        }
        if (msg.version != NP_LAPTOP_VERSION) {
            lx.refused++;
            if (msg.type != NP_LAPTOP_AUDIO) {
                laptop_answer(&from, NP_LAPTOP_CODE_BAD_VERSION, msg.epoch, now_ms);
            }
            continue;
        }
        mcast_laptop_heard(&lx.l, &msg, now_ms);
        const bool placed = mcast_laptop_map_bind(&lx.map, msg.epoch);
        if (msg.type == NP_LAPTOP_AUDIO) {
            laptop_audio(&msg, placed, (uint32_t)esp_timer_get_time(), now_ms);
        } else {
            bool codec_ok = mcast_stereo_hello_ok(msg.codec, STEREO) && msg.lookahead <= NP_LAPTOP_LOOKAHEAD_MAX;
            if (codec_ok && msg.type == NP_LAPTOP_HELLO) {
                lx.stereo = msg.codec == NP_LAPTOP_CODEC_OPUS_STEREO; /* ADR-0036 S2: its stereo streams in stereo */
            }
            mcast_laptop_tick(&lx.l, now_ms);
            laptop_answer(&from, codec_ok ? NP_LAPTOP_CODE_OK : NP_LAPTOP_CODE_BAD_CODEC, msg.epoch, now_ms);
        }
    }
    if (mcast_laptop_tick(&lx.l, now_ms) != 0) {
        laptop_sources_changed("laptop frames");
    }
    laptop_send_due();
    laptop_stats();
}

static void laptop_plan_hook(void)
{
    if (lx.q != NULL) {
        laptop_plan(false);
    }
}

/* One 20 ms cycle of the hub's own encoders: the overload check, and the capacity once a second. */
static void laptop_cycle(bool over)
{
    const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    /* With SHARE_SLEEP the load governor hands streams over and keeps the alarm (gov_short) */
    int handed = SHARE_SLEEP ? -1 : mcast_laptop_cycle(&lx.l, over, now_ms);
    if (handed >= 0) {
        SLOGW("stream %d: handed to the laptop (the hub's encoder missed its 20 ms deadline; until the next "
                      "profile or until the laptop's frames stop)", handed + 1);
        laptop_sources_changed("hub overloaded");
    }
    if (lx.l.alarm && !lx.alarm_logged) {
        SLOGW("phone streams: the hub's encoder misses its 20 ms deadline and no stream can be handed to the "
                      "laptop (no standby frames): ALARM (status hub_overload)");
    }
    lx.alarm_logged = lx.l.alarm;
    if (m.enc_cycles == 0) { /* enc_us_avg was just updated (once a second) */
        uint8_t n = 0;
        for (int i = 0; i < STREAMS; i++) {
            n += (uint8_t)(m.s[i].active && !m.s[i].paused && m.s[i].enc != NULL && !mcast_laptop_uses(&lx.l, i));
        }
        lx.l.capacity = mcast_laptop_capacity(m.st.enc_us_avg, n);
    }
}

/* The laptop input at the sender task's start: the key, the held frames, the timer, the plan. */
static void laptop_start(void)
{
    mcast_laptop_init(&lx.l, false, CONFIG_HUB_MCAST_LAPTOP_STANDBY, CONFIG_HUB_MCAST_HUB_ENCODE_MAX,
                      CONFIG_HUB_MCAST_LAPTOP_TIMEOUT_MS);
    mcast_laptop_map_init(&lx.map);
    for (int i = 0; i < STREAMS; i++) {
        lx.late_min_us[i] = INT32_MAX;
    }
    lx.lead_min_us = INT32_MAX;
    lx.stamp_seen = atomic_load(&s_stamp_r);
    const bool fixed = laptop_key_from_kconfig(s_laptop_key);
    if (!fixed) {
        esp_fill_random(s_laptop_key, sizeof s_laptop_key);
    }
    lx.q = heap_caps_calloc(STREAMS, sizeof *lx.q, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (lx.q == NULL) {
        lx.q = heap_caps_calloc(STREAMS, sizeof *lx.q, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    const esp_timer_create_args_t ta = {.callback = laptop_timer_cb, .name = "mcast_laptop"};
    if (lx.q == NULL || esp_timer_create(&ta, &lx.timer) != ESP_OK) {
        ESP_LOGE(TAG, "laptop input: no memory for the held frames (%u KB) - the hub encodes every stream",
                 (unsigned)(STREAMS * sizeof *lx.q / 1024));
        heap_caps_free(lx.q);
        lx.q = NULL;
        return;
    }
    for (int i = 0; i < STREAMS; i++) {
        mcast_laptop_queue_init(&lx.q[i]);
    }
    laptop_plan(true);
#ifndef AUDIO_HUB_BLOCK_POS
    const char *pos = "; audio_hub gives no USB positions yet (AUDIO_HUB_BLOCK_POS): laptop streams stay quiet "
                      "(unmapped)";
#else
    const char *pos = "";
#endif
    if (lx.sock >= 0) {
        ESP_LOGI(TAG, "laptop input: UDP %d, the hub encodes the first %u stream(s), timeout %d ms, hand-off %s, key %s%s",
                 CONFIG_HUB_MCAST_LAPTOP_PORT, (unsigned)lx.l.k, CONFIG_HUB_MCAST_LAPTOP_TIMEOUT_MS,
                 CONFIG_HUB_MCAST_LAPTOP_STANDBY ? "on" : "off", fixed ? "FIXED (bench build)" : "random", pos);
    } else {
        ESP_LOGI(TAG, "laptop input: off (the hub encodes every stream)");
    }
}

/* The stats line's laptop part. */
static void laptop_log(void)
{
    if (lx.sock < 0) {
        return;
    }
    char src[MCAST_LAPTOP_LOG_CAP];
    mcast_laptop_line(&lx.l, laptop_sent_mask(), src, sizeof src);
    char pk[STREAMS * 28] = "";
    size_t o = 0;
    for (int i = 0; i < STREAMS && o < sizeof pk; i++) {
        const mcast_laptop_stream_t *s = &lx.l.s[i];
        if (s->packets || s->dropped) {
            o += (size_t)snprintf(pk + o, sizeof pk - o, " s%d %" PRIu32 "/%" PRIu32 "/%" PRIu32, i + 1, s->packets,
                                  s->late, s->dropped);
        }
    }
    char lead[24] = "-";
    if (lx.lead_min_us != INT32_MAX) {
        snprintf(lead, sizeof lead, "%" PRId32 ".%" PRId32 " ms", lx.lead_min_us / 1000,
                 (lx.lead_min_us < 0 ? -lx.lead_min_us : lx.lead_min_us) % 1000 / 100);
    }
    m.st.laptop_lead_min_us = lx.lead_min_us != INT32_MAX ? lx.lead_min_us : 0;
    lx.lead_min_us = INT32_MAX;
    SLOGI("laptop: %s%s%s, %s | K %u, capacity %u%s | %s | frames sent/late/dropped%s | lead min %s | refused "
                  "%" PRIu32 " | handoffs %" PRIu32,
             lx.l.present ? "present" : "absent", lx.l.present && lx.l.name[0] ? " " : "",
             lx.l.present ? lx.l.name : "",
             m.st.laptop_placed ? "placed" : "not placed", (unsigned)lx.l.k, (unsigned)lx.l.capacity,
             lx.l.alarm ? " OVERLOAD!" : "", src, pk[0] ? pk : " -", lead, lx.refused, lx.l.handoffs);
}
#endif

/* ------------------------------------------------------------------------- */
/* Quality per plan (ADR-0025), sender task only                              */
/* ------------------------------------------------------------------------- */

#if CONFIG_HUB_MCAST_QUALITY_STEPS
#define QUALITY_STEPS true
#else
#define QUALITY_STEPS false /* the build's fixed CONFIG_HUB_MCAST_BITRATE, reason "build" */
#endif

static void quality_stats(void)
{
    const mcast_quality_t *q = &m.qual;
    m.st.enc_kbps = q->kbps;
    m.st.enc_complexity = (uint8_t)CONFIG_HUB_MCAST_COMPLEXITY;
    m.st.quality_reason = q->reason;
    m.st.quality_kbps = q->in.quality_kbps;
    m.st.step_kbps = q->q.hub_step_kbps;
    m.st.laptop_kbps = mcast_quality_laptop_kbps(q);
    m.st.airtime_permille = q->q.airtime_permille;
    m.st.airtime_limit_permille = q->limit_permille;
    m.st.airtime_single = q->in.double_send && !mcast_quality_double_send(q, true);
    m.st.airtime_over = q->q.over;
    m.st.overload_steps = q->overload_steps;
    m.st.air_rate_mbps = q->in.air_rate_mbps ? q->in.air_rate_mbps : q->rate_mbps;
    m.st.plan_card_streams = q->card;
}

/* Take the rate net_mcast_set_air_rate() left (docs/multicast.md "The access points' multicast rate"); true if it
 * changed (the caller replans). A build default np_air_rate_ok refuses counts as 6 Mbit/s. */
static bool air_rate_take(void)
{
    unsigned r = atomic_load(&s_air_rate);
    const char *src = "set by the kit";
    if (r == 0) {
        r = CONFIG_HUB_MCAST_AIR_RATE_MBPS;
        src = "the build's";
    }
    if (!np_air_rate_ok(r)) {
        ESP_LOGW(TAG, "airtime guard: multicast rate %u Mbit/s (%s) is not an OFDM rate: 6 Mbit/s", r, src);
        r = NP_AIR_RATE_DEFAULT_MBPS;
    }
    const bool changed = r != m.qual.rate_mbps;
    if (changed || !m.qual.have) {
        ESP_LOGI(TAG, "airtime guard: the access points' multicast rate %u Mbit/s (%s; docs/multicast.md \"The access "
                      "points' multicast rate\")", r, src);
    }
    mcast_quality_set_rate(&m.qual, r);
    return changed;
}

/* The plan's step (docs/multicast.md "The quality steps", "The airtime guard"): the streams sent now, by source. At the
 * start, with every profile (live_follow), when the encoder card takes or leaves streams, and with a new multicast rate;
 * a plan with the same inputs keeps its step. */
static void quality_replan(const char *why)
{
    uint8_t hub = 0, laptop = 0, card = 0;
    for (int i = 0; i < STREAMS; i++) {
        const stream_t *s = &m.s[i];
        if (!s->active || (s->paused && !s->shed)) { /* a stream the governor shed is still in the plan */
            continue;
        }
        if (enc_uses(i)) {
            card++; /* ADR-0035: the encoder card's streams, at the laptop's step and airtime in the guard */
            continue;
        }
#if CONFIG_HUB_MCAST_LAPTOP
        if (lx.q != NULL && mcast_laptop_uses(&lx.l, i)) {
            laptop++;
            continue;
        }
#endif
        hub += s->enc != NULL ? 1u : 0u;
    }
    if (mcast_quality_plan_card(&m.qual, hub, laptop, card, m.prof.mcast.double_send, m.prof.mcast_quality_kbps)) {
        gov_unshed(); /* ADR-0028: a new plan sends the shed streams again */
        mcast_gov_plan(&m.gov); /* its first seconds are no overload: a hold, the runs and the return wait anew */
        char line[MCAST_QUALITY_LOG_CAP];
        mcast_quality_line(&m.qual, line, sizeof line);
        if (m.qual.q.over) {
            SLOGW("quality (%s): %s: fewer phone streams, a higher multicast rate on the access points (and in "
                          "control.ini [venue] multicast_rate) or a smaller plan would fit (docs/multicast.md \"The "
                          "airtime guard\")", why, line);
        } else {
            SLOGI("quality (%s): %s", why, line);
        }
        plan_fit(); /* 2026-10-09: the plan's hub streams must fit with all of them sounding, before the film */
    }
    quality_stats();
    enc_quality(); /* the bitrate asked of the encoder card */
}

/* Stream s's encoder at the bitrate in force: Opus CBR takes a new bitrate at the next frame, without a click and
 * without anything the phones must know (the SDP has no bitrate). */
static void quality_encoder(stream_t *s)
{
    if (s->enc != NULL && s->kbps != m.qual.kbps &&
        esp_opus_enc_set_bitrate(s->enc, (int)m.qual.kbps * 1000) == ESP_AUDIO_ERR_OK) {
        s->kbps = m.qual.kbps;
    }
}

/* One 20 ms cycle of the hub's encoders: the overload guard lowers the step one step per overloaded second. */
static void quality_cycle(bool over)
{
    if (mcast_quality_cycle(&m.qual, over)) {
        SLOGW("overload: %u cycles over 20 ms in the last second: hub streams %u kbit/s from the next frame "
                      "(until the next plan)", MCAST_QUALITY_TRIP, (unsigned)m.qual.kbps);
        quality_stats();
    }
}

/* ------------------------------------------------------------------------- */
/* Encode only what sounds (ADR-0028; docs/multicast.md "Encode only what sounds") */
/* ------------------------------------------------------------------------- */

/* Stream i is encoded by the hub in the plan now: set up, sent (not paused or shed), with a feed, not the laptop's. */
static bool hub_stream(int i)
{
    const stream_t *s = &m.s[i];
    if (!s->active || s->paused || s->enc == NULL || enc_uses(i)) {
        return false;
    }
#if CONFIG_HUB_MCAST_LAPTOP
    if (lx.q != NULL && mcast_laptop_uses(&lx.l, i)) {
        return false;
    }
#endif
    return true;
}

/* The network takes packets now (link, address, socket). */
static bool ok_net(void)
{
    return atomic_load(&m.link_up) && atomic_load(&m.ip_ok) && m.sock >= 0;
}

/* ------------------------------------------------------------------------- */
/* Encoder-card streams (ADR-0035; docs/multicast.md "Encoder-card streams"), sender task only */
/* ------------------------------------------------------------------------- */

static void enc_timer_cb(void *arg)
{
    (void)arg;
    if (m.task) {
        xTaskNotifyGive(m.task); /* a held frame of the card is due */
    }
}

static void enc_ripe_cb(void *arg)
{
    (void)arg;
    atomic_store(&s_ripe_armed, false);
    if (m.task) {
        xTaskNotifyGive(m.task); /* the next frame of the ring has waited the budget */
    }
}

/* Streams the hub's own encoders have sound for (an encoder opened: the broadcasts' and phone feeds 1..4). */
static uint16_t enc_hub_feeds(void)
{
    uint16_t f = 0;
    for (int i = 0; i < STREAMS; i++) {
        f |= (uint16_t)((m.s[i].active && m.s[i].enc != NULL) << i);
    }
    return f;
}

/* Streams the card gets sound for: the four broadcasts and the phone feeds audio_hub renders (4, or 12 with
 * CONFIG_AUDIO_HUB_WIDE16) on the wide tap; streams 1..8 on the 8-wide one. */
static uint16_t enc_card_feeds(void)
{
    if (!s_enc.wide) {
        return (uint16_t)((1u << MCAST_LIVE_FEEDS) - 1u);
    }
    unsigned phone = audio_hub_phone_feeds();
    if (phone > STREAMS - MCAST_LIVE_PHONE0) {
        phone = STREAMS - MCAST_LIVE_PHONE0;
    }
    return (uint16_t)(((1u << MCAST_LIVE_PHONE0) - 1u) | (((1u << phone) - 1u) << MCAST_LIVE_PHONE0));
}

/* Streams in the plan: set up and enabled (sent, shed by the governor, or ended after the card went). */
static uint16_t enc_plan_mask(void)
{
    uint16_t sent = 0;
    for (int i = 0; i < STREAMS; i++) {
        const stream_t *s = &m.s[i];
        sent |= (uint16_t)((s->active && (!s->paused || s->shed || s->enc_ended)) << i);
    }
    return sent;
}

/* What the tap hands hub_enc: the streams the card encodes, the channel each reads, its bitrate and complexity. */
static void enc_feed_update(void)
{
    const uint16_t feeds = enc_card_feeds();
    for (int i = 0; i < STREAMS; i++) {
        uint8_t c = NET_MCAST_ENC_NO_CHANNEL;
        if (feeds & (1u << i)) {
            c = i < MCAST_LIVE_PHONE0 ? (m.s[i].active ? m.s[i].feed_ch : NET_MCAST_ENC_NO_CHANNEL) : (uint8_t)i;
        }
        s_enc.chan[i] = c;
    }
    uint16_t card = 0, on_air = 0, chan = 0;
    for (int i = 0; i < STREAMS; i++) {
        card |= (uint16_t)(enc_uses(i) << i);
        on_air |= (uint16_t)((m.s[i].active && !m.s[i].paused) << i);
        chan |= (uint16_t)((s_enc.chan[i] != NET_MCAST_ENC_NO_CHANNEL) << i);
    }
    const uint16_t active = mcast_enc_asked((uint16_t)(card | ex.e.handing), on_air, chan); /* + the hand-back's */
    /* ADR-0036 S2: of the streams announced stereo, those the card is asked for, within its stereo_max (lowest first;
     * hub_enc caps the same way); the tap gives each its pair where the block has it */
    ex.stereo = s_enc.stereo_tap ? mcast_stereo_card(stereo_plan(), active, ex.link.stereo_max) : 0u;
    atomic_store(&s_enc.stereo, ex.stereo);
    atomic_store(&s_enc.qual, (unsigned)ex.kbps << 8 | NET_MCAST_ENC_COMPLEXITY);
    atomic_store(&s_enc.active, active);
}

/* The bitrate asked of the card: the plan's step for its streams (the laptop's class), after the airtime guard
 * (ADR-0025); the default while the plan has none of its streams. */
static void enc_quality(void)
{
    if (!ex.on) {
        return;
    }
    const uint16_t k = mcast_quality_card_kbps(&m.qual);
    ex.kbps = k ? k : (uint16_t)NET_MCAST_ENC_KBPS;
    enc_feed_update();
}

/* Stream i ended: nobody can send it after the card went: off the air as a paused stream (SAP deletions when it was
 * announced). */
static void enc_end(int i)
{
    stream_t *s = &m.s[i];
    if (s->enc_ended || !s->active) {
        return;
    }
    const bool announced = !s->paused && m.sdps_built;
    s->enc_ended = true;
    s->paused = true;
    s->deletes_left = announced ? LIVE_DELETES : 0;
    s->have_prev = false;
    if (announced && ok_net() && m.prof.mcast.sap) {
        send_sap_one(i);
    }
}

/* Ended stream i is sent again (the card took it, or a plan gave it a source): resumed, version + 1, announced. Also a
 * stream the governor or the fallback shed that the card takes back (2026-10-26). */
static void enc_resume(int i)
{
    stream_t *s = &m.s[i];
    if (!s->enc_ended && !s->shed) {
        return;
    }
    s->enc_ended = false;
    s->shed = false;
    s->fb_wait = false;
    s->paused = false;
    s->deletes_left = 0;
    s->sdp_version++;
    if (m.sdps_built) {
        build_sdp(i);
    }
    if (m.sdps_built && ok_net() && m.prof.mcast.sap) {
        send_sap_one(i);
    }
}

/* "s2 s3 s4" for a mask ("-" for none). */
static void enc_mask_names(uint16_t mask, char *out, size_t cap)
{
    size_t o = 0;
    out[0] = '\0';
    for (int i = 0; i < STREAMS && o + 1 < cap; i++) {
        if (mask & (1u << i)) {
            const int n = snprintf(out + o, cap - o, "%ss%d", o ? " " : "", i + 1);
            if (n < 0) {
                break;
            }
            o += (size_t)n < cap - o ? (size_t)n : cap - o - 1;
        }
    }
    if (o == 0) {
        snprintf(out, cap, "-");
    }
}

/* K for the hub's fallback: the laptop input's (the profile's hub_encode_max, else the build's); without a laptop
 * input the profile's (0 = no cap). */
static uint8_t enc_fallback_k(void)
{
    unsigned k = m.prof.mcast_hub_encode_max;
#if CONFIG_HUB_MCAST_LAPTOP
    taskENTER_CRITICAL(&s_laptop_lock);
    k = s_laptop_cfg.k;
    taskEXIT_CRITICAL(&s_laptop_lock);
#endif
    return k <= STREAMS ? (uint8_t)k : 0u;
}

/* The hub's fallback load after a loss during a film (2026-10-26, bench-47; docs/multicast.md "The hub's fallback
 * load"): of the streams the rule gave back to the hub (taken), within K in stream order, one starts at the next frame
 * (none while the hub already sends a stream), the others wait (shed: back one at a time while the load allows,
 * lowest number first, or with the card); those beyond K end. Without the governor (no SHARE_SLEEP) every one within K
 * starts, as before. Returns the streams it started or shed (0: nothing taken back). */
static uint16_t enc_fallback(uint16_t taken, const np_encsrc_t *r, const char *why)
{
    taken &= r->hub;
    if (taken == 0) {
        return 0;
    }
    uint8_t first = 255u;
#if CONFIG_HUB_MCAST_SHARE_SLEEP
    uint16_t on_air = 0;
    for (int i = 0; i < STREAMS; i++) {
        on_air |= (uint16_t)((m.s[i].active && !m.s[i].paused) << i);
    }
    first = (r->hub & (uint16_t)~taken & on_air) != 0 ? 0u : 1u;
#endif
    const uint8_t k = enc_fallback_k();
    mcast_enc_fallback_t fb;
    mcast_enc_fallback(r->hub, taken, k, first, &fb);
    for (int i = 0; i < STREAMS; i++) {
        const uint16_t bit = (uint16_t)(1u << i);
        if (fb.end & bit) {
            enc_end(i);
        } else if (fb.wait & bit) {
            fallback_shed(i);
        }
    }
    mcast_enc_fallback_end(&ex.e, fb.end);
    mcast_enc_fallback_taken(&ex.e, (uint16_t)(fb.start | fb.wait)); /* the card's again when it is back (hand-back) */
    char a[64], b[64], c[64];
    enc_mask_names(fb.start, a, sizeof a);
    enc_mask_names(fb.wait, b, sizeof b);
    enc_mask_names(fb.end, c, sizeof c);
    SLOGW("fallback (%s): the hub sends %s now, %s wait%s (back one at a time while the load allows, or with the card), "
          "%s ended (beyond K %u); the lowest quality step from the next frame",
          why, a, b, fb.wait && __builtin_popcount(fb.wait) == 1 ? "s" : "", c, (unsigned)k);
    return (uint16_t)(fb.start | fb.wait | fb.end);
}

/* The hand-back (2026-10-26, bench-b2; docs/multicast.md "The hand-back"): the card back mid-film (BACK) is asked again
 * for the streams the hub took over in the fallback and still sends; the hub goes on sending each until the card's
 * first frame of it that is on time (enc_frame_in), so the hub encodes nothing again once they all came. */
static void enc_handback_begin(uint32_t now_ms)
{
    uint16_t hub_sent = 0;
    for (int i = 0; i < STREAMS; i++) {
        hub_sent |= (uint16_t)(hub_stream(i) << i);
    }
    const uint16_t ask = mcast_enc_handback_begin(&ex.e, hub_sent, enc_card_feeds(), now_ms);
    if (ask) {
        char a[64];
        enc_mask_names(ask, a, sizeof a);
        SLOGI("hand-back: %s asked of the encoder card again; the hub sends %s until the card's first frame on time "
              "(same SSRC, sequence and timestamps go on)", a, __builtin_popcount(ask) == 1 ? "it" : "them");
    }
}

/* Streams handed back in this pass (enc_frame_in): the hub encodes them no more; its step and the airtime anew. */
static void enc_handed(void)
{
    if (!ex.handed) {
        return;
    }
    char a[64];
    enc_mask_names(ex.handed, a, sizeof a);
    unsigned hub = 0;
    for (int i = 0; i < STREAMS; i++) {
        hub += hub_stream(i) ? 1u : 0u;
    }
    SLOGI("hand-back: %s sent by the encoder card again (a gap of %u frame%s at most), the hub encodes %u stream%s, "
          "%u still asked", a, (unsigned)ex.handed_gap, ex.handed_gap == 1 ? "" : "s", hub, hub == 1 ? "" : "s",
          (unsigned)__builtin_popcount(ex.e.handing));
    ex.handed = 0;
    ex.handed_gap = 0;
    streams_stats();
    quality_replan("hand-back to the encoder card");
    enc_feed_update();
}

/* Nothing plays now (no film title, no USB stream): a card adopted now takes every stream, as at a plan. */
static bool enc_idle(void)
{
    audio_hub_stats_t a;
    audio_hub_get_stats(&a);
    return m.st.title_len == 0 && a.state == HUB_IN_IDLE;
}

/* What plays, for the card's sound and its retries, at most every ENC_VIEW_MS (audio_hub_get_stats copies a lot). */
static void enc_view(uint32_t now_ms)
{
    if (ex.view && now_ms - ex.view_ms < ENC_VIEW_MS) {
        return;
    }
    audio_hub_stats_t a;
    audio_hub_get_stats(&a);
    ex.idle = m.st.title_len == 0 && a.state == HUB_IN_IDLE;
    ex.playing = a.state == HUB_IN_RUN;
    ex.view = true;
    ex.view_ms = now_ms;
}

/* A moment of the source rule (np_encsrc_rule): a plan (the start, a profile), the card lost or (back) adopted. */
static void enc_moment(uint8_t moment, const char *why)
{
    if (!ex.on) {
        return;
    }
    const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    mcast_enc_handback_moment(&ex.e, moment); /* a plan ends the fallback, a loss a hand-back under way */
    bool lon = false, lpresent = false;
    uint8_t k = 0;
    uint16_t quiet = 0;
#if CONFIG_HUB_MCAST_LAPTOP
    if (lx.q != NULL) {
        taskENTER_CRITICAL(&s_laptop_lock);
        lon = s_laptop_cfg.on;
        k = s_laptop_cfg.k;
        taskEXIT_CRITICAL(&s_laptop_lock);
        lpresent = lx.l.present;
        for (int i = 0; i < STREAMS; i++) {
            quiet |= (uint16_t)((lx.l.s[i].source == NP_LAPTOP_SRC_NONE) << i);
        }
    }
#endif
    const uint16_t sent = enc_plan_mask();
    np_encsrc_in_t in;
    mcast_enc_rule_in(&ex.e, sent, enc_hub_feeds(), enc_card_feeds(), k, lon, lpresent, quiet, moment, &in);
    uint16_t off_air = 0;
    for (int i = 0; i < STREAMS; i++) {
        off_air |= (uint16_t)((m.s[i].active && m.s[i].shed) << i);
    }
    mcast_enc_rule_off_air(&in, off_air); /* BACK: the card takes shed streams too (2026-10-26) */
    np_encsrc_t r;
    if (np_encsrc_rule(&in, &r) != 0) {
        return;
    }
    const uint16_t was_card = ex.e.card;
    mcast_enc_apply(&ex.e, &r, now_ms);
    bool streams = false;
    for (int i = 0; i < STREAMS; i++) {
        const uint16_t bit = (uint16_t)(1u << i);
        if ((r.ended & bit) && !m.s[i].enc_ended) {
            enc_end(i);
            streams = true;
        } else if (!(r.ended & bit) && m.s[i].enc_ended) {
            enc_resume(i);
            streams = true;
        } else if ((r.encoder & bit) && m.s[i].shed) {
            enc_resume(i); /* shed (the governor's or the fallback's): the card sends it again */
            streams = true;
        }
        if (moment == NP_ENCSRC_PLAN) {
            m.s[i].fb_wait = false; /* a plan ends the fallback: the plan's own rule (gov_unshed) */
        }
        if ((was_card & bit) && !(r.encoder & bit) && ex.q != NULL) {
            mcast_laptop_queue_init(&ex.q[i]); /* its held frames are the card's: gone with its role */
        }
        if (!(was_card & bit) && (r.encoder & bit) && ex.q != NULL) {
            mcast_laptop_queue_init(&ex.q[i]);
        }
    }
    const uint16_t fell_back = moment == NP_ENCSRC_LOST ? enc_fallback(was_card, &r, why) : 0u;
    streams |= fell_back != 0;
    if (moment == NP_ENCSRC_BACK) {
        enc_handback_begin(now_ms);
    }
    if (moment == NP_ENCSRC_PLAN) {
        ex.k_override = 0xFFu;
    } else if (moment == NP_ENCSRC_LOST && !lpresent) {
        ex.k_override = 0; /* no laptop: the hub takes every stream it has a feed for (enc_fallback caps it at K) */
    }
    if (streams && dx.subs != NULL) {
        direct_streams(); /* an ended stream's copies stop, a resumed one's may come */
        direct_stats();
    }
    streams_stats();
#if CONFIG_HUB_MCAST_LAPTOP
    if (moment != NP_ENCSRC_PLAN && lx.q != NULL) {
        laptop_plan(true); /* the laptop's part of what the card left or took (a plan: the caller's laptop plan) */
    }
#endif
    if (r.changed != 0 || moment != NP_ENCSRC_PLAN) {
        char line[MCAST_ENC_LOG_CAP];
        mcast_enc_line(&ex.e, sent, line, sizeof line);
        if (moment == NP_ENCSRC_LOST) {
            SLOGW("phone stream sources (%s): %s", why, line);
        } else {
            SLOGI("phone stream sources (%s): %s", why, line);
        }
    }
    if (moment != NP_ENCSRC_PLAN) {
        quality_replan(why); /* the hub's step for what it encodes now (a plan: the caller's replan) */
    }
    if (fell_back) {
        bool lowered = false;
        while (mcast_quality_lower(&m.qual)) { /* the fallback at the lowest step at once (the governor's lever 1) */
            lowered = true;
        }
        if (lowered) {
            quality_stats();
            SLOGW("fallback: hub streams %u kbit/s from the next frame (the lowest step)", (unsigned)m.qual.kbps);
        }
    }
    enc_feed_update();
}

/* A card frame from the inbox: placed on the tap's clock and held, or dropped (never sent late). */
static void enc_frame_in(const enc_in_t *f, uint32_t now_us, uint32_t now_ms)
{
    const int i = (int)f->stream - 1;
    const bool restart = (f->flags & NET_MCAST_ENC_FLAG_RESTART) != 0;
    /* a stream handed back (2026-10-26): still the hub's until this card frame proves on time; nothing counted before */
    const bool handing = f->stream >= 1 && f->stream <= STREAMS && (ex.e.handing & (1u << i)) != 0;
    /* ADR-0036 S2: a stereo frame only for a stream announced stereo (live_view: never without CONFIG_HUB_MCAST_STEREO) */
    const bool stereo_ok = f->stream >= 1 && f->stream <= STREAMS && m.s[i].v.stereo;
    if (!mcast_enc_frame_ok_ch(f->stream, f->data, f->len, f->pos, stereo_ok) || !(enc_uses(i) || handing) ||
        !m.s[i].active || m.s[i].paused) {
        if (!handing) {
            mcast_enc_frame(&ex.e, i, MCAST_ENC_FRAME_DROPPED, restart, now_ms);
        }
        return;
    }
    if (handing && ho.have_last[i] && (int32_t)((uint32_t)f->pos - ho.last_idx[i]) <= 0) {
        return; /* the hub sent this position itself: a later card frame takes over */
    }
    uint32_t t_end;
    atomic_thread_fence(memory_order_acquire);
    if (!mcast_enc_hist_get(&s_enc.hist, (uint32_t)(f->pos + FRAME), &t_end)) {
        if (!handing) {
            mcast_enc_frame(&ex.e, i, MCAST_ENC_FRAME_UNMAPPED, restart, now_ms);
        }
        return;
    }
    const uint32_t due = mcast_laptop_due(t_end, NET_MCAST_OPUS_LOOKAHEAD_US, s_enc.lookahead,
                                          CONFIG_HUB_MCAST_SEND_WAIT_US + s_enc.budget_us,
                                          CONFIG_HUB_USB_TARGET_MS * 1000u,
                                          m.off.fifo_us ? m.off.fifo_us : CONFIG_HUB_USB_TARGET_MS * 1000u);
    int32_t lead;
    const mcast_laptop_verdict_t v = mcast_laptop_verdict(due, now_us, &lead);
    if (lead < ex.lead_min_us) {
        ex.lead_min_us = lead;
    }
    if (handing) {
        if (v != MCAST_LAPTOP_QUEUE_IT) {
            return; /* late or early: the hub keeps it for now */
        }
        const uint32_t gap = ho.have_last[i] ? ((uint32_t)f->pos - ho.last_idx[i]) / FRAME - 1u : 0u;
        (void)mcast_enc_handback_frame(&ex.e, i, now_ms); /* the card's from this frame: the hub stops */
        mcast_laptop_queue_init(&ex.q[i]);
        ex.handed |= (uint16_t)(1u << i);
        if (gap > ex.handed_gap) {
            ex.handed_gap = gap < 255u ? (uint8_t)gap : 255u;
        }
    }
    if (v == MCAST_LAPTOP_SEND_NOW || v == MCAST_LAPTOP_DROP_LATE) {
        mcast_enc_frame(&ex.e, i, MCAST_ENC_FRAME_LATE, restart, now_ms);
        return;
    }
    const bool ok = v == MCAST_LAPTOP_QUEUE_IT &&
                    mcast_laptop_queue_push(&ex.q[i], (uint32_t)f->pos, due, f->data, f->len);
    mcast_enc_frame(&ex.e, i, ok ? MCAST_ENC_FRAME_QUEUED : MCAST_ENC_FRAME_DROPPED, restart, now_ms);
}

/* Every held card frame that is due, in order; then the timer for the next one. */
static void enc_send_due(void)
{
    if (!ex.on || ex.q == NULL) {
        return;
    }
    const uint32_t now = (uint32_t)esp_timer_get_time();
    bool have_next = false;
    uint32_t next = 0;
    for (int i = 0; i < STREAMS; i++) {
        mcast_laptop_queue_t *q = &ex.q[i];
        const mcast_laptop_frame_t *f;
        while ((f = mcast_laptop_queue_due(q, now)) != NULL) {
            if (enc_uses(i)) {
                held_send(i, f, now, &ex.late_min_us[i], true);
            }
            mcast_laptop_queue_pop(q);
        }
        uint32_t d;
        if (mcast_laptop_queue_next(q, &d) && (!have_next || (int32_t)(d - next) < 0)) {
            next = d;
            have_next = true;
        }
    }
    if (have_next && (!ex.armed || next != ex.armed_due)) {
        const int32_t wait = (int32_t)(next - now);
        esp_timer_stop(ex.timer); /* ESP_ERR_INVALID_STATE when it is not running: fine */
        esp_timer_start_once(ex.timer, wait > 20 ? (uint64_t)wait : 20u);
        ex.armed = true;
        ex.armed_due = next;
    } else if (!have_next) {
        ex.armed = false;
    }
}

/* The next frame of the ring may be read when it has waited the budget since its last block was tapped, so the hub's
 * own frames keep the send offset of the card's (one P, ADR-0015). true without the card or without a stamp. */
static bool enc_ripe(void)
{
    if (!ex.on || audio_ring_level(&m.ring) < (size_t)FRAME * FRAME_BYTES) {
        return true;
    }
    uint32_t t;
    atomic_thread_fence(memory_order_acquire);
    if (!mcast_enc_hist_get(&s_enc.hist, m.frames_out + FRAME, &t)) {
        return true;
    }
    const int32_t wait = (int32_t)(t + s_enc.budget_us - (uint32_t)esp_timer_get_time());
    if (wait <= 0) {
        return true;
    }
    if (!atomic_exchange(&s_ripe_armed, true)) {
        esp_timer_start_once(ex.ripe, wait > 20 ? (uint64_t)wait : 20u);
    }
    return false;
}

/* The card's streams' source and health in the stats (after streams_stats / laptop_stats wrote theirs). */
static void enc_sources_stats(void)
{
    if (!ex.on) {
        return;
    }
    for (int i = 0; i < STREAMS; i++) {
        const uint16_t bit = (uint16_t)(1u << i);
        uint8_t src;
        uint8_t health;
        if (ex.e.card & bit) {
            src = NP_LAPTOP_SRC_ENCODER;
            health = ex.e.s[i].health;
        } else if (ex.e.ended & bit) {
            src = NP_LAPTOP_SRC_OFF;
            health = NP_LAPTOP_HEALTH_OK;
        } else {
            continue;
        }
        m.st.source_all[i] = src;
        m.st.health_all[i] = health;
        if (i < NET_MCAST_STREAMS) {
            m.st.stream_source[i] = src;
            m.st.stream_health[i] = health;
        }
    }
}

static void enc_stats(void)
{
    m.st.encoder_registered = true;
    m.st.encoder_up = ex.e.up;
    m.st.encoder_adopted = ex.e.adopted;
    m.st.encoder_state = ex.link.state;
    m.st.encoder_boot_id = ex.e.boot_id;
    m.st.encoder_load_permille = ex.link.load_permille;
    m.st.encoder_channels = (uint8_t)__builtin_popcount(enc_card_feeds());
    m.st.encoder_complexity = NET_MCAST_ENC_COMPLEXITY;
    m.st.encoder_kbps = ex.kbps;
    m.st.encoder_all = ex.e.card;
    m.st.encoder_ended = ex.e.ended;
    m.st.encoder_budget_us = s_enc.budget_us;
    m.st.encoder_blocks = atomic_load(&s_enc.blocks);
    for (int i = 0; i < STREAMS; i++) { /* (the inbox's drops have no stream: the log line's "inbox dropped") */
        m.st.encoder_packets[i] = ex.e.s[i].packets;
        m.st.encoder_late[i] = ex.e.s[i].late;
        m.st.encoder_dropped[i] = ex.e.s[i].dropped;
    }
    m.st.encoder_adoptions = ex.e.adoptions;
    m.st.encoder_losses = ex.e.losses;
    m.st.encoder_last_change_ms = ex.e.last_change_ms;
    enc_sources_stats();
    stereo_stats();
}

/* The card's link reports, unregistration, frames and timeout; then the frames due. Every wake of the sender. */
static void enc_poll(void)
{
    if (!ex.on) {
        return;
    }
    uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    mcast_enc_look(&ex.e, now_ms); /* a long gap since the last pass is the hub's own stall, not the card's */
    if (atomic_exchange(&s_enc.unreg_new, false) && mcast_enc_unregister(&ex.e, now_ms) == MCAST_ENC_LINK_LOSE) {
        enc_moment(NP_ENCSRC_LOST, "encoder unregistered");
    }
    if (atomic_exchange(&s_enc.link_new, false)) {
        taskENTER_CRITICAL(&s_enc_lock);
        ex.link = s_enc.link;
        taskEXIT_CRITICAL(&s_enc_lock);
        const bool was_up = ex.e.up;
        const uint16_t was_boot = ex.e.boot_id;
        if (STEREO && ex.link.stereo_max != m.st.encoder_stereo_max) {
            const unsigned k = stereo_cost();
            SLOGI("encoder card: encodes up to %u stream%s in stereo, K %u.%u (%s)", (unsigned)ex.link.stereo_max,
                  ex.link.stereo_max == 1 ? "" : "s", k / 10u, k % 10u,
                  k == ex.link.stereo_cost_x10 ? "the card's" : "the build's: the card gave none");
            m.st.encoder_stereo_max = ex.link.stereo_max;
            enc_feed_update(); /* the streams it may encode in stereo (ADR-0036 S2) */
        }
        switch (mcast_enc_link(&ex.e, ex.link.up, ex.link.boot_id, ex.link.state, now_ms)) {
        case MCAST_ENC_LINK_ADOPT:
            SLOGI("encoder card: up (boot %04x, %u channels, load %u permille)", (unsigned)ex.link.boot_id,
                  (unsigned)ex.link.channels, (unsigned)ex.link.load_permille);
            if (enc_idle()) {
                enc_moment(NP_ENCSRC_PLAN, "encoder card adopted, nothing playing");
                quality_replan("encoder card adopted"); /* a plan here has no caller that replans: the card's streams
                                                           and bitrate in the guard (bench 2026-10-25 05:44) */
            } else {
                enc_moment(NP_ENCSRC_BACK, "encoder card adopted: idle roles"); /* replans itself */
            }
            break;
        case MCAST_ENC_LINK_LOSE:
            enc_moment(NP_ENCSRC_LOST, "encoder link down");
            break;
        default:
            if (was_up && ex.link.up && was_boot != 0 && ex.link.boot_id != was_boot) {
                SLOGW("encoder card: restarted (boot %04x -> %04x)", (unsigned)was_boot, (unsigned)ex.link.boot_id);
            }
            break;
        }
    }
    const uint32_t now_us = (uint32_t)esp_timer_get_time();
    now_ms = now_us / 1000u; /* (2026-10-26, bench-b2) after the moments above, which stamp the card's times with their
                                own, later clock: the tick never sees a reference after its now */
    unsigned r = atomic_load_explicit(&s_enc.in_r, memory_order_relaxed);
    const unsigned w = atomic_load_explicit(&s_enc.in_w, memory_order_acquire);
    for (; r != w; r++) {
        enc_frame_in(&s_enc.inbox[r % ENC_INBOX], now_us, now_ms);
    }
    atomic_store_explicit(&s_enc.in_r, r, memory_order_release);
    enc_handed(); /* streams handed back to the card in this pass: the hub's step anew */
    const uint16_t failed = mcast_enc_handback_expire(&ex.e, now_ms);
    if (failed) {
        char a[64];
        enc_mask_names(failed, a, sizeof a);
        SLOGW("hand-back: no frame of %s from the encoder card within %u ms: the hub keeps sending %s (asked again "
              "when the card comes back)", a, (unsigned)MCAST_ENC_HANDBACK_MS, __builtin_popcount(failed) == 1 ? "it" :
              "them");
        enc_feed_update();
    }
    const unsigned in_dropped = atomic_load(&s_enc.in_dropped);
    if (in_dropped != ex.in_dropped_seen) {
        ex.in_dropped_seen = in_dropped;
        mcast_enc_excuse(&ex.e, now_ms); /* the hub's inbox was full: frames the card sent, lost by the hub */
    }
    /* Only the streams that sound count for the timeout: the card sends nothing while nothing plays (hub_enc's link
     * judges it then); a card lost by the timeout while up is adopted again while nothing plays. */
    enc_view(now_ms);
    mcast_enc_sound(&ex.e, ex.playing ? (uint16_t)atomic_load(&s_enc.active) : 0u, now_ms);
    if (mcast_enc_tick(&ex.e, now_ms)) {
        enc_moment(NP_ENCSRC_LOST, "no frames from the encoder card");
    }
    if (mcast_enc_retry(&ex.e, ex.idle, now_ms) == MCAST_ENC_LINK_ADOPT) {
        SLOGI("encoder card: adopted again (still up, boot %04x, retry %" PRIu32 ")", (unsigned)ex.e.boot_id,
              ex.e.retries);
        enc_moment(NP_ENCSRC_PLAN, "encoder card adopted again, nothing playing");
        quality_replan("encoder card adopted again");
    }
    enc_send_due();
    enc_stats();
}

/* The card's part at the sender's start: its state, then the start's plan (before the laptop's, which leaves the
 * card's streams alone). */
static void enc_start(void)
{
    if (!atomic_load(&s_enc.registered)) {
        return; /* zero cost: no card, every stats field 0 */
    }
    mcast_enc_init(&ex.e, NET_MCAST_ENC_TIMEOUT_MS);
    ex.e.registered = true;
    ex.lead_min_us = INT32_MAX;
    for (int i = 0; i < STREAMS; i++) {
        ex.late_min_us[i] = INT32_MAX;
    }
    ex.kbps = NET_MCAST_ENC_KBPS;
    ex.on = true;
    enc_moment(NP_ENCSRC_PLAN, "start");
    atomic_store(&s_enc.feed, true);
    enc_stats();
    ESP_LOGI(TAG, "encoder card: %s registered, budget %" PRIu32 " ms, send offset %" PRIu32 ".%" PRIu32 " ms, %d "
                  "streams with sound (%s tap); waits for its link",
             s_enc.name, s_enc.budget_us / 1000u, send_offset_us() / 1000u, (send_offset_us() % 1000u) / 100u,
             __builtin_popcount(enc_card_feeds()),
             s_enc.stereo_tap ? "stereo stream" : s_enc.wide ? "wide" : "8-wide stream");
}

/* The stats line's encoder part. */
static void enc_log(void)
{
    if (!ex.on) {
        return;
    }
    char src[MCAST_ENC_LOG_CAP];
    mcast_enc_line(&ex.e, enc_plan_mask(), src, sizeof src);
    char pk[STREAMS * 28] = "";
    size_t o = 0;
    for (int i = 0; i < STREAMS && o < sizeof pk; i++) {
        const mcast_enc_stream_t *s = &ex.e.s[i];
        if (s->packets || s->late || s->dropped) {
            o += (size_t)snprintf(pk + o, sizeof pk - o, " s%d %" PRIu32 "/%" PRIu32 "/%" PRIu32, i + 1, s->packets,
                                  s->late, s->dropped);
        }
    }
    char lead[24] = "-";
    if (ex.lead_min_us != INT32_MAX) {
        snprintf(lead, sizeof lead, "%" PRId32 ".%" PRId32 " ms", ex.lead_min_us / 1000,
                 (ex.lead_min_us < 0 ? -ex.lead_min_us : ex.lead_min_us) % 1000 / 100);
    }
    m.st.encoder_lead_min_us = ex.lead_min_us != INT32_MAX ? ex.lead_min_us : 0;
    ex.lead_min_us = INT32_MAX;
    SLOGI("encoder: %s%s, %s, load %u permille | %d streams %u kbit/s c%u | %s | frames sent/late/dropped%s | lead min "
          "%s | inbox dropped %u | adoptions %" PRIu32 " losses %" PRIu32 " restarts %" PRIu32 " retries %" PRIu32
          " | asked %04x sounding %04x | hand-backs %" PRIu32 " failed %" PRIu32 " handing %04x",
          ex.e.adopted ? "adopted" : ex.e.up ? "up, not adopted" : "absent", ex.e.stalled ? " (no frames)" : "",
          ex.link.state == 2 ? "OVERLOAD" : ex.link.state == 1 ? "running" : "boot", (unsigned)ex.link.load_permille,
          __builtin_popcount(ex.e.card), (unsigned)ex.kbps, (unsigned)NET_MCAST_ENC_COMPLEXITY, src[0] ? src : "-",
          pk[0] ? pk : " -", lead, atomic_load(&s_enc.in_dropped), ex.e.adoptions, ex.e.losses, ex.e.restarts_seen,
          ex.e.retries, (unsigned)atomic_load(&s_enc.active), (unsigned)ex.e.sound, ex.e.handbacks,
          ex.e.handback_fails, (unsigned)ex.e.handing);
}

/* Every stream's sound for the status (net_mcast_stats_t.sound_all ...), after each frame. */
static void sound_stats(void)
{
    uint8_t with = 0, shared = 0, asleep = 0, not_sent = 0;
    for (int i = 0; i < STREAMS; i++) {
        const stream_t *s = &m.s[i];
        uint8_t v = NET_MCAST_SOUND_OFF, lead = 0;
        if (s->active && s->shed) {
            v = NET_MCAST_SOUND_NOT_SENT;
            not_sent++;
        } else if (s->active && !s->paused) {
            v = hub_stream(i) ? mcast_sound_state(&m.snd, i) : NET_MCAST_SOUND_ACTIVE; /* the laptop's: its encoder */
            if (v == NET_MCAST_SOUND_SHARED) {
                lead = (uint8_t)(m.snd.s[i].leader + 1);
                shared++;
            } else if (v == NET_MCAST_SOUND_ASLEEP) {
                asleep++;
            } else {
                with++;
            }
        }
        m.st.sound_all[i] = v;
        m.st.share_leader_all[i] = lead;
    }
    m.st.streams_with_sound = with;
    m.st.streams_shared = shared;
    m.st.streams_asleep = asleep;
    m.st.streams_not_sent = not_sent;
    m.st.sleeps = m.snd.sleeps;
    m.st.wakes = m.snd.wakes;
    m.st.joins = m.snd.joins;
    m.st.leaves = m.snd.leaves;
}

#if CONFIG_HUB_MCAST_SHARE_SLEEP
/* The pre-encoded silence frames: digital zero through the hub's own encoder settings, one per bitrate it can use; what
 * a stream's own encoder sends for silence anyway (measured: share-sleep-2026-10-08.md). The sender task, at its
 * start (about 40 encodes). */
static void silence_make(void)
{
    static const uint16_t kbps[SILENCE_STEPS] = {NP_QUALITY_KBPS_LOW, NP_QUALITY_KBPS_MID, NP_QUALITY_KBPS_HIGH,
                                                 (uint16_t)(CONFIG_HUB_MCAST_BITRATE / 1000)};
    static uint8_t last[OPUS_MAX];
    memset(s_mono, 0, sizeof s_mono);
    for (int k = 0; k < SILENCE_STEPS; k++) {
        bool dup = false;
        for (int j = 0; j < k; j++) {
            dup |= kbps[j] == kbps[k];
        }
        void *h = NULL;
        if (dup || opus_open(&h, kbps[k]) != ESP_OK) {
            if (!dup) {
                ESP_LOGE(TAG, "silence frame %u kbit/s: Opus encoder open failed - such streams never sleep",
                         (unsigned)kbps[k]);
            }
            continue;
        }
        uint32_t len = 0;
        bool same = false;
        for (int f = 0; f < 12; f++) { /* constant from the first frame (measured); 12 to be sure */
            esp_audio_enc_in_frame_t in = {.buffer = (uint8_t *)s_mono, .len = sizeof s_mono};
            esp_audio_enc_out_frame_t out = {.buffer = m.silence[k].data, .len = OPUS_MAX};
            if (esp_opus_enc_process(h, &in, &out) != ESP_AUDIO_ERR_OK || out.encoded_bytes == 0) {
                len = 0;
                break;
            }
            same = out.encoded_bytes == len && memcmp(last, m.silence[k].data, len) == 0;
            len = out.encoded_bytes;
            memcpy(last, m.silence[k].data, len);
        }
        esp_opus_enc_close(h);
        if (len == 0) {
            ESP_LOGE(TAG, "silence frame %u kbit/s: encode failed - such streams never sleep", (unsigned)kbps[k]);
            continue;
        }
        m.silence[k].kbps = kbps[k];
        m.silence[k].len = (uint16_t)len;
        ESP_LOGI(TAG, "silence frame %u kbit/s: %u bytes, TOC 0x%02x%s", (unsigned)kbps[k], (unsigned)len,
                 m.silence[k].data[0], same ? "" : " (the last two differ: check share-sleep-2026-10-08.md)");
    }
}

/* The silence frame for kbps, or NULL (then the stream encodes: it never sleeps at that bitrate). */
static const uint8_t *silence_for(uint16_t kbps, uint16_t *len)
{
    for (int k = 0; k < SILENCE_STEPS; k++) {
        if (m.silence[k].kbps == kbps && m.silence[k].len > 0) {
            *len = m.silence[k].len;
            return m.silence[k].data;
        }
    }
    return NULL;
}

static bool net_up(void)
{
    return m.sdps_built && atomic_load(&m.link_up) && atomic_load(&m.ip_ok) && m.sock >= 0;
}

static uint32_t gov_now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* The governor's last shed or return for the status (docs/multicast.md "Transients and recovery"). */
static void gov_event(int i, net_mcast_gov_event_t ev, uint8_t load, uint8_t secs)
{
    m.st.governor_last_stream = (uint8_t)(i + 1);
    m.st.governor_last_event = (uint8_t)ev;
    m.st.governor_last_load_pct = load;
    m.st.governor_last_secs = secs;
    m.st.governor_last_ms = gov_now_ms();
}

/* The governor's third lever: stream i is not sent until the load falls or the next plan, off the air as a paused
 * stream. */
static void gov_shed(int i)
{
    stream_t *s = &m.s[i];
    s->paused = true;
    s->shed = true;
    s->shed_load = m.gov.load_pct;
    s->shed_secs = (uint8_t)(m.gov.over_run > 255u ? 255u : m.gov.over_run);
    s->shed_listeners = m.st.direct_all[i];
    s->shed_ms = gov_now_ms();
    s->deletes_left = LIVE_DELETES; /* phones drop it from their list */
    s->have_prev = false;
    mcast_sound_reset(&m.snd, i);
    if (net_up() && m.prof.mcast.sap) {
        send_sap_one(i);
    }
    if (dx.subs != NULL) {
        direct_streams(); /* its copies end with STOPPED unknown_stream */
        direct_stats();
    }
    mcast_gov_shed_done(&m.gov);
    m.st.governor_sheds = m.gov.sheds;
    m.st.governor_back_after_s = m.gov.back_s;
    gov_event(i, NET_MCAST_GOV_EVENT_SHED, s->shed_load, s->shed_secs);
    streams_stats();
    const bool by_cost = mcast_cost_known(&m.cost) && m.cost.stream_us[i] > 0;
    SLOGW("governor: stream %d \"%s\" not sent: load %u %% > %u %% for %u s in a row, %u kbit/s, no laptop stand-by, "
                  "%u listener%s with a copy (back by itself after %u s %s %u %%, or with the next plan)",
             i + 1, s->v.name, (unsigned)m.gov.load_pct, (unsigned)m.gov.margin_pct, (unsigned)s->shed_secs,
             (unsigned)m.qual.kbps, (unsigned)s->shed_listeners, s->shed_listeners == 1 ? "" : "s",
             (unsigned)m.gov.back_s, by_cost ? "with the load predicted with it under" : "under",
             (unsigned)(m.gov.margin_pct - (by_cost ? MCAST_GOV_BACK_GAP : MCAST_GOV_BACK_BELOW)));
}

/* The hub's fallback (2026-10-26, enc_fallback): stream i, taken back from the card, waits: not sent, off the air as a
 * shed stream (its announcement ends), back by the governor's return one at a time, lowest number first, once the
 * load predicted with it on core 1 alone stays 5 points under the margin; or with the card when it comes back. */
static void fallback_shed(int i)
{
    stream_t *s = &m.s[i];
    const bool announced = !s->paused && m.sdps_built;
    s->paused = true;
    s->shed = true;
    s->fb_wait = true;
    s->shed_load = m.gov.load_pct;
    s->shed_secs = 0;
    s->shed_listeners = m.st.direct_all[i];
    s->shed_ms = gov_now_ms();
    s->deletes_left = announced ? LIVE_DELETES : 0; /* phones drop it from their list */
    s->have_prev = false;
    mcast_sound_reset(&m.snd, i);
    if (announced && net_up() && m.prof.mcast.sap) {
        send_sap_one(i);
    }
}

/* Shed stream i is sent again: resumed (version + 1, announced at once), as with a new plan. */
static void gov_resume(int i)
{
    stream_t *s = &m.s[i];
    s->shed = false;
    s->fb_wait = false;
    s->paused = false;
    s->deletes_left = 0;
    s->sdp_version++;
    if (m.sdps_built) {
        build_sdp(i);
    }
    if (net_up() && m.prof.mcast.sap) {
        send_sap_one(i);
    }
}

/* A new plan: the streams the governor shed are sent again (resumed: version + 1, announced at once). */
static void gov_unshed(void)
{
    bool any = false;
    for (int i = 0; i < STREAMS; i++) {
        stream_t *s = &m.s[i];
        if (!s->active || !s->shed || s->fb_wait) { /* the fallback's: one at a time (a real plan cleared fb_wait) */
            continue;
        }
        gov_resume(i);
        gov_event(i, NET_MCAST_GOV_EVENT_PLAN, m.gov.load_pct, 0);
        any = true;
        SLOGI("governor: stream %d \"%s\" sent again (a new plan; o= version %" PRIu32 ")", i + 1, s->v.name,
                 s->sdp_version);
    }
    if (any) {
        if (dx.subs != NULL) {
            direct_streams();
            direct_stats();
        }
        streams_stats();
    }
}

/* The shed stream that would come back next: the most listeners when shed, then the lowest number; -1 = none. */
static int gov_back_pick(void)
{
    if (m.st.streams_not_sent == 0) {
        return -1;
    }
    for (int i = 0; i < STREAMS; i++) {
        if (m.s[i].active && m.s[i].shed && m.s[i].fb_wait) {
            return i; /* the fallback's waiting streams first, lowest number first (the broadcasts' copies) */
        }
    }
    mcast_gov_back_t b[STREAMS];
    for (int i = 0; i < STREAMS; i++) {
        b[i] = (mcast_gov_back_t){.shed = m.s[i].active && m.s[i].shed, .listeners = m.s[i].shed_listeners};
    }
    return mcast_gov_pick_return(b, STREAMS);
}

/* docs/multicast.md "Sixteen channels: ...": the load predicted with the next shed stream back (the measured load plus
 * what its own encode adds to the split cycle plus its sends), for the governor's return; nothing while its cost or
 * the encoders' cost is not known (then the calm rule: 15 points under the margin). */
static void gov_back_predict(void)
{
    const int i = gov_back_pick();
    if (i < 0) {
        return;
    }
    const uint32_t load_us = (uint32_t)m.gov.load_pct * (MCAST_GOV_BUDGET_US / 100u);
    const int pct = m.s[i].fb_wait ? mcast_cost_alone_add_pct(&m.cost, load_us, i, m.qual.kbps) /* no core-0 hope */
                                   : mcast_cost_back_pct(&m.cost, load_us, i, CONFIG_HUB_MCAST_ENC_CORE1_MAX, enc0_max(),
                                                         m.qual.kbps);
    if (pct >= 0) {
        mcast_gov_back_predict(&m.gov, (unsigned)pct);
    }
}

/* The load stayed low (docs/multicast.md "Transients and recovery", rule 4), or (2026-10-09) the load predicted with it
 * stayed 5 points under the margin: one shed stream is sent again, the one that had the most listeners. */
static void gov_return(void)
{
    if (m.st.streams_not_sent == 0 || !mcast_gov_may_return(&m.gov)) {
        return;
    }
    const int i = gov_back_pick();
    if (i < 0) {
        return;
    }
    stream_t *s = &m.s[i];
    const bool predicted = m.gov.predicted;
    const unsigned calm = predicted ? m.gov.fit : m.gov.calm;
    const bool fb = s->fb_wait;
    gov_resume(i);
    mcast_gov_returned(&m.gov);
    m.st.governor_returns = m.gov.returns;
    m.st.governor_hold_s = m.gov.hold;
    gov_event(i, NET_MCAST_GOV_EVENT_BACK, m.gov.load_pct, (uint8_t)(calm > 255u ? 255u : calm));
    if (dx.subs != NULL) {
        direct_streams();
        direct_stats();
    }
    streams_stats();
    if (predicted) {
        SLOGI("governor: stream %d \"%s\" sent again: load %u %%, with it about %u %%, under %u %% for %u s (its "
              "encode %" PRIu32 " us at 128k; shed %" PRIu32 " s ago at %u %%, %u listener%s then; o= version %" PRIu32
              ")",
              i + 1, s->v.name, (unsigned)m.gov.load_pct, (unsigned)m.gov.back_pct,
              (unsigned)(m.gov.margin_pct - MCAST_GOV_BACK_GAP), calm, m.cost.stream_us[i],
              (gov_now_ms() - s->shed_ms) / 1000u, (unsigned)s->shed_load, (unsigned)s->shed_listeners,
              s->shed_listeners == 1 ? "" : "s", s->sdp_version);
    } else {
        SLOGI("governor: stream %d \"%s\" sent again: load %u %% under %u %% for %u s (shed %" PRIu32 " s ago at %u %%, "
                      "%u listener%s then; o= version %" PRIu32 ")",
                 i + 1, s->v.name, (unsigned)m.gov.load_pct, (unsigned)(m.gov.margin_pct - MCAST_GOV_BACK_BELOW), calm,
                 (gov_now_ms() - s->shed_ms) / 1000u, (unsigned)s->shed_load, (unsigned)s->shed_listeners,
                 s->shed_listeners == 1 ? "" : "s", s->sdp_version);
    }
    if (fb) {
        unsigned left = 0;
        for (int j = 0; j < STREAMS; j++) {
            left += m.s[j].active && m.s[j].shed && m.s[j].fb_wait ? 1u : 0u;
        }
        SLOGI("fallback: stream %d sent by the hub again, %u still waiting", i + 1, left);
    }
}

/* The stream the third lever sheds: of the hub's streams with their own encode now and no followers, the fewest
 * listeners, never a broadcast with one, never the only stream with sound, nothing under the margin
 * (src/mcast_governor.c). */
static int gov_pick(void)
{
    mcast_gov_stream_t c[STREAMS];
    for (int i = 0; i < STREAMS; i++) {
        bool lead = false;
        for (int j = i + 1; j < STREAMS; j++) {
            lead |= m.snd.s[j].leader == i;
        }
        c[i] = (mcast_gov_stream_t){.candidate = hub_stream(i) && !lead &&
                                                 mcast_sound_state(&m.snd, i) == MCAST_SOUND_STATE_ACTIVE,
                                    .broadcast = i < MCAST_LIVE_PHONE0,
                                    .listeners = m.st.direct_all[i],
                                    .sound = m.st.sound_all[i] == NET_MCAST_SOUND_ACTIVE};
    }
    return mcast_gov_pick(c, STREAMS, m.gov.over_);
}

/* A short second (docs/multicast.md "The load governor", "Transients and recovery"): after 2 in a row outside a hold
 * one lever, the first one available; the shed lever after 3 seconds above the margin in a row. */
static void gov_short(void)
{
    mcast_gov_lever_t lever = MCAST_GOV_WAIT;
    if (mcast_gov_may_act(&m.gov)) {
        lever = MCAST_GOV_FRAMES; /* until a lever below is pulled */
        if (mcast_quality_lower(&m.qual)) {
            lever = MCAST_GOV_STEP;
            SLOGW("governor: load %u %% > %u %%: hub streams %u kbit/s from the next frame (until the next plan)",
                     (unsigned)m.gov.load_pct, (unsigned)m.gov.margin_pct, (unsigned)m.qual.kbps);
            quality_stats();
        }
#if CONFIG_HUB_MCAST_LAPTOP
        if (lever == MCAST_GOV_FRAMES && lx.q != NULL) {
            const int handed = mcast_laptop_handoff(&lx.l, gov_now_ms());
            if (handed >= 0) {
                lever = MCAST_GOV_LAPTOP;
                mcast_sound_reset(&m.snd, handed);
                SLOGW("governor: load %u %% > %u %%: stream %d handed to the laptop (until the next profile or "
                              "until the laptop's frames stop)",
                         (unsigned)m.gov.load_pct, (unsigned)m.gov.margin_pct, handed + 1);
                laptop_sources_changed("hub overloaded");
            } else {
                lx.l.alarm = true; /* status hub_overload: nothing to hand over */
            }
        }
#endif
        if (lever == MCAST_GOV_FRAMES) {
            const int pick = gov_pick();
            lever = mcast_gov_decide(&m.gov, false, false, pick >= 0);
            if (lever == MCAST_GOV_SHED) {
                gov_shed(pick);
            }
        }
    }
    if (lever == MCAST_GOV_WAIT) {
        if (m.gov.held) {
            SLOGI("governor: load %u %% > %u %%: waiting - hold after a wake, a return or a new plan (%u s left)",
                     (unsigned)m.gov.load_pct, (unsigned)m.gov.margin_pct, (unsigned)m.gov.hold);
        } else if (!mcast_gov_may_act(&m.gov)) {
            SLOGI("governor: load %u %% (margin %u %%): waiting - short %u s in a row, a lever after %u",
                     (unsigned)m.gov.load_pct, (unsigned)m.gov.margin_pct, (unsigned)m.gov.run,
                     (unsigned)MCAST_GOV_ACT_RUN);
        } else {
            SLOGI("governor: load %u %% > %u %%: waiting - above the margin %u s in a row, a stream is shed after %u",
                     (unsigned)m.gov.load_pct, (unsigned)m.gov.margin_pct, (unsigned)m.gov.over_run,
                     (unsigned)MCAST_GOV_SHED_RUN);
        }
    }
    if (lever == MCAST_GOV_FRAMES && !mcast_quality_shed(&m.qual)) {
        SLOGW("governor: load %u %% > %u %%: nothing left to shed - frames the sender is behind on are skipped "
                      "(every hub stream)",
                 (unsigned)m.gov.load_pct, (unsigned)m.gov.margin_pct);
    }
    mcast_quality_set_shed(&m.qual, lever == MCAST_GOV_FRAMES);
    m.st.overload_steps = m.qual.overload_steps;
    m.st.governor_waiting = lever == MCAST_GOV_WAIT;
}

/* The plan-time fit (docs/multicast.md "Sixteen channels: ..."): a new plan's hub streams, every one of them sounding,
 * must fit the governor's margin by the encoders' measured cost; if not, the bitrate one step down at a time, then one
 * stream at a time to the laptop's stand-by encoder, all before the film starts. Shedding a stream stays the
 * governor's last lever during the film. Nothing while the costs are not measured (the first plan after the start). */
static void plan_fit(void)
{
    if (!m.snd.on) {
        return;
    }
    if (!mcast_cost_known(&m.cost)) {
        if (!m.plan_cost_told) {
            SLOGI("plan fit: the encoders' cost is not measured yet (no sound since the start): the governor decides "
                  "during the film");
            m.plan_cost_told = true;
        }
        return;
    }
    char cost[MCAST_COST_LINE_CAP];
    mcast_cost_line(&m.cost, cost, sizeof cost);
    for (int guard = 0; guard < 2 * STREAMS; guard++) {
        uint8_t n = 0;
        for (int i = 0; i < STREAMS; i++) {
            n += hub_stream(i) ? 1u : 0u;
        }
        const uint32_t us = mcast_cost_plan_us(&m.cost, n, CONFIG_HUB_MCAST_ENC_CORE1_MAX, enc0_max(), m.qual.kbps);
        const unsigned pct = (unsigned)((us * 100u + MCAST_GOV_BUDGET_US - 1u) / MCAST_GOV_BUDGET_US);
        if (pct <= m.gov.margin_pct) {
            SLOGI("plan fit: %u hub streams at %u kbit/s, all sounding: about %u %% of 20 ms (margin %u %%; %s)",
                  (unsigned)n, (unsigned)m.qual.kbps, pct, (unsigned)m.gov.margin_pct, cost);
            return;
        }
        const uint16_t was = m.qual.kbps;
        if (mcast_quality_lower(&m.qual)) {
            SLOGW("plan fit: %u hub streams at %u kbit/s would need about %u %% of 20 ms (margin %u %%): %u kbit/s "
                  "from the start (until the next plan; %s)",
                  (unsigned)n, (unsigned)was, pct, (unsigned)m.gov.margin_pct, (unsigned)m.qual.kbps, cost);
            quality_stats();
            continue;
        }
#if CONFIG_HUB_MCAST_LAPTOP
        if (lx.q != NULL) {
            const int handed = mcast_laptop_handoff(&lx.l, gov_now_ms());
            if (handed >= 0) {
                mcast_sound_reset(&m.snd, handed);
                SLOGW("plan fit: %u hub streams at %u kbit/s would need about %u %% of 20 ms (margin %u %%): stream %d "
                      "handed to the laptop from the start",
                      (unsigned)n, (unsigned)m.qual.kbps, pct, (unsigned)m.gov.margin_pct, handed + 1);
                laptop_sources_changed("plan fit");
                continue;
            }
        }
#endif
        SLOGW("plan fit: %u hub streams at %u kbit/s would need about %u %% of 20 ms (margin %u %%) if all sound, and "
              "nothing is left to lower or hand over: all are sent; the governor sheds one only if the load stays "
              "above the margin during the film (%s)",
              (unsigned)n, (unsigned)m.qual.kbps, pct, (unsigned)m.gov.margin_pct, cost);
        return;
    }
}
#else
static void gov_unshed(void)
{
}

static void plan_fit(void)
{
}

static void fallback_shed(int i)
{
    (void)i; /* never called: without the governor every stream within K starts (enc_fallback) */
}
#endif

/* One 20 ms cycle's whole work: the load per second for the status; with SHARE_SLEEP the governor's levers. */
static void gov_cycle(uint32_t work_us)
{
#if CONFIG_HUB_MCAST_SHARE_SLEEP
    if (m.snd.wakes != m.gov_wakes || m.snd.leaves != m.gov_leaves) {
        m.gov_wakes = m.snd.wakes; /* a stream woke or left its leader: its first encodes are no overload */
        m.gov_leaves = m.snd.leaves;
        mcast_gov_hold(&m.gov, MCAST_GOV_HOLD_WAKE_S);
    }
#endif
    if (!mcast_gov_cycle(&m.gov, work_us)) {
        return;
    }
    m.st.load_cycle_pct = m.gov.load_pct;
    m.st.governor_short = m.gov.short_;
#if CONFIG_HUB_MCAST_SHARE_SLEEP
    gov_back_predict(); /* a shed stream's return by its cost (2026-10-09) */
    if (m.gov.short_) {
        gov_short();
    } else {
        mcast_quality_set_shed(&m.qual, false);
        m.st.governor_waiting = false;
#if CONFIG_HUB_MCAST_LAPTOP
        lx.l.alarm = false;
#endif
        gov_return(); /* the load stayed low: one shed stream back */
    }
    m.st.governor_hold_s = m.gov.hold;
    m.st.governor_back_after_s = m.gov.back_s;
#endif
}

/* ------------------------------------------------------------------------- */
/* The helper encoder on core 0 (ADR-0025: the hub's encodes over both cores) */
/* ------------------------------------------------------------------------- */

#if CONFIG_HUB_MCAST_ENC_CORE0
/* The hub-encoded streams after the first CONFIG_HUB_MCAST_ENC_CORE1_MAX (in stream order) are encoded by this task on
 * core 0 at CONFIG_HUB_MCAST_ENC_CORE0_PRIO, below the audio task, USB and I2S (docs/multicast.md "Film audio plan"),
 * while the sender task encodes its own; the sender sends them all. Created the first time a frame gives it an encode
 * (with ENC_SPLIT since 2026-10-10 only when core 1 alone does not fit), with its own stack
 * (CONFIG_HUB_MCAST_ENC_CORE0_STACK, internal RAM: docs/multicast.md "The core-0 helper's stack"). */
static struct {
    TaskHandle_t task;
    bool tried;                         /* creation tried (once) */
    SemaphoreHandle_t done;
    atomic_bool busy;                   /* a job is running: its streams' encoders and packets are the helper's */
    atomic_uint gen, done_gen;          /* job numbers: a late job's "done" is never taken for a later one */
    uint16_t job;                       /* the job's streams (the sender sets it before the kick) */
    uint16_t ok;                        /* ... encoded (the helper sets it) */
    int16_t (*mono)[FRAME];             /* MCAST_LIVE_FEEDS input frames, by stream index, in PSRAM */
    int hdr[STREAMS];                   /* RTP header length in the stream's packet (streams 1..8 only) */
    uint32_t bytes[STREAMS];            /* Opus bytes written after it */
    uint32_t us;                        /* the job's encode time */
    uint32_t enc_us[MCAST_LIVE_FEEDS];  /* ... each encode's (the cost model, mcast_cost.h) */
    /* sender task: the stats line */
    uint64_t us_sum;
    uint32_t jobs, us_max_win, late, streams_win;
} c0;

static void enc0_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        const unsigned gen = atomic_load(&c0.gen);
        const uint16_t job = c0.job;
        const int64_t t0 = esp_timer_get_time();
        uint16_t ok = 0;
        for (int i = 0; i < MCAST_LIVE_FEEDS; i++) {
            if (!(job & (1u << i))) {
                continue;
            }
            stream_t *s = &m.s[i];
            uint8_t *pkt = s->pkt[s->cur];
            esp_audio_enc_in_frame_t in = {.buffer = (uint8_t *)c0.mono[i], .len = FRAME * sizeof(int16_t)};
            esp_audio_enc_out_frame_t out = {.buffer = pkt + c0.hdr[i], .len = (uint32_t)(PKT_CAP - c0.hdr[i])};
            const int64_t te = esp_timer_get_time();
            const bool done = esp_opus_enc_process(s->enc, &in, &out) == ESP_AUDIO_ERR_OK && out.encoded_bytes > 0;
            c0.enc_us[i] = (uint32_t)(esp_timer_get_time() - te);
            if (done) {
                c0.bytes[i] = out.encoded_bytes;
                ok |= (uint16_t)(1u << i);
            }
        }
        c0.us = (uint32_t)(esp_timer_get_time() - t0);
        c0.ok = ok;
        atomic_store(&c0.done_gen, gen);
        atomic_store(&c0.busy, false);
        xSemaphoreGive(c0.done);
    }
}

/* The helper exists (created the first time it is needed; false: everything on core 1). */
static bool enc0_ready(void)
{
    if (c0.task != NULL || c0.tried) {
        return c0.task != NULL;
    }
    c0.tried = true;
    c0.mono = heap_caps_calloc(MCAST_LIVE_FEEDS, sizeof *c0.mono, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    c0.done = xSemaphoreCreateBinary();
    if (c0.mono == NULL || c0.done == NULL ||
        xTaskCreatePinnedToCore(enc0_task, "mcast_enc0", CONFIG_HUB_MCAST_ENC_CORE0_STACK, NULL,
                                CONFIG_HUB_MCAST_ENC_CORE0_PRIO, &c0.task, 0) != pdPASS) {
        c0.task = NULL;
        ESP_LOGE(TAG, "core 0 encoder: no memory for its task (%d B of stack, internal RAM free %u B, largest block %u B) "
                      "- every stream is encoded on core 1",
                 CONFIG_HUB_MCAST_ENC_CORE0_STACK, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        return false;
    }
    if (ENC_SPLIT) {
        ESP_LOGI(TAG, "core 0 encoder: started (priority %d, stack %d B, internal RAM free %u B): core 1 encodes alone "
                      "while it fits the %u %% margin, core 0 takes the overflow (core 1 at most %d)",
                 CONFIG_HUB_MCAST_ENC_CORE0_PRIO, CONFIG_HUB_MCAST_ENC_CORE0_STACK,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)m.gov.margin_pct,
                 CONFIG_HUB_MCAST_ENC_CORE1_MAX);
    } else {
        ESP_LOGI(TAG, "core 0 encoder: started (priority %d, stack %d B): the hub-encoded streams after the first %d run "
                      "there",
                 CONFIG_HUB_MCAST_ENC_CORE0_PRIO, CONFIG_HUB_MCAST_ENC_CORE0_STACK, CONFIG_HUB_MCAST_ENC_CORE1_MAX);
    }
    return true;
}
#endif

/* The encodes the core-0 helper can take in a frame, for the cost model's split and predictions: any (255) while it
 * runs or was not tried yet, none without it. */
static uint8_t enc0_max(void)
{
#if CONFIG_HUB_MCAST_ENC_CORE0
    return c0.task != NULL || !c0.tried ? 255u : 0u;
#else
    return 0u;
#endif
}

/* ------------------------------------------------------------------------- */
/* Encoding and sending (core 1)                                              */
/* ------------------------------------------------------------------------- */

/* Stream i's frame is in its packet (h bytes of RTP header, then n Opus bytes): the multicast, its offset, the direct
 * copies and the double send (study p.33: the previous packet again, 20 ms after its first copy, same sequence
 * number; the app drops duplicates; the airtime guard may send once). */
static void stream_send(int i, int h, uint32_t n)
{
    stream_t *s = &m.s[i];
    uint8_t *pkt = s->pkt[s->cur];
    const int64_t t0 = esp_timer_get_time();
    m.st.frames_encoded++;
    s->pkt_len[s->cur] = (uint16_t)(h + (int)n);
    const bool sent = send_to(s->group, s->port, pkt, s->pkt_len[s->cur]);
    count_packet(i, sent);
    if (sent) {
        offset_sent(i); /* ADR-0015: the packet left */
    }
    if (dx.on) {
        direct_frame(i, pkt, s->pkt_len[s->cur]); /* ADR-0014: the same packet to each phone that asked */
    }
    if (mcast_quality_double_send(&m.qual, m.prof.mcast.double_send) && s->have_prev) {
        uint8_t prev = s->cur ^ 1u;
        count_packet(i, send_to(s->group, s->port, s->pkt[prev], s->pkt_len[prev]));
    }
    s->have_prev = true;
    s->cur ^= 1u;
    mcast_cost_send(&m.cost, (uint32_t)(esp_timer_get_time() - t0)); /* one stream's sends (the governor's return) */
}

/* Stream i sends nothing in this frame (paused, link down, no source, lost): the RTP clock goes on. */
static void stream_skip(int i, bool gap)
{
    stream_t *s = &m.s[i];
    np_rtp_stream_skip(&s->rtp, 1);
    s->have_prev = false;
    if (dx.on) {
        direct_gap(i, gap);
    }
}

/* ADR-0028: each stream's frame against the earlier ones (bit-identical) and digital silence, from the tap's block. */
static void sound_inputs(mcast_sound_in_t *in)
{
    if (!m.snd.on) {
        return;
    }
    for (int i = 0; i < STREAMS; i++) {
        if (!in[i].on) {
            continue;
        }
        const int16_t *ci = s_block + m.s[i].feed_ch;
        in[i].silent = mcast_sound_silent(ci, FRAME, CH);
        for (int j = 0; j < i; j++) { /* the first earlier one: a leader, never a follower (mcast_sound.h) */
            if (in[j].on && in[j].silent == in[i].silent && mcast_sound_same(s_block + m.s[j].feed_ch, ci, FRAME, CH)) {
                in[i].same_as = (int8_t)j;
                break;
            }
        }
    }
}

/* Stream i's own encode of this frame into its packet after h header bytes, sent at once; prime first: the previous
 * frame (thrown away) so the encoder catches up with what its phones decoded while it followed (ADR-0028). */
static bool encode_send(int i, int h, bool prime)
{
    stream_t *s = &m.s[i];
    const int64_t t0 = esp_timer_get_time();
#if CONFIG_HUB_MCAST_SHARE_SLEEP
    if (prime && m.prev != NULL) {
        static uint8_t scratch[OPUS_MAX];
        esp_audio_enc_in_frame_t pin = {.buffer = (uint8_t *)m.prev[i], .len = FRAME * sizeof(int16_t)};
        esp_audio_enc_out_frame_t pout = {.buffer = scratch, .len = sizeof scratch};
        (void)esp_opus_enc_process(s->enc, &pin, &pout);
    }
#else
    (void)prime;
#endif
    for (int k = 0; k < FRAME; k++) {
        s_mono[k] = s_block[k * CH + s->feed_ch];
    }
    uint8_t *pkt = s->pkt[s->cur];
    esp_audio_enc_in_frame_t in = {.buffer = (uint8_t *)s_mono, .len = sizeof s_mono};
    esp_audio_enc_out_frame_t out = {.buffer = pkt + h, .len = (uint32_t)(PKT_CAP - h)};
    const int64_t t1 = esp_timer_get_time();
    const bool ok = esp_opus_enc_process(s->enc, &in, &out) == ESP_AUDIO_ERR_OK && out.encoded_bytes > 0;
    const int64_t t2 = esp_timer_get_time();
    m.cyc_enc1_us += (uint32_t)(t2 - t0); /* the priming encode and the copy count as encoding, not as the rest */
    if (ok) {
        mcast_cost_encode(&m.cost, i, 1, (uint32_t)(t2 - t1), s->kbps); /* the frame's own encode only */
    }
    if (!ok) {
        m.st.encode_errors++; /* this sequence number is lost; receivers conceal it */
        m.st.frames_lost++;
        if (dx.on) {
            direct_gap(i, true);
        }
        return false;
    }
    stream_send(i, h, out.encoded_bytes);
    return true;
}

#if CONFIG_HUB_MCAST_SHARE_SLEEP
/* An asleep stream: its RTP header, then the pre-encoded silence frame of its bitrate (no encoder); without one for that
 * bitrate it encodes. */
static bool sleep_send(int i, int h)
{
    uint16_t len = 0;
    const uint8_t *f = silence_for(m.s[i].kbps, &len);
    if (f == NULL || h + len > PKT_CAP) {
        return encode_send(i, h, false);
    }
    stream_t *s = &m.s[i];
    memcpy(s->pkt[s->cur] + h, f, len);
    stream_send(i, h, len);
    return true;
}

/* A follower: its RTP header (h bytes), then the Opus frame its leader l sent in this frame after lh header bytes
 * (ready: l's packet left). */
static bool follow_send(int i, int h, int l, int lh, bool ready)
{
    if (!ready) {
        m.st.frames_lost++; /* the leader's frame was lost: so is the follower's */
        if (dx.on) {
            direct_gap(i, true);
        }
        return false;
    }
    const stream_t *ls = &m.s[l];
    const uint8_t sent = ls->cur ^ 1u; /* stream_send moved on: the packet just sent */
    const int n = (int)ls->pkt_len[sent] - lh;
    stream_t *s = &m.s[i];
    if (lh <= 0 || n <= 0 || h + n > PKT_CAP) {
        m.st.encode_errors++;
        m.st.frames_lost++;
        if (dx.on) {
            direct_gap(i, true);
        }
        return false;
    }
    memcpy(s->pkt[s->cur] + h, ls->pkt[sent] + lh, (size_t)n);
    stream_send(i, h, (uint32_t)n);
    return true;
}
#endif

static void process_frame(bool net_ok)
{
    int64_t t0 = esp_timer_get_time();
    bool encoded = false;
    uint32_t wait0_us = 0;              /* waiting for the core-0 job after this task's own work */
    m.cyc_enc1_us = 0;
    dx.cycle_us = 0;
    dx.cycle_wait_us = 0;
#if BENCH
    uint8_t on = 0; /* the streams that send this frame (the bench encoders read their feeds: streams 1..8) */
    for (int i = 0; i < MCAST_LIVE_FEEDS; i++) {
        on |= (uint8_t)((net_ok && m.s[i].active && !m.s[i].paused) << i);
    }
    if (on) {
        bench_kick(on); /* core 0 encodes while this task does the streams */
    }
#endif

    const uint32_t idx0 = m.frames_out - FRAME; /* the tap index of this frame's first sample */
    /* Pass 1: what each stream does in this frame; the RTP headers. */
    int hdr[STREAMS] = {0};
    mcast_sound_in_t sin[STREAMS];
    mcast_sound_out_t sout[STREAMS];
#if CONFIG_HUB_MCAST_ENC_CORE0
    const bool c0_busy = atomic_load(&c0.busy);
    const uint16_t c0_held = c0_busy ? c0.job : 0; /* a late job still owns these streams' encoders and packets */
#endif
    for (int i = 0; i < STREAMS; i++) {
        stream_t *s = &m.s[i];
        sin[i] = (mcast_sound_in_t){.on = false, .silent = false, .same_as = -1};
        if (!s->active) {
            continue;
        }
        if (enc_uses(i)) {
            continue; /* the encoder card's frames: sent by held_send() at their time (ADR-0035) */
        }
#if CONFIG_HUB_MCAST_LAPTOP
        if (lx.q != NULL && mcast_laptop_uses(&lx.l, i)) {
            continue; /* the laptop's frames: sent by laptop_send() at their time */
        }
#endif
        if (ex.on && ho.have_last[i] && ho.last_idx[i] + FRAME != idx0) { /* after the card's frames (ADR-0035) */
            const uint32_t gap = (idx0 - ho.last_idx[i]) / FRAME;
            if (gap > 1u && gap <= ENC_GAP_SKIP_MAX) {
                np_rtp_stream_skip(&s->rtp, gap - 1u); /* the frames nobody sent: the phones count them as lost */
            }
        }
        s->rtp.next_ts = ho.ts_off[i] + idx0; /* the same value as before, unless other frames were sent */
        if (s->have_prev && !(ho.have_last[i] && ho.last_idx[i] + FRAME == idx0)) {
            s->have_prev = false; /* the previous packet sent was not the previous frame (other frames before) */
            if (dx.on) {
                direct_gap(i, true);
            }
        }
        ho.have_last[i] = net_ok && !s->paused && s->enc != NULL;
        ho.last_idx[i] = idx0;
        bool held = s->enc == NULL; /* no feed and not the laptop's now: quiet */
#if CONFIG_HUB_MCAST_ENC_CORE0
        held |= (c0_held & (1u << i)) != 0;
#endif
        if (!net_ok || s->paused || held) {
            stream_skip(i, held && !s->paused && net_ok);
            continue;
        }
        quality_encoder(s); /* the bitrate in force, at this frame boundary */
        int h = np_rtp_stream_next(&s->rtp, s->pkt[s->cur], PKT_CAP);
        if (h < 0) {
            m.st.encode_errors++;
            m.st.frames_lost++;
            continue;
        }
        hdr[i] = h;
        sin[i].on = true;
    }

    /* ADR-0028: which streams share an encode and which sleep (every stream encodes with the switch off). Then who
     * encodes where (2026-10-09, docs/multicast.md "Sixteen channels: ..."): of the frame's n own encodes, core 0 takes
     * the k the cost model gives (the shortest cycle from the measured cost per encode on each core; ENC_SPLIT off: the
     * ones after the first CONFIG_HUB_MCAST_ENC_CORE1_MAX), the last ones in stream order; a stream leaving its leader
     * (prime) always here. */
    sound_inputs(sin);
    mcast_sound_frame(&m.snd, sin, sout, STREAMS);
    uint16_t own = 0, follow = 0, sleep = 0;
    uint16_t can0 = 0;                  /* own encodes the core-0 helper may take (not a prime) */
#if CONFIG_HUB_MCAST_ENC_CORE0
    uint16_t to0 = 0;
#endif
    for (int i = 0; i < STREAMS; i++) {
        if (!sin[i].on) {
            continue;
        }
        const uint16_t bit = (uint16_t)(1u << i);
        if (sout[i].action == MCAST_SOUND_FOLLOW) {
            follow |= bit;
#if CONFIG_HUB_MCAST_SHARE_SLEEP
            for (int k = 0; k < FRAME; k++) { /* its frame, to prime its own encoder if it leaves at the next one */
                m.prev[i][k] = s_block[k * CH + m.s[i].feed_ch];
            }
#endif
            continue;
        }
        if (sout[i].action == MCAST_SOUND_SLEEP) {
            sleep |= bit;
            continue;
        }
        own |= bit;
        if (sout[i].action == MCAST_SOUND_ENCODE && i < MCAST_LIVE_FEEDS) {
            can0 |= bit;
        }
    }
    (void)follow;
    (void)sleep;
    const uint8_t n_enc = (uint8_t)__builtin_popcount(own); /* this frame's own encodes, both cores */
#if CONFIG_HUB_MCAST_ENC_CORE0
    uint8_t k0 = 0;
    if (can0 && !c0_busy && enc0_max() > 0) {
        k0 = mcast_cost_split(&m.cost, n_enc, CONFIG_HUB_MCAST_ENC_CORE1_MAX, (uint8_t)__builtin_popcount(can0),
                              m.qual.kbps);
        if (k0 > 0 && !enc0_ready()) {
            k0 = 0; /* no helper (no memory): everything here */
        }
    }
    for (int i = STREAMS - 1; i >= 0 && k0 > 0; i--) { /* the last ones in stream order go to core 0 */
        const uint16_t bit = (uint16_t)(1u << i);
        if (!(can0 & bit)) {
            continue;
        }
        const stream_t *s = &m.s[i];
        for (int k = 0; k < FRAME; k++) {
            c0.mono[i][k] = s_block[k * CH + s->feed_ch];
        }
        c0.hdr[i] = hdr[i];
        to0 |= bit;
        own &= (uint16_t)~bit;
        k0--;
    }
    unsigned gen0 = 0;
    if (to0) {
        c0.job = to0;
        gen0 = atomic_fetch_add(&c0.gen, 1u) + 1u;
        atomic_store(&c0.busy, true);
        xTaskNotifyGive(c0.task); /* core 0 encodes these while this task does its own */
    }
#else
    const uint16_t to0 = 0; /* no core-0 helper in this build */
    (void)to0;
    (void)can0;
#endif

    /* Pass 2: this task's own encodes, each sent at once; the sleeping streams' silence frames; the followers of
     * streams done here, right after their leader. */
    uint16_t ready = 0;                 /* streams whose packet of this frame left (a follower copies it) */
    for (int i = 0; i < STREAMS; i++) {
        const uint16_t bit = (uint16_t)(1u << i);
        if (own & bit) {
#if CONFIG_HUB_MCAST_LAPTOP
            laptop_send_due(); /* laptop frames due meanwhile leave between the hub's encodes, not after them */
#endif
            enc_send_due(); /* the encoder card's too (ADR-0035) */
            if (encode_send(i, hdr[i], sout[i].action == MCAST_SOUND_PRIME)) {
                encoded = true;
                ready |= bit;
            }
        }
#if CONFIG_HUB_MCAST_SHARE_SLEEP
        else if (sleep & bit) {
            if (sleep_send(i, hdr[i])) {
                encoded = true;
                ready |= bit;
            }
        } else if ((follow & bit) && !(to0 & (1u << sout[i].leader))) {
            if (follow_send(i, hdr[i], sout[i].leader, hdr[sout[i].leader], (ready & (1u << sout[i].leader)) != 0)) {
                encoded = true;
                ready |= bit;
            }
        }
#endif
    }

#if CONFIG_HUB_MCAST_ENC_CORE0
    /* Pass 3: the core-0 job, sent when done, then the followers of its streams; not done within the 20 ms cycle: those
     * frames are lost (the job keeps its streams until it ends). */
    if (to0) {
        const int64_t deadline = t0 + 20000;
        const int64_t tw = esp_timer_get_time();
        while (atomic_load(&c0.done_gen) != gen0) {
            const int64_t left = deadline - esp_timer_get_time();
            TickType_t ticks = pdMS_TO_TICKS(left / 1000 + 1);
            if (left <= 0 || xSemaphoreTake(c0.done, ticks > 0 ? ticks : 1) != pdTRUE) {
                break;
            }
        }
        wait0_us = (uint32_t)(esp_timer_get_time() - tw);
        if (atomic_load(&c0.done_gen) == gen0) {
            for (int i = 0; i < MCAST_LIVE_FEEDS; i++) {
                if (!(to0 & (1u << i))) {
                    continue;
                }
                if (c0.ok & (1u << i)) {
                    mcast_cost_encode(&m.cost, i, 0, c0.enc_us[i], m.s[i].kbps);
                    encoded = true;
                    stream_send(i, c0.hdr[i], c0.bytes[i]);
                    ready |= (uint16_t)(1u << i);
                } else {
                    m.st.encode_errors++;
                    m.st.frames_lost++;
                    if (dx.on) {
                        direct_gap(i, true);
                    }
                }
            }
            c0.us_sum += c0.us;
            c0.jobs++;
            c0.streams_win = (uint32_t)__builtin_popcount(to0);
            if (c0.us > c0.us_max_win) {
                c0.us_max_win = c0.us;
            }
        } else {
            c0.late++; /* the next frames skip these streams until the job ends */
            mcast_cost_late0(&m.cost, (uint8_t)__builtin_popcount(to0), m.qual.kbps); /* fewer to core 0 from now */
            for (int i = 0; i < MCAST_LIVE_FEEDS; i++) {
                if (to0 & (1u << i)) {
                    m.st.encode_errors++;
                    m.st.frames_lost++;
                    m.s[i].have_prev = false;
                    if (dx.on) {
                        direct_gap(i, true);
                    }
                }
            }
        }
#if CONFIG_HUB_MCAST_SHARE_SLEEP
        for (int i = 0; i < STREAMS; i++) {
            if ((follow & (1u << i)) && (to0 & (1u << sout[i].leader)) &&
                follow_send(i, hdr[i], sout[i].leader, hdr[sout[i].leader], (ready & (1u << sout[i].leader)) != 0)) {
                encoded = true;
            }
        }
#endif
    }
#endif
    sound_stats(); /* ADR-0028: each stream's sound for the status */
#if BENCH_CORE1 > 0
    if (encoded) { /* after the streams: their packets have left; counts in enc us like a stream */
        mcast_bench_cycle(&bn.c1, bench_encode(bn.enc1, BENCH_CORE1, s_block, on, s_mono, s_bench_pkt));
    }
#endif

    if (encoded) {
        offset_cycle();
        uint32_t work = (uint32_t)(esp_timer_get_time() - t0); /* encoders, sending and the copies */
        uint32_t us = work - dx.cycle_us;                         /* the copies are timed apart */
        const bool over = mcast_load_cycle(&m.load, work);
        m.st.cycles_over = m.load.over;
        const uint32_t enc_part = m.cyc_enc1_us + wait0_us;
        (void)mcast_cost_cycle(&m.cost, work > enc_part ? work - enc_part : 0u, n_enc,
                               (uint8_t)__builtin_popcount(ready)); /* the cost model's second, before the governor's */
        gov_cycle(work); /* ADR-0028: the load per second; with SHARE_SLEEP the governor's levers */
        if (!SHARE_SLEEP) {
            quality_cycle(over); /* ADR-0025: an overloaded second lowers the step */
        }
        if (us > m.st.enc_us_max) {
            m.st.enc_us_max = us;
        }
        if (us > m.enc_us_max_win) {
            m.enc_us_max_win = us;
        }
        m.enc_us_sum += us;
        if (++m.enc_cycles >= 50) { /* 1 s */
            m.st.enc_us_avg = (uint32_t)(m.enc_us_sum / m.enc_cycles);
            m.enc_us_sum = 0;
            m.enc_cycles = 0;
        }
#if CONFIG_HUB_MCAST_LAPTOP
        if (lx.q != NULL) {
            /* overload hand-off or alarm only once the step cannot go lower ("The overload guard"); the capacity */
            laptop_cycle(over && (!QUALITY_STEPS || m.qual.kbps <= NP_QUALITY_KBPS_LOW));
        }
#endif
        if (dx.on) {
            if (dx.cycle_us > m.st.direct_us_max) {
                m.st.direct_us_max = dx.cycle_us;
            }
            if (dx.cycle_us > dx.us_max_win) {
                dx.us_max_win = dx.cycle_us;
            }
            dx.us_sum += dx.cycle_us;
            if (++dx.cycles >= 50) {
                m.st.direct_us_avg = (uint32_t)(dx.us_sum / dx.cycles);
                dx.us_sum = 0;
                dx.cycles = 0;
            }
        }
    } else if (m.st.streams_not_sent > 0) {
        const uint32_t work = (uint32_t)(esp_timer_get_time() - t0);
        (void)mcast_cost_cycle(&m.cost, work, 0, 0);
        gov_cycle(work); /* every stream shed: the governor still counts calm seconds */
    }
    if (!encoded && ex.on) {
        offset_cycle(); /* ADR-0035: the card sends every stream: the FIFO level and the offsets still once a second */
    }
}

/* The ring channels the hub's own encoders may read at the next frame, for the wide tap (src/mcast_tap.h): every
 * stream set up with a hub feed that the encoder card does not carry (paused, shed and the laptop's included, as
 * before). Bench builds' extra encoders read streams 1..8: every channel. */
static void tap_need_update(void)
{
    uint8_t need = MCAST_TAP_ALL;
    if (!BENCH) {
        uint16_t own = 0;
        uint8_t ch[STREAMS];
        for (int i = 0; i < STREAMS; i++) {
            const stream_t *s = &m.s[i];
            ch[i] = s->feed_ch;
            if (s->active && s->enc != NULL && !enc_uses(i)) {
                own |= (uint16_t)(1u << i);
            }
        }
        need = mcast_tap_need(own, ch, STREAMS);
    }
    if (need != (uint8_t)atomic_load_explicit(&s_tap_need, memory_order_relaxed)) {
        atomic_store_explicit(&s_tap_need, need, memory_order_release);
    }
}

#if CONFIG_HUB_MCAST_STATS_PERIOD_S > 0
/* The tap's cost per part over the last MCAST_TAP_COST_BLOCKS blocks (10 s), once per window. */
static void tap_cost_log(void)
{
    static unsigned last;
    const unsigned s1 = atomic_load_explicit(&s_tap_pub.seq, memory_order_acquire);
    if (s1 == last || (s1 & 1u) || !atomic_load(&s_enc.registered)) { /* the encoder card's builds only */
        return;
    }
    const mcast_tap_snap_t snap = s_tap_pub.snap;
    atomic_thread_fence(memory_order_acquire);
    if (atomic_load_explicit(&s_tap_pub.seq, memory_order_relaxed) != s1) {
        return; /* the tap wrote meanwhile: the next pass takes it */
    }
    last = s1;
    char line[MCAST_TAP_LINE_CAP];
    mcast_tap_line(&snap, esp_rom_get_cpu_ticks_per_us(), (uint8_t)atomic_load(&s_tap_need), line, sizeof line);
    SLOGI("%s (%s tap)", line, s_enc.wide ? "wide" : "8-wide");
}
#endif

/* The overload guard at its lowest step (docs/multicast.md "The overload guard"): the sender is a whole frame or more
 * behind its tap, so this frame is skipped for every hub-encoded stream instead of being encoded back to back (core 1
 * never runs flat out for seconds). The laptop's frames leave at their time as always. */
static void shed_frame(void)
{
    for (int i = 0; i < STREAMS; i++) {
        stream_t *s = &m.s[i];
        if (!s->active) {
            continue;
        }
        if (enc_uses(i)) {
            continue; /* the card's frames leave at their time */
        }
#if CONFIG_HUB_MCAST_LAPTOP
        if (lx.q != NULL && mcast_laptop_uses(&lx.l, i)) {
            continue;
        }
#endif
        ho.have_last[i] = false;
        m.st.frames_lost += hub_stream(i) ? 1u : 0u;
        stream_skip(i, true);
    }
    m.st.cycles_shed++;
}

/* n frames taken from the feed (encoded, or skipped while the link is down or the sender is late).
 * One frame = one packet per stream, so frames per esp_timer second is the packet rate phones get
 * and shows the P4 audio clock: 50/s at 48 kHz. */
static void rate_count(uint32_t n)
{
    int64_t now = esp_timer_get_time();
    if (m.rate.t0 == 0) {
        m.rate.t0 = m.rate.t = m.rate.win_t0 = now; /* the first frame starts the clock */
        return;
    }
    m.rate.frames += n;
    m.rate.t = now;
}

/* frames per 1000 s over dt_us, rounded */
static uint32_t rate_mfps(uint64_t frames, int64_t dt_us)
{
    return (uint32_t)((frames * 1000000000ull + (uint64_t)dt_us / 2) / (uint64_t)dt_us);
}

/* "rate 49.12/s, avg 49.118/s = 47153.2 Hz RATE!": since the last line, since the first frame, the
 * audio clock that average implies; RATE! when the last period is off by more than 0.5 %. */
static void format_rate(char *out, size_t cap)
{
    uint64_t wf = m.rate.frames - m.rate.win_frames;
    int64_t wdt = m.rate.t - m.rate.win_t0;
    int64_t dt = m.rate.t - m.rate.t0;
    if (wf == 0 || wdt <= 0 || dt <= 0) {
        snprintf(out, cap, "rate - (no audio frames)");
        return;
    }
    uint32_t w = rate_mfps(wf, wdt);
    uint32_t w_c = (w + 5) / 10; /* 1/100 per s */
    uint32_t a = rate_mfps(m.rate.frames, dt);
    uint64_t hz10 = (m.rate.frames * (uint64_t)FRAME * 10000000ull + (uint64_t)dt / 2) / (uint64_t)dt;
    bool off = w + RATE_TOL_MFPS < RATE_MFPS || w > RATE_MFPS + RATE_TOL_MFPS;
    snprintf(out, cap, "rate %" PRIu32 ".%02" PRIu32 "/s, avg %" PRIu32 ".%03" PRIu32 "/s = %" PRIu64 ".%" PRIu64 " Hz%s",
             w_c / 100, w_c % 100, a / 1000, a % 1000, hz10 / 10, hz10 % 10, off ? " RATE!" : "");
    m.rate.win_t0 = m.rate.t;
    m.rate.win_frames = m.rate.frames;
}

/* One line every CONFIG_HUB_MCAST_STATS_PERIOD_S (docs/multicast.md, "The stats line"). Runs in the
 * sender task, which owns every counter it prints except the atomics. */
static void log_stats(void)
{
    net_mcast_stats_t st;
    net_mcast_get_stats(&st);
    char net[176];
    const mcast_addr_t addr = addr_copy();
    const bool addr_set = addr.mode == MCAST_ADDR_MODE_FIXED || addr.mode == MCAST_ADDR_MODE_DHCP_FIRST;
    if (!m.eth_ok) {
        snprintf(net, sizeof net, "Ethernet not started");
    } else if (!st.link_up) {
        snprintf(net, sizeof net, "link down");
    } else if (!st.ip_ok) {
        if (mcast_addr_dhcp_wanted(&addr)) { /* 2026-10-26: what the DHCP client does ("The DHCP guard") */
            const uint32_t now = eth_ms();
            const dhcp_peek_t pk = dhcp_peek();
            int n = mcast_dhcp_wait_text(&s_dhcp, now, pk.state, pk.tries, net, sizeof net);
            const uint32_t in_ms = mcast_addr_fallback_in_ms(&addr, now);
            if (addr.mode == MCAST_ADDR_MODE_DHCP_FIRST && n > 0 && (size_t)n < sizeof net) {
                snprintf(net + n, sizeof net - (size_t)n, "; fixed address in %u.%u s", (unsigned)(in_ms / 1000u),
                         (unsigned)(in_ms % 1000u / 100u));
            }
        } else {
            snprintf(net, sizeof net, "link up, no IP yet");
        }
    } else {
        /* From the interface, not st.ip_addr: that one is set only once audio frames flow. */
        esp_netif_ip_info_t info = {0};
        esp_netif_get_ip_info(m.netif, &info);
        snprintf(net, sizeof net, "link up, ip " IPSTR "%s%s%s", IP2STR(&info.ip), addr_set ? " (" : "",
                 addr_set ? mcast_addr_from_name(addr.from) : "", addr_set ? ")" : "");
    }
    char pk[STREAMS * 36] = "";
    size_t o = 0;
    for (int i = 0; i < STREAMS && o < sizeof pk; i++) {
        if (m.s[i].active) {
            o += (size_t)snprintf(pk + o, sizeof pk - o, " s%d %" PRIu32 "/%" PRIu32 "%s", i + 1, st.packets_all[i],
                                  st.send_errors_all[i], m.s[i].paused ? " paused" : "");
        }
    }
    char rate[72];
    format_rate(rate, sizeof rate);
    char load[MCAST_LOAD_LINE_CAP];
    mcast_load_line(&m.load, load, sizeof load);
    char qcard[32] = ""; /* 2026-10-25: the encoder card's streams and bitrate, the venue's multicast rate */
    if (st.plan_card_streams) {
        snprintf(qcard, sizeof qcard, " card %u x %u kbit/s", (unsigned)st.plan_card_streams,
                 (unsigned)st.encoder_kbps);
    }
    char qrate[20] = "";
    if (st.air_rate_mbps && st.air_rate_mbps != NP_AIR_RATE_DEFAULT_MBPS) {
        snprintf(qrate, sizeof qrate, " at %u Mbit/s", (unsigned)st.air_rate_mbps);
    }
    char qual[144]; /* ADR-0025: the hub's bitrate and why, the airtime estimate; the core-0 encoder */
    int qn = snprintf(qual, sizeof qual, " | q %u kbit/s %s%s air %u.%u %%%s%s%s%s", (unsigned)st.enc_kbps,
                      np_quality_reason_name(st.quality_reason) ? np_quality_reason_name(st.quality_reason) : "?",
                      qcard, (unsigned)(st.airtime_permille / 10u), (unsigned)(st.airtime_permille % 10u), qrate,
                      st.airtime_single ? " single" : "", st.airtime_over ? " OVER" : "",
                      st.cycles_shed ? " shed" : "");
    if (qn > 0 && (size_t)qn < sizeof qual && st.cycles_shed) {
        snprintf(qual + qn, sizeof qual - (size_t)qn, " %" PRIu32, st.cycles_shed);
    }
#if CONFIG_HUB_MCAST_ENC_CORE0
    char core0[72] = "";
    if (c0.jobs > 0 || c0.late > 0) {
        snprintf(core0, sizeof core0, " | core0 %" PRIu32 " enc us avg %" PRIu32 " max %" PRIu32 " late %" PRIu32,
                 c0.streams_win, c0.jobs ? (uint32_t)(c0.us_sum / c0.jobs) : 0, c0.us_max_win, c0.late);
        c0.us_sum = 0;
        c0.jobs = 0;
        c0.us_max_win = 0;
    }
#else
    const char *core0 = "";
#endif
    SLOGI("stats: %s | pkts/err%s | %s | dropped %" PRIu32 " | sap %" PRIu32 " | enc_err %" PRIu32
                  " | enc us avg %" PRIu32 " max %" PRIu32 " (max since boot %" PRIu32 ") | %s%s%s",
             net, pk, rate, st.dropped_blocks, st.sap_sent, st.encode_errors, st.enc_us_avg, m.enc_us_max_win,
             st.enc_us_max, load, qual, core0);
    m.enc_us_max_win = 0;
    if (st.stereo_all) { /* ADR-0036 S2: only while a stream is announced stereo (a mono plan: the log as before) */
        const unsigned used = (unsigned)__builtin_popcount(st.encoder_stereo);
        char sl[192];
        mcast_stereo_line(st.stereo_all, st.stereo_sent, st.stereo_cap > used ? st.stereo_cap - used : 0u,
                          st.stereo_cost_x10, sl, sizeof sl);
        SLOGI("stereo: %s", sl);
    }
    char cost[MCAST_COST_LINE_CAP]; /* 2026-10-09: what an encode costs on each core (docs/multicast.md "Sixteen ...") */
    mcast_cost_line(&m.cost, cost, sizeof cost);
    /* 2026-10-10: the stacks' high-water marks, bytes never used (docs/multicast.md "The core-0 helper's stack") */
    char stack[64];
    int so = snprintf(stack, sizeof stack, "sender %u", (unsigned)uxTaskGetStackHighWaterMark(NULL));
#if CONFIG_HUB_MCAST_ENC_CORE0
    if (c0.task != NULL && so > 0 && (size_t)so < sizeof stack) {
        snprintf(stack + so, sizeof stack - (size_t)so, " enc0 %u", (unsigned)uxTaskGetStackHighWaterMark(c0.task));
    }
#else
    (void)so;
#endif
    SLOGI("cost: %s | stack free %s B", cost, stack);
#if CONFIG_HUB_NET_IGMP_QUERIER
    { /* ADR-0038 (2026-10-29): the IGMP querier's state (docs/network.md "Status"); only in a build with it */
        hub_net_querier_status_t qs;
        hub_net_querier_get(&qs);
        char ql[HUB_NET_QUERIER_LINE_CAP];
        hub_net_querier_line(&qs, ql, sizeof ql);
        SLOGI("%s | heard %" PRIu32, ql, qs.heard);
    }
#endif
    if (st.frames_encoded > 0) { /* ADR-0015: the send offset (docs/multicast.md "The stats line") */
        char per[STREAMS * 16] = "";
        size_t po = 0;
        for (int i = 0; i < STREAMS && po < sizeof per; i++) {
            if (m.s[i].active) {
                uint32_t us = st.send_offset_all_us[i];
                po += us ? (size_t)snprintf(per + po, sizeof per - po, " s%d %" PRIu32 ".%" PRIu32, i + 1, us / 1000u,
                                            (us % 1000u) / 100u)
                        : (size_t)snprintf(per + po, sizeof per - po, " s%d -", i + 1);
            }
        }
        char pres[64];
        if (st.presentation_ms) {
            snprintf(pres, sizeof pres, "P %u ms (T %u)", (unsigned)st.presentation_ms, (unsigned)st.presentation_t_ms);
        } else {
            snprintf(pres, sizeof pres, "P not announced%s", st.presentation_t_ms ? " (T too small)" : "");
        }
        SLOGI("offset: ms%s (lowest, last second; highest since the last line %" PRIu32 ".%" PRIu32
                      ") | fifo %" PRIu32 ".%" PRIu32 " ms | nominal %" PRIu32 ".%" PRIu32 " ms | %s",
                 per, m.off.max_line_us / 1000u, (m.off.max_line_us % 1000u) / 100u, m.off.fifo_us / 1000u,
                 (m.off.fifo_us % 1000u) / 100u, st.send_offset_nominal_us / 1000u,
                 (st.send_offset_nominal_us % 1000u) / 100u, pres);
        m.off.max_line_us = 0;
    }
    if (st.direct_on) { /* ADR-0014; nothing while direct copies are off: the log as before */
        char per[STREAMS * 12] = "";
        size_t po = 0;
        for (int i = 0; i < STREAMS && po < sizeof per; i++) {
            if (m.s[i].active) {
                po += (size_t)snprintf(per + po, sizeof per - po, " s%d %u", i + 1, (unsigned)st.direct_all[i]);
            }
        }
        SLOGI("direct: copies %u (peak %u, cap %u)%s | pkts/err %" PRIu32 "/%" PRIu32 " | msgs %" PRIu32
                      " ok %" PRIu32 " refused %" PRIu32 " (full %" PRIu32 ") expired %" PRIu32 " limited %" PRIu32
                      " | send us avg %" PRIu32 " max %" PRIu32 " (max since on %" PRIu32 ") | per copy %" PRIu32
                      " us | waited %" PRIu32 " | sap %" PRIu32,
                 (unsigned)st.direct_copies, (unsigned)st.direct_peak, (unsigned)st.direct_max, per, st.direct_packets,
                 st.direct_send_errors, st.direct_messages, st.direct_accepted, st.direct_refused,
                 st.direct_refused_full, st.direct_expired, st.direct_rate_limited, st.direct_us_avg, dx.us_max_win,
                 st.direct_us_max, st.direct_copies > 0 ? st.direct_us_avg / st.direct_copies : 0, dx.tx_waits,
                 st.direct_announcements);
        dx.us_max_win = 0;
    }
#if CONFIG_HUB_MCAST_SHARE_SLEEP
    if (st.share_sleep) { /* ADR-0028; nothing while the switch is off: the log as before */
        static const char *const tag[] = {"off", "act", "=", "zzz", "shed"};
        char per[STREAMS * 10] = "";
        size_t po = 0;
        for (int i = 0; i < STREAMS && po < sizeof per; i++) {
            if (!m.s[i].active) {
                continue;
            }
            const uint8_t v = st.sound_all[i] <= NET_MCAST_SOUND_NOT_SENT ? st.sound_all[i] : 0;
            po += v == NET_MCAST_SOUND_SHARED
                      ? (size_t)snprintf(per + po, sizeof per - po, " s%d =s%u", i + 1, (unsigned)st.share_leader_all[i])
                      : (size_t)snprintf(per + po, sizeof per - po, " s%d %s", i + 1, tag[v]);
        }
        SLOGI("load: %u %% of 20 ms (margin %u %%%s) | sound%s | with sound %u, shared %u, asleep %u, not sent %u "
                      "| lost %" PRIu32 " | sleeps %" PRIu32 " wakes %" PRIu32 " joins %" PRIu32 " leaves %" PRIu32,
                 (unsigned)st.load_cycle_pct, (unsigned)st.load_margin_pct, st.governor_short ? ", SHORT" : "", per,
                 (unsigned)st.streams_with_sound, (unsigned)st.streams_shared, (unsigned)st.streams_asleep,
                 (unsigned)st.streams_not_sent, st.frames_lost, st.sleeps, st.wakes, st.joins, st.leaves);
        if (st.governor_sheds > 0) { /* docs/multicast.md "Transients and recovery" */
            static const char *const ev[] = {"-", "shed", "back", "back (plan)"};
            const unsigned e = st.governor_last_event <= NET_MCAST_GOV_EVENT_PLAN ? st.governor_last_event : 0;
            SLOGI("load: governor: sheds %" PRIu32 " returns %" PRIu32 ", last s%u %s %" PRIu32 " s ago at %u %%, back "
                          "after %u s under %u %%, hold %u s%s",
                     st.governor_sheds, st.governor_returns, (unsigned)st.governor_last_stream, ev[e],
                     (uint32_t)(esp_timer_get_time() / 1000 - st.governor_last_ms) / 1000u,
                     (unsigned)st.governor_last_load_pct, (unsigned)st.governor_back_after_s,
                     (unsigned)(st.load_margin_pct > MCAST_GOV_BACK_BELOW ? st.load_margin_pct - MCAST_GOV_BACK_BELOW
                                                                          : 0),
                     (unsigned)st.governor_hold_s, st.governor_waiting ? ", waiting" : "");
        }
    }
#endif
#if BENCH
    bench_log();
#endif
#if CONFIG_HUB_MCAST_LAPTOP
    laptop_log();
#endif
    enc_log();
#if CONFIG_HUB_MCAST_CAPTIONS
    captions_log();
#endif
}

#if CONFIG_HUB_MCAST_CAPTIONS
/* ------------------------------------------------------------------------- */
/* Captions on phones (ADR-0026; docs/multicast.md "The hub's side: captions"), sender task only */
/* ------------------------------------------------------------------------- */

#define CC_LOOKAHEAD ((uint32_t)NET_MCAST_OPUS_LOOKAHEAD_US * 48u / 1000u) /* samples: 312, 120 with LOWDELAY */

static void captions_start(void)
{
    mcast_cc_init(&cx.c, esp_random());
    mcast_laptop_map_init(&cx.map);
    cx.stamp_seen = atomic_load(&s_stamp_r);
    const size_t n = CONFIG_HUB_MCAST_DIRECT_MAX_COPIES;
    cx.push_last = heap_caps_calloc(n, sizeof *cx.push_last, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    cx.push_next = heap_caps_calloc(n, sizeof *cx.push_next, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (cx.push_last == NULL || cx.push_next == NULL) {
        free(cx.push_last);
        free(cx.push_next);
        cx.push_last = calloc(n, sizeof *cx.push_last);
        cx.push_next = calloc(n, sizeof *cx.push_next);
    }
    cx.interval = 50u / CONFIG_HUB_MCAST_CAPTION_PUSH_PER_S;
    m.st.cc_on = true;
    ESP_LOGI(TAG, "captions: on (ADR-0026): up to %d sessions on 239.255.10.17..24 : 5036..5050, %d pieces/s in all, "
                  "pushed to copies that ask %d/s each (%d/s in all)%s",
             NP_CAPTION_MAX_SESSIONS, CONFIG_HUB_MCAST_CAPTION_PIECES_PER_S, CONFIG_HUB_MCAST_CAPTION_PUSH_PER_S,
             CONFIG_HUB_MCAST_CAPTION_PUSH_ALL_PER_S,
             cx.push_last != NULL && cx.push_next != NULL ? "" : " - no memory for the push: none");
}

/* The tap stamps' USB positions into the map (as laptop_poll does for its own). */
static void cc_feed_map(void)
{
    unsigned r = atomic_load_explicit(&s_stamp_r, memory_order_acquire);
    unsigned w = atomic_load_explicit(&s_stamp_w, memory_order_acquire);
    if ((int)(cx.stamp_seen - r) < 0) {
        cx.stamp_seen = r;
    }
    for (; cx.stamp_seen != w; cx.stamp_seen++) {
        unsigned k = cx.stamp_seen % STAMPS;
        mcast_laptop_map_block(&cx.map, s_stamp[k].end, s_stamp[k].n, s_stamp[k].t_us, &s_stamp[k].pos);
    }
}

static void cc_free(const uint8_t *p)
{
    free((void *)p); /* lists come from heap_caps_malloc (PSRAM) or malloc: free() takes both */
}

/* What the callers left: lists set or ended, the newest position report, live cues. */
static void cc_take(uint32_t now_ms)
{
    if (!atomic_exchange(&s_cc_new, false)) {
        return;
    }
    cc_pending_t pend[NP_CAPTION_MAX_SESSIONS] = {0};
    uint8_t mask;
    net_mcast_caption_report_t rep;
    bool have_rep;
    taskENTER_CRITICAL(&s_cc_lock);
    mask = s_cc_pending_mask;
    for (int i = 0; i < NP_CAPTION_MAX_SESSIONS; i++) {
        if (mask & (1u << i)) {
            pend[i] = s_cc_pending[i];
            s_cc_pending[i].buf = NULL;
        }
    }
    s_cc_pending_mask = 0;
    rep = s_cc_report;
    have_rep = s_cc_report_new;
    s_cc_report_new = false;
    taskEXIT_CRITICAL(&s_cc_lock);

    for (int i = 0; i < NP_CAPTION_MAX_SESSIONS; i++) {
        if (!(mask & (1u << i))) {
            continue;
        }
        const uint8_t session = (uint8_t)(i + 1);
        const uint8_t *old = NULL;
        if (!pend[i].set) {
            mcast_cc_end(&cx.c, session, &old);
            SLOGI("captions: session %u ended (SAP deletion)", (unsigned)session);
        } else if (pend[i].buf != NULL) {
            np_caption_list_t li;
            if (mcast_cc_set(&cx.c, session, pend[i].label, pend[i].buf, pend[i].len, &li, &old) != 0) {
                cc_free(pend[i].buf); /* checked by the caller already: not expected */
                SLOGW("captions: session %u: list refused (%s)", (unsigned)session,
                         np_caption_error_name(li.error) ? np_caption_error_name(li.error) : "?");
            } else {
                const mcast_cc_session_t *cs = &cx.c.s[i];
                SLOGI("captions: session %u \"%s\" %s %s, film %" PRIu32 ": %" PRIu32 " cues, %" PRIu32
                              " B in %u pieces, hash %016" PRIx64 ", version %" PRIu32,
                         (unsigned)session, cs->label, np_caption_kind_name(cs->kind), cs->lang, cs->film, cs->count,
                         cs->size, (unsigned)cs->pieces, cs->hash, cs->version);
            }
        }
        cc_free(old);
    }

    if (have_rep) {
        mcast_cc_report_t r = {.film = rep.film, .position_ms = rep.position_ms, .state = rep.state,
                               .reason = rep.reason, .rate = rep.rate, .epoch = rep.epoch, .usb_pos = rep.usb_pos};
        uint32_t idx = 0, t_us;
        bool approx = true;
        if (r.epoch != 0 && mcast_laptop_map_bind(&cx.map, r.epoch)) {
            approx = !mcast_laptop_map_place(&cx.map, r.usb_pos, &idx, &t_us);
        }
        if (approx) {
            unsigned w = atomic_load_explicit(&s_stamp_w, memory_order_acquire);
            idx = w != 0 ? s_stamp[(w - 1u) % STAMPS].end : m.frames_out; /* the newest sample at the hub */
        }
        const bool was_approx = cx.c.have && cx.c.approx;
        mcast_cc_report(&cx.c, &r, idx, approx, now_ms);
        if (approx != was_approx || cx.c.rep.reason != NP_CAPTION_REASON_TICK) {
            char line[128];
            mcast_cc_line(&cx.c, now_ms, line, sizeof line);
            SLOGI("captions: timeline %s: %s", np_caption_reason_name(cx.c.rep.reason), line);
        }
    }

    for (;;) {
        bool got = false;
        taskENTER_CRITICAL(&s_cc_lock);
        if (s_cc_live_r != s_cc_live_w) {
            cx.live = s_cc_live[s_cc_live_r % CC_LIVE_QUEUE];
            s_cc_live_r++;
            got = true;
        }
        taskEXIT_CRITICAL(&s_cc_lock);
        if (!got) {
            break;
        }
        np_caption_cue_t q = {.kind = cx.live.kind, .speaker = cx.live.speaker, .line1 = cx.live.line1,
                              .line2 = cx.live.line2, .speaker_len = (uint8_t)strlen(cx.live.speaker),
                              .line1_len = (uint8_t)strlen(cx.live.line1), .line2_len = (uint8_t)strlen(cx.live.line2)};
        int sn = mcast_cc_live(&cx.c, cx.live.lang, cx.live.label, &q, cx.live.show_ms, cx.live.clear, now_ms);
        if (sn <= 0) {
            SLOGW("captions: live cue (%s) not sent: %s", cx.live.lang,
                     sn == 0 ? "every caption session is taken" : "refused");
        } else {
            SLOGI("captions: live cue %" PRIu32 " (%s) to session %d%s", cx.c.live_id, cx.live.lang, sn,
                     cx.live.clear ? ": clear" : "");
        }
    }
}

static void cc_sap(uint8_t session, bool is_delete)
{
    int n = mcast_cc_sdp(&cx.c, session, m.ip_host, dx.on ? (uint16_t)CONFIG_HUB_MCAST_DIRECT_PORT : 0, cx.sdp,
                         sizeof cx.sdp);
    if (n <= 0) {
        return;
    }
    np_sap_header_t h = {.is_delete = is_delete, .msg_id_hash = np_sap_msg_id_hash(cx.sdp, (size_t)n),
                         .origin_ip = m.ip_host};
    int len = np_sap_build(&h, cx.sdp, (size_t)n, s_sap, sizeof s_sap);
    if (len > 0 && send_to(NP_SAP_GROUP, NP_SAP_PORT, s_sap, (size_t)len)) {
        m.st.sap_sent++;
    }
}

/* One caption message to session s's group. */
static void cc_send(uint8_t session, const uint8_t *msg, size_t len, uint32_t *counter)
{
    const np_mcast_stream_t *g = &np_default_caption_sessions[session - 1];
    if (send_to(g->group, g->port, msg, len)) {
        (*counter)++;
    } else {
        m.st.cc_send_errors++;
    }
}

typedef struct {
    const uint8_t *msg;
    size_t len;
    uint8_t session;
} cc_push_t;

static void cc_push_one(void *ctx, uint32_t ip, uint16_t port, uint16_t slot)
{
    const cc_push_t *p = ctx;
    (void)slot;
    direct_send(NULL, ip, port, p->msg, p->len);
    m.st.cc_push++;
}

/* A timeline or live cue of session s: to its group, and to the direct copies that asked for it. */
static void cc_send_and_push(uint8_t session, const uint8_t *msg, size_t len, uint32_t *counter)
{
    cc_send(session, msg, len, counter);
    if (dx.on && dx.subs != NULL) {
        cc_push_t p = {.msg = msg, .len = len, .session = session};
        np_direct_hub_captions(&dx.hub, session, NP_DIRECT_FLAG_CC, cc_push_one, &p);
    }
}

static void cc_count_one(void *ctx, uint32_t ip, uint16_t port, uint16_t slot)
{
    (void)ip, (void)port, (void)slot;
    (*(unsigned *)ctx)++;
}

static void cc_piece_one(void *ctx, uint32_t ip, uint16_t port, uint16_t slot)
{
    const cc_push_t *p = ctx;
    np_caption_msg_t pm;
    if (slot >= CONFIG_HUB_MCAST_DIRECT_MAX_COPIES ||
        !mcast_cc_push_ok(&cx.push_last[slot], cx.cycle, cx.interval, &cx.budget) ||
        !mcast_cc_piece(&cx.c, p->session, cx.push_next[slot]++, &pm)) {
        return;
    }
    int len = np_caption_msg_build(&pm, cx.buf, sizeof cx.buf);
    if (len > 0) {
        direct_send(NULL, ip, port, cx.buf, (size_t)len);
        m.st.cc_push++;
    }
}

/* Every 20 ms frame: what the callers left, the sessions' SAP (at the SAP tick, at once after a change), the
 * carousel's pieces, the timeline and live cues (to the groups and the copies that asked) and the pieces pushed to
 * copies. Nothing is sent while the network is not up. */
static void captions_cycle(bool ok, bool sap_tick)
{
    const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    cc_feed_map();
    cc_take(now_ms);
    const uint8_t ended = mcast_cc_tick(&cx.c, now_ms);
    for (int i = 0; i < NP_CAPTION_MAX_SESSIONS; i++) {
        if (ended & (1u << i)) {
            SLOGI("captions: live session %d ended (no live cue for 10 min)", i + 1);
        }
    }
    const uint8_t mask = mcast_cc_mask(&cx.c);
    if (dx.subs != NULL) {
        dx.hub.cc_mask = mask; /* the caption bits a copy can get (np_direct_hub_captions) */
    }
    cx.cycle++;
    const unsigned pieces = mcast_cc_pieces_due(&cx.c, 20000u, CONFIG_HUB_MCAST_CAPTION_PIECES_PER_S);
    if (ok) {
        for (uint8_t sn = 1; sn <= NP_CAPTION_MAX_SESSIONS; sn++) {
            bool del;
            if (m.prof.mcast.sap && mcast_cc_sap(&cx.c, sn, sap_tick, &del)) {
                cc_sap(sn, del);
            }
        }
        for (unsigned k = 0; k < pieces; k++) {
            np_caption_msg_t pm;
            if (!mcast_cc_next_piece(&cx.c, &pm)) {
                break;
            }
            int len = np_caption_msg_build(&pm, cx.buf, sizeof cx.buf);
            if (len > 0) {
                cc_send(pm.session, cx.buf, (size_t)len, &m.st.cc_pieces);
            }
        }
        if (mask != 0 && mcast_cc_timeline_due(&cx.c, now_ms)) {
            uint32_t off[STREAMS] = {0};
            uint16_t sent = 0;
            for (int i = 0; i < STREAMS; i++) {
                const stream_t *st = &m.s[i];
                if (!st->active || st->paused) {
                    continue;
                }
                off[i] = ho.ts_off[i]; /* RTP timestamp - tap index, whoever encodes the stream */
                sent |= (uint16_t)(1u << i);
            }
            for (uint8_t sn = 1; sn <= NP_CAPTION_MAX_SESSIONS; sn++) {
                if (!(mask & (1u << (sn - 1)))) {
                    continue;
                }
                int len = mcast_cc_timeline(&cx.c, sn, sent, off, CC_LOOKAHEAD, cx.buf, sizeof cx.buf);
                if (len > 0) {
                    cc_send_and_push(sn, cx.buf, (size_t)len, &m.st.cc_timelines);
                }
            }
        }
        const uint8_t *msg;
        size_t len;
        uint8_t sn;
        while ((sn = mcast_cc_live_due(&cx.c, now_ms, &msg, &len)) != 0) {
            cc_send_and_push(sn, msg, len, &m.st.cc_live);
        }
        if (dx.on && dx.subs != NULL && cx.push_last != NULL && cx.push_next != NULL) {
            /* the pieces to the copies that ask for them: each its own round, in turn, within the budgets */
            unsigned wanting = 0;
            for (sn = 1; sn <= NP_CAPTION_MAX_SESSIONS; sn++) {
                np_direct_hub_captions(&dx.hub, sn, NP_DIRECT_FLAG_CC | NP_DIRECT_FLAG_CC_PIECES, cc_count_one,
                                       &wanting);
            }
            cx.interval = mcast_cc_push_interval(wanting, CONFIG_HUB_MCAST_CAPTION_PUSH_PER_S,
                                                 CONFIG_HUB_MCAST_CAPTION_PUSH_ALL_PER_S);
            cx.budget = (CONFIG_HUB_MCAST_CAPTION_PUSH_ALL_PER_S + 49u) / 50u;
            for (sn = 1; wanting > 0 && sn <= NP_CAPTION_MAX_SESSIONS; sn++) {
                cc_push_t p = {.session = sn};
                np_direct_hub_captions(&dx.hub, sn, NP_DIRECT_FLAG_CC | NP_DIRECT_FLAG_CC_PIECES, cc_piece_one, &p);
            }
            cx.wanting = wanting;
        }
    }
    uint8_t lists = 0;
    uint32_t bytes = 0;
    for (int i = 0; i < NP_CAPTION_MAX_SESSIONS; i++) {
        if (cx.c.s[i].on && cx.c.s[i].list != NULL) {
            lists |= (uint8_t)(1u << i);
            bytes += cx.c.s[i].size;
        }
    }
    m.st.cc_sessions = mask;
    m.st.cc_lists = lists;
    m.st.cc_list_bytes = bytes;
    m.st.cc_report = cx.c.have;
    m.st.cc_approx = cx.c.approx;
    m.st.cc_stale = cx.c.stale;
    m.st.cc_state = cx.c.rep.state;
    m.st.cc_film = cx.c.rep.film;
    m.st.cc_position_ms = cx.c.rep.position_ms;
}

static void captions_log(void)
{
    char line[128];
    mcast_cc_line(&cx.c, (uint32_t)(esp_timer_get_time() / 1000), line, sizeof line);
    SLOGI("captions: sessions 0x%02x (lists 0x%02x, %" PRIu32 " B) | pieces %" PRIu32 " timelines %" PRIu32
                  " live %" PRIu32 " | push %" PRIu32 " (%u copies asking for pieces) | errors %" PRIu32 " | %s",
             (unsigned)m.st.cc_sessions, (unsigned)m.st.cc_lists, m.st.cc_list_bytes, m.st.cc_pieces,
             m.st.cc_timelines, m.st.cc_live, m.st.cc_push, cx.wanting, m.st.cc_send_errors, line);
}
#endif

static void net_task(void *arg)
{
    esp_err_t err = eth_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Ethernet init failed: %s - multicast off, Auracast unaffected", esp_err_to_name(err));
    }
    m.eth_ok = err == ESP_OK;
    dhcp_guard_start();
    socket_init();

    const uint32_t sap_period = (uint32_t)CONFIG_HUB_MCAST_SAP_PERIOD_S * (RATE / FRAME);
    uint32_t since_sap = 0;
    bool was_ok = false;
#if CONFIG_HUB_MCAST_STATS_PERIOD_S > 0
    const int64_t stats_period_us = (int64_t)CONFIG_HUB_MCAST_STATS_PERIOD_S * 1000000;
    int64_t next_stats = esp_timer_get_time() + stats_period_us;
#endif
    /* The tap was registered by net_mcast_start(); frames flow only from here on, so the seconds of
     * Ethernet bring-up (PHY scan) neither overrun the ring nor count as dropped. */
    slog_start(); /* the stats lines leave from their own task, never holding the sender on the UART */
    atomic_store(&m.accepting, true);
    atomic_store(&s_venue_new, false); /* clear first: a later call raises it again */
    venue_take();
    atomic_store(&s_pres_new, false);
    m.pres_t = UINT16_MAX;             /* log the first state */
    presentation_take();
    atomic_store(&s_title_new, false);
    if (!title_take()) {
        ESP_LOGI(TAG, "title: none (no a=x-title until the player reports a film)");
    }
    uint32_t ann_cycle = 0;            /* 20 ms cycles, for the announcements on the copies */
    atomic_store(&s_direct_new, false);
    direct_cfg_t dcfg;
    taskENTER_CRITICAL(&s_direct_lock);
    dcfg = s_direct;
    taskEXIT_CRITICAL(&s_direct_lock);
    reports_start(); /* ADR-0034: the phone table, before the hub's checks are made */
    direct_apply(&dcfg);
    if (!dx.on) {
        ESP_LOGI(TAG, "direct copies to phones: off (kit setting; ADR-0014)");
    }
    reports_open(); /* the SDPs are built later, with a=x-report */
    direct_stats();
    enc_start(); /* ADR-0035: the encoder card's sources (nothing unless hub_enc registered) */
#if CONFIG_HUB_MCAST_LAPTOP
    laptop_start(); /* ADR-0023: the laptop input, the source plan */
#endif
#if CONFIG_HUB_MCAST_CAPTIONS
    captions_start(); /* ADR-0026 */
#endif
    atomic_store(&s_air_new, false); /* clear first: a later call raises it again */
    air_rate_take();
    quality_replan("start"); /* ADR-0025: the step for the streams the hub encodes */
#if CONFIG_HUB_MCAST_SHARE_SLEEP
    if (m.snd.on) {
        silence_make(); /* ADR-0028: the pre-encoded silence frames */
        ESP_LOGI(TAG, "encode only what sounds (ADR-0028): streams with the same frames share an encoder, digital "
                      "silence sleeps after 2 s, load governor margin %u %% of 20 ms",
                 (unsigned)m.gov.margin_pct);
    }
#endif

    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
        if (atomic_exchange(&s_venue_new, false) && venue_take() && m.sdps_built) {
            build_sdps_new_version();  /* a changed session description gets a new version (RFC 4566 5.2) */
            since_sap = sap_period;    /* announce the new details with the next frame */
        }
        if (atomic_exchange(&s_pres_new, false) && presentation_take() && m.sdps_built) {
            build_sdps_new_version();  /* a=x-presentation added, changed or removed (ADR-0015) */
            since_sap = sap_period;
        }
        if (atomic_exchange(&s_air_new, false) && air_rate_take()) {
            quality_replan("multicast rate"); /* a new plan input: the guard at the venue's rate */
        }
        if (atomic_exchange(&s_title_new, false) && title_take() && m.sdps_built) {
            build_sdps_new_version();  /* a=x-title added, changed or removed ("Film title") */
            since_sap = sap_period;    /* announce it with the next frame, not only at the next tick */
        }
        if (atomic_exchange(&s_direct_new, false)) {
            taskENTER_CRITICAL(&s_direct_lock);
            dcfg = s_direct;
            taskEXIT_CRITICAL(&s_direct_lock);
            if (direct_apply(&dcfg) && m.sdps_built) {
                build_sdps_new_version(); /* a=x-direct added or removed */
                since_sap = sap_period;
            }
            direct_stats();
        }
        if (atomic_exchange(&s_live_new, false)) {
            taskENTER_CRITICAL(&s_live_lock);
            s_live_next = s_live;
            taskEXIT_CRITICAL(&s_live_lock);
            live_follow(&s_live_next);
        }
        if (dx.sock >= 0) { /* copies on, or reports on (ADR-0034) */
            direct_poll();
            direct_stats();
        }
        reports_tick();
        addr_tick();  /* 2026-10-26: dhcp_first without a lease -> the fixed address ("The hub's address") */
        dhcp_guard(); /* 2026-10-26: link up, no address -> the DHCP client restarted ("The DHCP guard") */
#if CONFIG_HUB_MCAST_LAPTOP
        laptop_poll(); /* the laptop's frames, the sources, the frames due */
#endif
        enc_poll(); /* ADR-0035: the encoder card's link, frames, sources and the frames due */
        tap_need_update(); /* after the sources: a stream the hub took back is rounded from the next block */
#if CONFIG_HUB_MCAST_STATS_PERIOD_S > 0
        tap_cost_log();
        int64_t now = esp_timer_get_time();
        if (now >= next_stats) {
            log_stats();
            next_stats = now - next_stats < stats_period_us ? next_stats + stats_period_us : now + stats_period_us;
        }
#endif

        /* Late? Drop the oldest whole frames: "the network never stalls the audio" (study p.32). */
        size_t level = audio_ring_level(&m.ring) / FRAME_BYTES;
        if (level > LATE_FRAMES + enc_hold_frames()) { /* + the card's budget the frames wait (ADR-0035) */
            uint32_t drop = (uint32_t)((level - FRAME) / FRAME);
            audio_ring_skip(&m.ring, (size_t)drop * FRAME * FRAME_BYTES);
            for (int i = 0; i < STREAMS; i++) {
                if (m.s[i].active) {
                    m.st.frames_lost += hub_stream(i) && ok_net() ? drop : 0u; /* ADR-0028 status: lost */
                    np_rtp_stream_skip(&m.s[i].rtp, drop);
                    m.s[i].have_prev = false;
                    ho.have_last[i] = false; /* skipped here: no second skip by the gap rule */
                    if (dx.on) {
                        direct_gap(i, true);
                    }
                }
            }
            m.late_blocks += drop * (FRAME / TAP_BLOCK);
            m.frames_out += drop * FRAME;
            rate_count(drop);
        }

        while (enc_ripe() && audio_ring_read_all(&m.ring, s_block, FRAME * FRAME_BYTES)) { /* ADR-0035: one O */
            rate_count(1);
            m.frames_out += FRAME;
            m.off.have = stamp_of(m.frames_out, &m.off.tap_us);
            bool ok = atomic_load(&m.link_up) && atomic_load(&m.ip_ok) && m.sock >= 0;
            if (ok && !was_ok) {
                apply_ip();
                since_sap = sap_period; /* announce immediately after (re)connect / reboot */
            }
            was_ok = ok;
            if (ok && mcast_quality_shed(&m.qual) && audio_ring_level(&m.ring) >= (size_t)FRAME * FRAME_BYTES) {
                shed_frame(); /* overloaded at the lowest step and a whole frame behind: skip, never back to back */
            } else {
                process_frame(ok);
            }
            bool sap_tick = false;
            if (ok && m.prof.mcast.sap && ++since_sap >= sap_period) {
                send_sap();
                since_sap = 0;
                sap_tick = true;
            }
#if CONFIG_HUB_MCAST_CAPTIONS
            captions_cycle(ok, sap_tick); /* the caption sessions' SAP, pieces, timelines, live cues and pushes */
#else
            (void)sap_tick;
#endif
            if (ok && m.prof.mcast.sap && dx.on) {
                /* each copy that asked: its stream's announcement once per SAP period, spread over the period */
                np_direct_hub_announce(&dx.hub, ann_cycle, sap_period, direct_announce, NULL);
            }
            ann_cycle++;
            if (ex.on) {
                /* 2026-10-26 (bench-47): the card's frames, link and sources between the hub's own frames too, so a
                 * sender behind on its own encodes never leaves the card's frames in the inbox past their time */
                enc_poll();
                tap_need_update();
            }
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Setup                                                                      */
/* ------------------------------------------------------------------------- */

static uint32_t rng(void *ctx)
{
    (void)ctx;
    return esp_random();
}

static esp_err_t opus_open(void **h, uint16_t kbps)
{
    esp_opus_enc_config_t c = ESP_OPUS_ENC_CONFIG_DEFAULT();
    c.sample_rate = RATE;
    c.channel = 1;
    c.bits_per_sample = 16;
    c.bitrate = (int)kbps * 1000; /* the quality step in force (ADR-0025); then per frame (quality_encoder) */
    c.frame_duration = ESP_OPUS_ENC_FRAME_DURATION_20_MS;
    c.application_mode = OPUS_APP; /* docs/multicast.md "Encoder budget for sixteen streams" */
    c.complexity = CONFIG_HUB_MCAST_COMPLEXITY;
    c.enable_fec = false; /* "only applicable to the LPC layer" (opus_defines.h, study p.33) */
    c.enable_dtx = false;
    c.enable_vbr = false; /* CBR: constant packet size and airtime */
    if (esp_opus_enc_open(&c, sizeof c, h) != ESP_AUDIO_ERR_OK) {
        return ESP_FAIL;
    }
    int in_sz = 0, out_sz = 0;
    esp_opus_enc_get_frame_size(*h, &in_sz, &out_sz);
    if (in_sz != (int)sizeof s_mono || out_sz > PKT_CAP - NP_RTP_HEADER_LEN) {
        ESP_LOGE(TAG, "unexpected Opus frame sizes in=%d out=%d", in_sz, out_sz);
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

esp_err_t net_mcast_start(const show_profile_t *profile)
{
    if (profile == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (m.task != NULL || atomic_load(&m.plan_ready)) {
        return ESP_ERR_INVALID_STATE;
    }
    m.prof = *profile;
    mcast_live_set_bus_slots(BUS_SLOTS()); /* a broadcast on board A slot 2-3 has a feed with 4-slot buses */
#if CONFIG_HUB_MCAST_FORCE_ENABLE
    m.prof.mcast.enabled = true;
#endif
    m.plan.enabled = m.prof.mcast.enabled;
    if (!m.prof.mcast.enabled) {
        ESP_LOGI(TAG, "multicast disabled in the profile");
        atomic_store(&m.plan_ready, true); /* net_mcast_apply_profile(): turning it on needs a restart */
        return ESP_OK;
    }

    /* The streams' buffers (about 3.5 KB each, sixteen of them since ADR-0025) in PSRAM: the sender task copies them
     * into lwIP's buffers anyway; internal RAM only if there is no PSRAM. */
    m.s = heap_caps_calloc(STREAMS, sizeof *m.s, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (m.s == NULL) {
        m.s = heap_caps_calloc(STREAMS, sizeof *m.s, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (m.s == NULL) {
        ESP_LOGE(TAG, "no memory for the %u KB of stream buffers", (unsigned)(STREAMS * sizeof *m.s / 1024));
        atomic_store(&m.plan_ready, true); /* not running: nothing applies live */
        return ESP_ERR_NO_MEM;
    }
    mcast_quality_init(&m.qual, QUALITY_STEPS, (uint16_t)(CONFIG_HUB_MCAST_BITRATE / 1000),
                       (uint16_t)(CONFIG_HUB_MCAST_AIRTIME_LIMIT_PCT * 10));
    m.st.hub_feeds = MCAST_LIVE_FEEDS;
    m.st.streams_max = STREAMS;
    quality_stats();
    mcast_gov_init(&m.gov, (uint8_t)CONFIG_HUB_MCAST_LOAD_MARGIN_PCT);
    mcast_cost_init(&m.cost, ENC_SPLIT);
    mcast_cost_rule(&m.cost, m.gov.margin_pct, CONFIG_HUB_MCAST_ENC_CORE1_MAX); /* 2026-10-10: core 1 first */
    mcast_sound_init(&m.snd, SHARE_SLEEP);
#if CONFIG_HUB_MCAST_SHARE_SLEEP
    m.prev = heap_caps_calloc(STREAMS, sizeof *m.prev, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (m.prev == NULL) {
        m.prev = heap_caps_calloc(STREAMS, sizeof *m.prev, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (m.prev == NULL) {
        ESP_LOGE(TAG, "no memory for the followers' frames: sharing and sleeping off (every stream encodes)");
        m.snd.on = false;
    }
#endif
    m.st.share_sleep = m.snd.on;
    m.st.load_margin_pct = m.gov.margin_pct;

    /* Stream plan: broadcast i -> mcast.group[i], phone-only stream k -> group.p<k+1> (the default plan when a group
     * is unset). The enabled broadcasts must make a valid plan, as before; a phone-only stream whose group does not
     * fit beside them is left out (logged), never the broadcasts. Streams 9..16 only with the laptop input. */
    np_mcast_stream_t plan[SHOW_MAX_BROADCASTS];
    size_t n = 0;
    static mcast_live_stream_t v[STREAMS]; /* about 2 KB: not on the caller's stack (net_mcast_start runs once) */
    static uint32_t group[STREAMS];
    static uint16_t port[STREAMS];
    static bool want[STREAMS];
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        live_view(&m.prof, i, &v[i]);
        if (!v[i].enabled) {
            continue;
        }
        if (v[i].feed < 0) {
            ESP_LOGE(TAG, "stream %d \"%s\": board %c slot %u: %s - not streamed", i + 1, v[i].name, v[i].board,
                     v[i].slot, mcast_live_no_feed_why(v[i].board, v[i].slot));
            continue;
        }
        mcast_live_group(&m.prof, i, &group[i], &port[i]); /* a zeroed entry: the default plan's */
        plan[n].tag = m.prof.bcast[i].name;
        plan[n].group = group[i];
        plan[n].port = port[i];
        n++;
        want[i] = true;
        m.plan.streamed[i] = true;
        m.plan.group[i] = group[i];
        m.plan.port[i] = port[i];
    }
    np_mcast_status_t chk = np_mcast_check_plan(plan, n);
    if (n == 0 || chk != NP_MCAST_OK) {
        ESP_LOGE(TAG, "multicast plan rejected: %s", n ? np_mcast_status_str(chk) : "no enabled broadcast");
        memset(&m.plan.streamed, 0, sizeof m.plan.streamed);
        atomic_store(&m.plan_ready, true); /* not running: nothing applies live */
        return ESP_ERR_INVALID_ARG;
    }
    for (int i = MCAST_LIVE_PHONE0; i < STREAMS; i++) {
        live_view(&m.prof, i, &v[i]);
        if (!v[i].enabled) {
            continue;
        }
        mcast_live_group(&m.prof, i, &group[i], &port[i]);
        char line[160];
        mcast_live_start_line(i, &v[i], group[i], port[i], line, sizeof line);
        if (v[i].feed < 0 && !feedless_ok()) {
            ESP_LOGW(TAG, "%s: not streamed (no hub feed: streams 9..16 need the laptop input)", line);
            m.st.start_failed_all |= (uint16_t)(1u << i);
            continue;
        }
        np_mcast_status_t fit = mcast_live_fits(&m.plan, i, group[i], port[i]);
        if (fit != NP_MCAST_OK) {
            ESP_LOGE(TAG, "%s: not streamed (%s)", line, np_mcast_status_str(fit));
            m.st.start_failed_all |= (uint16_t)(1u << i);
            continue;
        }
        want[i] = true;
        m.plan.streamed[i] = true;
        m.plan.group[i] = group[i];
        m.plan.port[i] = port[i];
    }

    for (int i = 0; i < STREAMS; i++) {
        m.off.min_us[i] = UINT32_MAX;
        if (!want[i]) {
            continue;
        }
        char line[160];
        mcast_live_start_line(i, &v[i], group[i], port[i], line, sizeof line);
        if (stream_setup(i, &v[i], group[i], port[i]) != ESP_OK) { /* new random SSRC and seq on every boot */
            ESP_LOGE(TAG, "%s: Opus encoder open failed", line);
            m.plan.streamed[i] = false;
            if (i < MCAST_LIVE_PHONE0) {
                atomic_store(&m.plan_ready, true); /* not running: nothing applies live */
                return ESP_ERR_NO_MEM;
            }
            m.st.start_failed_all |= (uint16_t)(1u << i); /* a phone-only stream: the others go on */
            continue;
        }
        ESP_LOGI(TAG, "%s", line);
    }
    streams_stats();
#if BENCH
    bench_start();
#endif

    /* 8 channels x 170 ms: in PSRAM (both cores share the P4's cache); internal RAM only if there is no PSRAM. */
    /* With the encoder card registered (ADR-0035) twice that: every frame waits the card's budget in it. */
    const size_t ring_bytes = atomic_load(&s_enc.registered) ? 2u * RING_BYTES : RING_BYTES;
    uint8_t *ring_mem = heap_caps_malloc(ring_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ring_mem == NULL) {
        ring_mem = heap_caps_malloc(ring_bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (ring_mem == NULL) {
        ESP_LOGE(TAG, "no memory for the %u KB stream ring", (unsigned)(ring_bytes / 1024));
        atomic_store(&m.plan_ready, true); /* not running: nothing applies live */
        return ESP_ERR_NO_MEM;
    }
    audio_ring_init(&m.ring, ring_mem, ring_bytes);
    m.st.send_offset_nominal_us = send_offset_us(); /* + the card's budget once hub_enc registered (ADR-0035) */
    /* Live profile changes from here on (the sender task takes them once it runs; Ethernet bring-up may take
     * seconds); calls before this point are replaced by this profile. */
    atomic_store(&s_live_new, false);
    m.plan.running = true;
    atomic_store(&m.plan_ready, true);
    if (xTaskCreatePinnedToCore(net_task, "net_mcast", CONFIG_HUB_MCAST_TASK_STACK, NULL,
                                CONFIG_HUB_MCAST_TASK_PRIO, &m.task, 1) != pdPASS) {
        m.plan.running = false; /* a profile given meanwhile stays unread: no sender task */
        return ESP_ERR_NO_MEM;
    }
    if (atomic_load(&s_enc.registered)) { /* ADR-0035: the tap's block buffers, PSRAM */
        s_enc.b16 = heap_caps_malloc(TAP_BLOCK * FRAME_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        s_enc.w32 = heap_caps_malloc(TAP_BLOCK * CH * sizeof(int32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
#if STEREO_TAP
    if (atomic_load(&s_enc.registered) && s_enc.b16 != NULL) {
        s_enc.stereo_tap = true; /* (before the tap's first call) ADR-0036 S2: the wide block, plus the pairs */
        if (!audio_hub_add_stereo_stream_tap(tap32, NULL)) {
            s_enc.stereo_tap = false;
            ESP_LOGW(TAG, "stereo stream tap refused (no PSRAM?): the encoder card gets the wide tap, every stream "
                          "mono");
        }
    }
#endif
    if (s_enc.stereo_tap) {
        s_enc.wide = true; /* the wide stream tap's block (16 channels) and the stereo pairs after it */
    } else if (atomic_load(&s_enc.registered) && s_enc.b16 != NULL && audio_hub_add_wide_stream_tap(tap32, NULL)) {
        s_enc.wide = true; /* ADR-0035: 16 wide for the encoder card; the ring takes channels 0..7 in 16 bits */
    } else if (!audio_hub_add_stream_tap(tap, NULL)) { /* 8 wide: the broadcasts and the phone feeds (ADR-0019) */
        ESP_LOGE(TAG, "no free audio_hub stream tap");
        return ESP_ERR_NO_MEM;
    }
    m.st.running = true;
    if (QUALITY_STEPS) {
        ESP_LOGI(TAG, "%u stream(s), Opus CBR 20 ms " OPUS_APP_NAME " c%d at the plan's quality step (ADR-0025: 128 / 96 / "
                      "64 kbit/s, airtime limit %d %%), SAP %s every %d s, double send %s",
                 (unsigned)m.st.streams, CONFIG_HUB_MCAST_COMPLEXITY, CONFIG_HUB_MCAST_AIRTIME_LIMIT_PCT,
                 m.prof.mcast.sap ? "on" : "off", CONFIG_HUB_MCAST_SAP_PERIOD_S, m.prof.mcast.double_send ? "on" : "off");
    } else {
        ESP_LOGI(TAG, "%u stream(s), Opus %d bps CBR 20 ms " OPUS_APP_NAME " c%d (no quality steps), SAP %s every %d s, "
                      "double send %s",
                 (unsigned)m.st.streams, CONFIG_HUB_MCAST_BITRATE, CONFIG_HUB_MCAST_COMPLEXITY,
                 m.prof.mcast.sap ? "on" : "off", CONFIG_HUB_MCAST_SAP_PERIOD_S, m.prof.mcast.double_send ? "on" : "off");
    }
    return ESP_OK;
}

/* One venue value: NULL/"" -> the default; a page's scheme in lowercase; refused -> the default, false. */
static bool venue_value(np_venue_field_t f, const char *what, const char *in, const char *dflt, char *out,
                        size_t cap)
{
    if (in == NULL || in[0] == '\0') {
        strlcpy(out, dflt, cap);
        return true;
    }
    size_t len = strnlen(in, cap);
    if (len < cap) {
        memcpy(out, in, len + 1);
        if (f == NP_VENUE_URL) {
            size_t scheme = strncasecmp(out, "http://", 7) == 0 ? 4 : strncasecmp(out, "https://", 8) == 0 ? 5 : 0;
            for (size_t i = 0; i < scheme; i++) {
                out[i] = (char)tolower((unsigned char)out[i]);
            }
        }
        if (np_venue_ok(f, out, len)) {
            return true;
        }
    }
    ESP_LOGW(TAG, "venue %s \"%.*s%s\" not valid (docs/multicast.md \"Venue details\"): \"%s\" announced instead",
             what, (int)(len < 48 ? len : 48), in, len < 48 ? "" : "...", dflt);
    strlcpy(out, dflt, cap);
    return false;
}

esp_err_t net_mcast_set_venue(const char *wifi_name, const char *venue_name, const char *venue_url)
{
    venue_t v;
    bool ok_wifi = venue_value(NP_VENUE_WIFI, "Wi-Fi name", wifi_name, NP_VENUE_WIFI_DEFAULT, v.wifi, sizeof v.wifi);
    bool ok_name = venue_value(NP_VENUE_NAME, "name", venue_name, NP_VENUE_NAME_DEFAULT, v.name, sizeof v.name);
    bool ok_url = venue_value(NP_VENUE_URL, "page", venue_url, NP_VENUE_URL_DEFAULT, v.url, sizeof v.url);
    taskENTER_CRITICAL(&s_venue_lock);
    s_venue = v;
    taskEXIT_CRITICAL(&s_venue_lock);
    atomic_store(&s_venue_new, true); /* the sender task compares, rebuilds and announces if they changed */
    return ok_wifi && ok_name && ok_url ? ESP_OK : ESP_ERR_INVALID_ARG;
}

esp_err_t net_mcast_set_title(const char *title)
{
    mcast_title_t t;
    mcast_title_prepare(&t, title); /* cleaned here, in the caller's task; only the copy is under the lock */
    taskENTER_CRITICAL(&s_title_lock);
    s_title = t;
    taskEXIT_CRITICAL(&s_title_lock);
    atomic_store(&s_title_new, true); /* the sender task compares, rebuilds and announces if it changed */
    return ESP_OK;
}

esp_err_t net_mcast_set_direct(bool on, uint16_t max_copies, uint8_t frames)
{
    if (max_copies > CONFIG_HUB_MCAST_DIRECT_MAX_COPIES || frames > NP_DIRECT_MAX_FRAMES) {
        ESP_LOGW(TAG, "direct copies: cap %u (most %d) or %u frames per packet (most %d) not possible - unchanged",
                 (unsigned)max_copies, CONFIG_HUB_MCAST_DIRECT_MAX_COPIES, (unsigned)frames, NP_DIRECT_MAX_FRAMES);
        return ESP_ERR_INVALID_ARG;
    }
    taskENTER_CRITICAL(&s_direct_lock);
    s_direct = (direct_cfg_t){.on = on, .max_copies = max_copies, .frames = frames};
    taskEXIT_CRITICAL(&s_direct_lock);
    atomic_store(&s_direct_new, true); /* the sender task applies it with the next frame */
    return ESP_OK;
}

esp_err_t net_mcast_set_presentation(uint16_t t_ms)
{
    if (t_ms > NP_PRESENTATION_MAX_MS) {
        ESP_LOGW(TAG, "presentation time: T %u ms above %u - unchanged", (unsigned)t_ms, (unsigned)NP_PRESENTATION_MAX_MS);
        return ESP_ERR_INVALID_ARG;
    }
    atomic_store(&s_pres_t, t_ms);
    atomic_store(&s_pres_new, true); /* the sender task rebuilds and announces if P changed */
    return t_ms == 0 || presentation_p(t_ms) != 0 ? ESP_OK : ESP_ERR_INVALID_ARG;
}

esp_err_t net_mcast_set_air_rate(uint8_t mbps)
{
    if (mbps != 0 && !np_air_rate_ok(mbps)) {
        ESP_LOGW(TAG, "airtime guard: multicast rate %u Mbit/s is not an OFDM rate - unchanged", (unsigned)mbps);
        return ESP_ERR_INVALID_ARG;
    }
    atomic_store(&s_air_rate, mbps);
    atomic_store(&s_air_new, true); /* the sender task replans if the rate changed */
    return ESP_OK;
}

esp_err_t net_mcast_apply_profile(const show_profile_t *profile)
{
    if (profile == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!atomic_load(&m.plan_ready)) {
        return ESP_OK; /* before net_mcast_start(): the profile it is given is the start */
    }
#if CONFIG_HUB_MCAST_FORCE_ENABLE
    const bool enabled = true;
#else
    const bool enabled = profile->mcast.enabled;
#endif
    mcast_live_restart_t r;
    mcast_live_plan_t plan;
    taskENTER_CRITICAL(&s_live_lock);
    plan = m.plan; /* the sender task adds the streams it starts on air */
    taskEXIT_CRITICAL(&s_live_lock);
    const bool restart = mcast_live_restart(&plan, enabled, profile, &r);
    if (restart) {
        char line[160];
        mcast_live_restart_line(&r, line, sizeof line);
        ESP_LOGW(TAG, "phone streams: %s: applies at the next restart%s", line,
                 plan.running ? " (the rest applies now)" : "");
    }
    atomic_store(&s_live_restart, restart);
    if (plan.running) {
        taskENTER_CRITICAL(&s_live_lock);
        s_live = *profile;
        taskEXIT_CRITICAL(&s_live_lock);
        atomic_store(&s_live_new, true); /* the sender task compares and applies it with the next frame */
    }
    return restart ? ESP_ERR_INVALID_STATE : ESP_OK;
}

void net_mcast_get_stats(net_mcast_stats_t *out)
{
    *out = m.st;
    out->profile_restart = atomic_load(&s_live_restart);
    out->link_up = atomic_load(&m.link_up);
    out->ip_ok = atomic_load(&m.ip_ok);
    out->tap_overruns = atomic_load(&m.tap_overruns);
    out->late_blocks = m.late_blocks;
    out->dropped_blocks = out->tap_overruns + out->late_blocks;
    out->log_lines_lost = s_slog_lost;
}

size_t net_mcast_get_reports(hub_api_lsn_phone_t *out, size_t max, net_mcast_reports_t *c)
{
    const bool ready = atomic_load(&rp.ready);
    size_t n = 0;
    if (ready && out != NULL && max > 0) {
        n = mcast_reports_copy(&s_rpt, out, max, (uint32_t)(esp_timer_get_time() / 1000));
    }
    if (c != NULL) {
        memset(c, 0, sizeof *c);
        c->on = atomic_load(&rp.on);
        if (ready) {
            taskENTER_CRITICAL(&s_reports_lock);
            c->reports = s_rpt.reports;
            c->dropped = s_rpt.dropped;
            memcpy(c->sent, rp.sent, sizeof c->sent);
            taskEXIT_CRITICAL(&s_reports_lock);
        }
        c->rejected = atomic_load(&rp.rejected);
        c->now_ms = (uint32_t)(esp_timer_get_time() / 1000); /* after the copy: no phone's last_ms is later */
    }
    return n;
}

/* Captions on phones (ADR-0026): the callers' side. */

#if CONFIG_HUB_MCAST_CAPTIONS
/* Copy text of at most cap - 1 bytes, not cutting a UTF-8 character. */
static void cc_copy(char *dst, size_t cap, const char *src)
{
    size_t n = src != NULL ? strlen(src) : 0;
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && ((unsigned char)src[n] & 0xC0u) == 0x80u) {
            n--;
        }
    }
    if (n > 0) {
        memcpy(dst, src, n);
    }
    dst[n] = '\0';
}
#endif

esp_err_t net_mcast_caption_set(uint8_t session, const char *label, const uint8_t *list, size_t len,
                                net_mcast_caption_info_t *info)
{
    if (info != NULL) {
        memset(info, 0, sizeof *info);
    }
#if CONFIG_HUB_MCAST_CAPTIONS
    if (session < 1 || session > NET_MCAST_CAPTION_SESSIONS) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t *buf = NULL;
    if (list != NULL && len > 0) {
        np_caption_list_t li;
        int r = np_caption_list_check(list, len, &li);
        if (info != NULL) {
            info->error = li.error;
            info->offset = li.bad_offset;
            memcpy(info->lang, li.lang, sizeof info->lang);
            info->kind = li.kind;
            info->film = li.film;
            info->cues = li.count;
            info->bytes = li.size;
            info->pieces = li.pieces;
            info->hash = li.hash;
        }
        if (r != 0) {
            ESP_LOGW(TAG, "captions: session %u: list refused: %s at byte %" PRIu32 " (docs/multicast.md \"The cue "
                          "list\")",
                     (unsigned)session, np_caption_error_name(li.error), li.bad_offset);
            return ESP_ERR_INVALID_ARG;
        }
        buf = heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (buf == NULL) {
            buf = malloc(len);
        }
        if (buf == NULL) {
            ESP_LOGW(TAG, "captions: session %u: no memory for %u bytes", (unsigned)session, (unsigned)len);
            return ESP_ERR_NO_MEM;
        }
        memcpy(buf, list, len);
    }
    char lab[NP_TITLE_MAX + 1];
    cc_copy(lab, sizeof lab, label);
    uint8_t *old;
    taskENTER_CRITICAL(&s_cc_lock);
    cc_pending_t *p = &s_cc_pending[session - 1];
    old = p->buf; /* a list given before and not taken yet: replaced */
    p->set = buf != NULL;
    p->buf = buf;
    p->len = buf != NULL ? len : 0;
    memcpy(p->label, lab, sizeof lab);
    s_cc_pending_mask |= (uint8_t)(1u << (session - 1));
    taskEXIT_CRITICAL(&s_cc_lock);
    free(old);
    atomic_store(&s_cc_new, true);
    return ESP_OK;
#else
    (void)session, (void)label, (void)list, (void)len;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t net_mcast_caption_position(const net_mcast_caption_report_t *r)
{
#if CONFIG_HUB_MCAST_CAPTIONS
    if (r == NULL || r->state > NP_CAPTION_PAUSED || r->reason > NP_CAPTION_REASON_STOP ||
        r->rate > NP_CAPTION_RATE_MAX || (r->state != NP_CAPTION_STOPPED && r->film == 0)) {
        return ESP_ERR_INVALID_ARG;
    }
    taskENTER_CRITICAL(&s_cc_lock);
    const uint8_t keep = s_cc_report_new && r->reason == NP_CAPTION_REASON_TICK ? s_cc_report.reason
                                                                                 : r->reason;
    s_cc_report = *r;
    s_cc_report.reason = keep; /* an event not taken yet is not lost to the tick after it */
    s_cc_report_new = true;
    taskEXIT_CRITICAL(&s_cc_lock);
    atomic_store(&s_cc_new, true);
    return ESP_OK;
#else
    (void)r;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t net_mcast_caption_live(const char *lang, const char *label, uint8_t kind, const char *speaker,
                                 const char *line1, const char *line2, uint32_t show_ms)
{
#if CONFIG_HUB_MCAST_CAPTIONS
    cc_live_req_t q = {.kind = kind, .show_ms = show_ms, .clear = line1 == NULL || line1[0] == '\0'};
    if (lang == NULL || strlen(lang) != 3) {
        return ESP_ERR_INVALID_ARG;
    }
    memcpy(q.lang, lang, 4);
    if ((speaker != NULL && strlen(speaker) > NP_CAPTION_SPEAKER_MAX) ||
        (line1 != NULL && strlen(line1) > NP_CAPTION_LINE_MAX) || (line2 != NULL && strlen(line2) > NP_CAPTION_LINE_MAX)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!q.clear) {
        cc_copy(q.speaker, sizeof q.speaker, speaker);
        cc_copy(q.line1, sizeof q.line1, line1);
        cc_copy(q.line2, sizeof q.line2, line2);
    }
    /* the rules of a live cue (text, kind, show_ms) checked here, so the caller hears of a refusal */
    np_caption_msg_t m1 = {.type = NP_CAPTION_LIVE, .session = 1, .id = 1, .show_ms = show_ms,
                           .flags = q.clear ? NP_CAPTION_FLAG_CLEAR : 0,
                           .cue = {.kind = kind, .speaker = q.speaker, .line1 = q.line1, .line2 = q.line2,
                                   .speaker_len = (uint8_t)strlen(q.speaker), .line1_len = (uint8_t)strlen(q.line1),
                                   .line2_len = (uint8_t)strlen(q.line2)}};
    uint8_t probe[NP_CAPTION_LIVE_MAX_LEN];
    for (int i = 0; i < 3; i++) {
        if (lang[i] < 'a' || lang[i] > 'z') {
            return ESP_ERR_INVALID_ARG;
        }
    }
    if (np_caption_msg_build(&m1, probe, sizeof probe) <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    cc_copy(q.label, sizeof q.label, label);
    esp_err_t err = ESP_OK;
    taskENTER_CRITICAL(&s_cc_lock);
    if (s_cc_live_w - s_cc_live_r < CC_LIVE_QUEUE) {
        s_cc_live[s_cc_live_w % CC_LIVE_QUEUE] = q;
        s_cc_live_w++;
    } else {
        err = ESP_ERR_NO_MEM;
    }
    taskEXIT_CRITICAL(&s_cc_lock);
    atomic_store(&s_cc_new, true);
    return err;
#else
    (void)lang, (void)label, (void)kind, (void)speaker, (void)line1, (void)line2, (void)show_ms;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t net_mcast_set_laptop(bool on, uint8_t hub_encode_max)
{
#if CONFIG_HUB_MCAST_LAPTOP
    if (hub_encode_max > MCAST_LIVE_FEEDS) {
        ESP_LOGW(TAG, "laptop input: K %u above %d - unchanged", (unsigned)hub_encode_max, MCAST_LIVE_FEEDS);
        return ESP_ERR_INVALID_ARG;
    }
    taskENTER_CRITICAL(&s_laptop_lock);
    s_laptop_cfg.on = on;
    s_laptop_cfg.k = hub_encode_max ? hub_encode_max : CONFIG_HUB_MCAST_HUB_ENCODE_MAX;
    taskEXIT_CRITICAL(&s_laptop_lock);
    return ESP_OK; /* taken at the start, or with the next profile (between films): never in the middle of a film */
#else
    (void)on;
    (void)hub_encode_max;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t net_mcast_get_laptop_input(net_mcast_laptop_input_t *out)
{
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof *out);
#if CONFIG_HUB_MCAST_LAPTOP
    if (atomic_load(&s_laptop_running)) {
        out->on = true;
        out->port = CONFIG_HUB_MCAST_LAPTOP_PORT;
        memcpy(out->key, s_laptop_key, sizeof out->key); /* written once before the port opened */
        out->hub_encode_max = m.st.hub_encode_max;
        return ESP_OK;
    }
#endif
    return ESP_ERR_INVALID_STATE;
}

/* ------------------------------------------------------------------------- */
/* Encoder-card streams (ADR-0035): hub_enc's calls                            */
/* ------------------------------------------------------------------------- */

esp_err_t net_mcast_enc_register(const net_mcast_enc_source_t *src)
{
    if (src == NULL || src->block == NULL || src->lookahead > NP_LAPTOP_LOOKAHEAD_MAX || src->budget_us > 200000u) {
        return ESP_ERR_INVALID_ARG;
    }
    if (m.task != NULL || atomic_load(&m.plan_ready) || atomic_load(&s_enc.registered)) {
        ESP_LOGE(TAG, "encoder card: registration refused (after net_mcast_start, or a second one)");
        return ESP_ERR_INVALID_STATE;
    }
    enc_in_t *inbox = heap_caps_calloc(ENC_INBOX, sizeof *inbox, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    mcast_laptop_queue_t *q = heap_caps_calloc(STREAMS, sizeof *q, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    const esp_timer_create_args_t ta = {.callback = enc_timer_cb, .name = "mcast_enc"};
    const esp_timer_create_args_t tr = {.callback = enc_ripe_cb, .name = "mcast_ripe"};
    if (inbox == NULL || q == NULL || esp_timer_create(&ta, &ex.timer) != ESP_OK) {
        heap_caps_free(inbox);
        heap_caps_free(q);
        ESP_LOGE(TAG, "encoder card: no memory for its frames (%u KB of PSRAM)",
                 (unsigned)((ENC_INBOX * sizeof *inbox + STREAMS * sizeof *q) / 1024));
        return ESP_ERR_NO_MEM;
    }
    if (esp_timer_create(&tr, &ex.ripe) != ESP_OK) {
        esp_timer_delete(ex.timer);
        heap_caps_free(inbox);
        heap_caps_free(q);
        return ESP_ERR_NO_MEM;
    }
    for (int i = 0; i < STREAMS; i++) {
        mcast_laptop_queue_init(&q[i]);
        s_enc.chan[i] = NET_MCAST_ENC_NO_CHANNEL;
    }
    mcast_enc_hist_init(&s_enc.hist);
    s_enc.inbox = inbox;
    ex.q = q;
    s_enc.block = src->block;
    s_enc.ctx = src->ctx;
    strlcpy(s_enc.name, src->name != NULL && src->name[0] ? src->name : "encoder", sizeof s_enc.name);
    s_enc.lookahead = src->lookahead ? src->lookahead
                                     : (uint16_t)((uint64_t)NET_MCAST_OPUS_LOOKAHEAD_US * RATE / 1000000u);
    s_enc.budget_us = src->budget_us ? src->budget_us : NET_MCAST_ENC_BUDGET_US;
    s_enc.extra_us = s_enc.budget_us;
    atomic_store(&s_enc.qual, NET_MCAST_ENC_KBPS << 8 | NET_MCAST_ENC_COMPLEXITY);
    atomic_store(&s_enc.registered, true); /* last: net_mcast_start() and the tap read the rest after it */
    ESP_LOGI(TAG, "encoder card: %s registered (budget %" PRIu32 " us, lookahead %u samples)", s_enc.name,
             s_enc.budget_us, (unsigned)s_enc.lookahead);
    return ESP_OK;
}

esp_err_t net_mcast_enc_unregister(void)
{
    if (!atomic_load(&s_enc.registered) || !atomic_load(&s_enc.feed)) {
        return ESP_ERR_INVALID_STATE;
    }
    atomic_store(&s_enc.feed, false);
    while (atomic_load(&s_enc.in_block) != 0) {
        vTaskDelay(1); /* a block callback runs: at most one block */
    }
    atomic_store(&s_enc.unreg_new, true);
    if (m.task) {
        xTaskNotifyGive(m.task);
    }
    return ESP_OK;
}

esp_err_t net_mcast_enc_set_link(const net_mcast_enc_link_t *l)
{
    if (l == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!atomic_load(&s_enc.registered)) {
        return ESP_ERR_INVALID_STATE;
    }
    taskENTER_CRITICAL(&s_enc_lock);
    s_enc.link = *l;
    taskEXIT_CRITICAL(&s_enc_lock);
    atomic_store(&s_enc.link_new, true);
    if (m.task) {
        xTaskNotifyGive(m.task);
    }
    return ESP_OK;
}

esp_err_t net_mcast_enc_frames(const net_mcast_enc_frame_t *f, size_t n)
{
    if (f == NULL && n > 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!atomic_load(&s_enc.registered) || !atomic_load(&s_enc.feed) || s_enc.inbox == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (atomic_exchange(&s_enc.in_busy, true)) {
        atomic_fetch_add(&s_enc.in_dropped, (unsigned)n); /* a second writer at once: one writer by the contract */
        return ESP_OK;
    }
    unsigned w = atomic_load_explicit(&s_enc.in_w, memory_order_relaxed);
    const unsigned r = atomic_load_explicit(&s_enc.in_r, memory_order_acquire);
    for (size_t k = 0; k < n; k++) {
        if (w - r >= ENC_INBOX) {
            atomic_fetch_add(&s_enc.in_dropped, (unsigned)(n - k));
            break;
        }
        enc_in_t *e = &s_enc.inbox[w % ENC_INBOX];
        const uint16_t len = f[k].len <= NET_MCAST_ENC_PAYLOAD_MAX ? f[k].len : 0u; /* 0: dropped as malformed */
        e->stream = f[k].stream;
        e->flags = f[k].flags;
        e->len = f[k].data != NULL ? len : 0u;
        e->pos = f[k].pos;
        if (e->len) {
            memcpy(e->data, f[k].data, e->len);
        }
        w++;
    }
    atomic_store_explicit(&s_enc.in_w, w, memory_order_release);
    atomic_store(&s_enc.in_busy, false);
    if (m.task) {
        xTaskNotifyGive(m.task);
    }
    return ESP_OK;
}
