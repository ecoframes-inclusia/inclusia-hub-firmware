/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "show_profile.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* ---------------------------------------------------------------------------------------- */
/* Small helpers                                                                            */
/* ---------------------------------------------------------------------------------------- */

typedef struct {
    const char *p;
    size_t n;
} span_t;

static const uint8_t DEFAULT_GROUP_IP[SHOW_MAX_MCAST_GROUPS][4] = {
    {239, 255, 10, 1}, {239, 255, 10, 2}, {239, 255, 10, 3}, {239, 255, 10, 4}};
static const uint16_t DEFAULT_GROUP_PORT[SHOW_MAX_MCAST_GROUPS] = {5004, 5006, 5008, 5010};
/* Phone-only streams (ADR-0019): the default plan goes on as streams 5..16, phone stream i (0-based)
 * on 239.255.10.(5+i):(5012+2i), i.e. 239.255.10.5:5012 ... 239.255.10.16:5034. */
static show_mcast_group_t default_phone_group(int i)
{
    return (show_mcast_group_t){{239, 255, 10, (uint8_t)(5 + i)}, (uint16_t)(5012 + 2 * i)};
}

static bool is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
}

static char lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static span_t trim(span_t s)
{
    while (s.n > 0 && is_space(s.p[0])) {
        s.p++;
        s.n--;
    }
    while (s.n > 0 && is_space(s.p[s.n - 1])) {
        s.n--;
    }
    return s;
}

/* Case-insensitive comparison of a span with a literal. */
static bool span_is(span_t s, const char *lit)
{
    size_t n = strlen(lit);
    if (s.n != n) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (lower(s.p[i]) != lower(lit[i])) {
            return false;
        }
    }
    return true;
}

#if defined(__GNUC__)
#define PRINTF_LIKE(f, a) __attribute__((format(printf, f, a)))
#else
#define PRINTF_LIKE(f, a)
#endif

PRINTF_LIKE(3, 4) static void set_msg(char *dst, size_t cap, const char *fmt, ...)
{
    if (dst == NULL || cap == 0) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(dst, cap, fmt, ap);
    va_end(ap);
}

bool show_utf8_valid(const char *s, size_t len)
{
    const uint8_t *p = (const uint8_t *)s;
    size_t i = 0;
    while (i < len) {
        uint8_t c = p[i];
        size_t extra;
        uint32_t cp;
        if (c < 0x80) {
            i++;
            continue;
        } else if ((c & 0xE0) == 0xC0) {
            extra = 1;
            cp = c & 0x1Fu;
        } else if ((c & 0xF0) == 0xE0) {
            extra = 2;
            cp = c & 0x0Fu;
        } else if ((c & 0xF8) == 0xF0) {
            extra = 3;
            cp = c & 0x07u;
        } else {
            return false;
        }
        if (extra > len - i - 1) {
            return false;
        }
        for (size_t k = 1; k <= extra; k++) {
            if ((p[i + k] & 0xC0) != 0x80) {
                return false;
            }
            cp = (cp << 6) | (p[i + k] & 0x3Fu);
        }
        /* Reject overlong forms, surrogates and code points above U+10FFFF. */
        static const uint32_t min_cp[4] = {0, 0x80, 0x800, 0x10000};
        if (cp < min_cp[extra] || (cp >= 0xD800 && cp <= 0xDFFF) || cp > 0x10FFFF) {
            return false;
        }
        i += extra + 1;
    }
    return true;
}

static bool has_control_chars(const char *s, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        uint8_t c = (uint8_t)s[i];
        if (c < 0x20 || c == 0x7F) {
            return true;
        }
    }
    return false;
}

/* Text field: UTF-8, no control characters, byte length within [min, cap-1]. */
static bool text_ok(const char *s, size_t len, size_t min, size_t cap)
{
    return len >= min && len <= cap - 1 && show_utf8_valid(s, len) && !has_control_chars(s, len);
}

bool show_preset_valid(const char *preset)
{
    /* <rate>_<set>_<quality>: 8/16/24/32/441 have sets 1..2, 48 has 1..6; quality 1 or 2 (BAP). */
    static const struct {
        const char *rate;
        char max_set;
    } rates[] = {{"8", '2'}, {"16", '2'}, {"24", '2'}, {"32", '2'}, {"441", '2'}, {"48", '6'}};
    if (preset == NULL) {
        return false;
    }
    const char *us = strchr(preset, '_');
    if (us == NULL) {
        return false;
    }
    size_t rate_len = (size_t)(us - preset);
    for (size_t i = 0; i < sizeof rates / sizeof rates[0]; i++) {
        if (strlen(rates[i].rate) == rate_len && strncmp(preset, rates[i].rate, rate_len) == 0) {
            const char *rest = us + 1;
            return rest[0] >= '1' && rest[0] <= rates[i].max_set && rest[1] == '_' &&
                   (rest[2] == '1' || rest[2] == '2') && rest[3] == '\0';
        }
    }
    return false;
}

static bool lang_ok(const char *s, size_t len)
{
    if (len != 3) {
        return false;
    }
    for (size_t i = 0; i < 3; i++) {
        if (s[i] < 'a' || s[i] > 'z') {
            return false;
        }
    }
    return true;
}

static bool is_letter(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

/* [show] ui_lang (2026-10-06): 2..3 letters (ISO 639-3 "ell" or 639-1 "el"), then groups of '-' or '_'
 * and 1..8 letters or digits ("pt-BR", "es-419", "zh_Hant"), 11 bytes at most. */
static bool ui_lang_ok(const char *s, size_t len)
{
    size_t i = 0;
    if (len < 2 || len > SHOW_UI_LANG_MAX - 1) {
        return false;
    }
    while (i < len && is_letter(s[i])) {
        i++;
    }
    if (i < 2 || i > 3) {
        return false;
    }
    while (i < len) {
        if (s[i] != '-' && s[i] != '_') {
            return false;
        }
        size_t start = ++i;
        while (i < len && (is_letter(s[i]) || (s[i] >= '0' && s[i] <= '9'))) {
            i++;
        }
        if (i == start || i - start > 8) {
            return false;
        }
    }
    return true;
}

#define UI_LANG_MSG "show.ui_lang: a language code such as ell, el or pt-BR (up to 11 characters)"
#define ORIG_LANG_MSG "show.original_lang: empty or a 3-letter ISO 639-3 code (or 639-2/B gre, 639-1 el)"

/* Language codes (2026-10-24): Auracast's Language LTV is ISO 639-3. The twenty ISO 639-2/B
 * (bibliographic) codes that differ from ISO 639-3, as "<B><639-3>". */
static const char LANG_B_TO_3[][7] = {
    "albsqi", "armhye", "baqeus", "burmya", "chizho", "czeces", "dutnld", "frefra", "geokat", "gerdeu",
    "greell", "iceisl", "macmkd", "maomri", "maymsa", "perfas", "rumron", "sloslk", "tibbod", "welcym",
};

/* Every ISO 639-1 code as "<639-1><639-3>" (macrolanguages map to the macrolanguage code, e.g. ar ara),
 * then the withdrawn ones old Java and Android still write (iw, in, ji, mo, sh). */
static const char LANG_1_TO_3[][6] = {
    "aaaar", "ababk", "aeave", "afafr", "akaka", "amamh", "anarg", "arara", "asasm", "avava", "ayaym",
    "azaze", "babak", "bebel", "bgbul", "bibis", "bmbam", "bnben", "bobod", "brbre", "bsbos", "cacat",
    "ceche", "chcha", "cocos", "crcre", "csces", "cuchu", "cvchv", "cycym", "dadan", "dedeu", "dvdiv",
    "dzdzo", "eeewe", "elell", "eneng", "eoepo", "esspa", "etest", "eueus", "fafas", "ffful", "fifin",
    "fjfij", "fofao", "frfra", "fyfry", "gagle", "gdgla", "glglg", "gngrn", "guguj", "gvglv", "hahau",
    "heheb", "hihin", "hohmo", "hrhrv", "hthat", "huhun", "hyhye", "hzher", "iaina", "idind", "ieile",
    "igibo", "iiiii", "ikipk", "ioido", "isisl", "itita", "iuiku", "jajpn", "jvjav", "kakat", "kgkon",
    "kikik", "kjkua", "kkkaz", "klkal", "kmkhm", "knkan", "kokor", "krkau", "kskas", "kukur", "kvkom",
    "kwcor", "kykir", "lalat", "lbltz", "lglug", "lilim", "lnlin", "lolao", "ltlit", "lulub", "lvlav",
    "mgmlg", "mhmah", "mimri", "mkmkd", "mlmal", "mnmon", "mrmar", "msmsa", "mtmlt", "mymya", "nanau",
    "nbnob", "ndnde", "nenep", "ngndo", "nlnld", "nnnno", "nonor", "nrnbl", "nvnav", "nynya", "ococi",
    "ojoji", "omorm", "orori", "ososs", "papan", "pipli", "plpol", "pspus", "ptpor", "quque", "rmroh",
    "rnrun", "roron", "rurus", "rwkin", "sasan", "scsrd", "sdsnd", "sesme", "sgsag", "sisin", "skslk",
    "slslv", "smsmo", "snsna", "sosom", "sqsqi", "srsrp", "ssssw", "stsot", "susun", "svswe", "swswa",
    "tatam", "tetel", "tgtgk", "ththa", "titir", "tktuk", "tltgl", "tntsn", "toton", "trtur", "tstso",
    "tttat", "twtwi", "tytah", "uguig", "ukukr", "ururd", "uzuzb", "veven", "vivie", "vovol", "wawln",
    "wowol", "xhxho", "yiyid", "yoyor", "zazha", "zhzho", "zuzul",
    "iwheb", "inind", "jiyid", "moron", "shhbs",
};

show_lang_result_t show_lang_to_639_3(const char *code, size_t len, char out[SHOW_LANG_MAX])
{
    char base[SHOW_LANG_MAX];
    size_t n = 0;
    out[0] = '\0';
    if (code == NULL || len == 0 || len > SHOW_LANG_CODE_MAX) {
        return SHOW_LANG_BAD;
    }
    while (n < len && is_letter(code[n])) {
        if (n == 3) {
            return SHOW_LANG_BAD; /* four letters or more: no ISO 639 code */
        }
        base[n] = lower(code[n]);
        n++;
    }
    if (n < 2) {
        return SHOW_LANG_BAD;
    }
    base[n] = '\0';
    /* BCP 47 subtags (region, script, variant): '-' or '_', then 1..8 letters or digits, as ui_lang. */
    for (size_t i = n; i < len;) {
        if (code[i] != '-' && code[i] != '_') {
            return SHOW_LANG_BAD;
        }
        size_t start = ++i;
        while (i < len && (is_letter(code[i]) || (code[i] >= '0' && code[i] <= '9'))) {
            i++;
        }
        if (i == start || i - start > 8) {
            return SHOW_LANG_BAD;
        }
    }
    if (n == 2) {
        for (size_t i = 0; i < sizeof LANG_1_TO_3 / sizeof LANG_1_TO_3[0]; i++) {
            if (LANG_1_TO_3[i][0] == base[0] && LANG_1_TO_3[i][1] == base[1]) {
                memcpy(out, LANG_1_TO_3[i] + 2, 3);
                out[3] = '\0';
                return SHOW_LANG_NORMALISED;
            }
        }
        return SHOW_LANG_BAD;
    }
    for (size_t i = 0; i < sizeof LANG_B_TO_3 / sizeof LANG_B_TO_3[0]; i++) {
        if (memcmp(LANG_B_TO_3[i], base, 3) == 0) {
            memcpy(out, LANG_B_TO_3[i] + 3, 3);
            out[3] = '\0';
            return SHOW_LANG_NORMALISED;
        }
    }
    memcpy(out, base, SHOW_LANG_MAX);
    return n < len ? SHOW_LANG_NORMALISED : SHOW_LANG_KEPT; /* subtags dropped, or kept as it was */
}

/* ---------------------------------------------------------------------------------------- */
/* Defaults                                                                                 */
/* ---------------------------------------------------------------------------------------- */

void show_profile_blank(show_profile_t *p)
{
    memset(p, 0, sizeof(*p));
    p->mode = SHOW_MODE_NORMAL;
    p->input_channels = 4;
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        show_broadcast_t *b = &p->bcast[i];
        strcpy(b->preset, "24_2_1");
        b->board = i < 2 ? 'A' : 'B';
        b->slot = (uint8_t)(i % 2);
        b->usb_channel = (uint8_t)i;
    }
    for (int g = 0; g < SHOW_MAX_MCAST_GROUPS; g++) {
        memcpy(p->mcast.group[g].ip, DEFAULT_GROUP_IP[g], 4);
        p->mcast.group[g].port = DEFAULT_GROUP_PORT[g];
    }
    p->mcast.sap = true;
    p->mcast.double_send = true;
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        show_phone_stream_t *ph = &p->phone[i];
        ph->usb_channel = (uint8_t)(SHOW_MAX_BROADCASTS + i); /* the mono8/mono16 layout: USB 5..16 */
        ph->group = default_phone_group(i);
    }
    /* [line_out] (2026-11-04): stream 1 at the build's level, as before the section existed. */
    p->line_out.source = SHOW_LINE_SRC_STREAM;
    p->line_out.stream = 1;
    p->line_out.usb_channel = SHOW_LINE_NONE;
    p->line_out.usb_channel_r = SHOW_LINE_NONE;
    p->line_out.other_usb_channel = SHOW_LINE_SAME;
    p->line_out.other_usb_channel_r = SHOW_LINE_SAME;
}

const char *show_line_src_name(int source)
{
    static const char *const names[SHOW_LINE_SRCS] = {"stream", "usb", "off"};
    return source >= 0 && source < SHOW_LINE_SRCS ? names[source] : "?";
}

bool show_line_out_is_default(const show_line_out_t *lo)
{
    return lo->source == SHOW_LINE_SRC_STREAM && lo->stream <= 1 && !lo->level_set;
}

bool show_profile_phone_in_use(const show_profile_t *p, int i)
{
    if (i < 0 || i >= SHOW_MAX_PHONE_STREAMS_ALL) {
        return false;
    }
    const show_phone_stream_t *ph = &p->phone[i];
    return ph->enabled || ph->name[0] != '\0' || ph->lang[0] != '\0' || ph->program_info[0] != '\0' ||
           ph->role != SHOW_ROLE_UNKNOWN;
}

/* Copy at most max bytes of src without splitting a UTF-8 sequence. */
static void copy_utf8_prefix(char *dst, const char *src, size_t max)
{
    size_t n = strlen(src);
    if (n > max) {
        n = max;
        while (n > 0 && ((uint8_t)src[n] & 0xC0) == 0x80) {
            n--;
        }
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* ---------------------------------------------------------------------------------------- */
/* Stereo versions (ADR-0036, 2026-10-29)                                                   */
/* ---------------------------------------------------------------------------------------- */

bool show_stereo_pair_ok(uint8_t usb_channel, bool mix, uint8_t mix_with)
{
    return mix && usb_channel % 2 == 0 && mix_with == usb_channel + 1;
}

bool show_profile_bcast_air_stereo(const show_profile_t *p, int i)
{
    if (p == NULL || i < 0 || i >= SHOW_MAX_BROADCASTS) {
        return false;
    }
    const show_broadcast_t *b = &p->bcast[i];
    return b->enabled && b->stereo && p->auracast_layout == SHOW_AURACAST_LAYOUT_S;
}

/* ---------------------------------------------------------------------------------------- */
/* Each version's role (ADR-0036 S2, 2026-10-30)                                            */
/* ---------------------------------------------------------------------------------------- */

/* In show_role_t order: the numbers are hub_api_role_t's and net_proto's np_role_t's. */
static const char *const ROLE_NAMES[SHOW_ROLES] = {
    "unknown", "original", "dub", "ad", "hoh", "kids", "easy", "commentary", "spoken",
};

const char *show_role_name(int role)
{
    return role >= 0 && role < SHOW_ROLES ? ROLE_NAMES[role] : "?";
}

int show_role_parse(const char *s, size_t len)
{
    if (s == NULL || len == 0) {
        return SHOW_ROLE_UNKNOWN;
    }
    span_t v = {s, len};
    for (int i = 0; i < SHOW_ROLES; i++) {
        if (span_is(v, ROLE_NAMES[i])) {
            return i;
        }
    }
    return -1;
}

/* text cut to at most max bytes on a UTF-8 boundary, trailing spaces dropped, then suffix; "mono" when
 * nothing of text is left. */
static void mono_copy_text(const char *text, const char *suffix, size_t total_max, char *out)
{
    size_t sfx = strlen(suffix);
    copy_utf8_prefix(out, text != NULL ? text : "", total_max - sfx);
    size_t n = strlen(out);
    while (n > 0 && out[n - 1] == ' ') {
        out[--n] = '\0';
    }
    if (n == 0) {
        strcpy(out, "mono");
    } else {
        memcpy(out + n, suffix, sfx + 1);
    }
}

void show_mono_copy_name(const char *name, char out[SHOW_BCAST_NAME_MAX])
{
    mono_copy_text(name, " mono", SHOW_BCAST_NAME_MAX - 1, out);
}

void show_mono_copy_info(const char *program_info, char out[SHOW_MONO_COPY_INFO_MAX])
{
    mono_copy_text(program_info, " - mono", SHOW_MONO_COPY_INFO_MAX - 1, out);
}

void show_mono_copy_preset(const char *preset, char out[SHOW_PRESET_MAX])
{
    size_t n = preset != NULL ? strlen(preset) : 0;
    if (n < SHOW_PRESET_MAX && (strncmp(preset != NULL ? preset : "", "16_", 3) == 0 ||
                                strncmp(preset != NULL ? preset : "", "24_", 3) == 0)) {
        memcpy(out, preset, n + 1);
        return;
    }
    char quality = (n > 0 && preset[n - 1] == '2') ? '2' : '1';
    memcpy(out, "24_2_", 5);
    out[5] = quality;
    out[6] = '\0';
}

void show_profile_default(show_profile_t *p, const char *venue)
{
    static const struct {
        const char *suffix, *lang, *info;
    } table[SHOW_MAX_BROADCASTS] = {
        {" INT", "eng", "International"},
        {" EL", "ell", "\xCE\x95\xCE\xBB\xCE\xBB\xCE\xB7\xCE\xBD\xCE\xB9\xCE\xBA\xCE\xAC"}, /* Ελληνικά */
        {" AD", "ell",
         "\xCE\x91\xCE\xBA\xCE\xBF\xCF\x85\xCF\x83\xCF\x84\xCE\xB9\xCE\xBA\xCE\xAE "         /* Ακουστική */
         "\xCF\x80\xCE\xB5\xCF\x81\xCE\xB9\xCE\xB3\xCF\x81\xCE\xB1\xCF\x86\xCE\xAE"},        /* περιγραφή */
        {" KIDS", "ell",
         "\xCE\xA0\xCE\xB1\xCE\xB9\xCE\xB4\xCE\xB9\xCE\xBA\xCE\xAE "                         /* Παιδική */
         "\xCE\xB5\xCE\xBA\xCE\xB4\xCE\xBF\xCF\x87\xCE\xAE"},                                /* εκδοχή */
    };
    char v[SHOW_BCAST_NAME_MAX - 5]; /* longest suffix " KIDS" is 5 bytes: names stay within 32 bytes */

    show_profile_blank(p);
    if (venue == NULL || venue[0] == '\0') {
        venue = "Cinema";
    }
    copy_utf8_prefix(p->name, venue, SHOW_NAME_MAX - 1);
    copy_utf8_prefix(v, venue, sizeof v - 1);

    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        show_broadcast_t *b = &p->bcast[i];
        b->enabled = true;
        snprintf(b->name, sizeof b->name, "%s%s", v, table[i].suffix);
        strcpy(b->lang, table[i].lang);
        strcpy(b->program_info, table[i].info);
    }
}

/* Broadcast i's route in the default layout for a card with `channels` channels. */
static show_route_t default_route(uint8_t channels, int i)
{
    show_route_t r = {.usb_channel = (uint8_t)i, .mix = false, .mix_with = 0};
    if (channels == 2 * SHOW_MAX_BROADCASTS) {
        /* The 8-channel card: one stereo pair per version (ADR-0009): USB 1+2, 3+4, 5+6, 7+8. Every
         * other card (4, the 16-channel card of ADR-0020) is mono: USB 1..4. */
        r.usb_channel = (uint8_t)(2 * i);
        r.mix = true;
        r.mix_with = (uint8_t)(2 * i + 1);
    }
    return r;
}

/* Phone stream i's route in a blank profile, on any card: USB 5..16 mono (the mono8/mono16 layout). */
static show_route_t default_phone_route(int i)
{
    return (show_route_t){.usb_channel = (uint8_t)(SHOW_MAX_BROADCASTS + i), .mix = false, .mix_with = 0};
}

static show_route_t route_of(const show_broadcast_t *b)
{
    return (show_route_t){.usb_channel = b->usb_channel, .mix = b->mix, .mix_with = b->mix_with};
}

static show_route_t phone_route_of(const show_phone_stream_t *ph)
{
    return (show_route_t){.usb_channel = ph->usb_channel, .mix = ph->mix, .mix_with = ph->mix_with};
}

static void set_route(show_broadcast_t *b, show_route_t r)
{
    b->usb_channel = r.usb_channel;
    b->mix = r.mix;
    b->mix_with = r.mix_with;
}

static void set_phone_route(show_phone_stream_t *ph, show_route_t r)
{
    ph->usb_channel = r.usb_channel;
    ph->mix = r.mix;
    ph->mix_with = r.mix_with;
}

void show_profile_default_ch(show_profile_t *p, const char *venue, uint8_t input_channels)
{
    if (input_channels < SHOW_INPUT_CH_MIN) {
        input_channels = SHOW_INPUT_CH_MIN;
    } else if (input_channels > SHOW_INPUT_CH_MAX) {
        input_channels = SHOW_INPUT_CH_MAX;
    }
    show_profile_default(p, venue);
    p->input_channels = input_channels;
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        show_broadcast_t *b = &p->bcast[i];
        set_route(b, default_route(input_channels, i));
        if (b->usb_channel >= input_channels) {
            b->enabled = false;
        }
    }
}

void show_profile_default_mono8(show_profile_t *p, const char *venue)
{
    /* Broadcasts on USB 1..4 and the blank phone streams on USB 5..8 are already the mono8 layout. */
    show_profile_default(p, venue);
    p->input_channels = 2 * SHOW_MAX_BROADCASTS;
}

void show_profile_default_mono16(show_profile_t *p, const char *venue)
{
    /* As mono8: the blank phone streams are already on USB 5..16. */
    show_profile_default(p, venue);
    p->input_channels = SHOW_MAX_STREAMS;
}

uint8_t show_profile_auto_kbps(unsigned hub_encoded)
{
    /* ADR-0025 point 5, from the bench of 2026-10-06 (CPU at 64/96/128 kbit/s, a listening test). */
    if (hub_encoded <= 4) {
        return 128;
    }
    return hub_encoded <= 6 ? 96 : 64;
}

uint8_t show_profile_mcast_kbps(const show_profile_t *p, unsigned hub_encoded, bool laptop_encoded)
{
    if (p->mcast_quality_kbps != SHOW_MCAST_QUALITY_AUTO) {
        return p->mcast_quality_kbps;
    }
    return laptop_encoded ? 128 : show_profile_auto_kbps(hub_encoded);
}

bool show_profile_set_other_card(show_profile_t *p, uint8_t card_channels)
{
    if (card_channels == 0) {
        memset(&p->other, 0, sizeof p->other);
        memset(p->other_phone, 0, sizeof p->other_phone);
        p->line_out.other_usb_channel = SHOW_LINE_SAME;
        p->line_out.other_usb_channel_r = SHOW_LINE_SAME;
        return true;
    }
    if (card_channels < SHOW_INPUT_CH_MIN || card_channels > SHOW_INPUT_CH_MAX ||
        card_channels == p->input_channels) {
        return false;
    }
    p->other.input_channels = card_channels;
    p->line_out.other_usb_channel = SHOW_LINE_SAME; /* the line out's [line_out] channels on that card too */
    p->line_out.other_usb_channel_r = SHOW_LINE_SAME;
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        p->other.route[i] = default_route(card_channels, i);
    }
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        p->other_phone[i] = default_phone_route(i);
    }
    return true;
}

/* ---------------------------------------------------------------------------------------- */
/* Value parsers                                                                            */
/* ---------------------------------------------------------------------------------------- */

static bool parse_bool(span_t v, bool *out)
{
    static const char *yes[] = {"true", "yes", "on", "1"};
    static const char *no[] = {"false", "no", "off", "0"};
    for (size_t i = 0; i < 4; i++) {
        if (span_is(v, yes[i])) {
            *out = true;
            return true;
        }
        if (span_is(v, no[i])) {
            *out = false;
            return true;
        }
    }
    return false;
}

/* Decimal (optionally signed) or 0x-prefixed hexadecimal integer within [min, max]. */
static bool parse_int(span_t v, int32_t min, int32_t max, int32_t *out)
{
    size_t i = 0;
    bool neg = false;
    int64_t acc = 0;
    if (v.n == 0) {
        return false;
    }
    if (v.p[0] == '-' || v.p[0] == '+') {
        neg = v.p[0] == '-';
        i = 1;
    }
    unsigned base = 10;
    if (v.n - i > 2 && v.p[i] == '0' && lower(v.p[i + 1]) == 'x') {
        base = 16;
        i += 2;
    }
    if (i >= v.n) {
        return false;
    }
    for (; i < v.n; i++) {
        char c = lower(v.p[i]);
        int d;
        if (c >= '0' && c <= '9') {
            d = c - '0';
        } else if (base == 16 && c >= 'a' && c <= 'f') {
            d = c - 'a' + 10;
        } else {
            return false;
        }
        acc = acc * (int64_t)base + d;
        if (acc > 0x7FFFFFFFLL + 1) {
            return false;
        }
    }
    if (neg) {
        acc = -acc;
    }
    if (acc < min || acc > max) {
        return false;
    }
    *out = (int32_t)acc;
    return true;
}

/* "a.b.c.d:port", multicast (224.0.0.0/4) only. */
static bool parse_group(span_t v, show_mcast_group_t *g)
{
    size_t i = 0;
    for (int octet = 0; octet < 4; octet++) {
        uint32_t val = 0;
        size_t digits = 0;
        while (i < v.n && v.p[i] >= '0' && v.p[i] <= '9' && digits < 3) {
            val = val * 10 + (uint32_t)(v.p[i] - '0');
            i++;
            digits++;
        }
        if (digits == 0 || val > 255) {
            return false;
        }
        g->ip[octet] = (uint8_t)val;
        char sep = octet < 3 ? '.' : ':';
        if (i >= v.n || v.p[i] != sep) {
            return false;
        }
        i++;
    }
    /* Port: 1..5 decimal digits, 1..65535. */
    size_t digits = v.n - i;
    uint32_t port = 0;
    if (digits == 0 || digits > 5) {
        return false;
    }
    for (; i < v.n; i++) {
        if (v.p[i] < '0' || v.p[i] > '9') {
            return false;
        }
        port = port * 10 + (uint32_t)(v.p[i] - '0');
    }
    if (port == 0 || port > 65535) {
        return false;
    }
    g->port = (uint16_t)port;
    return g->ip[0] >= 224 && g->ip[0] <= 239;
}

static void span_copy(char *dst, span_t v)
{
    memcpy(dst, v.p, v.n);
    dst[v.n] = '\0';
}

/* ---------------------------------------------------------------------------------------- */
/* Parser                                                                                   */
/* ---------------------------------------------------------------------------------------- */

typedef enum { SEC_NONE, SEC_SHOW, SEC_BCAST, SEC_MCAST, SEC_ROUTES, SEC_PHONE, SEC_LINE, SEC_UNKNOWN } section_t;

typedef struct {
    show_profile_t *p;
    show_parse_result_t *res;
    section_t sec;
    int bidx;                                     /* [broadcast.N] or [phone.N]: N - 1 */
    bool route_usb[SHOW_MAX_BROADCASTS];          /* [routes.<n>ch] set usb_channel.N ... */
    bool route_mix[SHOW_MAX_BROADCASTS];          /* ... and mix_with.N */
    bool route_phone_usb[SHOW_MAX_PHONE_STREAMS_ALL]; /* ... and usb_channel.pN ... */
    bool route_phone_mix[SHOW_MAX_PHONE_STREAMS_ALL]; /* ... and mix_with.pN */
    bool route_line_usb;                          /* ... and line_out.usb_channel ... (2026-11-04) */
    bool route_line_r;                            /* ... and line_out.usb_channel_r */
} parser_t;

/* Adds "<sec>.<idx>.lang <as written> -> <639-3>" to res->notes (2026-10-24); idx 0: "<sec>.<key> ..."
 * ("show.original_lang el -> ell", 2026-10-30). Each entry keeps room for a final "; ..." so a note that
 * does not fit ends the list with it. */
static void note_lang(show_parse_result_t *res, const char *sec, int idx, const char *key, span_t v, const char *to)
{
    char one[48], what[32];
    size_t cap = sizeof res->notes, used = strlen(res->notes);
    res->lang_normalised++;
    if (used >= 3 && strcmp(res->notes + used - 3, "...") == 0) {
        return; /* already full */
    }
    if (idx > 0) {
        snprintf(what, sizeof what, "%s.%d.%s", sec, idx, key);
    } else {
        snprintf(what, sizeof what, "%s.%s", sec, key);
    }
    int n = snprintf(one, sizeof one, "%s%s %.*s -> %s", used != 0 ? "; " : "", what, (int)v.n, v.p, to);
    if (n > 0 && (size_t)n < sizeof one && used + (size_t)n + 6 <= cap) {
        memcpy(res->notes + used, one, (size_t)n + 1);
    } else {
        snprintf(res->notes + used, cap - used, "%s...", used != 0 ? "; " : "");
    }
}

/* [broadcast.N] / [phone.N] lang (2026-10-24): ISO 639-3, or a form show_lang_to_639_3() rewrites
 * (reported in res->notes). Empty means "unset"; validate() requires a lang when enabled. */
static bool apply_lang(parser_t *ps, span_t v, char *dst, const char *sec, int idx)
{
    char tmp[SHOW_LANG_MAX];
    if (v.n == 0) {
        dst[0] = '\0';
        return true;
    }
    show_lang_result_t r = show_lang_to_639_3(v.p, v.n, tmp);
    if (r == SHOW_LANG_BAD) {
        set_msg(ps->res->message, sizeof ps->res->message, "%s.%d.lang: 3-letter ISO 639-3 code (or 639-2/B gre, 639-1 el)",
                sec, idx);
        return false;
    }
    if (r == SHOW_LANG_NORMALISED) {
        note_lang(ps->res, sec, idx, "lang", v, tmp);
    }
    memcpy(dst, tmp, SHOW_LANG_MAX);
    return true;
}

/* [broadcast.N] / [phone.N] role (2026-10-30): a SHOW_ROLE_RULE word in any case; empty = unknown. */
static bool apply_role(parser_t *ps, span_t v, uint8_t *dst, const char *sec, int idx)
{
    int r = show_role_parse(v.p, v.n);
    if (r < 0) {
        set_msg(ps->res->message, sizeof ps->res->message, "%s.%d.role: " SHOW_ROLE_RULE, sec, idx);
        return false;
    }
    *dst = (uint8_t)r;
    return true;
}

/* Returns false and fills res->message on a bad value. Unknown keys only add a warning. */
static bool apply_show_key(parser_t *ps, span_t k, span_t v)
{
    show_profile_t *p = ps->p;
    int32_t n;
    if (span_is(k, "name")) {
        if (!text_ok(v.p, v.n, 0, SHOW_NAME_MAX)) {
            set_msg(ps->res->message, sizeof ps->res->message, "show.name: up to 63 bytes of UTF-8 text");
            return false;
        }
        span_copy(p->name, v);
    } else if (span_is(k, "extra_delay_ms")) {
        if (!parse_int(v, 0, SHOW_DELAY_MAX_MS, &n)) {
            set_msg(ps->res->message, sizeof ps->res->message, "show.extra_delay_ms: integer 0..%d",
                    SHOW_DELAY_MAX_MS);
            return false;
        }
        p->extra_delay_ms = (uint16_t)n;
    } else if (span_is(k, "tx_power_dbm")) {
        if (!parse_int(v, SHOW_TX_POWER_MIN_DBM, SHOW_TX_POWER_MAX_DBM, &n)) {
            set_msg(ps->res->message, sizeof ps->res->message, "show.tx_power_dbm: integer %d..%d",
                    SHOW_TX_POWER_MIN_DBM, SHOW_TX_POWER_MAX_DBM);
            return false;
        }
        p->tx_power_dbm = (int8_t)n;
    } else if (span_is(k, "mode")) {
        if (span_is(v, "normal")) {
            p->mode = SHOW_MODE_NORMAL;
        } else if (span_is(v, "show")) {
            p->mode = SHOW_MODE_SHOW;
        } else {
            set_msg(ps->res->message, sizeof ps->res->message, "show.mode: 'normal' or 'show'");
            return false;
        }
    } else if (span_is(k, "input_channels")) {
        if (!parse_int(v, SHOW_INPUT_CH_MIN, SHOW_INPUT_CH_MAX, &n)) {
            set_msg(ps->res->message, sizeof ps->res->message, "show.input_channels: integer %d..%d",
                    SHOW_INPUT_CH_MIN, SHOW_INPUT_CH_MAX);
            return false;
        }
        p->input_channels = (uint8_t)n;
    } else if (span_is(k, "presentation_ms")) {
        /* Empty means off, as 0 (ADR-0015 point 7: every path plays as before). */
        if (v.n == 0) {
            p->presentation_ms = 0;
            return true;
        }
        if (!parse_int(v, 0, SHOW_PRESENTATION_MAX_MS, &n) || (n != 0 && n < SHOW_PRESENTATION_MIN_MS)) {
            set_msg(ps->res->message, sizeof ps->res->message, "show.presentation_ms: 0 (off) or an integer %d..%d",
                    SHOW_PRESENTATION_MIN_MS, SHOW_PRESENTATION_MAX_MS);
            return false;
        }
        p->presentation_ms = (uint16_t)n;
    } else if (span_is(k, "ui_lang")) {
        /* Empty means the build's language (CONFIG_HUB_UI_LANG). The language part is stored lowercase,
         * a region or script as written ("pt-BR"). */
        if (v.n != 0 && !ui_lang_ok(v.p, v.n)) {
            set_msg(ps->res->message, sizeof ps->res->message, UI_LANG_MSG);
            return false;
        }
        span_copy(p->ui_lang, v);
        for (size_t i = 0; i < v.n && is_letter(p->ui_lang[i]); i++) {
            p->ui_lang[i] = lower(p->ui_lang[i]);
        }
    } else if (span_is(k, "auracast_layout")) {
        /* ADR-0036 point 5 (2026-10-29): A (empty = A) or S; B stays reserved for Option B (24 kHz). */
        if (v.n == 0 || span_is(v, "a")) {
            p->auracast_layout = SHOW_AURACAST_LAYOUT_A;
        } else if (span_is(v, "s")) {
            p->auracast_layout = SHOW_AURACAST_LAYOUT_S;
        } else {
            set_msg(ps->res->message, sizeof ps->res->message, "show.auracast_layout: A or S (B is reserved)");
            return false;
        }
    } else if (span_is(k, "original_lang")) {
        /* ADR-0036 S2 (2026-10-30): the film's language, as lang (other forms rewritten and noted); empty =
         * unknown. */
        char tmp[SHOW_LANG_MAX];
        if (v.n == 0) {
            p->original_lang[0] = '\0';
            return true;
        }
        show_lang_result_t r = show_lang_to_639_3(v.p, v.n, tmp);
        if (r == SHOW_LANG_BAD) {
            set_msg(ps->res->message, sizeof ps->res->message, ORIG_LANG_MSG);
            return false;
        }
        if (r == SHOW_LANG_NORMALISED) {
            note_lang(ps->res, "show", 0, "original_lang", v, tmp);
        }
        memcpy(p->original_lang, tmp, SHOW_LANG_MAX);
    } else {
        ps->res->warnings++;
    }
    return true;
}

static bool apply_bcast_key(parser_t *ps, span_t k, span_t v)
{
    show_broadcast_t *b = &ps->p->bcast[ps->bidx];
    char *msg = ps->res->message;
    size_t mcap = sizeof ps->res->message;
    int idx = ps->bidx + 1;
    int32_t n;
    bool flag;

    if (span_is(k, "enabled")) {
        if (!parse_bool(v, &flag)) {
            set_msg(msg, mcap, "broadcast.%d.enabled: true or false", idx);
            return false;
        }
        b->enabled = flag;
    } else if (span_is(k, "name")) {
        /* Empty means "unset" (as serialised for blank, disabled broadcasts); validate() requires
         * a name for every enabled broadcast. */
        if (v.n > 0 && !text_ok(v.p, v.n, 4, SHOW_BCAST_NAME_MAX)) {
            set_msg(msg, mcap, "broadcast.%d.name: 4..32 bytes of UTF-8 text", idx);
            return false;
        }
        span_copy(b->name, v);
    } else if (span_is(k, "lang")) {
        return apply_lang(ps, v, b->lang, "broadcast", idx);
    } else if (span_is(k, "program_info")) {
        if (!text_ok(v.p, v.n, 0, SHOW_PROGRAM_INFO_MAX)) {
            set_msg(msg, mcap, "broadcast.%d.program_info: up to 63 bytes of UTF-8 text", idx);
            return false;
        }
        span_copy(b->program_info, v);
    } else if (span_is(k, "preset")) {
        char tmp[SHOW_PRESET_MAX];
        if (v.n >= sizeof tmp) {
            set_msg(msg, mcap, "broadcast.%d.preset: unknown BAP preset", idx);
            return false;
        }
        span_copy(tmp, v);
        if (!show_preset_valid(tmp)) {
            set_msg(msg, mcap, "broadcast.%d.preset: unknown BAP preset '%s'", idx, tmp);
            return false;
        }
        memcpy(b->preset, tmp, sizeof tmp);
    } else if (span_is(k, "rtn")) {
        if (!parse_int(v, 0, 15, &n)) {
            set_msg(msg, mcap, "broadcast.%d.rtn: integer 0..15 (0 = preset default)", idx);
            return false;
        }
        b->rtn = (uint8_t)n;
    } else if (span_is(k, "board")) {
        if (span_is(v, "a")) {
            b->board = 'A';
        } else if (span_is(v, "b")) {
            b->board = 'B';
        } else {
            set_msg(msg, mcap, "broadcast.%d.board: A or B", idx);
            return false;
        }
    } else if (span_is(k, "slot")) {
        if (!parse_int(v, 0, SHOW_SLOT_MAX - 1, &n)) { /* 0..1 until 2026-10-24; 4..5 reserved (Option B) */
            set_msg(msg, mcap, "broadcast.%d.slot: integer 0..%d", idx, SHOW_SLOT_MAX - 1);
            return false;
        }
        b->slot = (uint8_t)n;
    } else if (span_is(k, "usb_channel")) {
        if (!parse_int(v, 0, SHOW_INPUT_CH_MAX - 1, &n)) {
            set_msg(msg, mcap, "broadcast.%d.usb_channel: integer 0..%d", idx, SHOW_INPUT_CH_MAX - 1);
            return false;
        }
        b->usb_channel = (uint8_t)n;
    } else if (span_is(k, "mix_with")) {
        /* Empty means mono from usb_channel alone. */
        if (v.n == 0) {
            b->mix = false;
            b->mix_with = 0;
            return true;
        }
        if (!parse_int(v, 0, SHOW_INPUT_CH_MAX - 1, &n)) {
            set_msg(msg, mcap, "broadcast.%d.mix_with: empty (mono) or an integer 0..%d", idx,
                    SHOW_INPUT_CH_MAX - 1);
            return false;
        }
        b->mix = true;
        b->mix_with = (uint8_t)n;
    } else if (span_is(k, "stereo")) {
        /* ADR-0036 (2026-10-29): keep the pair usb_channel + mix_with apart; validate() checks the pair. */
        if (!parse_bool(v, &flag)) {
            set_msg(msg, mcap, "broadcast.%d.stereo: 0 (mono) or 1 (stereo)", idx);
            return false;
        }
        b->stereo = flag;
    } else if (span_is(k, "role")) {
        return apply_role(ps, v, &b->role, "broadcast", idx);
    } else if (span_is(k, "encrypted")) {
        if (!parse_bool(v, &flag)) {
            set_msg(msg, mcap, "broadcast.%d.encrypted: true or false", idx);
            return false;
        }
        b->encrypted = flag;
    } else if (span_is(k, "broadcast_code")) {
        if (!text_ok(v.p, v.n, 0, SHOW_BCAST_CODE_MAX)) {
            set_msg(msg, mcap, "broadcast.%d.broadcast_code: up to 16 bytes of UTF-8 text", idx);
            return false;
        }
        span_copy(b->broadcast_code, v);
    } else if (span_is(k, "broadcast_id")) {
        if (!parse_int(v, 0, 0xFFFFFF, &n)) {
            set_msg(msg, mcap, "broadcast.%d.broadcast_id: 0 (auto) or a 24-bit value", idx);
            return false;
        }
        b->broadcast_id = (uint32_t)n;
    } else {
        ps->res->warnings++;
    }
    return true;
}

/* [phone.N] (ADR-0019): the [broadcast.N] keys a phone-only stream has, with the same rules. */
static bool apply_phone_key(parser_t *ps, span_t k, span_t v)
{
    show_phone_stream_t *ph = &ps->p->phone[ps->bidx];
    char *msg = ps->res->message;
    size_t mcap = sizeof ps->res->message;
    int idx = ps->bidx + 1;
    int32_t n;
    bool flag;

    if (span_is(k, "enabled")) {
        if (!parse_bool(v, &flag)) {
            set_msg(msg, mcap, "phone.%d.enabled: true or false", idx);
            return false;
        }
        ph->enabled = flag;
    } else if (span_is(k, "name")) {
        /* Empty means "unset", as in [broadcast.N]; validate() requires a name when enabled. */
        if (v.n > 0 && !text_ok(v.p, v.n, 4, SHOW_BCAST_NAME_MAX)) {
            set_msg(msg, mcap, "phone.%d.name: 4..32 bytes of UTF-8 text", idx);
            return false;
        }
        span_copy(ph->name, v);
    } else if (span_is(k, "lang")) {
        return apply_lang(ps, v, ph->lang, "phone", idx);
    } else if (span_is(k, "program_info")) {
        if (!text_ok(v.p, v.n, 0, SHOW_PROGRAM_INFO_MAX)) {
            set_msg(msg, mcap, "phone.%d.program_info: up to 63 bytes of UTF-8 text", idx);
            return false;
        }
        span_copy(ph->program_info, v);
    } else if (span_is(k, "usb_channel")) {
        if (!parse_int(v, 0, SHOW_INPUT_CH_MAX - 1, &n)) {
            set_msg(msg, mcap, "phone.%d.usb_channel: integer 0..%d", idx, SHOW_INPUT_CH_MAX - 1);
            return false;
        }
        ph->usb_channel = (uint8_t)n;
    } else if (span_is(k, "mix_with")) {
        /* Empty means mono from usb_channel alone. */
        if (v.n == 0) {
            ph->mix = false;
            ph->mix_with = 0;
            return true;
        }
        if (!parse_int(v, 0, SHOW_INPUT_CH_MAX - 1, &n)) {
            set_msg(msg, mcap, "phone.%d.mix_with: empty (mono) or an integer 0..%d", idx, SHOW_INPUT_CH_MAX - 1);
            return false;
        }
        ph->mix = true;
        ph->mix_with = (uint8_t)n;
    } else if (span_is(k, "stereo")) {
        if (!parse_bool(v, &flag)) {
            set_msg(msg, mcap, "phone.%d.stereo: 0 (mono) or 1 (stereo)", idx);
            return false;
        }
        ph->stereo = flag;
    } else if (span_is(k, "role")) {
        return apply_role(ps, v, &ph->role, "phone", idx);
    } else {
        ps->res->warnings++; /* also preset, board, slot...: a phone-only stream has none of them */
    }
    return true;
}

/* The number 1..max written in s with one or two digits and no leading zero; else 0. */
static int small_number(span_t s, int max)
{
    if (s.n == 0 || s.n > 2 || s.p[0] < '1' || s.p[0] > '9') {
        return 0;
    }
    int v = s.p[0] - '0';
    if (s.n == 2) {
        if (s.p[1] < '0' || s.p[1] > '9') {
            return 0;
        }
        v = 10 * v + (s.p[1] - '0');
    }
    return v <= max ? v : 0;
}

/* N of a key "<prefix>p<N>" (group.p1, usb_channel.p12, ...), N = 1..SHOW_MAX_PHONE_STREAMS_ALL; else 0. */
static int phone_key_index(span_t k, const char *prefix)
{
    size_t n = strlen(prefix);
    if (k.n < n + 2 || !span_is((span_t){k.p, n}, prefix) || lower(k.p[n]) != 'p') {
        return 0;
    }
    return small_number((span_t){k.p + n + 1, k.n - n - 1}, SHOW_MAX_PHONE_STREAMS_ALL);
}

static bool apply_mcast_key(parser_t *ps, span_t k, span_t v)
{
    show_multicast_t *m = &ps->p->mcast;
    char *msg = ps->res->message;
    size_t mcap = sizeof ps->res->message;
    bool flag;

    if (span_is(k, "enabled") || span_is(k, "sap") || span_is(k, "double_send")) {
        if (!parse_bool(v, &flag)) {
            set_msg(msg, mcap, "multicast.%.*s: true or false", (int)k.n, k.p);
            return false;
        }
        if (span_is(k, "enabled")) {
            m->enabled = flag;
        } else if (span_is(k, "sap")) {
            m->sap = flag;
        } else {
            m->double_send = flag;
        }
        return true;
    }
    if (k.n == 7 && span_is((span_t){k.p, 6}, "group.") && k.p[6] >= '1' && k.p[6] <= '0' + SHOW_MAX_MCAST_GROUPS) {
        int g = k.p[6] - '1';
        show_mcast_group_t tmp;
        if (!parse_group(v, &tmp)) {
            set_msg(msg, mcap, "multicast.group.%d: expected a multicast address a.b.c.d:port (224.0.0.0/4)",
                    g + 1);
            return false;
        }
        m->group[g] = tmp;
        return true;
    }
    if (span_is(k, "hub_encode_max")) {
        /* ADR-0023 / ADR-0025 (2026-10-06): 0 or empty = the hub's build default. */
        int32_t n = 0;
        if (v.n != 0 && !parse_int(v, 0, SHOW_HUB_ENCODE_MAX, &n)) {
            set_msg(msg, mcap, "multicast.hub_encode_max: integer 0..%d (0 = the build default)", SHOW_HUB_ENCODE_MAX);
            return false;
        }
        ps->p->mcast_hub_encode_max = (uint8_t)n;
        return true;
    }
    if (span_is(k, "quality")) {
        /* ADR-0025 point 5 (2026-10-06): auto (or empty) = the table by the hub-encoded streams. */
        int32_t n = 0;
        if (v.n != 0 && !span_is(v, "auto") &&
            (!parse_int(v, 64, 128, &n) || (n != 64 && n != 96 && n != 128))) {
            set_msg(msg, mcap, "multicast.quality: auto, 64, 96 or 128 (kbit/s)");
            return false;
        }
        ps->p->mcast_quality_kbps = (uint8_t)n;
        return true;
    }
    int pn = phone_key_index(k, "group.");
    if (pn > 0) {
        show_mcast_group_t tmp;
        if (!parse_group(v, &tmp)) {
            set_msg(msg, mcap, "multicast.group.p%d: expected a multicast address a.b.c.d:port (224.0.0.0/4)", pn);
            return false;
        }
        ps->p->phone[pn - 1].group = tmp;
        return true;
    }
    ps->res->warnings++;
    return true;
}

/* [routes.<n>ch]: usb_channel.N and mix_with.N (N = 1..4), as the [broadcast.N] keys. */
/* A line out channel: empty = SHOW_LINE_NONE, else 0..SHOW_INPUT_CH_MAX-1 (checked against the card by
 * show_profile_validate()). */
static bool parse_line_channel(span_t v, int8_t *out)
{
    int32_t n;
    if (v.n == 0) {
        *out = SHOW_LINE_NONE;
        return true;
    }
    if (!parse_int(v, 0, SHOW_INPUT_CH_MAX - 1, &n)) {
        return false;
    }
    *out = (int8_t)n;
    return true;
}

/* [line_out] (2026-11-04, the hall's own pair). */
static bool apply_line_key(parser_t *ps, span_t k, span_t v)
{
    show_line_out_t *lo = &ps->p->line_out;
    char *msg = ps->res->message;
    size_t mcap = sizeof ps->res->message;
    int32_t n;
    if (span_is(k, "source")) {
        if (v.n == 0 || span_is(v, "stream")) {
            lo->source = SHOW_LINE_SRC_STREAM;
        } else if (span_is(v, "usb")) {
            lo->source = SHOW_LINE_SRC_USB;
        } else if (span_is(v, "off")) {
            lo->source = SHOW_LINE_SRC_OFF;
        } else {
            set_msg(msg, mcap, "line_out.source: stream, usb or off");
            return false;
        }
    } else if (span_is(k, "stream")) {
        if (v.n == 0) {
            lo->stream = 1;
        } else if (parse_int(v, 1, SHOW_LINE_STREAM_MAX, &n)) {
            lo->stream = (uint8_t)n;
        } else {
            set_msg(msg, mcap, "line_out.stream: 1..%d", SHOW_LINE_STREAM_MAX);
            return false;
        }
    } else if (span_is(k, "usb_channel")) {
        if (!parse_line_channel(v, &lo->usb_channel)) {
            set_msg(msg, mcap, "line_out.usb_channel: empty or an integer 0..%d", SHOW_INPUT_CH_MAX - 1);
            return false;
        }
    } else if (span_is(k, "usb_channel_r")) {
        if (!parse_line_channel(v, &lo->usb_channel_r)) {
            set_msg(msg, mcap, "line_out.usb_channel_r: empty, or another channel than usb_channel");
            return false;
        }
    } else if (span_is(k, "mono")) {
        if (!parse_bool(v, &lo->mono)) {
            set_msg(msg, mcap, "line_out.mono: true or false");
            return false;
        }
    } else if (span_is(k, "level_db")) {
        if (v.n == 0) {
            lo->level_set = false;
            lo->level_db = 0;
        } else if (parse_int(v, SHOW_LINE_LEVEL_MIN_DB, SHOW_LINE_LEVEL_MAX_DB, &n)) {
            lo->level_set = true;
            lo->level_db = (int8_t)n;
        } else {
            set_msg(msg, mcap, "line_out.level_db: %d..%d", SHOW_LINE_LEVEL_MIN_DB, SHOW_LINE_LEVEL_MAX_DB);
            return false;
        }
    } else {
        ps->res->warnings++;
    }
    return true;
}

static bool apply_routes_key(parser_t *ps, span_t k, span_t v)
{
    show_other_card_t *o = &ps->p->other;
    char *msg = ps->res->message;
    size_t mcap = sizeof ps->res->message;
    unsigned card = o->input_channels;
    int32_t n;
    int idx;

    if (span_is(k, "line_out.usb_channel")) {
        if (!parse_line_channel(v, &ps->p->line_out.other_usb_channel)) {
            set_msg(msg, mcap, "routes.%uch.line_out.usb_channel: empty or an integer 0..%d", card,
                    SHOW_INPUT_CH_MAX - 1);
            return false;
        }
        ps->route_line_usb = true;
    } else if (span_is(k, "line_out.usb_channel_r")) {
        if (!parse_line_channel(v, &ps->p->line_out.other_usb_channel_r)) {
            set_msg(msg, mcap, "routes.%uch.line_out.usb_channel_r: empty or an integer 0..%d", card,
                    SHOW_INPUT_CH_MAX - 1);
            return false;
        }
        ps->route_line_r = true;
    } else if (k.n == 13 && span_is((span_t){k.p, 12}, "usb_channel.") && k.p[12] >= '1' &&
        k.p[12] <= '0' + SHOW_MAX_BROADCASTS) {
        idx = k.p[12] - '0';
        if (!parse_int(v, 0, SHOW_INPUT_CH_MAX - 1, &n)) {
            set_msg(msg, mcap, "routes.%uch.usb_channel.%d: integer 0..%d", card, idx, SHOW_INPUT_CH_MAX - 1);
            return false;
        }
        o->route[idx - 1].usb_channel = (uint8_t)n;
        ps->route_usb[idx - 1] = true;
    } else if (k.n == 10 && span_is((span_t){k.p, 9}, "mix_with.") && k.p[9] >= '1' &&
               k.p[9] <= '0' + SHOW_MAX_BROADCASTS) {
        idx = k.p[9] - '0';
        show_route_t *r = &o->route[idx - 1];
        ps->route_mix[idx - 1] = true;
        if (v.n == 0) {
            r->mix = false;
            r->mix_with = 0;
            return true;
        }
        if (!parse_int(v, 0, SHOW_INPUT_CH_MAX - 1, &n)) {
            set_msg(msg, mcap, "routes.%uch.mix_with.%d: empty (mono) or an integer 0..%d", card, idx,
                    SHOW_INPUT_CH_MAX - 1);
            return false;
        }
        r->mix = true;
        r->mix_with = (uint8_t)n;
    } else if ((idx = phone_key_index(k, "usb_channel.")) > 0) {
        if (!parse_int(v, 0, SHOW_INPUT_CH_MAX - 1, &n)) {
            set_msg(msg, mcap, "routes.%uch.usb_channel.p%d: integer 0..%d", card, idx, SHOW_INPUT_CH_MAX - 1);
            return false;
        }
        ps->p->other_phone[idx - 1].usb_channel = (uint8_t)n;
        ps->route_phone_usb[idx - 1] = true;
    } else if ((idx = phone_key_index(k, "mix_with.")) > 0) {
        show_route_t *r = &ps->p->other_phone[idx - 1];
        ps->route_phone_mix[idx - 1] = true;
        if (v.n == 0) {
            r->mix = false;
            r->mix_with = 0;
            return true;
        }
        if (!parse_int(v, 0, SHOW_INPUT_CH_MAX - 1, &n)) {
            set_msg(msg, mcap, "routes.%uch.mix_with.p%d: empty (mono) or an integer 0..%d", card, idx,
                    SHOW_INPUT_CH_MAX - 1);
            return false;
        }
        r->mix = true;
        r->mix_with = (uint8_t)n;
    } else {
        ps->res->warnings++;
    }
    return true;
}

static bool open_section(parser_t *ps, span_t name)
{
    if (span_is(name, "show")) {
        ps->sec = SEC_SHOW;
    } else if (span_is(name, "multicast")) {
        ps->sec = SEC_MCAST;
    } else if (span_is(name, "line_out")) {
        ps->sec = SEC_LINE;
    } else if (name.n == 11 && span_is((span_t){name.p, 10}, "broadcast.") && name.p[10] >= '1' &&
               name.p[10] <= '0' + SHOW_MAX_BROADCASTS) {
        ps->sec = SEC_BCAST;
        ps->bidx = name.p[10] - '1';
        ps->p->bcast[ps->bidx].enabled = true; /* a present section is enabled unless it says otherwise */
    } else if (name.n > 6 && span_is((span_t){name.p, 6}, "phone.") &&
               small_number((span_t){name.p + 6, name.n - 6}, SHOW_MAX_PHONE_STREAMS_ALL) > 0) {
        ps->sec = SEC_PHONE;
        ps->bidx = small_number((span_t){name.p + 6, name.n - 6}, SHOW_MAX_PHONE_STREAMS_ALL) - 1;
        ps->p->phone[ps->bidx].enabled = true; /* as [broadcast.N] */
    } else if (name.n > 9 && span_is((span_t){name.p, 7}, "routes.") && span_is((span_t){name.p + name.n - 2, 2}, "ch") &&
               small_number((span_t){name.p + 7, name.n - 9}, SHOW_INPUT_CH_MAX) >= SHOW_INPUT_CH_MIN) {
        /* The routes for the other USB card; one such section per file. It starts from that card's
         * default layout, so an empty section means "the default routes on that card". */
        show_other_card_t *o = &ps->p->other;
        uint8_t card = (uint8_t)small_number((span_t){name.p + 7, name.n - 9}, SHOW_INPUT_CH_MAX);
        if (o->input_channels != 0 && o->input_channels != card) {
            set_msg(ps->res->message, sizeof ps->res->message,
                    "routes.%uch: one [routes.<n>ch] section per file (routes.%uch is there already)",
                    (unsigned)card, (unsigned)o->input_channels);
            return false;
        }
        if (o->input_channels == 0) {
            o->input_channels = card;
            for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
                o->route[i] = default_route(card, i);
            }
            for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
                ps->p->other_phone[i] = default_phone_route(i);
            }
        }
        ps->sec = SEC_ROUTES;
    } else {
        ps->sec = SEC_UNKNOWN;
        ps->res->warnings++;
    }
    return true;
}

bool show_profile_parse(const char *text, size_t len, show_profile_t *out, show_parse_result_t *res)
{
    show_parse_result_t local;
    if (res == NULL) {
        res = &local;
    }
    memset(res, 0, sizeof(*res));
    show_profile_blank(out);

    parser_t ps = {.p = out, .res = res, .sec = SEC_NONE, .bidx = -1};
    size_t pos = 0;
    int line = 0;

    /* UTF-8 byte order mark written by some Windows editors. */
    if (len >= 3 && (uint8_t)text[0] == 0xEF && (uint8_t)text[1] == 0xBB && (uint8_t)text[2] == 0xBF) {
        pos = 3;
    }

    while (pos < len) {
        line++;
        size_t eol = pos;
        while (eol < len && text[eol] != '\n') {
            eol++;
        }
        span_t s = trim((span_t){text + pos, eol - pos});
        pos = eol + 1;

        if (s.n == 0 || s.p[0] == ';' || s.p[0] == '#') {
            continue;
        }
        if (s.p[0] == '[') {
            if (s.n < 2 || s.p[s.n - 1] != ']') {
                res->line = line;
                set_msg(res->message, sizeof res->message, "malformed section header");
                return false;
            }
            if (!open_section(&ps, trim((span_t){s.p + 1, s.n - 2}))) {
                res->line = line;
                return false;
            }
            continue;
        }

        const char *eq = memchr(s.p, '=', s.n);
        if (eq == NULL) {
            res->line = line;
            set_msg(res->message, sizeof res->message, "expected 'key = value'");
            return false;
        }
        span_t key = trim((span_t){s.p, (size_t)(eq - s.p)});
        span_t val = trim((span_t){eq + 1, s.n - (size_t)(eq - s.p) - 1});
        if (val.n >= 2 && val.p[0] == '"' && val.p[val.n - 1] == '"') {
            val.p++;
            val.n -= 2;
        }

        bool ok = true;
        switch (ps.sec) {
            case SEC_NONE:
                res->line = line;
                set_msg(res->message, sizeof res->message, "key outside of a section");
                return false;
            case SEC_SHOW:
                ok = apply_show_key(&ps, key, val);
                break;
            case SEC_BCAST:
                ok = apply_bcast_key(&ps, key, val);
                break;
            case SEC_MCAST:
                ok = apply_mcast_key(&ps, key, val);
                break;
            case SEC_ROUTES:
                ok = apply_routes_key(&ps, key, val);
                break;
            case SEC_PHONE:
                ok = apply_phone_key(&ps, key, val);
                break;
            case SEC_LINE:
                ok = apply_line_key(&ps, key, val);
                break;
            case SEC_UNKNOWN:
                break; /* already warned once for the section */
        }
        if (!ok) {
            res->line = line;
            return false;
        }
    }

    /* In [routes.<n>ch], a usb_channel.N without mix_with.N is mono (not the default layout's mix),
     * whatever the order of the two keys. */
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        if (ps.route_usb[i] && !ps.route_mix[i]) {
            out->other.route[i].mix = false;
            out->other.route[i].mix_with = 0;
        }
    }
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        if (ps.route_phone_usb[i] && !ps.route_phone_mix[i]) {
            out->other_phone[i].mix = false;
            out->other_phone[i].mix_with = 0;
        }
    }
    /* The same for the line out: line_out.usb_channel without line_out.usb_channel_r is one channel on both
     * sides there, not [line_out]'s right channel. */
    if (ps.route_line_usb && !ps.route_line_r) {
        out->line_out.other_usb_channel_r = SHOW_LINE_NONE;
    }

    if (!show_profile_validate(out, res->message, sizeof res->message)) {
        res->line = 0;
        return false;
    }
    return true;
}

/* ---------------------------------------------------------------------------------------- */
/* Validation                                                                               */
/* ---------------------------------------------------------------------------------------- */

/* A USB channel that both broadcasts read (usb_channel, and mix_with when mixing), or -1. The
 * usb_channel pair is tried first. */
static int shared_channel(const show_route_t *a, const show_route_t *b)
{
    const uint8_t ca[2] = {a->usb_channel, a->mix_with};
    const uint8_t cb[2] = {b->usb_channel, b->mix_with};
    int na = a->mix ? 2 : 1;
    int nb = b->mix ? 2 : 1;
    for (int i = 0; i < na; i++) {
        for (int j = 0; j < nb; j++) {
            if (ca[i] == cb[j]) {
                return ca[i];
            }
        }
    }
    return -1;
}

/* A stereo version's route must be a pair (ADR-0036 point 2), never silently mono. card 0: the file's
 * own routes ([broadcast.N] / [phone.N]); else the [routes.<card>ch] route. Channels in the message are
 * 1-based as on the screen, the keys' values 0-based. */
static bool stereo_route_ok(const show_route_t *r, unsigned card, const char *sec, int idx, char *err,
                            size_t err_len)
{
    if (show_stereo_pair_ok(r->usb_channel, r->mix, r->mix_with)) {
        return true;
    }
    char found[16];
    if (r->mix) {
        snprintf(found, sizeof found, "USB %u+%u", r->usb_channel + 1u, r->mix_with + 1u);
    } else {
        snprintf(found, sizeof found, "USB %u", r->usb_channel + 1u);
    }
    unsigned left = r->usb_channel & ~1u; /* the pair the left channel was probably meant in */
    if (card == 0) {
        set_msg(err, err_len, "%s.%d stereo: %s is not a pair; use usb_channel = %u, mix_with = %u (USB %u+%u)", sec,
                idx, found, left, left + 1, left + 1, left + 2);
    } else {
        set_msg(err, err_len, "routes.%uch: %s.%d stereo: %s is not a pair (use USB %u+%u)", card, sec, idx, found,
                left + 1, left + 2);
    }
    return false;
}

/* [routes.<n>ch]: the [broadcast.N] route rules, for the enabled broadcasts, against the other card. */
static bool validate_other_card(const show_profile_t *p, char *err, size_t err_len)
{
    const show_other_card_t *o = &p->other;
    const unsigned card = o->input_channels;
    if (card == 0) {
        return true;
    }
    if (card < SHOW_INPUT_CH_MIN || card > SHOW_INPUT_CH_MAX) {
        set_msg(err, err_len, "routes.%uch: a card of %d..%d channels", card, SHOW_INPUT_CH_MIN, SHOW_INPUT_CH_MAX);
        return false;
    }
    if (card == p->input_channels) {
        set_msg(err, err_len, "routes.%uch: the [broadcast.N] routes are for %u channels already (input_channels)",
                card, card);
        return false;
    }
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        const show_route_t *r = &o->route[i];
        int idx = i + 1;
        if (!p->bcast[i].enabled) {
            continue;
        }
        if (r->usb_channel >= card) {
            set_msg(err, err_len, "routes.%uch.usb_channel.%d %u: must be below %u", card, idx,
                    (unsigned)r->usb_channel, card);
            return false;
        }
        if (r->mix && r->mix_with >= card) {
            set_msg(err, err_len, "routes.%uch.mix_with.%d %u: must be below %u", card, idx, (unsigned)r->mix_with,
                    card);
            return false;
        }
        if (r->mix && r->mix_with == r->usb_channel) {
            set_msg(err, err_len, "routes.%uch.mix_with.%d %u: must differ from usb_channel.%d", card, idx,
                    (unsigned)r->mix_with, idx);
            return false;
        }
        if (p->bcast[i].stereo && !stereo_route_ok(r, card, "broadcast", idx, err, err_len)) {
            return false;
        }
        for (int j = 0; j < i; j++) {
            int ch = p->bcast[j].enabled ? shared_channel(&o->route[j], r) : -1;
            if (ch >= 0) {
                set_msg(err, err_len, "routes.%uch: broadcast.%d and broadcast.%d both use USB channel %u", card,
                        j + 1, idx, (unsigned)ch);
                return false;
            }
        }
    }
    /* The phone-only streams' routes (usb_channel.pN / mix_with.pN) against the same card. */
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        const show_route_t *r = &p->other_phone[i];
        int idx = i + 1;
        if (!p->phone[i].enabled) {
            continue;
        }
        if (r->usb_channel >= card) {
            set_msg(err, err_len, "routes.%uch.usb_channel.p%d %u: must be below %u", card, idx,
                    (unsigned)r->usb_channel, card);
            return false;
        }
        if (r->mix && r->mix_with >= card) {
            set_msg(err, err_len, "routes.%uch.mix_with.p%d %u: must be below %u", card, idx, (unsigned)r->mix_with,
                    card);
            return false;
        }
        if (r->mix && r->mix_with == r->usb_channel) {
            set_msg(err, err_len, "routes.%uch.mix_with.p%d %u: must differ from usb_channel.p%d", card, idx,
                    (unsigned)r->mix_with, idx);
            return false;
        }
        if (p->phone[i].stereo && !stereo_route_ok(r, card, "phone", idx, err, err_len)) {
            return false;
        }
        for (int j = 0; j < SHOW_MAX_BROADCASTS; j++) {
            int ch = p->bcast[j].enabled ? shared_channel(&o->route[j], r) : -1;
            if (ch >= 0) {
                set_msg(err, err_len, "routes.%uch: broadcast.%d and phone.%d both use USB channel %u", card, j + 1,
                        idx, (unsigned)ch);
                return false;
            }
        }
        for (int j = 0; j < i; j++) {
            int ch = p->phone[j].enabled ? shared_channel(&p->other_phone[j], r) : -1;
            if (ch >= 0) {
                set_msg(err, err_len, "routes.%uch: phone.%d and phone.%d both use USB channel %u", card, j + 1, idx,
                        (unsigned)ch);
                return false;
            }
        }
    }
    return true;
}

/* Phone stream i's group; a zero-filled one (a caller that memsets) is the default group.p<i+1>. */
static show_mcast_group_t phone_group(const show_profile_t *p, int i)
{
    show_mcast_group_t g = p->phone[i].group;
    static const uint8_t zero[4] = {0, 0, 0, 0};
    if (g.port == 0 && memcmp(g.ip, zero, 4) == 0) {
        g = default_phone_group(i);
    }
    return g;
}

static bool group_ok(const show_mcast_group_t *g)
{
    return g->ip[0] >= 224 && g->ip[0] <= 239 && g->port != 0;
}

static bool group_same(const show_mcast_group_t *a, const show_mcast_group_t *b)
{
    return memcmp(a->ip, b->ip, 4) == 0 && a->port == b->port;
}

/* [phone.N] (ADR-0019): the enabled ones, against each other and the enabled broadcasts. */
static bool validate_phone_streams(const show_profile_t *p, char *err, size_t err_len)
{
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        const show_phone_stream_t *ph = &p->phone[i];
        int idx = i + 1;
        if (ph->role >= SHOW_ROLES) {
            set_msg(err, err_len, "phone.%d.role: " SHOW_ROLE_RULE, idx);
            return false;
        }
        if (!ph->enabled) {
            continue;
        }
        if (!text_ok(ph->name, strlen(ph->name), 4, SHOW_BCAST_NAME_MAX)) {
            set_msg(err, err_len, "phone.%d.name: 4..32 bytes of UTF-8 text", idx);
            return false;
        }
        if (!lang_ok(ph->lang, strlen(ph->lang))) {
            set_msg(err, err_len, "phone.%d.lang: 3 lowercase letters (ISO 639-3)", idx);
            return false;
        }
        if (!text_ok(ph->program_info, strlen(ph->program_info), 0, SHOW_PROGRAM_INFO_MAX)) {
            set_msg(err, err_len, "phone.%d.program_info: up to 63 bytes of UTF-8 text", idx);
            return false;
        }
        if (ph->usb_channel >= p->input_channels) {
            set_msg(err, err_len, "phone.%d.usb_channel %u: must be below input_channels (%u)", idx,
                    (unsigned)ph->usb_channel, (unsigned)p->input_channels);
            return false;
        }
        if (ph->mix && ph->mix_with >= p->input_channels) {
            set_msg(err, err_len, "phone.%d.mix_with %u: must be below input_channels (%u)", idx,
                    (unsigned)ph->mix_with, (unsigned)p->input_channels);
            return false;
        }
        if (ph->mix && ph->mix_with == ph->usb_channel) {
            set_msg(err, err_len, "phone.%d.mix_with %u: must differ from usb_channel", idx, (unsigned)ph->mix_with);
            return false;
        }
        const show_route_t r = phone_route_of(ph);
        if (ph->stereo && !stereo_route_ok(&r, 0, "phone", idx, err, err_len)) {
            return false;
        }
        for (int j = 0; j < SHOW_MAX_BROADCASTS; j++) {
            const show_broadcast_t *b = &p->bcast[j];
            if (!b->enabled) {
                continue;
            }
            const show_route_t rb = route_of(b);
            int ch = shared_channel(&rb, &r);
            if (ch >= 0) {
                set_msg(err, err_len, "broadcast.%d and phone.%d both use USB channel %u", j + 1, idx, (unsigned)ch);
                return false;
            }
            if (strcmp(b->name, ph->name) == 0) {
                set_msg(err, err_len, "broadcast.%d and phone.%d have the same name", j + 1, idx);
                return false;
            }
        }
        for (int j = 0; j < i; j++) {
            const show_phone_stream_t *o = &p->phone[j];
            if (!o->enabled) {
                continue;
            }
            const show_route_t ro = phone_route_of(o);
            int ch = shared_channel(&ro, &r);
            if (ch >= 0) {
                set_msg(err, err_len, "phone.%d and phone.%d both use USB channel %u", j + 1, idx, (unsigned)ch);
                return false;
            }
            if (strcmp(o->name, ph->name) == 0) {
                set_msg(err, err_len, "phone.%d and phone.%d have the same name", j + 1, idx);
                return false;
            }
        }
        if (!p->mcast.enabled) {
            continue;
        }
        const show_mcast_group_t grp = phone_group(p, i);
        if (!group_ok(&grp)) {
            set_msg(err, err_len, "multicast.group.p%d: not a multicast address/port", idx);
            return false;
        }
        for (int g = 0; g < SHOW_MAX_MCAST_GROUPS; g++) {
            if (group_same(&p->mcast.group[g], &grp)) {
                set_msg(err, err_len, "multicast.group.%d and group.p%d are identical", g + 1, idx);
                return false;
            }
        }
        for (int j = 0; j < i; j++) {
            const show_mcast_group_t other = phone_group(p, j);
            if (p->phone[j].enabled && group_same(&other, &grp)) {
                set_msg(err, err_len, "multicast.group.p%d and group.p%d are identical", j + 1, idx);
                return false;
            }
        }
    }
    return true;
}

/* The layout "S" (ADR-0036 points 5-6): a board with a stereo broadcast sends it on slots 0 (left) and 1
 * (right), its mono copy on slot 2, and one mono broadcast on slot 3. */
static bool validate_layout_s(const show_profile_t *p, char *err, size_t err_len)
{
    if (p->auracast_layout != SHOW_AURACAST_LAYOUT_S) {
        return true;
    }
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        const show_broadcast_t *b = &p->bcast[i];
        int idx = i + 1;
        if (!show_profile_bcast_air_stereo(p, i)) {
            continue;
        }
        if (b->slot != SHOW_LAYOUT_S_SLOT_LEFT) {
            set_msg(err, err_len, "broadcast.%d stereo (layout S): slot must be 0 (left 0, right 1, mono copy 2)", idx);
            return false;
        }
        for (int j = 0; j < SHOW_MAX_BROADCASTS; j++) {
            const show_broadcast_t *o = &p->bcast[j];
            if (j == i || !o->enabled || o->board != b->board) {
                continue;
            }
            if (show_profile_bcast_air_stereo(p, j)) {
                set_msg(err, err_len, "broadcast.%d and broadcast.%d: layout S takes one stereo broadcast per board",
                        i < j ? idx : j + 1, i < j ? j + 1 : idx);
                return false;
            }
            if (o->slot == SHOW_LAYOUT_S_SLOT_RIGHT || o->slot == SHOW_LAYOUT_S_SLOT_MONO_COPY) {
                set_msg(err, err_len, "broadcast.%d: board %c slot %u is broadcast.%d's (layout S: stereo on slots 0..2)",
                        j + 1, o->board, (unsigned)o->slot, idx);
                return false;
            }
        }
        char copy[SHOW_BCAST_NAME_MAX];
        show_mono_copy_name(b->name, copy);
        for (int j = 0; j < SHOW_MAX_BROADCASTS; j++) {
            if (p->bcast[j].enabled && strcmp(p->bcast[j].name, copy) == 0) {
                set_msg(err, err_len, "broadcast.%d's mono copy has the name of broadcast.%d", idx, j + 1);
                return false;
            }
            char other[SHOW_BCAST_NAME_MAX];
            if (j < i && show_profile_bcast_air_stereo(p, j)) {
                show_mono_copy_name(p->bcast[j].name, other);
                if (strcmp(other, copy) == 0) {
                    set_msg(err, err_len, "broadcast.%d and broadcast.%d: their mono copies have the same name", j + 1,
                            idx);
                    return false;
                }
            }
        }
        for (int j = 0; j < SHOW_MAX_PHONE_STREAMS_ALL; j++) {
            if (p->phone[j].enabled && strcmp(p->phone[j].name, copy) == 0) {
                set_msg(err, err_len, "broadcast.%d's mono copy has the name of phone.%d", idx, j + 1);
                return false;
            }
        }
    }
    return true;
}

/* The line out's channels with source usb on a card of `card` channels (2026-11-04); pre is "" or
 * "routes.<n>ch: " for the other card's values. */
static bool line_channels_ok(int l, int r, unsigned card, const char *pre, char *err, size_t err_len)
{
    if (l < 0) {
        set_msg(err, err_len, "%sline_out: source usb needs usb_channel", pre);
        return false;
    }
    if ((unsigned)l >= card) {
        set_msg(err, err_len, "%sline_out.usb_channel: USB 1..%u on this %u-channel profile", pre, card, card);
        return false;
    }
    if (r >= 0 && (unsigned)r >= card) {
        set_msg(err, err_len, "%sline_out.usb_channel_r: USB 1..%u on this %u-channel profile", pre, card, card);
        return false;
    }
    if (r == l) {
        set_msg(err, err_len, "%sline_out.usb_channel_r: empty, or another channel than usb_channel", pre);
        return false;
    }
    return true;
}

static bool line_channel_in_range(int c, bool same_ok)
{
    return (c >= SHOW_LINE_NONE && c < SHOW_INPUT_CH_MAX) || (same_ok && c == SHOW_LINE_SAME);
}

static bool validate_line_out(const show_profile_t *p, char *err, size_t err_len)
{
    const show_line_out_t *lo = &p->line_out;
    if (lo->source >= SHOW_LINE_SRCS) {
        set_msg(err, err_len, "line_out.source: stream, usb or off");
        return false;
    }
    if (lo->stream > SHOW_LINE_STREAM_MAX) { /* 0 (zero-filled) = 1 */
        set_msg(err, err_len, "line_out.stream: 1..%d", SHOW_LINE_STREAM_MAX);
        return false;
    }
    if (lo->level_set && (lo->level_db < SHOW_LINE_LEVEL_MIN_DB || lo->level_db > SHOW_LINE_LEVEL_MAX_DB)) {
        set_msg(err, err_len, "line_out.level_db: %d..%d", SHOW_LINE_LEVEL_MIN_DB, SHOW_LINE_LEVEL_MAX_DB);
        return false;
    }
    if (lo->source != SHOW_LINE_SRC_USB) {
        return true; /* the channels and mono are not used (nor written) */
    }
    if (!line_channel_in_range(lo->usb_channel, false) || !line_channel_in_range(lo->usb_channel_r, false) ||
        !line_channel_in_range(lo->other_usb_channel, true) || !line_channel_in_range(lo->other_usb_channel_r, true)) {
        set_msg(err, err_len, "line_out.usb_channel: empty or an integer 0..%d", SHOW_INPUT_CH_MAX - 1);
        return false;
    }
    if (!line_channels_ok(lo->usb_channel, lo->usb_channel_r, p->input_channels, "", err, err_len)) {
        return false;
    }
    if (p->other.input_channels != 0) {
        char pre[24];
        int l = lo->other_usb_channel == SHOW_LINE_SAME ? lo->usb_channel : lo->other_usb_channel;
        int r = lo->other_usb_channel_r == SHOW_LINE_SAME ? lo->usb_channel_r : lo->other_usb_channel_r;
        snprintf(pre, sizeof pre, "routes.%uch: ", (unsigned)p->other.input_channels);
        if (!line_channels_ok(l, r, p->other.input_channels, pre, err, err_len)) {
            return false;
        }
    }
    return true;
}

bool show_profile_validate(const show_profile_t *p, char *err, size_t err_len)
{
    if (!text_ok(p->name, strlen(p->name), 0, SHOW_NAME_MAX)) {
        set_msg(err, err_len, "show.name: up to 63 bytes of UTF-8 text");
        return false;
    }
    if (p->extra_delay_ms > SHOW_DELAY_MAX_MS) {
        set_msg(err, err_len, "show.extra_delay_ms: 0..%d", SHOW_DELAY_MAX_MS);
        return false;
    }
    if (p->presentation_ms != 0 &&
        (p->presentation_ms < SHOW_PRESENTATION_MIN_MS || p->presentation_ms > SHOW_PRESENTATION_MAX_MS)) {
        set_msg(err, err_len, "show.presentation_ms: 0 (off) or %d..%d", SHOW_PRESENTATION_MIN_MS,
                SHOW_PRESENTATION_MAX_MS);
        return false;
    }
    if (p->presentation_ms != 0 && p->extra_delay_ms != 0) {
        /* T decides the Auracast delay; extra_delay_ms on top would move Auracast off T. */
        set_msg(err, err_len, "show.extra_delay_ms %u: must be 0 when presentation_ms is set",
                (unsigned)p->extra_delay_ms);
        return false;
    }
    if (p->tx_power_dbm < SHOW_TX_POWER_MIN_DBM || p->tx_power_dbm > SHOW_TX_POWER_MAX_DBM) {
        set_msg(err, err_len, "show.tx_power_dbm: %d..%d", SHOW_TX_POWER_MIN_DBM, SHOW_TX_POWER_MAX_DBM);
        return false;
    }
    if (p->mode != SHOW_MODE_NORMAL && p->mode != SHOW_MODE_SHOW) {
        set_msg(err, err_len, "show.mode: normal or show");
        return false;
    }
    if (p->input_channels < SHOW_INPUT_CH_MIN || p->input_channels > SHOW_INPUT_CH_MAX) {
        set_msg(err, err_len, "show.input_channels: %d..%d", SHOW_INPUT_CH_MIN, SHOW_INPUT_CH_MAX);
        return false;
    }
    size_t ui_lang_len = 0;
    while (ui_lang_len < SHOW_UI_LANG_MAX && p->ui_lang[ui_lang_len] != '\0') {
        ui_lang_len++; /* a field without its NUL is too long */
    }
    if (ui_lang_len != 0 && !ui_lang_ok(p->ui_lang, ui_lang_len)) {
        set_msg(err, err_len, UI_LANG_MSG);
        return false;
    }
    if (p->mcast_hub_encode_max > SHOW_HUB_ENCODE_MAX) {
        set_msg(err, err_len, "multicast.hub_encode_max: 0..%d", SHOW_HUB_ENCODE_MAX);
        return false;
    }
    if (p->mcast_quality_kbps != SHOW_MCAST_QUALITY_AUTO && p->mcast_quality_kbps != 64 &&
        p->mcast_quality_kbps != 96 && p->mcast_quality_kbps != 128) {
        set_msg(err, err_len, "multicast.quality: auto, 64, 96 or 128 (kbit/s)");
        return false;
    }
    if (p->auracast_layout != SHOW_AURACAST_LAYOUT_A && p->auracast_layout != SHOW_AURACAST_LAYOUT_S) {
        set_msg(err, err_len, "show.auracast_layout: A or S (B is reserved)");
        return false;
    }
    if (p->original_lang[0] != '\0' &&
        (memchr(p->original_lang, '\0', SHOW_LANG_MAX) == NULL || !lang_ok(p->original_lang, strlen(p->original_lang)))) {
        set_msg(err, err_len, "show.original_lang: empty or 3 lowercase letters (ISO 639-3)");
        return false;
    }

    int enabled = 0;
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        const show_broadcast_t *b = &p->bcast[i];
        int idx = i + 1;
        if (!show_preset_valid(b->preset)) {
            set_msg(err, err_len, "broadcast.%d.preset: unknown BAP preset", idx);
            return false;
        }
        if (b->role >= SHOW_ROLES) {
            set_msg(err, err_len, "broadcast.%d.role: " SHOW_ROLE_RULE, idx);
            return false;
        }
        if (!b->enabled) {
            continue;
        }
        enabled++;
        if (!text_ok(b->name, strlen(b->name), 4, SHOW_BCAST_NAME_MAX)) {
            set_msg(err, err_len, "broadcast.%d.name: 4..32 bytes of UTF-8 text", idx);
            return false;
        }
        if (!lang_ok(b->lang, strlen(b->lang))) {
            set_msg(err, err_len, "broadcast.%d.lang: 3 lowercase letters (ISO 639-3)", idx);
            return false;
        }
        if (!text_ok(b->program_info, strlen(b->program_info), 0, SHOW_PROGRAM_INFO_MAX)) {
            set_msg(err, err_len, "broadcast.%d.program_info: up to 63 bytes of UTF-8 text", idx);
            return false;
        }
        if (b->rtn > 15) {
            set_msg(err, err_len, "broadcast.%d.rtn: 0..15", idx);
            return false;
        }
        if ((b->board != 'A' && b->board != 'B') || b->slot >= SHOW_SLOT_MAX) {
            set_msg(err, err_len, "broadcast.%d: board must be A or B and slot 0..%d", idx, SHOW_SLOT_MAX - 1);
            return false;
        }
        if (b->usb_channel >= p->input_channels) {
            set_msg(err, err_len, "broadcast.%d.usb_channel %u: must be below input_channels (%u)", idx,
                    (unsigned)b->usb_channel, (unsigned)p->input_channels);
            return false;
        }
        if (b->mix && b->mix_with >= p->input_channels) {
            set_msg(err, err_len, "broadcast.%d.mix_with %u: must be below input_channels (%u)", idx,
                    (unsigned)b->mix_with, (unsigned)p->input_channels);
            return false;
        }
        if (b->mix && b->mix_with == b->usb_channel) {
            set_msg(err, err_len, "broadcast.%d.mix_with %u: must differ from usb_channel", idx,
                    (unsigned)b->mix_with);
            return false;
        }
        const show_route_t own = route_of(b);
        if (b->stereo && !stereo_route_ok(&own, 0, "broadcast", idx, err, err_len)) {
            return false;
        }
        if (b->encrypted && !text_ok(b->broadcast_code, strlen(b->broadcast_code), 4, SHOW_BCAST_CODE_MAX)) {
            set_msg(err, err_len, "broadcast.%d.broadcast_code: 4..16 bytes required when encrypted", idx);
            return false;
        }
        if (b->broadcast_id > 0xFFFFFFu) {
            set_msg(err, err_len, "broadcast.%d.broadcast_id: 24-bit value", idx);
            return false;
        }
        for (int j = 0; j < i; j++) {
            const show_broadcast_t *o = &p->bcast[j];
            if (!o->enabled) {
                continue;
            }
            if (o->board == b->board && o->slot == b->slot) {
                set_msg(err, err_len, "broadcast.%d and broadcast.%d both use board %c slot %u", j + 1, idx, b->board,
                        (unsigned)b->slot);
                return false;
            }
            const show_route_t ro = route_of(o), rb = route_of(b);
            int ch = shared_channel(&ro, &rb);
            if (ch >= 0 && o->usb_channel == b->usb_channel) {
                set_msg(err, err_len, "broadcast.%d and broadcast.%d both use usb_channel %u", j + 1, idx,
                        (unsigned)ch);
                return false;
            }
            if (ch >= 0) {
                set_msg(err, err_len, "broadcast.%d and broadcast.%d both use USB channel %u (mix_with)", j + 1,
                        idx, (unsigned)ch);
                return false;
            }
            if (strcmp(o->name, b->name) == 0) {
                set_msg(err, err_len, "broadcast.%d and broadcast.%d have the same name", j + 1, idx);
                return false;
            }
            if (b->broadcast_id != 0 && o->broadcast_id == b->broadcast_id) {
                set_msg(err, err_len, "broadcast.%d and broadcast.%d have the same broadcast_id", j + 1, idx);
                return false;
            }
        }
    }
    if (enabled == 0) {
        set_msg(err, err_len, "no broadcast is enabled");
        return false;
    }
    if (!validate_phone_streams(p, err, err_len)) {
        return false;
    }
    if (!validate_layout_s(p, err, err_len)) {
        return false;
    }
    if (!validate_other_card(p, err, err_len)) {
        return false;
    }
    if (!validate_line_out(p, err, err_len)) {
        return false;
    }

    if (p->mcast.enabled) {
        for (int g = 0; g < SHOW_MAX_MCAST_GROUPS; g++) {
            const show_mcast_group_t *a = &p->mcast.group[g];
            if (a->ip[0] < 224 || a->ip[0] > 239 || a->port == 0) {
                set_msg(err, err_len, "multicast.group.%d: not a multicast address/port", g + 1);
                return false;
            }
            for (int h = 0; h < g; h++) {
                const show_mcast_group_t *o = &p->mcast.group[h];
                if (memcmp(o->ip, a->ip, 4) == 0 && o->port == a->port) {
                    set_msg(err, err_len, "multicast.group.%d and group.%d are identical", h + 1, g + 1);
                    return false;
                }
            }
        }
    }
    return true;
}

bool show_profile_check_card(const show_profile_t *p, uint8_t card_channels, char *err, size_t err_len)
{
    if (p->input_channels == card_channels) {
        return true;
    }
    set_msg(err, err_len, "profile for the %u-channel USB card; this Inclusia has the %u-channel card",
            (unsigned)p->input_channels, (unsigned)card_channels);
    return false;
}

bool show_profile_for_card(show_profile_t *p, uint8_t card_channels, char *err, size_t err_len)
{
    if (p->input_channels == card_channels) {
        return true;
    }
    if (p->other.input_channels != card_channels) {
        return show_profile_check_card(p, card_channels, err, err_len);
    }
    /* Swap, so p->other keeps the routes of the card the file was written for. */
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        const show_route_t mine = route_of(&p->bcast[i]);
        set_route(&p->bcast[i], p->other.route[i]);
        p->other.route[i] = mine;
    }
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        const show_route_t mine = phone_route_of(&p->phone[i]);
        set_phone_route(&p->phone[i], p->other_phone[i]);
        p->other_phone[i] = mine;
    }
    show_line_out_t *lo = &p->line_out; /* each value the [routes.<n>ch] section set (2026-11-04) */
    if (lo->other_usb_channel != SHOW_LINE_SAME) {
        int8_t mine = lo->usb_channel;
        lo->usb_channel = lo->other_usb_channel;
        lo->other_usb_channel = mine;
    }
    if (lo->other_usb_channel_r != SHOW_LINE_SAME) {
        int8_t mine = lo->usb_channel_r;
        lo->usb_channel_r = lo->other_usb_channel_r;
        lo->other_usb_channel_r = mine;
    }
    p->other.input_channels = p->input_channels;
    p->input_channels = card_channels;
    return true;
}

bool show_profile_check_slots(const show_profile_t *p, uint8_t bus_slots, char *err, size_t err_len)
{
    unsigned slots = bus_slots != 0 ? bus_slots : 2; /* 0: a caller without the TDM build's count */
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        const show_broadcast_t *b = &p->bcast[i];
        if (b->enabled && b->slot >= slots) {
            set_msg(err, err_len, "broadcast.%d: board %c slot %u, but this Inclusia sends slots 0..%u per board", i + 1,
                    b->board, (unsigned)b->slot, slots - 1);
            return false;
        }
        if (show_profile_bcast_air_stereo(p, i) && slots <= SHOW_LAYOUT_S_SLOT_MONO_COPY) {
            set_msg(err, err_len, "broadcast.%d stereo needs slots 0..2; this Inclusia sends slots 0..%u per board",
                    i + 1, slots - 1);
            return false;
        }
    }
    return true;
}

bool show_profile_onto_one_board(show_profile_t *p, char board)
{
    if (board != 'A' && board != 'B') {
        return false;
    }
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        p->bcast[i].board = board;
        p->bcast[i].slot = (uint8_t)i;
    }
    return true;
}

/* ---------------------------------------------------------------------------------------- */
/* Serializer                                                                               */
/* ---------------------------------------------------------------------------------------- */

typedef struct {
    char *out;
    size_t cap;
    size_t len;
    bool overflow;
} writer_t;

PRINTF_LIKE(2, 3) static void emit(writer_t *w, const char *fmt, ...)
{
    if (w->overflow) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(w->out + w->len, w->cap - w->len, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= w->cap - w->len) {
        w->overflow = true;
        return;
    }
    w->len += (size_t)n;
}

/* key = value, quoting values that would not survive trimming/quote stripping. */
static void emit_str(writer_t *w, const char *key, const char *val)
{
    size_t n = strlen(val);
    if (n == 0) {
        emit(w, "%s =\n", key);
    } else if (is_space(val[0]) || is_space(val[n - 1]) || val[0] == '"') {
        emit(w, "%s = \"%s\"\n", key, val);
    } else {
        emit(w, "%s = %s\n", key, val);
    }
}

static const char *bool_str(bool b)
{
    return b ? "true" : "false";
}

/* A line out channel: 0-based, or empty for SHOW_LINE_NONE (2026-11-04). */
static void emit_line_channel(writer_t *w, const char *key, int8_t c)
{
    if (c < 0) {
        emit(w, "%s =\n", key);
    } else {
        emit(w, "%s = %d\n", key, (int)c);
    }
}

int show_profile_serialize(const show_profile_t *p, char *out, size_t cap)
{
    if (out == NULL || cap == 0) {
        return -1;
    }
    writer_t w = {.out = out, .cap = cap, .len = 0, .overflow = false};
    out[0] = '\0';

    emit(&w, "; Auracast Cinema show profile (docs/show-profile.md)\n\n[show]\n");
    emit_str(&w, "name", p->name);
    emit(&w, "extra_delay_ms = %u\n", (unsigned)p->extra_delay_ms);
    emit(&w, "tx_power_dbm = %d\n", (int)p->tx_power_dbm);
    emit(&w, "mode = %s\n", p->mode == SHOW_MODE_SHOW ? "show" : "normal");
    emit(&w, "input_channels = %u\n", (unsigned)p->input_channels);
    if (p->presentation_ms != 0) {
        /* Only when on: a profile without T stays exactly as before (older readers, op-app). */
        emit(&w, "presentation_ms = %u\n", (unsigned)p->presentation_ms);
    }
    if (p->ui_lang[0] != '\0') {
        /* Only when set: without it the touchscreen keeps the build's language, as before. */
        emit(&w, "ui_lang = %.*s\n", SHOW_UI_LANG_MAX - 1, p->ui_lang);
    }
    if (p->auracast_layout == SHOW_AURACAST_LAYOUT_S) {
        /* Only when S: a profile in layout A stays exactly as before (ADR-0036, 2026-10-29). */
        emit(&w, "auracast_layout = S\n");
    }
    if (p->original_lang[0] != '\0') {
        /* Only when known: a profile without it stays exactly as before (ADR-0036 S2, 2026-10-30). */
        emit(&w, "original_lang = %.*s\n", SHOW_LANG_MAX - 1, p->original_lang);
    }

    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        const show_broadcast_t *b = &p->bcast[i];
        emit(&w, "\n[broadcast.%d]\n", i + 1);
        emit(&w, "enabled = %s\n", bool_str(b->enabled));
        emit_str(&w, "name", b->name);
        emit_str(&w, "lang", b->lang);
        emit_str(&w, "program_info", b->program_info);
        emit(&w, "preset = %s\n", b->preset);
        emit(&w, "rtn = %u\n", (unsigned)b->rtn);
        emit(&w, "board = %c\n", b->board);
        emit(&w, "slot = %u\n", (unsigned)b->slot);
        emit(&w, "usb_channel = %u\n", (unsigned)b->usb_channel);
        if (b->mix) {
            /* Only when mixing: a mono profile stays exactly as before (older readers, op-app). */
            emit(&w, "mix_with = %u\n", (unsigned)b->mix_with);
        }
        if (b->stereo) {
            /* Only when stereo: a mono version stays exactly as before (ADR-0036, 2026-10-29). */
            emit(&w, "stereo = 1\n");
        }
        if (b->role != SHOW_ROLE_UNKNOWN) {
            /* Only when said: a version without a role stays exactly as before (2026-10-30). */
            emit(&w, "role = %s\n", show_role_name(b->role));
        }
        emit(&w, "encrypted = %s\n", bool_str(b->encrypted));
        emit_str(&w, "broadcast_code", b->broadcast_code);
        if (b->broadcast_id == 0) {
            emit(&w, "broadcast_id = 0\n");
        } else {
            emit(&w, "broadcast_id = 0x%06" PRIX32 "\n", b->broadcast_id);
        }
    }

    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        /* Only the phone-only streams in use: a profile without them stays exactly as before. */
        const show_phone_stream_t *ph = &p->phone[i];
        if (!show_profile_phone_in_use(p, i)) {
            continue;
        }
        emit(&w, "\n[phone.%d]\n", i + 1);
        emit(&w, "enabled = %s\n", bool_str(ph->enabled));
        emit_str(&w, "name", ph->name);
        emit_str(&w, "lang", ph->lang);
        emit_str(&w, "program_info", ph->program_info);
        emit(&w, "usb_channel = %u\n", (unsigned)ph->usb_channel);
        if (ph->mix) {
            emit(&w, "mix_with = %u\n", (unsigned)ph->mix_with);
        }
        if (ph->stereo) {
            emit(&w, "stereo = 1\n");
        }
        if (ph->role != SHOW_ROLE_UNKNOWN) {
            emit(&w, "role = %s\n", show_role_name(ph->role));
        }
    }

    if (p->other.input_channels != 0) {
        /* Only when set: a profile for one card stays exactly as before. */
        emit(&w, "\n[routes.%uch]\n", (unsigned)p->other.input_channels);
        for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
            const show_route_t *r = &p->other.route[i];
            emit(&w, "usb_channel.%d = %u\n", i + 1, (unsigned)r->usb_channel);
            if (r->mix) {
                emit(&w, "mix_with.%d = %u\n", i + 1, (unsigned)r->mix_with);
            }
        }
        for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
            const show_route_t *r = &p->other_phone[i];
            if (!show_profile_phone_in_use(p, i)) {
                continue;
            }
            emit(&w, "usb_channel.p%d = %u\n", i + 1, (unsigned)r->usb_channel);
            if (r->mix) {
                emit(&w, "mix_with.p%d = %u\n", i + 1, (unsigned)r->mix_with);
            }
        }
        /* The line out's channels on that card, only with source usb and when the file set them (2026-11-04). */
        if (p->line_out.source == SHOW_LINE_SRC_USB && p->line_out.other_usb_channel != SHOW_LINE_SAME) {
            emit_line_channel(&w, "line_out.usb_channel", p->line_out.other_usb_channel);
        }
        if (p->line_out.source == SHOW_LINE_SRC_USB && p->line_out.other_usb_channel_r != SHOW_LINE_SAME) {
            emit_line_channel(&w, "line_out.usb_channel_r", p->line_out.other_usb_channel_r);
        }
    }

    emit(&w, "\n[multicast]\n");
    emit(&w, "enabled = %s\n", bool_str(p->mcast.enabled));
    for (int g = 0; g < SHOW_MAX_MCAST_GROUPS; g++) {
        const show_mcast_group_t *a = &p->mcast.group[g];
        emit(&w, "group.%d = %u.%u.%u.%u:%u\n", g + 1, (unsigned)a->ip[0], (unsigned)a->ip[1], (unsigned)a->ip[2],
             (unsigned)a->ip[3], (unsigned)a->port);
    }
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        if (!show_profile_phone_in_use(p, i)) {
            continue;
        }
        const show_mcast_group_t a = phone_group(p, i);
        emit(&w, "group.p%d = %u.%u.%u.%u:%u\n", i + 1, (unsigned)a.ip[0], (unsigned)a.ip[1], (unsigned)a.ip[2],
             (unsigned)a.ip[3], (unsigned)a.port);
    }
    emit(&w, "sap = %s\n", bool_str(p->mcast.sap));
    emit(&w, "double_send = %s\n", bool_str(p->mcast.double_send));
    /* The film plan's keys (2026-10-06), only when not the default: a profile without them stays as before. */
    if (p->mcast_hub_encode_max != 0) {
        emit(&w, "hub_encode_max = %u\n", (unsigned)p->mcast_hub_encode_max);
    }
    if (p->mcast_quality_kbps != SHOW_MCAST_QUALITY_AUTO) {
        emit(&w, "quality = %u\n", (unsigned)p->mcast_quality_kbps);
    }

    const show_line_out_t *lo = &p->line_out;
    if (!show_line_out_is_default(lo)) {
        /* Only when not the default (stream 1 at the build's level): a profile without it stays exactly as
         * before (2026-11-04). source always; stream with a stream other than 1; the channels and mono only
         * with usb (what the source uses); level_db when set. */
        emit(&w, "\n[line_out]\n");
        emit(&w, "source = %s\n", show_line_src_name(lo->source));
        if (lo->source == SHOW_LINE_SRC_STREAM && lo->stream > 1) {
            emit(&w, "stream = %u\n", (unsigned)lo->stream);
        }
        if (lo->source == SHOW_LINE_SRC_USB) {
            emit_line_channel(&w, "usb_channel", lo->usb_channel);
            if (lo->usb_channel_r != SHOW_LINE_NONE) {
                emit_line_channel(&w, "usb_channel_r", lo->usb_channel_r);
            }
            if (lo->mono) {
                emit(&w, "mono = 1\n");
            }
        }
        if (lo->level_set) {
            emit(&w, "level_db = %d\n", (int)lo->level_db);
        }
    }

    if (w.overflow) {
        out[0] = '\0';
        return -1;
    }
    return (int)w.len;
}
