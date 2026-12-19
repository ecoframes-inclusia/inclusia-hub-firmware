/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of hub_ctl's stereo and roles (src/hub_ctl_stereo.c; control-api.md "Stereo, the hub's id and the line out",
 * "Each version's role and the film's original language", "The plan rule in show mode"; ADR-0036 S2), and the Show
 * Player's plan against the same keys in a profile file: tools/ui_sim/profiles/kit_one_s31_16.ini, the bench's show
 * profile, with stereo keys the way each path writes them. A plan goes in as a profile (profile_save + profile_apply): the
 * same parser, the same take_profile_locked() (routes, map, net_mcast_apply_profile) as a profile at the start, so what
 * can differ is the guard on the way and the map afterwards. 2026-11-02.
 */
#include <stdio.h>
#include <string.h>

#include "enc_link.h"
#include "hub_api.h"
#include "hub_ctl_stereo.h"
#include "show_profile.h"
#include "unity.h"

#define KIT_FILE "tools/ui_sim/profiles/kit_one_s31_16.ini"
#define TDM_SLOTS 4 /* the show line's buses (s31tdm) */

static char s_text[16384];

/* The kit's profile, with CRs removed. */
static size_t read_kit(void)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", SHOW_PROFILE_REPO_DIR, KIT_FILE);
    FILE *f = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL_MESSAGE(f, path);
    const size_t n = fread(s_text, 1, sizeof s_text - 1, f);
    fclose(f);
    size_t w = 0;
    for (size_t r = 0; r < n; r++) {
        if (s_text[r] != '\r') {
            s_text[w++] = s_text[r];
        }
    }
    s_text[w] = '\0';
    return w;
}

/* Sets `line` in `section`, right under its header (a key anywhere in its section reads the same). */
static void add_key(const char *section, const char *line)
{
    static char rest[sizeof s_text];
    char *at = strstr(s_text, section);
    TEST_ASSERT_NOT_NULL_MESSAGE(at, section);
    at += strlen(section);
    TEST_ASSERT_EQUAL_CHAR('\n', *at);
    at++;
    snprintf(rest, sizeof rest, "%s", at);
    snprintf(at, sizeof s_text - (size_t)(at - s_text), "%s\n%s", line, rest);
}

static void parse(show_profile_t *p)
{
    show_parse_result_t res;
    TEST_ASSERT_TRUE_MESSAGE(show_profile_parse(s_text, strlen(s_text), p, &res), res.message);
    TEST_ASSERT_EQUAL_UINT(0, res.warnings);
    TEST_ASSERT_EQUAL_UINT8(16, p->input_channels);
    char err[96];
    TEST_ASSERT_TRUE_MESSAGE(show_profile_check_slots(p, TDM_SLOTS, err, sizeof err), err);
}

/* The two stereo phone streams of the plan: [phone.1] on USB 5+6 and [phone.3] on USB 7+8; the next place stays empty. */
static void add_stereo_plan(void)
{
    add_key("[phone.1]", "mix_with = 5");
    add_key("[phone.1]", "stereo = 1");
    add_key("[phone.2]", "enabled = false");
    add_key("[phone.3]", "mix_with = 7");
    add_key("[phone.3]", "stereo = 1");
    add_key("[phone.4]", "enabled = false");
}

/* What hub_ctl makes live of a profile: its routes, then the map with them (hub_ctl_init() and take_profile_locked()). */
static void live_map_of(const show_profile_t *p, router_map_t *m)
{
    hub_api_route_t routes[SHOW_MAX_BROADCASTS];
    hub_api_profile_routes_slots(p, p->input_channels, TDM_SLOTS, routes);
    memset(m, 0, sizeof *m);
    TEST_ASSERT_TRUE(hub_api_build_map_slots(p, p->input_channels, TDM_SLOTS, routes, m));
}

static void assert_stereo_plan_map(const router_map_t *m)
{
    TEST_ASSERT_TRUE(m->phone_stereo[0]);
    TEST_ASSERT_FALSE(m->phone_stereo[1]);
    TEST_ASSERT_TRUE(m->phone_stereo[2]);
    TEST_ASSERT_FALSE(m->phone_stereo[3]);
    TEST_ASSERT_FALSE(m->phone_stereo[4]);
}

static void test_limit_is_the_hubs_not_the_plans(void)
{
    /* no room known: net_mcast's stereo_cap */
    TEST_ASSERT_EQUAL_UINT(0, hub_ctl_stereo_limit(0, 0, 18));
    TEST_ASSERT_EQUAL_UINT(2, hub_ctl_stereo_limit(2, 0, 18));
    TEST_ASSERT_EQUAL_UINT(8, hub_ctl_stereo_limit(8, 0, 0));
    TEST_ASSERT_EQUAL_UINT(16, hub_ctl_stereo_limit(200, 0, 18)); /* the field holds at most every stream */
    /* the room rule at K 1.8, room 9.0: 0 of 16 streams, but a plan of 8 can have 8 (docs/p4-enc.md section 12) */
    TEST_ASSERT_EQUAL_UINT(0, enc_link_stereo_fit(16, 18, 90, ENC_LINK_MAX_CHANNELS));
    TEST_ASSERT_EQUAL_UINT(8, hub_ctl_stereo_limit(0, 90, 18));
    TEST_ASSERT_EQUAL_UINT(8, hub_ctl_stereo_limit(2, 90, 18)); /* whatever the plan on the hub leaves now */
    /* a dearer K: fewer, and never more than the fit of some plan */
    const unsigned dear = hub_ctl_stereo_limit(0, 90, 40);
    TEST_ASSERT_TRUE(dear >= 1 && dear < 8);
    TEST_ASSERT_EQUAL_UINT(dear, enc_link_stereo_fit(dear, 40, 90, ENC_LINK_MAX_CHANNELS));
    TEST_ASSERT_TRUE(enc_link_stereo_fit(ENC_LINK_STEREO_MAX, 40, 90, ENC_LINK_MAX_CHANNELS) < dear); /* n = 8 is not it */
    for (unsigned n = 1; n <= ENC_LINK_MAX_CHANNELS; n++) {
        TEST_ASSERT_TRUE(enc_link_stereo_fit(n, 40, 90, ENC_LINK_MAX_CHANNELS) <= dear);
        TEST_ASSERT_TRUE(enc_link_stereo_fit(n, 18, 90, ENC_LINK_MAX_CHANNELS) <= 8);
    }
}

static void test_stereo_from_stats(void)
{
    static net_mcast_stats_t st;
    memset(&st, 0, sizeof st);
    hub_api_stereo_t s;
    char text[96];

    /* A build without the stereo code: mono, whatever the other fields say */
    st.stereo_cap = 4;
    st.channels_all[0] = 2;
    memset(&s, 0xa5, sizeof s);
    hub_ctl_stereo_of(&st, &s);
    TEST_ASSERT_EQUAL_UINT8(0, s.cap.phone_streams);
    TEST_ASSERT_EQUAL_UINT8(1, s.channels[0]);
    TEST_ASSERT_EQUAL_STRING("This firmware sends every version in mono.", hub_api_stereo_text(&s.cap, text, sizeof text));

    /* The stereo build: no card adopted: 0 */
    memset(&st, 0, sizeof st);
    st.stereo_build = true;
    hub_ctl_stereo_of(&st, &s);
    TEST_ASSERT_EQUAL_UINT8(0, s.cap.phone_streams);

    /* A card with a fixed stereo_max; the streams: not sent, mono, stereo */
    st.stereo_cap = 2;
    st.stereo_cost_x10 = 18;
    st.channels_all[0] = 1;
    st.channels_all[4] = 2;
    st.channels_all[6] = 2;
    st.channels_all[15] = 0;
    memset(&s, 0xa5, sizeof s);
    hub_ctl_stereo_of(&st, &s);
    TEST_ASSERT_EQUAL_UINT8(2, s.cap.phone_streams);
    for (int i = 0; i < HUB_API_STREAMS_ALL; i++) {
        TEST_ASSERT_EQUAL_UINT8(i == 4 || i == 6 ? 2 : 1, s.channels[i]);
    }
    TEST_ASSERT_EQUAL_STRING("Stereo: up to 2 phone streams; Auracast in mono.",
                             hub_api_stereo_text(&s.cap, text, sizeof text));

    /* Auracast stays mono until S3 */
    TEST_ASSERT_EQUAL_UINT8(0, s.cap.broadcasts);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        TEST_ASSERT_FALSE(s.air_stereo[i]);
    }

#ifdef NET_MCAST_STEREO_ROOM
    /* The kit's show: the encoder's room, 16 mono streams on: the cap now is 0, the hub's limit 8 */
    memset(&st, 0, sizeof st);
    st.stereo_build = true;
    st.stereo_cap = 0;
    st.stereo_cost_x10 = 18;
    st.encoder_stereo_room_x10 = 90;
    hub_ctl_stereo_of(&st, &s);
    TEST_ASSERT_EQUAL_UINT8(8, s.cap.phone_streams);

    /* Why a stream announced stereo goes mono: net_mcast's word for that stream; a number outside reads none */
    st.mono_reason_all[4] = NET_MCAST_MONO_CARD_FULL;
    st.mono_reason_all[8] = NET_MCAST_MONO_HUB_ENCODER;
    st.mono_reason_all[9] = 200;
    hub_ctl_stereo_of(&st, &s);
    TEST_ASSERT_EQUAL_STRING("card_full", hub_api_mono_reason_name(s.mono_reason[4]));
    TEST_ASSERT_EQUAL_STRING("hub_encoder", hub_api_mono_reason_name(s.mono_reason[8]));
    TEST_ASSERT_EQUAL_UINT8(HUB_API_MONO_NONE, s.mono_reason[9]);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_MONO_NONE, s.mono_reason[0]);
#endif
}

/* measurements/hub-audio-2026-11-02.md step 4, card off, mpv alone: s1 and s2 send, s3 s4 s5 s7 shed, s9..s16 ended,
 * while the stats' sources said only s1 "hub": status.plan said 1 phone stream, multicast s2 off */
static void test_sources_true_to_what_is_sent(void)
{
    static net_mcast_stats_t st;
    memset(&st, 0, sizeof st);
    hub_api_stream_src_t all[HUB_API_STREAMS_ALL];
    st.source_all[0] = HUB_API_SOURCE_HUB; /* the rest stale: off */
    st.sent_all = 0x0003u;
    st.paused_all = 0x005Cu;
    st.encoder_ended = 0xFF00u;
    hub_ctl_sources_of(&st, all);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_SOURCE_HUB, all[0].source);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_SOURCE_HUB, all[1].source);
    for (int i = 2; i < HUB_API_STREAMS_ALL; i++) {
        TEST_ASSERT_EQUAL_UINT8(HUB_API_SOURCE_OFF, all[i].source);
    }
    hub_api_plan_t plan;
    hub_api_plan_card_t card;
    hub_api_plan_count_card(all, HUB_API_STREAMS_ALL, &plan, &card);
    TEST_ASSERT_EQUAL_UINT8(2, plan.streams);
    TEST_ASSERT_EQUAL_UINT8(2, plan.hub_encoded);
    TEST_ASSERT_EQUAL_UINT8(0, card.card_encoded);

    /* shed while the role still says hub: not sent, so off, and it no longer counts */
    memset(&st, 0, sizeof st);
    st.source_all[2] = HUB_API_SOURCE_HUB;
    st.health_all[2] = HUB_API_HEALTH_OVERLOAD;
    st.paused_all = 0x0004u;
    hub_ctl_sources_of(&st, all);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_SOURCE_OFF, all[2].source);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_HEALTH_OK, all[2].health);

    /* an ended stream stays off even if its bit says sent */
    memset(&st, 0, sizeof st);
    st.sent_all = 0x0100u;
    st.encoder_ended = 0x0100u;
    hub_ctl_sources_of(&st, all);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_SOURCE_OFF, all[8].source);

    /* the other sources and every health as reported: the card, the laptop, a quiet laptop stream */
    memset(&st, 0, sizeof st);
    st.source_all[0] = HUB_API_SOURCE_ENCODER;
    st.health_all[0] = HUB_API_HEALTH_LATE;
    st.source_all[1] = HUB_API_SOURCE_LAPTOP;
    st.health_all[1] = HUB_API_HEALTH_OVERLOAD;
    st.source_all[2] = HUB_API_SOURCE_NONE;
    st.health_all[2] = HUB_API_HEALTH_MISSING;
    st.source_all[3] = HUB_API_SOURCE_HUB;
    st.health_all[3] = HUB_API_HEALTH_OVERLOAD;
    st.sent_all = 0x000Bu; /* not stream 3: the quiet one */
    hub_ctl_sources_of(&st, all);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_SOURCE_ENCODER, all[0].source);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_HEALTH_LATE, all[0].health);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_SOURCE_LAPTOP, all[1].source);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_SOURCE_NONE, all[2].source);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_HEALTH_MISSING, all[2].health);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_SOURCE_HUB, all[3].source);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_HEALTH_OVERLOAD, all[3].health);

    /* nothing running: every stream off */
    memset(&st, 0, sizeof st);
    hub_ctl_sources_of(&st, all);
    hub_api_plan_count_card(all, HUB_API_STREAMS_ALL, &plan, &card);
    TEST_ASSERT_EQUAL_UINT8(0, plan.streams);
}

/* status.change_count's signature from net_mcast's stats: what a screen shows moves it, what ticks does not */
static void test_change_in_of_stats(void)
{
    static net_mcast_stats_t st;
    memset(&st, 0, sizeof st);
    hub_api_change_in_t in;
    memset(&in, 0, sizeof in);
    hub_ctl_change_in_of(&st, &in);
    const uint32_t base = hub_api_change_sig(&in);

    /* the counters of a film running: no move */
    st.packets_all[0] = 123456;
    st.send_errors_all[1] = 7;
    st.encoder_late[3] = 9;
    st.encoder_packets[3] = 99;
    st.direct_all[2] = 40;
    st.frames_lost = 3;
    st.sound_all[1] = 2;
    st.load_cycle_pct = 73;
    st.encoder_load_permille = 700;
    hub_ctl_change_in_of(&st, &in);
    TEST_ASSERT_EQUAL_UINT32(base, hub_api_change_sig(&in));

    /* the card goes: its streams end, the state moves */
    st.encoder_losses = 1;
    st.encoder_registered = true;
    hub_ctl_change_in_of(&st, &in);
    const uint32_t lost = hub_api_change_sig(&in);
    TEST_ASSERT_NOT_EQUAL(base, lost);
    st.encoder_ended = 0xFF00u;
    hub_ctl_change_in_of(&st, &in);
    TEST_ASSERT_NOT_EQUAL(lost, hub_api_change_sig(&in));
    const uint32_t ended = hub_api_change_sig(&in);
    /* the governor sheds a stream */
    st.paused_all = 4u;
    hub_ctl_change_in_of(&st, &in);
    TEST_ASSERT_NOT_EQUAL(ended, hub_api_change_sig(&in));
    /* a stream's source, its health */
    const uint32_t shed = hub_api_change_sig(&in);
    st.source_all[1] = 1;
    hub_ctl_change_in_of(&st, &in);
    TEST_ASSERT_NOT_EQUAL(shed, hub_api_change_sig(&in));
    const uint32_t src = hub_api_change_sig(&in);
    st.health_all[15] = 2;
    hub_ctl_change_in_of(&st, &in);
    TEST_ASSERT_NOT_EQUAL(src, hub_api_change_sig(&in));
}

static void test_roles_of_profile(void)
{
    static show_profile_t p;
    hub_api_roles_t r;
    read_kit();
    parse(&p);
    hub_ctl_roles_of(&p, &r);
    for (int i = 0; i < HUB_API_STREAMS_ALL; i++) {
        TEST_ASSERT_EQUAL_UINT8(HUB_API_ROLE_UNKNOWN, r.role[i]);
    }
    TEST_ASSERT_EQUAL_STRING("", r.original_lang);

    add_key("[show]", "original_lang = el");
    add_key("[broadcast.1]", "role = original");
    add_key("[broadcast.3]", "role = ad");
    add_key("[phone.1]", "role = hoh");
    add_key("[phone.12]", "role = spoken");
    parse(&p);
    hub_ctl_roles_of(&p, &r);
    TEST_ASSERT_EQUAL_STRING("ell", r.original_lang); /* normalised by the parser */
    TEST_ASSERT_EQUAL_UINT8(HUB_API_ROLE_ORIGINAL, r.role[0]);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_ROLE_UNKNOWN, r.role[1]);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_ROLE_AD, r.role[2]);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_ROLE_HOH, r.role[4]);   /* [phone.1] = stream 5 */
    TEST_ASSERT_EQUAL_UINT8(HUB_API_ROLE_SPOKEN, r.role[15]); /* [phone.12] = stream 16 */
    TEST_ASSERT_EQUAL_STRING("spoken", hub_api_role_name(r.role[15]));

    p.phone[0].role = 200; /* validate() refuses it: never a name the contract does not have */
    hub_ctl_roles_of(&p, &r);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_ROLE_UNKNOWN, r.role[4]);
}

/* (Task of 2026-11-02, step 3) The plan pushed by the Show Player = the profile keys the bench ran at the start. */
static void test_plan_applied_as_the_profile_keys(void)
{
    static show_profile_t mono, plan, boot, again;
    static router_map_t map_plan, map_boot;
    unsigned restarts = 0xFFu;

    read_kit();
    parse(&mono);
    add_stereo_plan();
    parse(&plan);

    /* (a) the file at the start, written by a person: other key order, the same show */
    read_kit();
    add_key("[phone.4]", "enabled = false");
    add_key("[phone.3]", "stereo = 1");
    add_key("[phone.3]", "mix_with = 7");
    add_key("[phone.2]", "enabled = false");
    add_key("[phone.1]", "stereo = 1");
    add_key("[phone.1]", "mix_with = 5");
    parse(&boot);

    /* the map a plan makes live is the one the same keys make at the start, with the phones' pairs */
    live_map_of(&plan, &map_plan);
    live_map_of(&boot, &map_boot);
    TEST_ASSERT_EQUAL_MEMORY(&map_boot, &map_plan, sizeof map_boot);
    assert_stereo_plan_map(&map_plan);

    /* the versions' fields are what status writes for both */
    TEST_ASSERT_EQUAL_INT(5, hub_api_version_right(plan.phone[0].stereo, plan.phone[0].usb_channel, plan.phone[0].mix,
                                                   plan.phone[0].mix_with));
    TEST_ASSERT_EQUAL_INT(7, hub_api_version_right(plan.phone[2].stereo, plan.phone[2].usb_channel, plan.phone[2].mix,
                                                   plan.phone[2].mix_with));
    TEST_ASSERT_EQUAL_INT(-1, hub_api_version_right(plan.phone[4].stereo, plan.phone[4].usb_channel, plan.phone[4].mix,
                                                    plan.phone[4].mix_with));
    TEST_ASSERT_EQUAL_UINT(0, hub_api_profile_impact(&boot, &plan, 16, &restarts));
    TEST_ASSERT_EQUAL_UINT(0, restarts);

    /* the guard on the way: no broadcast restarts, no audio question, only phone streams */
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_PHONE, hub_api_profile_impact(&mono, &plan, 16, &restarts));
    TEST_ASSERT_EQUAL_UINT(0, restarts);
    TEST_ASSERT_EQUAL_UINT((1u << 0) | (1u << 1) | (1u << 2) | (1u << 3), hub_api_profile_phone_changes(&mono, &plan));

    /* in show mode: taken between films as the plan, and back to mono the same way */
    TEST_ASSERT_TRUE(hub_api_profile_plan_only(&mono, &plan, 16));
    TEST_ASSERT_TRUE(hub_api_profile_plan_only(&plan, &mono, 16));
    TEST_ASSERT_FALSE(hub_api_profile_names_only(&mono, &plan, 16));
    TEST_ASSERT_EQUAL_STRING("plan", hub_api_show_taken_rule(&mono, &plan, 16));

    /* the file the hub keeps (profile.ini) reads back as the same plan */
    static char saved[sizeof s_text];
    const int n = show_profile_serialize(&plan, saved, sizeof saved);
    TEST_ASSERT_TRUE(n > 0 && n < 8192); /* HUB_STORAGE_PROFILE_MAX_BYTES */
    show_parse_result_t res;
    TEST_ASSERT_TRUE_MESSAGE(show_profile_parse(saved, (size_t)n, &again, &res), res.message);
    TEST_ASSERT_EQUAL_UINT(0, hub_api_profile_impact(&plan, &again, 16, NULL));
    TEST_ASSERT_TRUE(again.phone[0].stereo);
    TEST_ASSERT_EQUAL_UINT8(5, again.phone[0].mix_with);
}

static void test_applies_of_stereo_and_roles(void)
{
    static show_profile_t mono, b;
    unsigned restarts = 0xFFu;
    read_kit();
    parse(&mono);

    /* roles and the film's language: nothing heard, no question, with the names in show mode */
    b = mono;
    b.phone[0].role = SHOW_ROLE_AD;
    b.bcast[1].role = SHOW_ROLE_DUB;
    strcpy(b.original_lang, "eng");
    const unsigned live = hub_api_profile_impact(&mono, &b, 16, &restarts);
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_LIVE, live);
    TEST_ASSERT_EQUAL_UINT(0, live & HUB_API_IMPACT_HEARD);
    TEST_ASSERT_EQUAL_UINT(0, restarts);
    TEST_ASSERT_EQUAL_UINT(0, hub_api_profile_phone_changes(&mono, &b));
    TEST_ASSERT_TRUE(hub_api_profile_names_only(&mono, &b, 16));
    TEST_ASSERT_EQUAL_STRING("names", hub_api_show_taken_rule(&mono, &b, 16));

    /* a phone stream that is already the pair's mix: only the flag, `phone` */
    b = mono;
    b.phone[0].mix = true;
    b.phone[0].mix_with = 5;
    b.phone[1].enabled = false;
    static show_profile_t c;
    c = b;
    c.phone[0].stereo = true;
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_PHONE, hub_api_profile_impact(&b, &c, 16, NULL));
    TEST_ASSERT_EQUAL_UINT(1u << 0, hub_api_profile_phone_changes(&b, &c));
    TEST_ASSERT_TRUE(hub_api_profile_plan_only(&b, &c, 16));

    /* the mix of another channel to the pair is a route change besides: refused as any */
    c = b;
    c.phone[0].mix_with = 7;
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_AUDIO, hub_api_profile_impact(&b, &c, 16, NULL));
    TEST_ASSERT_FALSE(hub_api_profile_plan_only(&b, &c, 16));
    c.phone[0].usb_channel = 6; /* the left moves: not this flip */
    c.phone[0].mix_with = 7;
    c.phone[0].stereo = true;
    TEST_ASSERT_TRUE((hub_api_profile_impact(&b, &c, 16, NULL) & HUB_API_IMPACT_AUDIO) != 0);
    TEST_ASSERT_FALSE(hub_api_profile_plan_only(&b, &c, 16));

    /* a broadcast under layout A: its phone stream and its slot's mix, no restart; between films */
    b = mono;
    b.bcast[0].mix = true;
    b.bcast[0].mix_with = 1;
    b.bcast[0].stereo = true;
    restarts = 0xFFu;
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_PHONE | HUB_API_IMPACT_AUDIO, hub_api_profile_impact(&mono, &b, 16, &restarts));
    TEST_ASSERT_EQUAL_UINT(0, restarts);
    TEST_ASSERT_TRUE(hub_api_profile_plan_only(&mono, &b, 16));

    /* the same under layout S: its board restarts, refused in show mode */
    show_profile_t *s = &c;
    *s = mono;
    s->auracast_layout = SHOW_AURACAST_LAYOUT_S;
    static show_profile_t s2;
    s2 = *s;
    s2.bcast[0].mix = true;
    s2.bcast[0].mix_with = 1;
    s2.bcast[0].stereo = true;
    restarts = 0;
    TEST_ASSERT_TRUE((hub_api_profile_impact(s, &s2, 16, &restarts) & HUB_API_IMPACT_ALL) != 0);
    TEST_ASSERT_EQUAL_UINT(0x0Fu, restarts);
    TEST_ASSERT_FALSE(hub_api_profile_plan_only(s, &s2, 16));

    /* the layout alone: `all`, refused in show mode */
    TEST_ASSERT_TRUE((hub_api_profile_impact(&mono, s, 16, NULL) & HUB_API_IMPACT_ALL) != 0);
    TEST_ASSERT_FALSE(hub_api_profile_plan_only(&mono, s, 16));
}

void run_hub_ctl_stereo_tests(void)
{
    RUN_TEST(test_limit_is_the_hubs_not_the_plans);
    RUN_TEST(test_stereo_from_stats);
    RUN_TEST(test_change_in_of_stats);
    RUN_TEST(test_sources_true_to_what_is_sent);
    RUN_TEST(test_roles_of_profile);
    RUN_TEST(test_plan_applied_as_the_profile_keys);
    RUN_TEST(test_applies_of_stereo_and_roles);
}
