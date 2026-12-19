/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "link_proto.h"

#include <string.h>

/* Little-endian byte writer / reader. Bounds are checked once per message against its size. */
typedef struct {
    uint8_t *p;
} wr_t;

typedef struct {
    const uint8_t *p;
} rd_t;

static void w_u8(wr_t *w, uint8_t v)
{
    *w->p++ = v;
}

static void w_u16(wr_t *w, uint16_t v)
{
    w_u8(w, (uint8_t)(v & 0xFFu));
    w_u8(w, (uint8_t)(v >> 8));
}

static void w_u32(wr_t *w, uint32_t v)
{
    for (int i = 0; i < 4; i++) {
        w_u8(w, (uint8_t)(v >> (8 * i)));
    }
}

static void w_bytes(wr_t *w, const uint8_t *src, size_t n)
{
    memcpy(w->p, src, n);
    w->p += n;
}

static size_t bounded_strlen(const char *s, size_t max)
{
    size_t n = 0;
    while (n < max && s[n] != '\0') {
        n++;
    }
    return n;
}

/* Fixed-size string field: copy up to n-1 bytes, NUL-pad the rest (field always NUL-terminated). */
static void w_str(wr_t *w, const char *s, size_t n)
{
    size_t len = bounded_strlen(s, n - 1);
    memcpy(w->p, s, len);
    memset(w->p + len, 0, n - len);
    w->p += n;
}

static uint8_t r_u8(rd_t *r)
{
    return *r->p++;
}

static uint16_t r_u16(rd_t *r)
{
    uint16_t v = r_u8(r);
    v |= (uint16_t)((uint16_t)r_u8(r) << 8);
    return v;
}

static uint32_t r_u32(rd_t *r)
{
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        v |= (uint32_t)r_u8(r) << (8 * i);
    }
    return v;
}

static void r_bytes(rd_t *r, uint8_t *dst, size_t n)
{
    memcpy(dst, r->p, n);
    r->p += n;
}

static void r_str(rd_t *r, char *dst, size_t n)
{
    memcpy(dst, r->p, n);
    dst[n - 1] = '\0';
    r->p += n;
}

/* ---------------------------------------------------------------------------------------- */

int link_pack_hello(const link_hello_t *m, uint8_t *out, size_t cap)
{
    if (cap < LINK_HELLO_SIZE) {
        return -1;
    }
    wr_t w = {out};
    w_u8(&w, m->proto_ver);
    w_str(&w, m->fw_version, LINK_FW_VERSION_LEN);
    w_u32(&w, m->git_hash);
    return (int)LINK_HELLO_SIZE;
}

bool link_unpack_hello(const uint8_t *p, size_t len, link_hello_t *m)
{
    if (len < LINK_HELLO_SIZE) {
        return false;
    }
    rd_t r = {p};
    m->proto_ver = r_u8(&r);
    r_str(&r, m->fw_version, LINK_FW_VERSION_LEN);
    m->git_hash = r_u32(&r);
    return true;
}

int link_pack_hello_ack(const link_hello_ack_t *m, uint8_t *out, size_t cap)
{
    if (cap < LINK_HELLO_ACK_SIZE) {
        return -1;
    }
    wr_t w = {out};
    w_u8(&w, m->proto_ver);
    w_u8(&w, m->board_role);
    w_u8(&w, m->slot_count);
    w_u8(&w, m->chip_rev_major);
    w_u8(&w, m->chip_rev_minor);
    w_bytes(&w, m->bd_addr, sizeof m->bd_addr);
    w_str(&w, m->fw_version, LINK_FW_VERSION_LEN);
    w_u32(&w, m->git_hash);
    return (int)LINK_HELLO_ACK_SIZE;
}

bool link_unpack_hello_ack(const uint8_t *p, size_t len, link_hello_ack_t *m)
{
    if (len < LINK_HELLO_ACK_SIZE) {
        return false;
    }
    rd_t r = {p};
    m->proto_ver = r_u8(&r);
    m->board_role = r_u8(&r);
    m->slot_count = r_u8(&r);
    m->chip_rev_major = r_u8(&r);
    m->chip_rev_minor = r_u8(&r);
    r_bytes(&r, m->bd_addr, sizeof m->bd_addr);
    r_str(&r, m->fw_version, LINK_FW_VERSION_LEN);
    m->git_hash = r_u32(&r);
    return true;
}

int link_pack_ping(const link_ping_t *m, uint8_t *out, size_t cap)
{
    if (cap < LINK_PING_SIZE) {
        return -1;
    }
    wr_t w = {out};
    w_u32(&w, m->t_ms);
    return (int)LINK_PING_SIZE;
}

bool link_unpack_ping(const uint8_t *p, size_t len, link_ping_t *m)
{
    if (len < LINK_PING_SIZE) {
        return false;
    }
    rd_t r = {p};
    m->t_ms = r_u32(&r);
    return true;
}

int link_pack_set_broadcast(const link_set_broadcast_t *m, uint8_t *out, size_t cap)
{
    if (cap < LINK_SET_BROADCAST_SIZE) {
        return -1;
    }
    wr_t w = {out};
    w_u8(&w, m->slot);
    w_u8(&w, m->enabled);
    w_str(&w, m->preset, LINK_PRESET_LEN);
    w_u8(&w, m->rtn);
    w_u32(&w, m->presentation_delay_us);
    w_u32(&w, m->broadcast_id & 0x00FFFFFFu);
    w_u8(&w, m->encrypted);
    w_bytes(&w, m->broadcast_code, LINK_BCAST_CODE_LEN);
    w_str(&w, m->name, LINK_NAME_LEN);
    w_str(&w, m->lang, LINK_LANG_LEN);
    w_str(&w, m->program_info, LINK_PROGRAM_INFO_LEN);
    w_u8(&w, (uint8_t)m->tx_power_dbm);
    w_u8(&w, m->i2s_channel);
    return (int)LINK_SET_BROADCAST_SIZE;
}

bool link_unpack_set_broadcast(const uint8_t *p, size_t len, link_set_broadcast_t *m)
{
    if (len < LINK_SET_BROADCAST_SIZE) {
        return false;
    }
    rd_t r = {p};
    m->slot = r_u8(&r);
    m->enabled = r_u8(&r);
    r_str(&r, m->preset, LINK_PRESET_LEN);
    m->rtn = r_u8(&r);
    m->presentation_delay_us = r_u32(&r);
    m->broadcast_id = r_u32(&r) & 0x00FFFFFFu;
    m->encrypted = r_u8(&r);
    r_bytes(&r, m->broadcast_code, LINK_BCAST_CODE_LEN);
    r_str(&r, m->name, LINK_NAME_LEN);
    r_str(&r, m->lang, LINK_LANG_LEN);
    r_str(&r, m->program_info, LINK_PROGRAM_INFO_LEN);
    m->tx_power_dbm = (int8_t)r_u8(&r);
    m->i2s_channel = r_u8(&r);
    return true;
}

static int pack_u8_msg(uint8_t v, uint8_t *out, size_t cap)
{
    if (cap < 1) {
        return -1;
    }
    out[0] = v;
    return 1;
}

int link_pack_slot_mask(const link_slot_mask_t *m, uint8_t *out, size_t cap)
{
    return pack_u8_msg(m->slot_mask, out, cap);
}

bool link_unpack_slot_mask(const uint8_t *p, size_t len, link_slot_mask_t *m)
{
    if (len < LINK_SLOT_MASK_SIZE) {
        return false;
    }
    m->slot_mask = p[0];
    return true;
}

int link_pack_set_mode(const link_set_mode_t *m, uint8_t *out, size_t cap)
{
    return pack_u8_msg(m->mode, out, cap);
}

bool link_unpack_set_mode(const uint8_t *p, size_t len, link_set_mode_t *m)
{
    if (len < LINK_SET_MODE_SIZE) {
        return false;
    }
    m->mode = p[0];
    return true;
}

int link_pack_set_input(const link_set_input_t *m, uint8_t *out, size_t cap)
{
    return pack_u8_msg(m->source, out, cap);
}

bool link_unpack_set_input(const uint8_t *p, size_t len, link_set_input_t *m)
{
    if (len < LINK_SET_INPUT_SIZE) {
        return false;
    }
    m->source = p[0];
    return true;
}

int link_pack_set_chan_map(const link_set_chan_map_t *m, uint8_t *out, size_t cap)
{
    if (cap < LINK_SET_CHAN_MAP_SIZE) {
        return -1;
    }
    wr_t w = {out};
    w_bytes(&w, m->chan_map, LINK_CHAN_MAP_LEN);
    w_u8(&w, m->flags);
    return (int)LINK_SET_CHAN_MAP_SIZE;
}

bool link_unpack_set_chan_map(const uint8_t *p, size_t len, link_set_chan_map_t *m)
{
    if (len < LINK_SET_CHAN_MAP_SIZE) {
        return false;
    }
    rd_t r = {p};
    r_bytes(&r, m->chan_map, LINK_CHAN_MAP_LEN);
    m->flags = r_u8(&r);
    return true;
}

unsigned link_chan_map_count(const uint8_t map[LINK_CHAN_MAP_LEN])
{
    unsigned n = 0;
    for (unsigned i = 0; i < LINK_CHAN_COUNT; i++) {
        n += (map[i / 8u] >> (i % 8u)) & 1u;
    }
    return n;
}

bool link_chan_map_valid(const uint8_t map[LINK_CHAN_MAP_LEN])
{
    /* Bits 37..39 live in the top of the last byte. */
    if (map[LINK_CHAN_MAP_LEN - 1u] & (uint8_t)(0xFFu << (LINK_CHAN_COUNT % 8u))) {
        return false;
    }
    return link_chan_map_count(map) >= LINK_CHAN_MAP_MIN_USED;
}

void link_chan_map_all(uint8_t map[LINK_CHAN_MAP_LEN])
{
    memset(map, 0xFF, LINK_CHAN_MAP_LEN - 1u);
    map[LINK_CHAN_MAP_LEN - 1u] = (uint8_t)((1u << (LINK_CHAN_COUNT % 8u)) - 1u);
}

int link_pack_status(const link_status_t *m, uint8_t *out, size_t cap)
{
    if (m->slot_count > LINK_MAX_SLOTS || m->health_count > LINK_MAX_HEALTH) {
        return -1;
    }
    /* A buffer sized for the first layout (callers older than the appended fields) gets that layout. */
    const size_t base = LINK_STATUS_SIZE((size_t)m->slot_count);
    const size_t full = LINK_STATUS_FULL_SIZE((size_t)m->slot_count, (size_t)m->health_count);
    if (cap < base) {
        return -1;
    }
    const bool ext = cap >= full;
    wr_t w = {out};
    w_u32(&w, m->uptime_ms);
    w_u8(&w, m->input_state);
    w_u8(&w, m->slot_count);
    for (unsigned i = 0; i < m->slot_count; i++) {
        w_u8(&w, m->slot[i].state);
        w_u8(&w, m->slot[i].error_code);
        w_u32(&w, m->slot[i].sdu_sent);
        w_u32(&w, m->slot[i].sdu_late);
    }
    w_u32(&w, m->ring_level_us);
    w_u32(&w, (uint32_t)m->drift_mppm);
    w_u32(&w, m->slips);
    w_u32(&w, m->inserts);
    w_u8(&w, m->cpu_enc_pct);
    w_u8(&w, m->cpu_other_pct);
    w_u32(&w, m->heap_internal_free);
    w_u8(&w, (uint8_t)m->tx_power_dbm);
    w_u32(&w, m->i2s_overruns);
    w_u16(&w, m->resets);
    if (!ext) {
        return (int)base;
    }
    w_bytes(&w, m->chan_map, LINK_CHAN_MAP_LEN);
    w_u8(&w, m->chan_map_flags);
    w_u8(&w, m->chan_map_hci);
    w_u16(&w, m->level_window_ms);
    w_u8(&w, m->health_count);
    for (unsigned k = 0; k < m->health_count; k++) {
        const link_slot_health_t *h = &m->health[k];
        w_u8(&w, h->source);
        w_u8(&w, h->input_state);
        w_u16(&w, (uint16_t)h->rms_dbfs_x10);
        w_u16(&w, (uint16_t)h->peak_dbfs_x10);
        w_u8(&w, h->flags);
        w_u32(&w, h->clips);
    }
    return (int)full;
}

bool link_unpack_status(const uint8_t *p, size_t len, link_status_t *m)
{
    if (len < LINK_STATUS_SIZE(0u)) {
        return false;
    }
    uint8_t slots = p[5];
    if (slots > LINK_MAX_SLOTS || len < LINK_STATUS_SIZE((size_t)slots)) {
        return false;
    }
    memset(m, 0, sizeof(*m));
    rd_t r = {p};
    m->uptime_ms = r_u32(&r);
    m->input_state = r_u8(&r);
    m->slot_count = r_u8(&r);
    for (unsigned i = 0; i < slots; i++) {
        m->slot[i].state = r_u8(&r);
        m->slot[i].error_code = r_u8(&r);
        m->slot[i].sdu_sent = r_u32(&r);
        m->slot[i].sdu_late = r_u32(&r);
    }
    m->ring_level_us = r_u32(&r);
    m->drift_mppm = (int32_t)r_u32(&r);
    m->slips = r_u32(&r);
    m->inserts = r_u32(&r);
    m->cpu_enc_pct = r_u8(&r);
    m->cpu_other_pct = r_u8(&r);
    m->heap_internal_free = r_u32(&r);
    m->tx_power_dbm = (int8_t)r_u8(&r);
    m->i2s_overruns = r_u32(&r);
    m->resets = r_u16(&r);
    /* Appended fields: absent in an older sender's STATUS (they stay 0). */
    const size_t base = LINK_STATUS_SIZE((size_t)slots);
    if (len < base + LINK_STATUS_EXT_SIZE(0u)) {
        return true;
    }
    uint8_t health = p[base + LINK_STATUS_EXT_SIZE(0u) - 1u];
    if (health > LINK_MAX_HEALTH || len < base + LINK_STATUS_EXT_SIZE((size_t)health)) {
        return false;
    }
    r_bytes(&r, m->chan_map, LINK_CHAN_MAP_LEN);
    m->chan_map_flags = r_u8(&r);
    m->chan_map_hci = r_u8(&r);
    m->level_window_ms = r_u16(&r);
    m->health_count = r_u8(&r);
    for (unsigned k = 0; k < health; k++) {
        link_slot_health_t *h = &m->health[k];
        h->source = r_u8(&r);
        h->input_state = r_u8(&r);
        h->rms_dbfs_x10 = (int16_t)r_u16(&r);
        h->peak_dbfs_x10 = (int16_t)r_u16(&r);
        h->flags = r_u8(&r);
        h->clips = r_u32(&r);
    }
    return true;
}

int link_pack_event(const link_event_t *m, uint8_t *out, size_t cap)
{
    if (cap < LINK_EVENT_SIZE) {
        return -1;
    }
    wr_t w = {out};
    w_u8(&w, m->level);
    w_u16(&w, m->code);
    w_str(&w, m->text, LINK_EVENT_TEXT_LEN);
    if (cap < LINK_EVENT_FULL_SIZE) {
        return (int)LINK_EVENT_SIZE; /* buffer sized for the first layout */
    }
    w_u8(&w, m->slot_mask);
    w_u32(&w, (uint32_t)m->value);
    return (int)LINK_EVENT_FULL_SIZE;
}

bool link_unpack_event(const uint8_t *p, size_t len, link_event_t *m)
{
    if (len < LINK_EVENT_SIZE) {
        return false;
    }
    rd_t r = {p};
    m->level = r_u8(&r);
    m->code = r_u16(&r);
    r_str(&r, m->text, LINK_EVENT_TEXT_LEN);
    m->slot_mask = 0;
    m->value = 0;
    if (len >= LINK_EVENT_FULL_SIZE) {
        m->slot_mask = r_u8(&r);
        m->value = (int32_t)r_u32(&r);
    }
    return true;
}

int link_pack_monitor_report(const link_monitor_report_t *m, uint8_t *out, size_t cap)
{
    if (cap < LINK_MONITOR_REPORT_SIZE) {
        return -1;
    }
    wr_t w = {out};
    w_u32(&w, m->broadcast_id & 0x00FFFFFFu);
    w_str(&w, m->name, LINK_NAME_LEN);
    w_u8(&w, (uint8_t)m->rssi_dbm);
    w_u32(&w, m->window_ms);
    w_u32(&w, m->recv);
    w_u32(&w, m->lost);
    w_u32(&w, m->err);
    w_u16(&w, m->sync_losses);
    w_u8(&w, m->bis_count);
    return (int)LINK_MONITOR_REPORT_SIZE;
}

bool link_unpack_monitor_report(const uint8_t *p, size_t len, link_monitor_report_t *m)
{
    if (len < LINK_MONITOR_REPORT_SIZE) {
        return false;
    }
    rd_t r = {p};
    m->broadcast_id = r_u32(&r) & 0x00FFFFFFu;
    r_str(&r, m->name, LINK_NAME_LEN);
    m->rssi_dbm = (int8_t)r_u8(&r);
    m->window_ms = r_u32(&r);
    m->recv = r_u32(&r);
    m->lost = r_u32(&r);
    m->err = r_u32(&r);
    m->sync_losses = r_u16(&r);
    m->bis_count = r_u8(&r);
    return true;
}

int link_pack_ack(const link_ack_t *m, uint8_t *out, size_t cap)
{
    if (cap < LINK_ACK_SIZE) {
        return -1;
    }
    wr_t w = {out};
    w_u8(&w, m->acked_seq);
    w_u8(&w, m->acked_type);
    w_u8(&w, m->result);
    return (int)LINK_ACK_SIZE;
}

bool link_unpack_ack(const uint8_t *p, size_t len, link_ack_t *m)
{
    if (len < LINK_ACK_SIZE) {
        return false;
    }
    rd_t r = {p};
    m->acked_seq = r_u8(&r);
    m->acked_type = r_u8(&r);
    m->result = r_u8(&r);
    return true;
}

int link_pack_panel_request(const link_panel_request_t *m, uint8_t *out, size_t cap)
{
    if (m->len == 0 || m->len > LINK_PANEL_REQUEST_MAX || cap < LINK_PANEL_REQUEST_HDR + (size_t)m->len) {
        return -1;
    }
    wr_t w = {out};
    w_u16(&w, m->id);
    w_bytes(&w, (const uint8_t *)m->line, m->len);
    return (int)(LINK_PANEL_REQUEST_HDR + m->len);
}

bool link_unpack_panel_request(const uint8_t *p, size_t len, link_panel_request_t *m)
{
    if (len <= LINK_PANEL_REQUEST_HDR || len > LINK_MAX_PAYLOAD) {
        return false;
    }
    const size_t n = len - LINK_PANEL_REQUEST_HDR;
    if (memchr(p + LINK_PANEL_REQUEST_HDR, 0, n) != NULL) {
        return false;
    }
    rd_t r = {p};
    m->id = r_u16(&r);
    m->len = (uint8_t)n;
    r_bytes(&r, (uint8_t *)m->line, n);
    m->line[n] = '\0';
    return true;
}

int link_pack_panel_answer(const link_panel_answer_t *m, uint8_t *out, size_t cap)
{
    if (m->len > LINK_PANEL_ANSWER_MAX || cap < LINK_PANEL_ANSWER_HDR + (size_t)m->len) {
        return -1;
    }
    wr_t w = {out};
    w_u16(&w, m->id);
    w_u16(&w, m->piece);
    w_u8(&w, m->flags);
    if (m->len > 0) {
        w_bytes(&w, m->data, m->len);
    }
    return (int)(LINK_PANEL_ANSWER_HDR + m->len);
}

bool link_unpack_panel_answer(const uint8_t *p, size_t len, link_panel_answer_t *m)
{
    if (len < LINK_PANEL_ANSWER_HDR || len > LINK_MAX_PAYLOAD) {
        return false;
    }
    rd_t r = {p};
    m->id = r_u16(&r);
    m->piece = r_u16(&r);
    m->flags = r_u8(&r);
    m->len = (uint8_t)(len - LINK_PANEL_ANSWER_HDR);
    m->data = r.p;
    return true;
}

int link_pack_panel_levels(const link_panel_levels_t *m, uint8_t *out, size_t cap)
{
    if (m->stream_count > LINK_PANEL_MAX_STREAMS || m->input_count > LINK_PANEL_MAX_INPUTS) {
        return -1;
    }
    const size_t size = LINK_PANEL_LEVELS_SIZE((size_t)m->stream_count, (size_t)m->input_count);
    if (cap < size) {
        return -1;
    }
    wr_t w = {out};
    w_u32(&w, m->change);
    w_u32(&w, m->pending_id);
    w_u8(&w, m->stream_count);
    w_u8(&w, m->input_count);
    w_u16(&w, m->stream_clip);
    w_u16(&w, m->stream_silent);
    w_u16(&w, m->input_clip);
    w_u16(&w, m->input_silent);
    for (unsigned i = 0; i < m->stream_count; i++) {
        w_u8(&w, m->stream[i].rms);
        w_u8(&w, m->stream[i].peak);
    }
    for (unsigned k = 0; k < m->input_count; k++) {
        w_u8(&w, m->input[k].rms);
        w_u8(&w, m->input[k].peak);
    }
    return (int)size;
}

bool link_unpack_panel_levels(const uint8_t *p, size_t len, link_panel_levels_t *m)
{
    if (len < LINK_PANEL_LEVELS_SIZE(0u, 0u)) {
        return false;
    }
    const uint8_t streams = p[8];
    const uint8_t inputs = p[9];
    if (streams > LINK_PANEL_MAX_STREAMS || inputs > LINK_PANEL_MAX_INPUTS ||
        len < LINK_PANEL_LEVELS_SIZE((size_t)streams, (size_t)inputs)) {
        return false;
    }
    memset(m, 0, sizeof(*m));
    rd_t r = {p};
    m->change = r_u32(&r);
    m->pending_id = r_u32(&r);
    m->stream_count = r_u8(&r);
    m->input_count = r_u8(&r);
    m->stream_clip = r_u16(&r);
    m->stream_silent = r_u16(&r);
    m->input_clip = r_u16(&r);
    m->input_silent = r_u16(&r);
    for (unsigned i = 0; i < streams; i++) {
        m->stream[i].rms = r_u8(&r);
        m->stream[i].peak = r_u8(&r);
    }
    for (unsigned k = 0; k < inputs; k++) {
        m->input[k].rms = r_u8(&r);
        m->input[k].peak = r_u8(&r);
    }
    return true;
}

uint8_t link_panel_level_from_x10(int dbfs_x10)
{
    if (dbfs_x10 <= -600) {
        return 0;
    }
    if (dbfs_x10 >= 0) {
        return LINK_PANEL_LEVEL_MAX;
    }
    return (uint8_t)((dbfs_x10 + 600 + 2) / 5);
}

const char *link_msg_name(uint8_t type)
{
    switch (type) {
        case LINK_MSG_HELLO:
            return "HELLO";
        case LINK_MSG_HELLO_ACK:
            return "HELLO_ACK";
        case LINK_MSG_PING:
            return "PING";
        case LINK_MSG_PONG:
            return "PONG";
        case LINK_MSG_SET_BROADCAST:
            return "SET_BROADCAST";
        case LINK_MSG_START:
            return "START";
        case LINK_MSG_STOP:
            return "STOP";
        case LINK_MSG_SET_MODE:
            return "SET_MODE";
        case LINK_MSG_SET_INPUT:
            return "SET_INPUT";
        case LINK_MSG_SET_CHAN_MAP:
            return "SET_CHAN_MAP";
        case LINK_MSG_STATUS:
            return "STATUS";
        case LINK_MSG_GET_STATUS:
            return "GET_STATUS";
        case LINK_MSG_MONITOR_REPORT:
            return "MONITOR_REPORT";
        case LINK_MSG_EVENT:
            return "EVENT";
        case LINK_MSG_PANEL_REQUEST:
            return "PANEL_REQUEST";
        case LINK_MSG_PANEL_ANSWER:
            return "PANEL_ANSWER";
        case LINK_MSG_PANEL_LEVELS:
            return "PANEL_LEVELS";
        case LINK_MSG_ACK:
            return "ACK";
        default:
            if (type >= LINK_MSG_OTA_FIRST && type <= LINK_MSG_OTA_LAST) {
                return "OTA_RESERVED";
            }
            return "UNKNOWN";
    }
}
