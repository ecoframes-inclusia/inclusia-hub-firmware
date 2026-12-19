/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The PCM5122 line out (variant dac5122, 2026-10-31; hub_line.h, docs/runbooks/p4-audio-dac5122.md): the DAC's register
 * sequence and its clock arithmetic against TI's Table 131, the slot map (bus B slots 2-3 only; bus A and bus B slots
 * 0-1 bit-identical with and without the line out, fold on and off, T on and off), the line reader of the 24-bit
 * line (= the full read's two channels, crossfades included; the impulse at T - L_line), and a bit-level model of bus
 * A's Philips TDM frame read by the PCM5122 in TDM/DSP mode with offset 1.
 */
#include "hub_delay.h"
#include "hub_line.h"
#include "hub_tdm.h"
#include "router.h"
#include "unity.h"

#include <stdlib.h>
#include <string.h>

#define F     240 /* frames a block */
#define S     HUB_TDM_SLOTS
#define RATE  48000u
#define PHONE 12

static uint32_t s_rng = 12345u;

static int32_t rnd32(void)
{
    s_rng = s_rng * 1103515245u + 12345u;
    const uint32_t hi = s_rng >> 16;
    s_rng = s_rng * 1103515245u + 12345u;
    return (int32_t)((hi << 16) | (s_rng >> 16));
}

static void fill_rnd(int32_t *w, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        w[i] = rnd32();
    }
}

/* ------------------------------------------------------------------------- */
/* The PCM5122's registers                                                    */
/* ------------------------------------------------------------------------- */

static void test_volume_register(void)
{
    TEST_ASSERT_EQUAL_HEX8(0x30, pcm5122_volume_reg(0)); /* 0 dB (SLAS763C Register 61) */
    TEST_ASSERT_EQUAL_HEX8(0x3C, pcm5122_volume_reg(-6));
    TEST_ASSERT_EQUAL_HEX8(0x44, pcm5122_volume_reg(-10));
    TEST_ASSERT_EQUAL_HEX8(0xA8, pcm5122_volume_reg(-60));
    TEST_ASSERT_EQUAL_HEX8(0x30, pcm5122_volume_reg(6));   /* never above 0 dB */
    TEST_ASSERT_EQUAL_HEX8(0xA8, pcm5122_volume_reg(-90)); /* never below the contract's -60 */
}

/* The value written last to reg in the sequence (-1 if never), and the index of that write. */
static int last_write(const pcm5122_wr_t *seq, size_t n, uint8_t reg, size_t *at)
{
    int v = -1;
    for (size_t i = 0; i < n; i++) {
        if (seq[i].reg == reg) {
            v = seq[i].val;
            if (at) {
                *at = i;
            }
        }
    }
    return v;
}

static void test_init_sequence(void)
{
    const pcm5122_cfg_t cfg = {.level_db = -6, .muted = false, .aofs = PCM5122_AOFS_LINE, .bckp = false};
    pcm5122_wr_t seq[PCM5122_SEQ_MAX];
    const size_t n = pcm5122_init_seq(&cfg, seq, PCM5122_SEQ_MAX);
    TEST_ASSERT_TRUE(n > 10 && n <= PCM5122_SEQ_MAX);
    /* page 0 first; standby before the reset (Register 1: "must be set only when the DAC is in standby"); standby again
     * after it (the reset clears Register 2); wake last */
    TEST_ASSERT_EQUAL_HEX8(PCM5122_REG_PAGE, seq[0].reg);
    TEST_ASSERT_EQUAL_HEX8(0x00, seq[0].val);
    TEST_ASSERT_EQUAL_HEX8(PCM5122_REG_POWER, seq[1].reg);
    TEST_ASSERT_EQUAL_HEX8(0x10, seq[1].val);
    TEST_ASSERT_EQUAL_HEX8(PCM5122_REG_RESET, seq[2].reg);
    TEST_ASSERT_EQUAL_HEX8(0x11, seq[2].val);
    TEST_ASSERT_TRUE(seq[2].delay_ms >= 1);
    TEST_ASSERT_EQUAL_HEX8(PCM5122_REG_POWER, seq[3].reg);
    TEST_ASSERT_EQUAL_HEX8(0x10, seq[3].val);
    TEST_ASSERT_EQUAL_HEX8(PCM5122_REG_POWER, seq[n - 1].reg);
    TEST_ASSERT_EQUAL_HEX8(0x00, seq[n - 1].val);
    for (size_t i = 4; i < n - 1; i++) {
        TEST_ASSERT_NOT_EQUAL(PCM5122_REG_RESET, seq[i].reg); /* one reset, before the set-up */
        TEST_ASSERT_NOT_EQUAL(PCM5122_REG_POWER, seq[i].reg); /* standby throughout the set-up */
        TEST_ASSERT_NOT_EQUAL(PCM5122_REG_PAGE, seq[i].reg);
    }
    /* the values (SLAS763C: Registers 37, 9, 13, 4, 20-24, 27-30, 34-36, 40-42, 60-62, 65, 3) */
    TEST_ASSERT_EQUAL_INT(0x7A, last_write(seq, n, PCM5122_REG_ERRDET, NULL));
    TEST_ASSERT_EQUAL_INT(0x00, last_write(seq, n, PCM5122_REG_BCK_LRCK, NULL)); /* slave, normal BCK */
    TEST_ASSERT_EQUAL_INT(0x10, last_write(seq, n, PCM5122_REG_PLL_REF, NULL));  /* PLL from BCK */
    TEST_ASSERT_EQUAL_INT(0x01, last_write(seq, n, PCM5122_REG_PLL, NULL));
    TEST_ASSERT_EQUAL_INT(0x00, last_write(seq, n, PCM5122_REG_PLL_P, NULL));
    TEST_ASSERT_EQUAL_INT(16, last_write(seq, n, PCM5122_REG_PLL_J, NULL));
    TEST_ASSERT_EQUAL_INT(0x00, last_write(seq, n, PCM5122_REG_PLL_D_HI, NULL));
    TEST_ASSERT_EQUAL_INT(0x00, last_write(seq, n, PCM5122_REG_PLL_D_LO, NULL));
    TEST_ASSERT_EQUAL_INT(0x00, last_write(seq, n, PCM5122_REG_PLL_R, NULL));
    TEST_ASSERT_EQUAL_INT(1, last_write(seq, n, PCM5122_REG_DDSP, NULL));
    TEST_ASSERT_EQUAL_INT(15, last_write(seq, n, PCM5122_REG_DDAC, NULL));
    TEST_ASSERT_EQUAL_INT(3, last_write(seq, n, PCM5122_REG_DNCP, NULL));
    TEST_ASSERT_EQUAL_INT(7, last_write(seq, n, PCM5122_REG_DOSR, NULL));
    TEST_ASSERT_EQUAL_INT(0x00, last_write(seq, n, PCM5122_REG_FS_SPEED, NULL));
    TEST_ASSERT_EQUAL_INT(0x04, last_write(seq, n, PCM5122_REG_IDAC_HI, NULL));
    TEST_ASSERT_EQUAL_INT(0x00, last_write(seq, n, PCM5122_REG_IDAC_LO, NULL));
    TEST_ASSERT_EQUAL_INT(0x13, last_write(seq, n, PCM5122_REG_FORMAT, NULL)); /* TDM/DSP, 32 bit */
    TEST_ASSERT_EQUAL_INT(1, last_write(seq, n, PCM5122_REG_AOFS, NULL));
    TEST_ASSERT_EQUAL_INT(0x11, last_write(seq, n, PCM5122_REG_DATAPATH, NULL));
    TEST_ASSERT_EQUAL_INT(0x00, last_write(seq, n, PCM5122_REG_AUTOMUTE, NULL));
    TEST_ASSERT_EQUAL_INT(0x01, last_write(seq, n, PCM5122_REG_VOL_CTL, NULL));
    TEST_ASSERT_EQUAL_INT(0x3C, last_write(seq, n, PCM5122_REG_VOL_L, NULL));
    TEST_ASSERT_EQUAL_INT(0x3C, last_write(seq, n, PCM5122_REG_VOL_R, NULL));
    TEST_ASSERT_EQUAL_INT(0x00, last_write(seq, n, PCM5122_REG_MUTE, NULL));
    /* the clock-flex registers (page 253) are never needed: the DAC clock mux stays on its default (PLL) */
    TEST_ASSERT_EQUAL_INT(-1, last_write(seq, n, 0x0E, NULL));

    /* muted, inverted BCK, another offset and level: only those registers change */
    const pcm5122_cfg_t c2 = {.level_db = -20, .muted = true, .aofs = 65, .bckp = true};
    pcm5122_wr_t seq2[PCM5122_SEQ_MAX];
    TEST_ASSERT_EQUAL_size_t(n, pcm5122_init_seq(&c2, seq2, PCM5122_SEQ_MAX));
    for (size_t i = 0; i < n; i++) {
        TEST_ASSERT_EQUAL_HEX8(seq[i].reg, seq2[i].reg);
        const uint8_t r = seq[i].reg;
        if (r == PCM5122_REG_MUTE) {
            TEST_ASSERT_EQUAL_HEX8(0x11, seq2[i].val);
        } else if (r == PCM5122_REG_BCK_LRCK) {
            TEST_ASSERT_EQUAL_HEX8(0x20, seq2[i].val);
        } else if (r == PCM5122_REG_AOFS) {
            TEST_ASSERT_EQUAL_HEX8(65, seq2[i].val);
        } else if (r == PCM5122_REG_VOL_L || r == PCM5122_REG_VOL_R) {
            TEST_ASSERT_EQUAL_HEX8(0x30 + 40, seq2[i].val);
        } else {
            TEST_ASSERT_EQUAL_HEX8(seq[i].val, seq2[i].val);
        }
    }
    /* too small a buffer: nothing */
    TEST_ASSERT_EQUAL_size_t(0, pcm5122_init_seq(&cfg, seq2, n - 1));
    TEST_ASSERT_EQUAL_size_t(0, pcm5122_init_seq(&cfg, NULL, PCM5122_SEQ_MAX));
}

/* The clock tree the sequence sets, against SLAS763C 8.3.6.5 and Table 131's row fS 48 kHz, RSCK 128 (VREF mode). */
static void test_pll_arithmetic(void)
{
    const pcm5122_cfg_t cfg = {.level_db = 0, .aofs = PCM5122_AOFS_LINE};
    pcm5122_wr_t seq[PCM5122_SEQ_MAX];
    const size_t n = pcm5122_init_seq(&cfg, seq, PCM5122_SEQ_MAX);
    const uint64_t bck = 48000u * 4u * 32u; /* bus A: 4 x 32-bit slots, 6.144 MHz */
    TEST_ASSERT_EQUAL_UINT64(6144000u, bck);
    const int p = last_write(seq, n, PCM5122_REG_PLL_P, NULL) + 1;
    const int j = last_write(seq, n, PCM5122_REG_PLL_J, NULL);
    const int d = (last_write(seq, n, PCM5122_REG_PLL_D_HI, NULL) << 8) | last_write(seq, n, PCM5122_REG_PLL_D_LO, NULL);
    const int r = last_write(seq, n, PCM5122_REG_PLL_R, NULL) + 1;
    TEST_ASSERT_EQUAL_INT(0, d); /* integer K: the looser input range applies */
    TEST_ASSERT_EQUAL_UINT64(0, bck % (uint64_t)p);
    const uint64_t ref = bck / (uint64_t)p;
    TEST_ASSERT_TRUE(ref >= 1000000u && ref <= 20000000u); /* 1 MHz <= PLLCKIN / P <= 20 MHz */
    TEST_ASSERT_TRUE(j >= 1 && j <= 63);
    const uint64_t vco = ref * (uint64_t)j * (uint64_t)r;
    TEST_ASSERT_EQUAL_UINT64(98304000u, vco);
    TEST_ASSERT_TRUE(vco >= 64000000u && vco <= 100000000u); /* VREF mode */
    TEST_ASSERT_EQUAL_UINT64(2048u * 48000u, vco);            /* fS = PLLCK / 2048 */
    const uint64_t ddsp = (uint64_t)last_write(seq, n, PCM5122_REG_DDSP, NULL) + 1u;
    const uint64_t ddac = (uint64_t)last_write(seq, n, PCM5122_REG_DDAC, NULL) + 1u;
    const uint64_t dncp = (uint64_t)last_write(seq, n, PCM5122_REG_DNCP, NULL) + 1u;
    const uint64_t dosr = (uint64_t)last_write(seq, n, PCM5122_REG_DOSR, NULL) + 1u;
    TEST_ASSERT_EQUAL_UINT64(0, vco % ddsp);
    TEST_ASSERT_EQUAL_UINT64(0, vco % ddac);
    const uint64_t dsp = vco / ddsp, dac = vco / ddac;
    TEST_ASSERT_EQUAL_UINT64(49152000u, dsp);         /* DSP CLK 49.152 MHz */
    TEST_ASSERT_EQUAL_UINT64(128u * 48000u, dac);     /* MOD fS 128, 6144 kHz */
    TEST_ASSERT_EQUAL_UINT64(16u * 48000u, dac / dosr); /* "DOSR must be chosen so that MOD fS / DOSR = 16" */
    TEST_ASSERT_EQUAL_UINT64(1536000u, dac / dncp);   /* CP f 1536 kHz */
    const int idac = (last_write(seq, n, PCM5122_REG_IDAC_HI, NULL) << 8) | last_write(seq, n, PCM5122_REG_IDAC_LO, NULL);
    TEST_ASSERT_EQUAL_INT((int)(dsp / 48000u), idac); /* DSP fS 1024 */
    /* the bus's BCK is within the BCK detection's 32..256 fS (Register 37 IDBK) and Table 4's TDM 128/256 fS */
    TEST_ASSERT_EQUAL_UINT64(128u, bck / 48000u);
}

static void test_status_text(void)
{
    char buf[160];
    const pcm5122_regs_t run = {.pll = 0x01, .clkdet = 0x4C, .clkerr = 0x00, .amute = 0x03, .state = 0x85,
                                .format = 0x13};
    TEST_ASSERT_TRUE(pcm5122_running(&run));
    TEST_ASSERT_TRUE(pcm5122_pll_locked(&run));
    TEST_ASSERT_FALSE(pcm5122_lost_setup(&run));
    pcm5122_status_text(&run, buf, sizeof buf);
    TEST_ASSERT_EQUAL_STRING("run, PLL locked, clock flags 0x4c/0x00, unmuted", buf);
    const pcm5122_regs_t nowire = {.pll = 0x11, .clkdet = 0x70, .clkerr = 0x05, .amute = 0x00, .state = 0x08,
                                   .format = 0x13};
    TEST_ASSERT_FALSE(pcm5122_running(&nowire));
    TEST_ASSERT_FALSE(pcm5122_pll_locked(&nowire));
    pcm5122_status_text(&nowire, buf, sizeof buf);
    TEST_ASSERT_EQUAL_STRING("standby, PLL NOT locked, clock flags 0x70/0x05 (no BCK/LRCK, clocks missing, clock "
                             "error), analog mute",
                             buf);
    const pcm5122_regs_t reset = {.format = PCM5122_FORMAT_RESET};
    TEST_ASSERT_TRUE(pcm5122_lost_setup(&reset));
    TEST_ASSERT_EQUAL_STRING("run", pcm5122_power_name(5));
    TEST_ASSERT_EQUAL_STRING("?", pcm5122_power_name(9));
}

/* ------------------------------------------------------------------------- */
/* The slot map                                                               */
/* ------------------------------------------------------------------------- */

typedef struct {
    int32_t bus0[F * 2], bus1[F * 2], phone[F * PHONE];
    int32_t stereo[F * 20];
} src_blocks_t;

static src_blocks_t s_src;

static hub_line_src_t make_src(int stereo_left)
{
    fill_rnd(s_src.bus0, F * 2);
    fill_rnd(s_src.bus1, F * 2);
    fill_rnd(s_src.phone, F * PHONE);
    fill_rnd(s_src.stereo, F * 20);
    const hub_line_src_t src = {
        .bus0 = s_src.bus0,
        .bus1 = s_src.bus1,
        .phone = s_src.phone,
        .phone_feeds = PHONE,
        .stereo = stereo_left >= 0 ? s_src.stereo : NULL,
        .stereo_ch = 20,
        .stereo_left = stereo_left,
    };
    return src;
}

static void test_fill_every_stream(void)
{
    static int32_t tdm[F * S], before[F * S];
    for (unsigned stream = 0; stream <= HUB_LINE_STREAMS + 1; stream++) {
        const hub_line_src_t src = make_src(-1);
        fill_rnd(tdm, F * S);
        memcpy(before, tdm, sizeof tdm);
        TEST_ASSERT_FALSE(hub_line_fill(&src, stream, tdm, F));
        for (int f = 0; f < F; f++) {
            /* slots 0 and 1 never change */
            TEST_ASSERT_EQUAL_INT32(before[f * S + 0], tdm[f * S + 0]);
            TEST_ASSERT_EQUAL_INT32(before[f * S + 1], tdm[f * S + 1]);
            int32_t want = 0;
            if (stream >= 1 && stream <= 2) {
                want = s_src.bus0[f * 2 + (stream - 1)];
            } else if (stream >= 3 && stream <= 4) {
                want = s_src.bus1[f * 2 + (stream - 3)];
            } else if (stream >= 5 && stream <= 4 + PHONE) {
                want = s_src.phone[f * PHONE + (stream - 5)];
            }
            TEST_ASSERT_EQUAL_INT32(want, tdm[f * S + HUB_LINE_SLOT_L]);
            TEST_ASSERT_EQUAL_INT32(want, tdm[f * S + HUB_LINE_SLOT_R]); /* mono: the same on both sides */
        }
    }
}

static void test_fill_stereo_pair_and_short_phone_feeds(void)
{
    static int32_t tdm[F * S];
    /* a stereo stream: its pair from the stereo stream tap's block, left at stereo_left, right next */
    hub_line_src_t src = make_src(18);
    TEST_ASSERT_TRUE(hub_line_fill(&src, 7, tdm, F));
    for (int f = 0; f < F; f++) {
        TEST_ASSERT_EQUAL_INT32(s_src.stereo[f * 20 + 18], tdm[f * S + HUB_LINE_SLOT_L]);
        TEST_ASSERT_EQUAL_INT32(s_src.stereo[f * 20 + 19], tdm[f * S + HUB_LINE_SLOT_R]);
    }
    /* a pair that would not fit the block: mono instead */
    src = make_src(19);
    TEST_ASSERT_FALSE(hub_line_fill(&src, 7, tdm, F));
    TEST_ASSERT_EQUAL_INT32(s_src.phone[0 * PHONE + 2], tdm[HUB_LINE_SLOT_L]);
    /* no stereo block this block (a map without the pair took over): mono */
    src = make_src(-1);
    src.stereo_left = 16;
    TEST_ASSERT_FALSE(hub_line_fill(&src, 7, tdm, F));
    TEST_ASSERT_EQUAL_INT32(s_src.phone[5 * PHONE + 2], tdm[5 * S + HUB_LINE_SLOT_R]);
    /* a card with 4 phone feeds: streams 9..16 have none: silence */
    src = make_src(-1);
    src.phone_feeds = 4;
    TEST_ASSERT_FALSE(hub_line_fill(&src, 8, tdm, F));
    TEST_ASSERT_EQUAL_INT32(s_src.phone[3 * 4 + 3], tdm[3 * S + HUB_LINE_SLOT_L]);
    TEST_ASSERT_FALSE(hub_line_fill(&src, 9, tdm, F));
    for (int f = 0; f < F; f++) {
        TEST_ASSERT_EQUAL_INT32(0, tdm[f * S + HUB_LINE_SLOT_L]);
        TEST_ASSERT_EQUAL_INT32(0, tdm[f * S + HUB_LINE_SLOT_R]);
    }
}

/*
 * our main risk (2026-10-31): bus A's words (what the S31 receives) and bus B's slots 0-1 stay bit for bit what they
 * are without the line out, through the audio task's TDM steps: the fill after the router, then (T on) the 24-bit line
 * with the Auracast reader and the line reader, then the packing with the one-board fold (on and off) and the tags.
 */
/* audio_hub.c line_delay_block(): bus B's pair through the line out's 2-channel line, in place */
static void pair_through_line(hub_delay_line32_t *lp, hub_delay_reader_t *rd, int32_t *t)
{
    int32_t *first = NULL, *second = NULL;
    const uint32_t n1 = hub_delay_line32_spans(lp, F, &first, &second);
    hub_line_take_pair(t, S, HUB_LINE_SLOT_L, HUB_LINE_SLOT_R, first, n1);
    if (n1 < F) {
        hub_line_take_pair(t + (size_t)n1 * S, S, HUB_LINE_SLOT_L, HUB_LINE_SLOT_R, second, F - n1);
    }
    hub_delay_line32_commit(lp, F);
    hub_delay_line32_read_pair(lp, rd, 0, 1, t, S, HUB_LINE_SLOT_L, HUB_LINE_SLOT_R, F);
}

static void run_blocks(bool line, bool t_on, bool fold, int32_t *out0, int32_t *out1, int blocks)
{
    static int32_t r0[F * S], r1[F * S];
    static int32_t mem[24000 * HUB_TDM_WIDE];
    hub_delay_line32_t dl, dp;
    hub_delay_reader_t rda, rdl;
    memset(mem, 0, sizeof mem);
    if (line) { /* as audio_hub.c: 6 slots, then the pair (its 2 channels: the same memory) */
        hub_delay_line32_attach(&dl, mem, 24000, HUB_TDM_WIDE_LESS_PAIR);
        hub_delay_line32_attach(&dp, mem + (size_t)24000 * HUB_TDM_WIDE_LESS_PAIR, 24000, 2);
    } else {
        hub_delay_line32_attach(&dl, mem, 24000, HUB_TDM_WIDE);
    }
    hub_delay_reader_init(&rda, 0, 960);
    hub_delay_reader_init(&rdl, 0, 960);
    hub_delay_reader_set(&rda, 7000);  /* T 500 ms - Auracast 125.5 ms, roughly */
    hub_delay_reader_set(&rdl, 22632); /* T 500 ms - line 28.5 ms */
    s_rng = 777u;
    for (int b = 0; b < blocks; b++) {
        fill_rnd(r0, F * S); /* the router's 4-slot buses */
        fill_rnd(r1, F * S);
        const hub_line_src_t src = make_src(-1);
        if (line) {
            hub_line_fill(&src, 1, r1, F);
        }
        if (t_on) {
            if (line) {
                hub_tdm_delay_less_pair(&dl, &rda, r0, r1, F);
                pair_through_line(&dp, &rdl, r1);
            } else {
                hub_tdm_delay(&dl, &rda, r0, r1, F);
            }
        }
        hub_tdm_pack(r0, r1, F, fold, true);
        memcpy(&out0[(size_t)b * F * S], r0, sizeof r0);
        memcpy(&out1[(size_t)b * F * S], r1, sizeof r1);
    }
}

static void test_bus_a_bit_identical_with_the_line_out(void)
{
    enum { BLOCKS = 120 }; /* 600 ms: past the Auracast delay and both readers' crossfades */
    static int32_t a0[BLOCKS * F * S], a1[BLOCKS * F * S], b0[BLOCKS * F * S], b1[BLOCKS * F * S];
    for (int t = 0; t < 2; t++) {
        for (int fold = 0; fold < 2; fold++) {
            run_blocks(false, t, fold, a0, a1, BLOCKS);
            run_blocks(true, t, fold, b0, b1, BLOCKS);
            TEST_ASSERT_EQUAL_MEMORY(a0, b0, sizeof a0); /* bus A: every word, every tag */
            for (size_t i = 0; i < (size_t)BLOCKS * F; i++) {
                TEST_ASSERT_EQUAL_HEX32((uint32_t)a1[i * S + 0], (uint32_t)b1[i * S + 0]);
                TEST_ASSERT_EQUAL_HEX32((uint32_t)a1[i * S + 1], (uint32_t)b1[i * S + 1]);
                /* the line out's slots carry tagged 24-bit words like every slot */
                TEST_ASSERT_EQUAL_HEX32(0xA2u, (uint32_t)b1[i * S + 2] & 0xFFu);
                TEST_ASSERT_EQUAL_HEX32(0xA3u, (uint32_t)b1[i * S + 3] & 0xFFu);
            }
        }
    }
}

/* ------------------------------------------------------------------------- */
/* The line reader                                                            */
/* ------------------------------------------------------------------------- */

static void test_read_pair_equals_the_full_read(void)
{
    enum { CAP = 6000, BLOCKS = 60 };
    static int32_t mem[CAP * HUB_TDM_WIDE], blk[F * HUB_TDM_WIDE], full[F * HUB_TDM_WIDE], pair[F * S];
    hub_delay_line32_t l;
    hub_delay_line32_attach(&l, mem, CAP, HUB_TDM_WIDE);
    memset(mem, 0, sizeof mem);
    hub_delay_reader_t ra, rb;
    hub_delay_reader_init(&ra, 0, 480);
    hub_delay_reader_init(&rb, 0, 480);
    s_rng = 99u;
    for (int b = 0; b < BLOCKS; b++) {
        if (b == 3 || b == 30) { /* moves with crossfades, the second one across block edges */
            const uint32_t d = b == 3 ? 1000u : 4321u;
            TEST_ASSERT_TRUE(hub_delay_reader_set(&ra, d));
            TEST_ASSERT_TRUE(hub_delay_reader_set(&rb, d));
        }
        fill_rnd(blk, F * HUB_TDM_WIDE);
        hub_delay_line32_write(&l, blk, F);
        hub_delay_line32_read(&l, &ra, full, F);
        fill_rnd(pair, F * S);
        static int32_t keep[F * S];
        memcpy(keep, pair, sizeof pair);
        hub_delay_line32_read_pair(&l, &rb, HUB_LINE_LINE_CH_L, HUB_LINE_LINE_CH_R, pair, S, HUB_LINE_SLOT_L,
                                   HUB_LINE_SLOT_R, F);
        for (int f = 0; f < F; f++) {
            TEST_ASSERT_EQUAL_INT32(full[f * HUB_TDM_WIDE + HUB_LINE_LINE_CH_L], pair[f * S + HUB_LINE_SLOT_L]);
            TEST_ASSERT_EQUAL_INT32(full[f * HUB_TDM_WIDE + HUB_LINE_LINE_CH_R], pair[f * S + HUB_LINE_SLOT_R]);
            TEST_ASSERT_EQUAL_INT32(keep[f * S + 0], pair[f * S + 0]);
            TEST_ASSERT_EQUAL_INT32(keep[f * S + 1], pair[f * S + 1]);
        }
        TEST_ASSERT_EQUAL(ra.fading, rb.fading);
        TEST_ASSERT_EQUAL_UINT32(ra.xfade_pos, rb.xfade_pos);
        TEST_ASSERT_EQUAL_UINT32(ra.delay, rb.delay);
    }
    TEST_ASSERT_TRUE(hub_delay_reader_settled(&rb));
}

static void test_line_delay_and_impulse(void)
{
    TEST_ASSERT_EQUAL_UINT32(0, hub_line_delay_frames(0, HUB_LINE_LATENCY_US_EST, RATE));
    TEST_ASSERT_EQUAL_UINT32(22632, hub_line_delay_frames(500, HUB_LINE_LATENCY_US_EST, RATE)); /* 471.5 ms */
    TEST_ASSERT_EQUAL_UINT32(0, hub_line_delay_frames(100, 150000, RATE));                    /* slower than T */
    TEST_ASSERT_EQUAL_UINT32(48, hub_line_delay_frames(100, 99000, RATE));
    TEST_ASSERT_EQUAL_UINT32(0, hub_line_delay_frames(100, 99990, RATE));                     /* 10 us = 0.48 frame */
    TEST_ASSERT_EQUAL_UINT32(1, hub_line_delay_frames(100, 99989, RATE));                     /* 11 us = 0.53 frame */
    /* the estimate is the Auracast estimate's own parts: USB 13 + DMA 15 + the DAC filter */
    TEST_ASSERT_EQUAL_UINT32(HUB_DELAY_INPUT_EST_US + HUB_DELAY_DMA_EST_BLOCKS * 5000u + 500u, HUB_LINE_LATENCY_US_EST);

    /* an impulse in the line out's left slot comes out of the line reader d frames later, the Auracast reader's slots
     * at their own delay: the two paths do not mix */
    enum { CAP = 30000 };
    static int32_t mem[CAP * HUB_TDM_WIDE];
    static int32_t r0[F * S], r1[F * S];
    memset(mem, 0, sizeof mem);
    hub_delay_line32_t l, lp;
    hub_delay_line32_attach(&l, mem, CAP, HUB_TDM_WIDE_LESS_PAIR);
    hub_delay_line32_attach(&lp, mem + (size_t)CAP * HUB_TDM_WIDE_LESS_PAIR, CAP, 2);
    hub_delay_reader_t ra, rl;
    const uint32_t da = 7000, dl = hub_line_delay_frames(500, HUB_LINE_LATENCY_US_EST, RATE);
    hub_delay_reader_init(&ra, da, 960);
    hub_delay_reader_init(&rl, dl, 960);
    const uint32_t at = 5 * F + 17; /* frame index of the impulse */
    int64_t seen_line = -1, seen_aura = -1;
    for (uint32_t b = 0; b < (at + dl) / F + 3; b++) {
        memset(r0, 0, sizeof r0);
        memset(r1, 0, sizeof r1);
        if (b == at / F) {
            r0[(at % F) * S] = 0x12345600; /* the same moment on bus A's slot 0 */
            r1[(at % F) * S + HUB_LINE_SLOT_L] = 0x12345600;
        }
        hub_tdm_delay_less_pair(&l, &ra, r0, r1, F);
        pair_through_line(&lp, &rl, r1);
        for (int f = 0; f < F; f++) {
            if (r0[f * S] != 0 && seen_aura < 0) {
                seen_aura = (int64_t)b * F + f;
            }
            if (r1[f * S + HUB_LINE_SLOT_L] != 0) {
                TEST_ASSERT_EQUAL_INT32(0x12345600, r1[f * S + HUB_LINE_SLOT_L]);
                TEST_ASSERT_EQUAL_INT64(-1, seen_line);
                seen_line = (int64_t)b * F + f;
            }
            TEST_ASSERT_EQUAL_INT32(0, r1[f * S + HUB_LINE_SLOT_R]);
        }
    }
    TEST_ASSERT_EQUAL_INT64((int64_t)at + da, seen_aura); /* the Auracast slots at their own delay */
    TEST_ASSERT_EQUAL_INT64((int64_t)at + dl, seen_line);
}

/* ------------------------------------------------------------------------- */
/* The wire: bus A's Philips TDM frame as the PCM5122 reads it                */
/* ------------------------------------------------------------------------- */

/*
 * One frame of 4 x 32-bit words on the wire as I2S0 sends it (audio_hub.c tdm_bus_open(): Philips TDM, ws_pol false =
 * WS low while the first half goes out, ws_width half a frame, bit_shift: every word one BCK after its WS edge), and
 * the PCM5122 in TDM/DSP mode (SLAS763C Figures 16-18: the frame starts at the BCK where LRCK is first seen high; the
 * left word starts AOFS BCKs later, the right word right after it, ALEN = 32 bits). Two frames back to back, so the
 * bit after the last one of a frame is the next frame's (the shift carries slot 3's LSB into the next frame).
 */
static void wire_frames(const int32_t w[2][S], int ws[256], int data[256])
{
    for (int i = 0; i < 256; i++) {
        const int fr = i / 128, k = i % 128;
        ws[i] = k >= 64; /* low for slots 0-1 (64 BCK), high for slots 2-3 */
        /* bit_shift: BCK k carries bit (k - 1) of the frame's 128-bit word stream; BCK 0 carries the previous frame's
         * last bit */
        const int pos = k - 1;
        const int f2 = pos < 0 ? fr - 1 : fr;
        const int p2 = pos < 0 ? 127 : pos;
        data[i] = f2 < 0 ? 0 : (int)(((uint32_t)w[f2][p2 / 32] >> (31 - p2 % 32)) & 1u);
    }
}

static void dac_read(const int ws[256], const int data[256], unsigned aofs, uint32_t *left, uint32_t *right)
{
    int start = -1;
    for (int i = 1; i < 256; i++) {
        if (ws[i] && !ws[i - 1]) {
            start = i; /* the rising edge: frame start */
            break;
        }
    }
    TEST_ASSERT_TRUE(start >= 0);
    uint32_t l = 0, r = 0;
    for (int b = 0; b < 32; b++) {
        l = (l << 1) | (uint32_t)data[(start + (int)aofs + b) % 256];
        r = (r << 1) | (uint32_t)data[(start + (int)aofs + 32 + b) % 256];
    }
    *left = l;
    *right = r;
}

static void test_wire_model_offset_one_reads_slots_2_and_3(void)
{
    const int32_t w[2][S] = {{0x11111100 | 0xA0, 0x22222200 | 0xA1, 0x33333300 | 0xA2, 0x44444400 | 0xA3},
                             {0x11111100 | 0xA0, 0x22222200 | 0xA1, 0x33333300 | 0xA2, 0x44444400 | 0xA3}};
    int ws[256], data[256];
    wire_frames(w, ws, data);
    uint32_t l = 0, r = 0;
    dac_read(ws, data, PCM5122_AOFS_LINE, &l, &r);
    TEST_ASSERT_EQUAL_HEX32(0x333333A2u, l);
    TEST_ASSERT_EQUAL_HEX32(0x444444A3u, r);
    /* the bench's console fallbacks land on the other words: offset 0 shifts by a bit, 65 reads slots 0-1 */
    dac_read(ws, data, 0, &l, &r);
    TEST_ASSERT_NOT_EQUAL(0x333333A2u, l);
    dac_read(ws, data, 65, &l, &r);
    TEST_ASSERT_EQUAL_HEX32(0x111111A0u, l);
    TEST_ASSERT_EQUAL_HEX32(0x222222A1u, r);
}

void run_hub_line_tests(void);

static void test_take_pair(void)
{
    int32_t tdm[3 * S], two[6];
    for (int i = 0; i < 3 * S; i++) {
        tdm[i] = 100 + i;
    }
    hub_line_take_pair(tdm, S, HUB_LINE_SLOT_L, HUB_LINE_SLOT_R, two, 3);
    const int32_t want[6] = {102, 103, 106, 107, 110, 111};
    TEST_ASSERT_EQUAL_INT32_ARRAY(want, two, 6);
}

/* lock-dac (bench 11-02 S+D): six slots in the 24-bit line and the pair in its own 2-channel line, in the 8-slot line's
 * memory as audio_hub.c lays them out, play exactly the samples of the 8-slot line read twice (hub_tdm_delay() and the line
 * out's own reader): every slot, block for block, past two wraps, with moves of T crossfading. Random audio in all 8. */
static void test_six_slots_and_pair_equal_the_8_slot_line(void)
{
    enum { CAP = 16000 };
    static int32_t mem_a[CAP * HUB_TDM_WIDE], mem_b[CAP * HUB_TDM_WIDE];
    static int32_t a0[F * S], a1[F * S], b0[F * S], b1[F * S];
    memset(mem_a, 0, sizeof mem_a);
    memset(mem_b, 0, sizeof mem_b);
    hub_delay_line32_t la, lb, lp;
    hub_delay_line32_attach(&la, mem_a, CAP, HUB_TDM_WIDE);
    hub_delay_line32_attach(&lb, mem_b, CAP, HUB_TDM_WIDE_LESS_PAIR);
    hub_delay_line32_attach(&lp, mem_b + (size_t)CAP * HUB_TDM_WIDE_LESS_PAIR, CAP, 2);
    hub_delay_reader_t ra, rb, rl, rp;
    hub_delay_reader_init(&ra, 0, 960);
    hub_delay_reader_init(&rb, 0, 960);
    hub_delay_reader_init(&rl, 0, 960);
    hub_delay_reader_init(&rp, 0, 960);
    srand(11);
    const uint32_t blocks = 2u * CAP / F + 200u;
    for (uint32_t blk = 0; blk < blocks; blk++) {
        if (blk == 0 || blk == 300 || blk == 500 || blk == blocks - 100) {
            /* T 500: Auracast 364.5 ms, the line out 453.5 ms; then longer, shorter (the line's end included) and off */
            const uint32_t da = blk == 0 ? 17496u : blk == 300 ? 12000u : blk == 500 ? 3000u : 0u;
            const uint32_t dl = blk == 0 ? 21768u % (CAP - F) : blk == 300 ? CAP - F : blk == 500 ? 100u : 0u;
            hub_delay_reader_set(&ra, da % (CAP - F));
            hub_delay_reader_set(&rb, da % (CAP - F));
            hub_delay_reader_set(&rl, dl);
            hub_delay_reader_set(&rp, dl);
        }
        for (int i = 0; i < F * S; i++) {
            a0[i] = b0[i] = (int32_t)((uint32_t)rand() << 8);
            a1[i] = b1[i] = (int32_t)((uint32_t)rand() << 8);
        }
        const int32_t kept2 = b1[S + HUB_LINE_SLOT_L], kept3 = b1[S + HUB_LINE_SLOT_R];
        /* the 8-slot line and the line out's own read of it */
        hub_tdm_delay(&la, &ra, a0, a1, F);
        hub_delay_line32_read_pair(&la, &rl, HUB_LINE_LINE_CH_L, HUB_LINE_LINE_CH_R, a1, S, HUB_LINE_SLOT_L,
                                   HUB_LINE_SLOT_R, F);
        /* the two lines */
        hub_tdm_delay_less_pair(&lb, &rb, b0, b1, F);
        TEST_ASSERT_EQUAL_INT32(kept2, b1[S + HUB_LINE_SLOT_L]); /* the pair is the line out's */
        TEST_ASSERT_EQUAL_INT32(kept3, b1[S + HUB_LINE_SLOT_R]);
        int32_t *first = NULL, *second = NULL;
        const uint32_t n1 = hub_delay_line32_spans(&lp, F, &first, &second);
        hub_line_take_pair(b1, S, HUB_LINE_SLOT_L, HUB_LINE_SLOT_R, first, n1);
        if (n1 < F) {
            TEST_ASSERT_NOT_NULL(second);
            hub_line_take_pair(b1 + (size_t)n1 * S, S, HUB_LINE_SLOT_L, HUB_LINE_SLOT_R, second, F - n1);
        }
        hub_delay_line32_commit(&lp, F);
        hub_delay_line32_read_pair(&lp, &rp, 0, 1, b1, S, HUB_LINE_SLOT_L, HUB_LINE_SLOT_R, F);
        TEST_ASSERT_EQUAL_INT32_ARRAY(a0, b0, F * S);
        TEST_ASSERT_EQUAL_INT32_ARRAY(a1, b1, F * S);
        TEST_ASSERT_EQUAL(ra.fading, rb.fading);
        TEST_ASSERT_EQUAL(rl.fading, rp.fading);
        TEST_ASSERT_EQUAL_UINT32(ra.xfade_pos, rb.xfade_pos);
        TEST_ASSERT_EQUAL_UINT32(rl.xfade_pos, rp.xfade_pos);
    }
    TEST_ASSERT_TRUE(hub_delay_reader_settled(&rb));
    TEST_ASSERT_TRUE(hub_delay_reader_settled(&rp));
}

/* The bytes a block of the delay's PSRAM: the line out adds none (bench 11-02: the pair's write and read through a line of
 * its own came on top of the 8 slots, 3840 B a block more, about +110 us). */
static void test_two_lines_move_the_8_slot_lines_bytes(void)
{
    const size_t eight = 2u * F * HUB_TDM_WIDE * sizeof(int32_t);
    const size_t two_lines = 2u * F * HUB_TDM_WIDE_LESS_PAIR * sizeof(int32_t) + 2u * F * 2u * sizeof(int32_t);
    TEST_ASSERT_EQUAL_size_t(eight, two_lines);
}

/* ------------------------------------------------------------------------- */
/* hall-pair (2026-11-04): the line out's own source, straight from USB        */
/* ------------------------------------------------------------------------- */

#define IN_CH 16

/* USB 1+2 to the hall (our layout), one channel on both sides, a pair's mono mix, and channels the card has not */
static void test_fill_usb_pair_one_channel_mono_and_missing(void)
{
    static int32_t in[F * IN_CH], tdm[F * S], before[F * S];
    fill_rnd(in, F * IN_CH);
    for (int i = 0; i < F * IN_CH; i++) {
        in[i] &= ~0xFF; /* 24-bit samples, left-justified, as the USB input block holds them */
    }
    fill_rnd(tdm, F * S);
    memcpy(before, tdm, sizeof tdm);
    TEST_ASSERT_TRUE(hub_line_fill_usb(in, IN_CH, 0, 1, false, tdm, F));
    for (int f = 0; f < F; f++) {
        TEST_ASSERT_EQUAL_INT32(before[f * S + 0], tdm[f * S + 0]); /* slots 0 and 1 never change */
        TEST_ASSERT_EQUAL_INT32(before[f * S + 1], tdm[f * S + 1]);
        TEST_ASSERT_EQUAL_INT32(in[f * IN_CH + 0], tdm[f * S + HUB_LINE_SLOT_L]);
        TEST_ASSERT_EQUAL_INT32(in[f * IN_CH + 1], tdm[f * S + HUB_LINE_SLOT_R]);
    }
    /* any two channels, either way round */
    TEST_ASSERT_TRUE(hub_line_fill_usb(in, IN_CH, 15, 6, false, tdm, F));
    TEST_ASSERT_EQUAL_INT32(in[7 * IN_CH + 15], tdm[7 * S + HUB_LINE_SLOT_L]);
    TEST_ASSERT_EQUAL_INT32(in[7 * IN_CH + 6], tdm[7 * S + HUB_LINE_SLOT_R]);
    /* one channel: the same on both sides (also r == l) */
    TEST_ASSERT_FALSE(hub_line_fill_usb(in, IN_CH, 4, -1, false, tdm, F));
    for (int f = 0; f < F; f++) {
        TEST_ASSERT_EQUAL_INT32(in[f * IN_CH + 4], tdm[f * S + HUB_LINE_SLOT_L]);
        TEST_ASSERT_EQUAL_INT32(in[f * IN_CH + 4], tdm[f * S + HUB_LINE_SLOT_R]);
    }
    TEST_ASSERT_FALSE(hub_line_fill_usb(in, IN_CH, 9, 9, false, tdm, F));
    TEST_ASSERT_EQUAL_INT32(in[3 * IN_CH + 9], tdm[3 * S + HUB_LINE_SLOT_R]);
    /* a pair's mono mix: ADR-0036 rule 3, the router's own arithmetic, both sides */
    TEST_ASSERT_FALSE(hub_line_fill_usb(in, IN_CH, 2, 3, true, tdm, F));
    for (int f = 0; f < F; f++) {
        const int32_t m = router_mono_s32(in[f * IN_CH + 2], in[f * IN_CH + 3]);
        TEST_ASSERT_EQUAL_INT32(m, tdm[f * S + HUB_LINE_SLOT_L]);
        TEST_ASSERT_EQUAL_INT32(m, tdm[f * S + HUB_LINE_SLOT_R]);
    }
    /* mono with one channel is that channel */
    TEST_ASSERT_FALSE(hub_line_fill_usb(in, IN_CH, 5, -1, true, tdm, F));
    TEST_ASSERT_EQUAL_INT32(in[11 * IN_CH + 5], tdm[11 * S + HUB_LINE_SLOT_L]);
    /* an 8-channel card: USB 10 and a right channel USB 9 are not there: silence on both sides, slots 0-1 untouched */
    static const int bad[][2] = {{9, -1}, {0, 8}, {-1, 1}};
    for (size_t k = 0; k < sizeof bad / sizeof bad[0]; k++) {
        fill_rnd(tdm, F * S);
        memcpy(before, tdm, sizeof tdm);
        TEST_ASSERT_FALSE(hub_line_fill_usb(in, 8, bad[k][0], bad[k][1], false, tdm, F));
        for (int f = 0; f < F; f++) {
            TEST_ASSERT_EQUAL_INT32(0, tdm[f * S + HUB_LINE_SLOT_L]);
            TEST_ASSERT_EQUAL_INT32(0, tdm[f * S + HUB_LINE_SLOT_R]);
            TEST_ASSERT_EQUAL_INT32(before[f * S + 1], tdm[f * S + 1]);
        }
    }
    TEST_ASSERT_FALSE(hub_line_fill_usb(NULL, IN_CH, 0, 1, false, tdm, F));
}

static void test_pick_pack_valid_and_text(void)
{
    const hub_line_pick_t picks[] = {
        {.source = HUB_LINE_SRC_STREAM, .stream = 1, .usb_l = -1, .usb_r = -1},
        {.source = HUB_LINE_SRC_STREAM, .stream = 16, .usb_l = -1, .usb_r = -1},
        {.source = HUB_LINE_SRC_USB, .usb_l = 0, .usb_r = 1},
        {.source = HUB_LINE_SRC_USB, .usb_l = 15, .usb_r = 14, .mono = true},
        {.source = HUB_LINE_SRC_USB, .usb_l = 4, .usb_r = -1},
        {.source = HUB_LINE_SRC_OFF, .usb_l = -1, .usb_r = -1},
    };
    for (size_t i = 0; i < sizeof picks / sizeof picks[0]; i++) {
        TEST_ASSERT_TRUE(hub_line_pick_valid(&picks[i]));
        const hub_line_pick_t q = hub_line_pick_unpack(hub_line_pick_pack(&picks[i]));
        TEST_ASSERT_EQUAL_UINT8(picks[i].source, q.source);
        TEST_ASSERT_EQUAL_UINT8(picks[i].stream, q.stream);
        TEST_ASSERT_EQUAL_INT8(picks[i].usb_l, q.usb_l);
        TEST_ASSERT_EQUAL_INT8(picks[i].usb_r, q.usb_r);
        TEST_ASSERT_EQUAL(picks[i].mono, q.mono);
        TEST_ASSERT_TRUE(hub_line_pick_equal(&picks[i], &q));
        for (size_t j = 0; j < sizeof picks / sizeof picks[0]; j++) {
            TEST_ASSERT_EQUAL(i == j, hub_line_pick_equal(&picks[i], &picks[j]));
        }
    }
    /* the same channel twice is one channel; mono without a right channel is nothing more; unused fields do not count */
    const hub_line_pick_t twice = {.source = HUB_LINE_SRC_USB, .usb_l = 4, .usb_r = 4, .mono = true};
    TEST_ASSERT_TRUE(hub_line_pick_equal(&twice, &picks[4]));
    const hub_line_pick_t stream_junk = {.source = HUB_LINE_SRC_STREAM, .stream = 1, .usb_l = 3, .usb_r = 7, .mono = true};
    TEST_ASSERT_TRUE(hub_line_pick_equal(&stream_junk, &picks[0]));
    /* the build's default before any set: stream 1 = a zero word but the stream (s_line's initialiser) */
    TEST_ASSERT_EQUAL_UINT32(1u << 8, hub_line_pick_pack(&picks[0]));
    /* out of range */
    const hub_line_pick_t bad[] = {
        {.source = HUB_LINE_SRC_STREAM, .stream = 17},
        {.source = HUB_LINE_SRC_USB, .usb_l = -1, .usb_r = 1},
        {.source = HUB_LINE_SRC_USB, .usb_l = 16, .usb_r = -1},
        {.source = HUB_LINE_SRC_USB, .usb_l = 0, .usb_r = 16},
        {.source = HUB_LINE_SRC_USB, .usb_l = 0, .usb_r = -2},
        {.source = 3},
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        TEST_ASSERT_FALSE(hub_line_pick_valid(&bad[i]));
    }
    char t[48];
    hub_line_pick_text(&picks[2], t, sizeof t);
    TEST_ASSERT_EQUAL_STRING("USB 1+2", t);
    hub_line_pick_text(&picks[3], t, sizeof t);
    TEST_ASSERT_EQUAL_STRING("USB 16+15 as mono", t);
    hub_line_pick_text(&picks[4], t, sizeof t);
    TEST_ASSERT_EQUAL_STRING("USB 5 on both sides", t);
    hub_line_pick_text(&picks[1], t, sizeof t);
    TEST_ASSERT_EQUAL_STRING("stream 16", t);
    hub_line_pick_text(&picks[5], t, sizeof t);
    TEST_ASSERT_EQUAL_STRING("nothing (off)", t);
}

#define DIP_STEP ((0x80000000LL / 32768) * (32768 / HUB_LINE_DIP_FRAMES + 1)) /* full scale x one Q15 gain step */

/* One audio block of line_fill_block(): begin, the fill of s->cur (constant level per source: the old one +A, the new
 * one -B, silence for off), end. */
static void sel_block(hub_line_sel_t *s, const hub_line_pick_t *want, int32_t *tdm)
{
    hub_line_sel_begin(s, want);
    const int32_t v = s->cur.source == HUB_LINE_SRC_OFF ? 0 : s->cur.source == HUB_LINE_SRC_USB ? -0x40000000 : 0x7FFFFF00;
    for (int f = 0; f < F; f++) {
        tdm[f * S + HUB_LINE_SLOT_L] = v;
        tdm[f * S + HUB_LINE_SLOT_R] = v;
        tdm[f * S + 0] = 0x1234; /* slots 0-1: never touched by the dip */
    }
    hub_line_sel_end(s, tdm, F);
}

/* A change of source dips: 10 ms down on the old one to silence, 10 ms up on the new one; no step larger than one
 * 480th of full scale; nothing at all while steady; a change back mid-dip turns round where it is. */
static void test_source_change_dips_without_a_click(void)
{
    static int32_t tdm[F * S];
    const hub_line_pick_t s1 = {.source = HUB_LINE_SRC_STREAM, .stream = 1, .usb_l = -1, .usb_r = -1};
    const hub_line_pick_t usb12 = {.source = HUB_LINE_SRC_USB, .usb_l = 0, .usb_r = 1};
    hub_line_sel_t s;
    hub_line_sel_init(&s, &s1);
    sel_block(&s, &s1, tdm);
    TEST_ASSERT_EQUAL_INT32(0x7FFFFF00, tdm[0 * S + HUB_LINE_SLOT_L]); /* steady: bit for bit */
    TEST_ASSERT_EQUAL_INT32(0x7FFFFF00, tdm[(F - 1) * S + HUB_LINE_SLOT_R]);
    TEST_ASSERT_EQUAL_UINT8(0, s.phase);

    int64_t prev = 0x7FFFFF00;
    int64_t biggest = 0;
    int frames_old = 0, frames_new = 0, zero_at = -1;
    for (int b = 0; b < 6; b++) {
        sel_block(&s, &usb12, tdm);
        for (int f = 0; f < F; f++) {
            const int64_t v = tdm[f * S + HUB_LINE_SLOT_L];
            TEST_ASSERT_EQUAL_INT32((int32_t)v, tdm[f * S + HUB_LINE_SLOT_R]);
            TEST_ASSERT_EQUAL_INT32(0x1234, tdm[f * S + 0]);
            const int64_t step = v > prev ? v - prev : prev - v;
            biggest = step > biggest ? step : biggest;
            frames_old += v > 0;
            frames_new += v < 0;
            if (v == 0 && zero_at < 0) {
                zero_at = b * F + f;
            }
            prev = v;
        }
    }
    TEST_ASSERT_TRUE(biggest <= DIP_STEP); /* one Q15 gain step of full scale: about -54 dBFS a frame at most */
    TEST_ASSERT_EQUAL_INT((int)HUB_LINE_DIP_FRAMES, frames_old); /* 10 ms on the old source, fading */
    TEST_ASSERT_EQUAL_INT((int)HUB_LINE_DIP_FRAMES, zero_at);    /* then one silent frame: the new source at gain 0 */
    TEST_ASSERT_EQUAL_INT(6 * F - (int)HUB_LINE_DIP_FRAMES - 1, frames_new); /* the rest: 10 ms up, then steady */
    TEST_ASSERT_EQUAL_INT32(-0x40000000, tdm[(F - 1) * S + HUB_LINE_SLOT_L]); /* steady on the new source */
    TEST_ASSERT_EQUAL_UINT8(0, s.phase);
    TEST_ASSERT_TRUE(hub_line_pick_equal(&s.cur, &usb12));

    /* turned round: one block down towards USB 1+2's replacement, then the operator goes back: up again, no jump */
    const hub_line_pick_t off = {.source = HUB_LINE_SRC_OFF, .usb_l = -1, .usb_r = -1};
    sel_block(&s, &off, tdm);
    const int32_t low = tdm[(F - 1) * S + HUB_LINE_SLOT_L];
    TEST_ASSERT_TRUE(low < 0 && low > -0x40000000);
    sel_block(&s, &usb12, tdm);
    const int64_t jump = (int64_t)tdm[0 * S + HUB_LINE_SLOT_L] - low;
    TEST_ASSERT_TRUE(jump >= -DIP_STEP && jump <= DIP_STEP);
    const int64_t last = tdm[(F - 1) * S + HUB_LINE_SLOT_L]; /* back up within the block: one step below full */
    TEST_ASSERT_TRUE(last - -0x40000000LL <= DIP_STEP && last < 0);
    TEST_ASSERT_TRUE(hub_line_pick_equal(&s.cur, &usb12));
    TEST_ASSERT_EQUAL_UINT8(0, s.phase);
    sel_block(&s, &usb12, tdm);
    TEST_ASSERT_EQUAL_INT32(-0x40000000, tdm[0 * S + HUB_LINE_SLOT_L]);
}

/* sel_block() as line_fill_block() runs it since line-cost: begin and end only when not steady. Returns steady. */
static bool sel_block_fast(hub_line_sel_t *s, const hub_line_pick_t *want, int32_t *tdm)
{
    const uint32_t w = hub_line_pick_pack(want); /* what audio_hub_set_line_out() stores */
    const bool steady = hub_line_sel_steady(s, w);
    if (!steady) {
        const hub_line_pick_t u = hub_line_pick_unpack(w);
        hub_line_sel_begin(s, &u);
    }
    const int32_t v = s->cur.source == HUB_LINE_SRC_OFF ? 0 : s->cur.source == HUB_LINE_SRC_USB ? -0x40000000 : 0x7FFFFF00;
    for (int f = 0; f < F; f++) {
        tdm[f * S + HUB_LINE_SLOT_L] = v;
        tdm[f * S + HUB_LINE_SLOT_R] = v;
        tdm[f * S + 0] = 0x1234;
    }
    if (!steady) {
        hub_line_sel_end(s, tdm, F);
    }
    return steady;
}

/* line-cost (2026-11-05): skipping hub_line_sel_begin/end while steady changes no sample: a run of changes (a dip, a
 * turn round, a change to the same source, back to the first) gives bit for bit the blocks of always calling both;
 * steady on every block but the dips', and steady again right after each dip. Every valid pick's word packs back to
 * itself (else a block would never be steady). */
static void test_steady_blocks_skip_the_selector(void)
{
    static int32_t a[F * S], b[F * S];
    const hub_line_pick_t s1 = {.source = HUB_LINE_SRC_STREAM, .stream = 1, .usb_l = -1, .usb_r = -1};
    const hub_line_pick_t usb12 = {.source = HUB_LINE_SRC_USB, .usb_l = 0, .usb_r = 1};
    const hub_line_pick_t off = {.source = HUB_LINE_SRC_OFF, .usb_l = -1, .usb_r = -1};
    const hub_line_pick_t *seq[] = {&s1,    &s1,    &usb12, &usb12, &usb12, &usb12, &usb12, &usb12, &off, &usb12,
                                    &usb12, &usb12, &usb12, &s1,    &s1,    &s1,    &s1,    &s1,    &s1,  &s1};
    hub_line_sel_t slow, fast;
    hub_line_sel_init(&slow, &s1);
    hub_line_sel_init(&fast, &s1);
    TEST_ASSERT_TRUE(hub_line_sel_steady(&fast, 1u << 8)); /* s_line's initialiser: the build's stream 1 */
    int steady_blocks = 0;
    for (size_t k = 0; k < sizeof seq / sizeof seq[0]; k++) {
        sel_block(&slow, seq[k], a);
        steady_blocks += sel_block_fast(&fast, seq[k], b);
        TEST_ASSERT_EQUAL_MEMORY(a, b, sizeof a);
        TEST_ASSERT_EQUAL_UINT8(slow.phase, fast.phase);
        TEST_ASSERT_EQUAL_UINT32(slow.pos, fast.pos);
        TEST_ASSERT_TRUE(hub_line_pick_equal(&slow.cur, &fast.cur));
        TEST_ASSERT_EQUAL_UINT32(hub_line_pick_pack(&fast.cur), fast.word);
    }
    /* blocks of 240 frames: 0-1 steady; 2-5 the dip to USB 1+2 (480 down, 480 up); 6-7 steady; 8 down towards off,
     * 9 back up (turned round at 240); 10-12 steady; 13-16 the dip to stream 1; 17-19 steady */
    TEST_ASSERT_EQUAL_INT(2 + 2 + 3 + 3, steady_blocks);
    TEST_ASSERT_TRUE(hub_line_sel_steady(&fast, hub_line_pick_pack(&s1)));
    TEST_ASSERT_FALSE(hub_line_sel_steady(&fast, hub_line_pick_pack(&usb12)));

    for (unsigned st = 0; st <= HUB_LINE_STREAMS; st++) {
        const hub_line_pick_t p = {.source = HUB_LINE_SRC_STREAM, .stream = (uint8_t)st, .usb_l = -1, .usb_r = -1};
        const uint32_t w = hub_line_pick_pack(&p);
        const hub_line_pick_t q = hub_line_pick_unpack(w);
        TEST_ASSERT_EQUAL_UINT32(w, hub_line_pick_pack(&q));
    }
    for (int l = 0; l < HUB_LINE_USB_MAX; l++) {
        for (int r = -1; r < HUB_LINE_USB_MAX; r++) {
            for (int m = 0; m < 2; m++) {
                const hub_line_pick_t p = {.source = HUB_LINE_SRC_USB, .usb_l = (int8_t)l, .usb_r = (int8_t)r, .mono = m != 0};
                const uint32_t w = hub_line_pick_pack(&p);
                const hub_line_pick_t q = hub_line_pick_unpack(w);
                TEST_ASSERT_EQUAL_UINT32(w, hub_line_pick_pack(&q));
                hub_line_sel_t s;
                hub_line_sel_init(&s, &p);
                TEST_ASSERT_TRUE(hub_line_sel_steady(&s, w));
            }
        }
    }
    const uint32_t w_off = hub_line_pick_pack(&off);
    const hub_line_pick_t q_off = hub_line_pick_unpack(w_off);
    TEST_ASSERT_EQUAL_UINT32(w_off, hub_line_pick_pack(&q_off));
}

/*
 * Our layout end to end on the line out's side: USB 1+2 to the hall through the pair's own line at the line
 * out's delay at T, while bus A carries other channels (here USB 3..6's samples, as the router would put them) at the
 * Auracast delay: an impulse on USB 1 comes out left only, one on USB 2 right only, both at T - L_line; the Auracast
 * slots keep their own delay and never see the hall's channels.
 */
static void test_owners_layout_hall_pair_at_its_delay(void)
{
    enum { CAP = 30000 };
    static int32_t mem[CAP * HUB_TDM_WIDE];
    static int32_t in[F * IN_CH], r0[F * S], r1[F * S];
    memset(mem, 0, sizeof mem);
    hub_delay_line32_t l, lp;
    hub_delay_line32_attach(&l, mem, CAP, HUB_TDM_WIDE_LESS_PAIR);
    hub_delay_line32_attach(&lp, mem + (size_t)CAP * HUB_TDM_WIDE_LESS_PAIR, CAP, 2);
    hub_delay_reader_t ra, rl;
    const uint32_t da = 7000, dl = hub_line_delay_frames(500, HUB_LINE_LATENCY_US_EST, RATE);
    hub_delay_reader_init(&ra, da, 960);
    hub_delay_reader_init(&rl, dl, 960);
    const uint32_t at_l = 5 * F + 17, at_r = 6 * F + 3, at_a = 4 * F + 100;
    int64_t seen_l = -1, seen_r = -1, seen_a = -1;
    for (uint32_t b = 0; b < (at_r + dl) / F + 3; b++) {
        memset(in, 0, sizeof in);
        memset(r0, 0, sizeof r0);
        memset(r1, 0, sizeof r1);
        if (b == at_l / F) {
            in[(at_l % F) * IN_CH + 0] = 0x11111100; /* USB 1 */
        }
        if (b == at_r / F) {
            in[(at_r % F) * IN_CH + 1] = 0x22222200; /* USB 2 */
        }
        if (b == at_a / F) {
            r0[(at_a % F) * S + 0] = in[(at_a % F) * IN_CH + 2] = 0x33333300; /* USB 3 on broadcast 1 (bus A slot 0) */
        }
        TEST_ASSERT_TRUE(hub_line_fill_usb(in, IN_CH, 0, 1, false, r1, F));
        hub_tdm_delay_less_pair(&l, &ra, r0, r1, F);
        pair_through_line(&lp, &rl, r1);
        for (int f = 0; f < F; f++) {
            const int64_t t = (int64_t)b * F + f;
            if (r1[f * S + HUB_LINE_SLOT_L] != 0) {
                TEST_ASSERT_EQUAL_INT32(0x11111100, r1[f * S + HUB_LINE_SLOT_L]);
                TEST_ASSERT_EQUAL_INT64(-1, seen_l);
                seen_l = t;
            }
            if (r1[f * S + HUB_LINE_SLOT_R] != 0) {
                TEST_ASSERT_EQUAL_INT32(0x22222200, r1[f * S + HUB_LINE_SLOT_R]);
                TEST_ASSERT_EQUAL_INT64(-1, seen_r);
                seen_r = t;
            }
            if (r0[f * S + 0] != 0) {
                TEST_ASSERT_EQUAL_INT32(0x33333300, r0[f * S + 0]);
                seen_a = seen_a < 0 ? t : seen_a;
            }
            for (int k = 1; k < S; k++) {
                TEST_ASSERT_EQUAL_INT32(0, r0[f * S + k]); /* the hall's channels never reach bus A */
            }
        }
    }
    TEST_ASSERT_EQUAL_INT64((int64_t)at_l + dl, seen_l);
    TEST_ASSERT_EQUAL_INT64((int64_t)at_r + dl, seen_r);
    TEST_ASSERT_EQUAL_INT64((int64_t)at_a + da, seen_a);
}

void run_hub_line_tests(void)
{
    RUN_TEST(test_fill_usb_pair_one_channel_mono_and_missing);
    RUN_TEST(test_pick_pack_valid_and_text);
    RUN_TEST(test_source_change_dips_without_a_click);
    RUN_TEST(test_steady_blocks_skip_the_selector);
    RUN_TEST(test_owners_layout_hall_pair_at_its_delay);
    RUN_TEST(test_take_pair);
    RUN_TEST(test_six_slots_and_pair_equal_the_8_slot_line);
    RUN_TEST(test_two_lines_move_the_8_slot_lines_bytes);
    RUN_TEST(test_volume_register);
    RUN_TEST(test_init_sequence);
    RUN_TEST(test_pll_arithmetic);
    RUN_TEST(test_status_text);
    RUN_TEST(test_fill_every_stream);
    RUN_TEST(test_fill_stereo_pair_and_short_phone_feeds);
    RUN_TEST(test_bus_a_bit_identical_with_the_line_out);
    RUN_TEST(test_read_pair_equals_the_full_read);
    RUN_TEST(test_line_delay_and_impulse);
    RUN_TEST(test_wire_model_offset_one_reads_slots_2_and_3);
}
