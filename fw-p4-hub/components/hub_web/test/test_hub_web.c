/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of hub_web's pure part (web_core): who asks, the PIN check's answers (the check itself is
 * hub_ctl_check_pin() on the hub; here hub_api_pin_check(), the logic it runs), X-Hub-Client, no CORS,
 * the Host and Origin checks, the rate limit, the bundle, the event frames (now playing too), the
 * backend's answers (JSON and text), and the whole path through hubctl's console_api with a fake hub in
 * hub_ctl_do()'s shape.
 */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "console_api.h"
#include "show_profile.h"
#include "unity.h"
#include "web_core.h"

#define PIN "246810"

/* ------------------------------------------------------------------------- */
/* A scripted backend                                                         */
/* ------------------------------------------------------------------------- */

static struct {
    char line[1024];    /* the last request line */
    int calls;
    const char *answer; /* the whole cable answer to give */
    bool had_who;
    hub_api_origin_t from;
    char who[96];       /* hub_api_who_text() of who asks */
    char journal[16][192];
    int n_journal;
} bk;

/* hub_ctl's now-playing change counter (hub_api_np_view_t.changes). */
static struct {
    uint32_t value;
    uint32_t bump; /* added during each backend call: a report that changed the film or its state */
    int calls;
} fake_np;

static bool fake_np_changes(void *ctx, uint32_t *changes)
{
    fake_np.calls++;
    *changes = fake_np.value;
    return true;
}

static void add_journal(const char *line)
{
    if (bk.n_journal < 16) {
        snprintf(bk.journal[bk.n_journal++], sizeof bk.journal[0], "%s", line);
    }
}

static int script_backend(void *ctx, const hub_api_who_t *who, char *line, char *out, size_t cap)
{
    snprintf(bk.line, sizeof bk.line, "%s", line);
    bk.calls++;
    bk.had_who = who != NULL;
    if (who != NULL) {
        bk.from = who->from;
        hub_api_who_text(who, bk.who, sizeof bk.who);
    }
    snprintf(out, cap, "%s", bk.answer);
    fake_np.value += fake_np.bump;
    return 200;
}

static void script_journal(void *ctx, const char *line)
{
    add_journal(line);
}

/* hub_ctl_check_pin() as hub_ctl has it: hub_api_pin_check() with one guard, wrong PINs journaled. */
static struct {
    const char *pin; /* the hub's PIN; NULL = none */
    bool lan_open;   /* hub_ctl's no-PIN setting for the LAN (ADR-0013): every check passes */
    hub_api_pin_guard_t guard;
    uint64_t now_ms;
    int checks;
    char who[96];
    char given[32];
} fake_pin;

static hub_api_err_t fake_pin_check(void *ctx, const hub_api_who_t *who, const char *given, hub_api_pin_result_t *r)
{
    fake_pin.checks++;
    hub_api_who_text(who, fake_pin.who, sizeof fake_pin.who);
    snprintf(fake_pin.given, sizeof fake_pin.given, "%s", given != NULL ? given : "(none)");
    TEST_ASSERT_EQUAL_INT(HUB_API_FROM_LAN, who->from);
    if (fake_pin.lan_open) {
        memset(r, 0, sizeof *r);
        return HUB_API_OK;
    }
    const hub_api_err_t e = hub_api_pin_check(&fake_pin.guard, fake_pin.pin, given, fake_pin.now_ms, r);
    char line[160];
    if (r->counted) {
        snprintf(line, sizeof line, "%s wrong PIN (%u in a row)", fake_pin.who, (unsigned)fake_pin.guard.fails);
        add_journal(line);
    }
    if (r->locked_now) {
        snprintf(line, sizeof line, "PIN checks locked for %u s", (unsigned)(fake_pin.guard.lock_ms / 1000));
        add_journal(line);
    }
    return e;
}

static bool fake_pin_set(void *ctx)
{
    return fake_pin.pin != NULL;
}

static const uint8_t INDEX_GZ[] = {0x1f, 0x8b, 0x08, 0x00, 'x'};
static const uint8_t APP_GZ[] = {0x1f, 0x8b, 0x08, 0x00, 'y', 'z'};
static const web_file_t FILES[] = {
    {"index.html.gz", INDEX_GZ, sizeof INDEX_GZ},
    {"js/app.js.gz", APP_GZ, sizeof APP_GZ},
};

static char line_buf[WEB_REQUEST_MAX]; /* the hub's sizes (hub_web.c) */
static char out_buf[WEB_ANSWER_MAX];
static const web_buf_t BUF = {line_buf, sizeof line_buf, out_buf, sizeof out_buf, NULL, 0};
static web_t w;
static web_resp_t o;

static uint64_t now_ms = 1000;

static void setup(const char *pin, bool events, uint32_t rate)
{
    memset(&bk, 0, sizeof bk);
    memset(&fake_pin, 0, sizeof fake_pin);
    memset(&fake_np, 0, sizeof fake_np);
    fake_pin.pin = pin;
    bk.answer = "{\"status\":200,\"body\":{\"ok\":true}}";
    const web_config_t cfg = {
        .pin_check = fake_pin_check,
        .pin_set = fake_pin_set,
        .files = FILES,
        .n_files = 2,
        .events = events,
        .rate_per_s = rate,
        .rate_burst = 2 * rate,
        .backend = script_backend,
        .journal = script_journal,
    };
    web_init(&w, &cfg);
}

static void get(const char *target)
{
    fake_pin.now_ms = now_ms;
    const web_req_t r = {.method = WEB_GET, .target = target, .host = "192.168.50.10", .peer = "192.168.50.20",
                         .now_ms = now_ms};
    web_answer(&w, &r, &BUF, &o);
}

static void get_pin(const char *target, const char *pin)
{
    fake_pin.now_ms = now_ms;
    const web_req_t r = {.method = WEB_GET, .target = target, .host = "192.168.50.10", .pin = pin,
                         .peer = "192.168.50.20", .now_ms = now_ms};
    web_answer(&w, &r, &BUF, &o);
}

static void post(const char *target, const char *body, const char *client, const char *pin)
{
    fake_pin.now_ms = now_ms;
    const web_req_t r = {.method = WEB_POST, .target = target, .host = "192.168.50.10", .client = client,
                         .pin = pin, .body = body, .body_len = body ? strlen(body) : 0,
                         .peer = "192.168.50.20", .now_ms = now_ms};
    web_answer(&w, &r, &BUF, &o);
}

static char body_text[WEB_ANSWER_MAX + 1];

static const char *body(void)
{
    snprintf(body_text, sizeof body_text, "%.*s", (int)o.body_len, o.body);
    return body_text;
}

static const char *hdr(const char *name)
{
    for (size_t i = 0; i < o.n_headers; i++) {
        if (strcmp(o.headers[i].name, name) == 0) {
            return o.headers[i].value;
        }
    }
    return NULL;
}

static void assert_error(int status, const char *code)
{
    char want[64];
    snprintf(want, sizeof want, "\"error\":\"%s\"", code);
    TEST_ASSERT_EQUAL_INT(status, o.status);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body(), want), body());
    TEST_ASSERT_EQUAL_STRING("application/json; charset=utf-8", o.content_type);
}

static void assert_no_cors(void)
{
    for (size_t i = 0; i < o.n_headers; i++) {
        TEST_ASSERT_NULL_MESSAGE(strstr(o.headers[i].name, "Access-Control"), o.headers[i].name);
    }
}

/* ------------------------------------------------------------------------- */
/* Tests                                                                      */
/* ------------------------------------------------------------------------- */

static void test_pin_check_gets_who(void)
{
    setup(PIN, true, 0);
    post("/api/v1/action/start", NULL, "op-app/0.2", PIN);
    TEST_ASSERT_EQUAL_INT(200, o.status);
    TEST_ASSERT_EQUAL_INT(1, fake_pin.checks);
    TEST_ASSERT_EQUAL_STRING("lan 192.168.50.20 op-app/0.2", fake_pin.who);
    TEST_ASSERT_EQUAL_STRING(PIN, fake_pin.given);
    post("/api/v1/action/start", NULL, "op-app/0.2", NULL); /* no header: NULL to the check */
    TEST_ASSERT_EQUAL_STRING("(none)", fake_pin.given);
    assert_error(401, "PIN_REQUIRED");

    /* reads without a profile file never ask for the PIN */
    fake_pin.checks = 0;
    get("/api/v1/status");
    get("/api/v1/profiles");
    get("/api/v1/log?n=5");
    TEST_ASSERT_EQUAL_INT(0, fake_pin.checks);
    /* info asks the check with no PIN (info.needs_pin): nothing counted, nothing journaled */
    bk.n_journal = 0;
    get("/api/v1/info");
    TEST_ASSERT_EQUAL_INT(1, fake_pin.checks);
    TEST_ASSERT_EQUAL_STRING("(none)", fake_pin.given);
    TEST_ASSERT_EQUAL_INT(0, fake_pin.guard.fails);
    TEST_ASSERT_EQUAL_INT(0, bk.n_journal);
    fake_pin.checks = 0;
    get_pin("/api/v1/profiles/cinema.ini", PIN);
    TEST_ASSERT_EQUAL_INT(1, fake_pin.checks);

    /* without a PIN check (a build that forgot it) every change is refused */
    const web_config_t none = {.backend = script_backend};
    web_init(&w, &none);
    bk.calls = 0;
    post("/api/v1/action/start", NULL, "op-app/0.2", PIN);
    assert_error(403, "PIN_NOT_SET");
    get_pin("/api/v1/profiles/profile.ini", PIN);
    assert_error(403, "PIN_NOT_SET");
    TEST_ASSERT_EQUAL_INT(0, bk.calls);
}

static void test_reads_forwarded(void)
{
    setup(PIN, true, 0);
    bk.answer = "{\"status\":200,\"body\":{\"api\":1,\"state\":\"setup\"}}";
    get("/api/v1/status");
    TEST_ASSERT_EQUAL_INT(200, o.status);
    TEST_ASSERT_EQUAL_STRING("GET /api/v1/status", bk.line);
    TEST_ASSERT_EQUAL_STRING("{\"api\":1,\"state\":\"setup\"}", body());
    TEST_ASSERT_EQUAL_STRING("application/json; charset=utf-8", o.content_type);
    TEST_ASSERT_EQUAL_STRING("no-store", hdr("Cache-Control"));
    TEST_ASSERT_FALSE(o.changed);
    assert_no_cors();

    get("/api/v1/log?n=5"); /* the query goes along */
    TEST_ASSERT_EQUAL_STRING("GET /api/v1/log?n=5", bk.line);

    bk.answer = "{\"status\":404,\"body\":{\"ok\":false,\"error\":\"NOT_FOUND\",\"message\":\"Unknown request.\"}}";
    get("/api/v1/nothing");
    assert_error(404, "NOT_FOUND");

    /* Python's json.dumps spacing (cable_sim) is taken too */
    bk.answer = "{\"status\": 200, \"body\": {\"a\": 1}}\r\n";
    get("/api/v1/status");
    TEST_ASSERT_EQUAL_INT(200, o.status);
    TEST_ASSERT_EQUAL_STRING("{\"a\": 1}", body());
}

static void test_info_is_the_lans(void)
{
    setup(PIN, true, 0);
    bk.answer = "{\"status\":200,\"body\":{\"api\":1,\"needs_pin\":false,\"pin_set\":false,"
                "\"features\":{\"monitor_out\":true,\"events\":false,\"profiles\":false}}}";
    get("/api/v1/info");
    TEST_ASSERT_EQUAL_STRING("{\"api\":1,\"needs_pin\":true,\"pin_set\":true,"
                             "\"features\":{\"monitor_out\":true,\"events\":true,\"profiles\":false}}",
                             body());
    setup(NULL, false, 0);
    bk.answer = "{\"status\":200,\"body\":{\"needs_pin\": false,\"pin_set\": true,\"features\":{\"events\": true}}}";
    get("/api/v1/info");
    TEST_ASSERT_EQUAL_STRING("{\"needs_pin\": true,\"pin_set\": false,\"features\":{\"events\": false}}", body());

    /* hub_ctl opens the control to the LAN (ADR-0013): no PIN needed, with or without one set */
    setup(NULL, true, 0);
    fake_pin.lan_open = true;
    bk.answer = "{\"status\":200,\"body\":{\"api\":1,\"needs_pin\":true,\"pin_set\":true,\"features\":{\"events\":false}}}";
    get("/api/v1/info");
    TEST_ASSERT_EQUAL_STRING("{\"api\":1,\"needs_pin\":false,\"pin_set\":false,\"features\":{\"events\":true}}", body());
    setup(PIN, true, 0);
    fake_pin.lan_open = true;
    bk.answer = "{\"status\":200,\"body\":{\"api\":1,\"needs_pin\":true,\"pin_set\":true,\"features\":{\"events\":false}}}";
    get("/api/v1/info");
    TEST_ASSERT_EQUAL_STRING("{\"api\":1,\"needs_pin\":false,\"pin_set\":true,\"features\":{\"events\":true}}", body());

    /* while the PIN checks are locked the LAN needs the PIN (and the probe does not add to it) */
    setup(PIN, true, 0);
    for (int i = 0; i < 5; i++) {
        post("/api/v1/action/start", NULL, "t/1", "111111");
    }
    assert_error(429, "LOCKED_OUT");
    const uint32_t fails = fake_pin.guard.fails;
    bk.answer = "{\"status\":200,\"body\":{\"needs_pin\":false}}";
    get("/api/v1/info");
    TEST_ASSERT_EQUAL_STRING("{\"needs_pin\":true}", body());
    TEST_ASSERT_EQUAL_UINT32(fails, fake_pin.guard.fails);
}

/* ADR-0013: the admin phone app on the audience's open Wi-Fi, no PIN. Only the PIN goes; the rest stays. */
static void test_open_lan(void)
{
    setup(NULL, true, 0);
    fake_pin.lan_open = true;
    post("/api/v1/action/stop", "confirm=1", "admin-app/0.1", NULL);
    TEST_ASSERT_EQUAL_INT(200, o.status);
    TEST_ASSERT_EQUAL_STRING("POST /api/v1/action/stop confirm=1", bk.line);
    TEST_ASSERT_EQUAL_STRING("lan 192.168.50.20 admin-app/0.1", bk.who); /* hub_ctl journals who asks */
    get("/api/v1/profiles/profile.ini"); /* the file may hold a broadcast code: open too (ADR-0013) */
    TEST_ASSERT_EQUAL_INT(200, o.status);
    TEST_ASSERT_EQUAL_STRING("GET /api/v1/profiles/profile.ini", bk.line);

    /* still: X-Hub-Client on every change, no CORS, no page from another site, no escaped paths */
    bk.calls = 0;
    post("/api/v1/action/stop", "confirm=1", NULL, NULL);
    assert_error(400, "BAD_REQUEST");
    const web_req_t pre = {.method = WEB_OPTIONS, .target = "/api/v1/action/stop", .host = "192.168.50.10",
                           .origin = "http://evil.example", .now_ms = now_ms};
    web_answer(&w, &pre, &BUF, &o);
    TEST_ASSERT_EQUAL_INT(405, o.status);
    assert_no_cors();
    const web_req_t csrf = {.method = WEB_POST, .target = "/api/v1/action/stop", .host = "192.168.50.10",
                            .origin = "http://evil.example", .client = "x/1", .peer = "192.168.50.77",
                            .now_ms = now_ms};
    web_answer(&w, &csrf, &BUF, &o);
    assert_error(400, "BAD_REQUEST");
    const web_req_t rebind = {.method = WEB_POST, .target = "/api/v1/action/stop", .host = "hub.evil.example",
                              .client = "x/1", .now_ms = now_ms};
    web_answer(&w, &rebind, &BUF, &o);
    assert_error(400, "BAD_REQUEST");
    get("/api/v1/%70rofiles/profile.ini");
    assert_error(400, "BAD_REQUEST");
    TEST_ASSERT_EQUAL_INT(0, bk.calls);

    /* the admin app: its web view shows the page from the hub (Host = the address from SAP, Origin =
     * that page), and the app's own requests carry no Origin; an mDNS name works too */
    const web_req_t webview = {.method = WEB_POST, .target = "/api/v1/action/start", .host = "192.168.50.10",
                               .origin = "http://192.168.50.10", .client = "op-app/0.3", .peer = "192.168.50.31",
                               .now_ms = now_ms};
    web_answer(&w, &webview, &BUF, &o);
    TEST_ASSERT_EQUAL_INT(200, o.status);
    TEST_ASSERT_EQUAL_STRING("lan 192.168.50.31 op-app/0.3", bk.who);
    const web_req_t app = {.method = WEB_POST, .target = "/api/v1/action/start", .host = "192.168.50.10:80",
                           .client = "admin-app/0.1", .peer = "192.168.50.31", .now_ms = now_ms};
    web_answer(&w, &app, &BUF, &o);
    TEST_ASSERT_EQUAL_INT(200, o.status);
    const web_req_t mdns = {.method = WEB_GET, .target = "/", .host = "auracast-hub.local", .now_ms = now_ms};
    web_answer(&w, &mdns, &BUF, &o);
    TEST_ASSERT_EQUAL_INT(200, o.status);
    TEST_ASSERT_EQUAL_STRING("gzip", hdr("Content-Encoding"));

    /* the rate limit stays */
    setup(NULL, true, 5);
    fake_pin.lan_open = true;
    int busy = 0;
    for (int i = 0; i < 12; i++) {
        post("/api/v1/action/start", NULL, "admin-app/0.1", NULL);
        busy += o.status == 503;
    }
    TEST_ASSERT_EQUAL_INT(2, busy);
}

static void test_text_answers(void)
{
    setup(PIN, true, 0);
    bk.answer = "{\"status\":200,\"body\":\"[show]\\nname = Caf\\u00e9 \\ud83d\\ude00 \\\"x\\\" \\\\ \\/\"}";
    get_pin("/api/v1/profiles/cinema.ini", PIN);
    TEST_ASSERT_EQUAL_INT(200, o.status);
    TEST_ASSERT_EQUAL_STRING("text/plain; charset=utf-8", o.content_type);
    TEST_ASSERT_EQUAL_STRING("[show]\nname = Caf\xc3\xa9 \xf0\x9f\x98\x80 \"x\" \\ /", body());

    bk.answer = "{\"status\":200,\"body\":\"bad \\q escape\"}";
    get("/api/v1/log.txt");
    assert_error(503, "BUSY");
    bk.answer = "not an answer";
    get("/api/v1/status");
    assert_error(503, "BUSY");
    bk.answer = "{\"status\":20,\"body\":{}}";
    get("/api/v1/status");
    assert_error(503, "BUSY");
}

static void test_post_needs_client(void)
{
    setup(PIN, true, 0);
    post("/api/v1/action/start", NULL, NULL, PIN);
    assert_error(400, "BAD_REQUEST");
    TEST_ASSERT_NOT_NULL(strstr(body(), "X-Hub-Client"));
    post("/api/v1/action/start", NULL, "", PIN);
    assert_error(400, "BAD_REQUEST");
    TEST_ASSERT_EQUAL_INT(0, bk.calls);
    TEST_ASSERT_EQUAL_STRING("lan 192.168.50.20 start -> BAD_REQUEST (no X-Hub-Client)", bk.journal[0]);
    TEST_ASSERT_EQUAL_INT(0, fake_pin.checks); /* refused before the PIN counts */
}

static void test_post_forwarded(void)
{
    setup(PIN, true, 0);
    post("/api/v1/action/route", "broadcast=2&ch=2&ch2=3&confirm=1", "op-app/0.2", PIN);
    TEST_ASSERT_EQUAL_INT(200, o.status);
    TEST_ASSERT_EQUAL_STRING("POST /api/v1/action/route broadcast=2&ch=2&ch2=3&confirm=1", bk.line);
    TEST_ASSERT_TRUE(bk.had_who);
    TEST_ASSERT_EQUAL_INT(HUB_API_FROM_LAN, bk.from);
    TEST_ASSERT_EQUAL_STRING("lan 192.168.50.20 op-app/0.2", bk.who);
    TEST_ASSERT_TRUE(o.changed);
    assert_no_cors();

    post("/api/v1/action/start", NULL, "op-app/0.2", PIN);
    TEST_ASSERT_EQUAL_STRING("POST /api/v1/action/start", bk.line);

    /* a body that is not URL-encoded (a raw space would start the next field of a cable line) */
    bk.calls = 0;
    post("/api/v1/action/route", "broadcast=2 GET", "op-app/0.2", PIN);
    assert_error(400, "BAD_REQUEST");
    post("/api/v1/action/route", "name=caf\xc3\xa9", "op-app/0.2", PIN);
    assert_error(400, "BAD_REQUEST");
    TEST_ASSERT_EQUAL_INT(0, bk.calls);

    /* a client name with spaces or control bytes is passed on safely */
    post("/api/v1/action/start", NULL, "op app\x01", PIN);
    TEST_ASSERT_EQUAL_STRING("lan 192.168.50.20 op_app_", bk.who);
    /* reads name who asks too */
    get("/api/v1/status");
    TEST_ASSERT_EQUAL_STRING("lan 192.168.50.20", bk.who);
}

static void test_pin_and_lockout(void)
{
    setup(PIN, true, 0);
    now_ms = 1000;
    post("/api/v1/action/start", NULL, "t/1", NULL);
    assert_error(401, "PIN_REQUIRED");
    post("/api/v1/action/start", NULL, "t/1", "");
    assert_error(401, "PIN_REQUIRED");
    TEST_ASSERT_EQUAL_INT(0, bk.calls);

    for (int i = 1; i <= 4; i++) {
        post("/api/v1/action/start", NULL, "t/1", "111111");
        assert_error(403, "PIN_WRONG");
        char want[32];
        snprintf(want, sizeof want, "\"attempts_left\":%d", 5 - i);
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body(), want), body());
    }
    /* web_core journals the refusals the check did not count; the check journals the wrong PINs */
    TEST_ASSERT_EQUAL_STRING("lan 192.168.50.20 t/1 start -> PIN_REQUIRED", bk.journal[0]);
    TEST_ASSERT_EQUAL_STRING("lan 192.168.50.20 t/1 wrong PIN (1 in a row)", bk.journal[2]);
    TEST_ASSERT_EQUAL_STRING("lan 192.168.50.20 t/1 wrong PIN (4 in a row)", bk.journal[5]);
    post("/api/v1/action/start", NULL, "t/1", "111111");
    assert_error(429, "LOCKED_OUT");
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body(), "\"retry_after_ms\":60000"), body());
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body(), "\"message\":\"Too many wrong PINs: wait and try again.\""), body());
    TEST_ASSERT_EQUAL_STRING("lan 192.168.50.20 t/1 wrong PIN (5 in a row)", bk.journal[6]);
    TEST_ASSERT_EQUAL_STRING("PIN checks locked for 60 s", bk.journal[7]);
    TEST_ASSERT_EQUAL_INT(8, bk.n_journal); /* one line each, never twice */

    now_ms += 1000; /* locked: the right PIN too, and profile reads */
    post("/api/v1/action/start", NULL, "t/1", PIN);
    assert_error(429, "LOCKED_OUT");
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body(), "\"retry_after_ms\":59000"), body());
    TEST_ASSERT_EQUAL_STRING("lan 192.168.50.20 t/1 start -> LOCKED_OUT", bk.journal[8]);
    get_pin("/api/v1/profiles/profile.ini", PIN);
    assert_error(429, "LOCKED_OUT");
    get("/api/v1/status"); /* reads without the PIN still work */
    TEST_ASSERT_EQUAL_INT(200, o.status);
    TEST_ASSERT_EQUAL_INT(1, bk.calls);

    /* after the wait one more wrong PIN locks again, twice as long; up to 15 min */
    now_ms += 59000;
    post("/api/v1/action/start", NULL, "t/1", "111111");
    assert_error(429, "LOCKED_OUT");
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body(), "\"retry_after_ms\":120000"), body());
    const uint32_t waits[] = {240000, 480000, 900000, 900000};
    for (size_t i = 0; i < 4; i++) {
        now_ms += 1000000;
        post("/api/v1/action/start", NULL, "t/1", "111111");
        char want[40];
        snprintf(want, sizeof want, "\"retry_after_ms\":%u", (unsigned)waits[i]);
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body(), want), body());
    }

    /* the right PIN after the wait resets everything */
    now_ms += 1000000;
    post("/api/v1/action/start", NULL, "t/1", PIN);
    TEST_ASSERT_EQUAL_INT(200, o.status);
    post("/api/v1/action/start", NULL, "t/1", "111111");
    assert_error(403, "PIN_WRONG");
    TEST_ASSERT_NOT_NULL(strstr(body(), "\"attempts_left\":4"));
}

static void test_no_pin_set(void)
{
    setup(NULL, true, 0);
    post("/api/v1/action/start", NULL, "t/1", "246810");
    assert_error(403, "PIN_NOT_SET");
    get_pin("/api/v1/profiles/profile.ini", "246810");
    assert_error(403, "PIN_NOT_SET");
    TEST_ASSERT_EQUAL_INT(0, bk.calls);
    get("/api/v1/profiles"); /* the list holds no code */
    TEST_ASSERT_EQUAL_INT(200, o.status);
    get("/api/v1/status");
    TEST_ASSERT_EQUAL_INT(200, o.status);
}

static void test_profile_read_needs_pin(void)
{
    setup(PIN, true, 0);
    get("/api/v1/profiles/profile.ini");
    assert_error(401, "PIN_REQUIRED");
    TEST_ASSERT_EQUAL_INT(0, bk.calls);
    get_pin("/api/v1/profiles/profile.ini", PIN);
    TEST_ASSERT_EQUAL_INT(200, o.status);
    TEST_ASSERT_EQUAL_STRING("GET /api/v1/profiles/profile.ini", bk.line);
    /* an escaped path would reach the file past the check: refused */
    bk.calls = 0;
    get("/api/v1/%70rofiles/profile.ini");
    assert_error(400, "BAD_REQUEST");
    get("/api/v1/profiles%2Fprofile.ini");
    assert_error(400, "BAD_REQUEST");
    TEST_ASSERT_EQUAL_INT(0, bk.calls);
    /* a % in the query is fine */
    get("/api/v1/log?n=%35");
    TEST_ASSERT_EQUAL_INT(200, o.status);
}

static void test_no_cors(void)
{
    setup(PIN, true, 0);
    const web_req_t pre = {.method = WEB_OPTIONS, .target = "/api/v1/action/start", .host = "192.168.50.10",
                           .origin = "http://evil.example", .now_ms = now_ms};
    web_answer(&w, &pre, &BUF, &o);
    TEST_ASSERT_EQUAL_INT(405, o.status);
    TEST_ASSERT_NOT_NULL(strstr(body(), "\"error\":\"BAD_REQUEST\""));
    TEST_ASSERT_NOT_NULL(strstr(body(), "No CORS"));
    assert_no_cors();
    const web_req_t put = {.method = WEB_OTHER, .target = "/api/v1/status", .now_ms = now_ms};
    web_answer(&w, &put, &BUF, &o);
    TEST_ASSERT_EQUAL_INT(405, o.status);
    TEST_ASSERT_EQUAL_INT(0, bk.calls);
}

static void test_host_and_origin(void)
{
    setup(PIN, true, 0);
    const char *good[] = {"192.168.50.10", "192.168.50.10:80", "10.0.0.1:8080", "localhost", "LOCALHOST:8811",
                          "auracast-hub.local", "Hub.LOCAL:80", "[fe80::1]:80", "[::1]"};
    const char *bad[] = {"evil.example",   "evil.example:80", "192.168.50.10.evil.example", "1.2.3.4.5",
                         "999.1.1.1",      "192.168.50.10:",  "192.168.50.10:x",            "",
                         ".local",         "hub local",       "localhost.evil.example",     "[::1",
                         "10.0.0.1:123456"};
    for (size_t i = 0; i < sizeof good / sizeof good[0]; i++) {
        const web_req_t r = {.method = WEB_GET, .target = "/api/v1/status", .host = good[i], .now_ms = now_ms};
        web_answer(&w, &r, &BUF, &o);
        TEST_ASSERT_EQUAL_INT_MESSAGE(200, o.status, good[i]);
    }
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        const web_req_t r = {.method = WEB_GET, .target = "/", .host = bad[i], .now_ms = now_ms};
        web_answer(&w, &r, &BUF, &o);
        TEST_ASSERT_EQUAL_INT_MESSAGE(400, o.status, bad[i]);
    }
    /* no Host at all (HTTP/1.0 tools): allowed; a browser always sends one */
    const web_req_t none = {.method = WEB_GET, .target = "/api/v1/status", .now_ms = now_ms};
    web_answer(&w, &none, &BUF, &o);
    TEST_ASSERT_EQUAL_INT(200, o.status);

    /* a POST from a page carries its Origin: this server's only */
    const char *origins[] = {"http://192.168.50.10", "https://192.168.50.10", "HTTP://192.168.50.10"};
    for (size_t i = 0; i < 3; i++) {
        const web_req_t r = {.method = WEB_POST, .target = "/api/v1/action/start", .host = "192.168.50.10",
                             .origin = origins[i], .client = "op-app/0.2", .pin = PIN, .now_ms = now_ms};
        web_answer(&w, &r, &BUF, &o);
        TEST_ASSERT_EQUAL_INT_MESSAGE(200, o.status, origins[i]);
    }
    const char *foreign[] = {"http://evil.example", "http://192.168.50.10:8080", "null", "file://"};
    bk.calls = 0;
    fake_pin.checks = 0;
    for (size_t i = 0; i < 4; i++) {
        const web_req_t r = {.method = WEB_POST, .target = "/api/v1/action/start", .host = "192.168.50.10",
                             .origin = foreign[i], .client = "op-app/0.2", .pin = PIN, .now_ms = now_ms};
        web_answer(&w, &r, &BUF, &o);
        TEST_ASSERT_EQUAL_INT_MESSAGE(400, o.status, foreign[i]);
    }
    TEST_ASSERT_EQUAL_INT(0, bk.calls);
    TEST_ASSERT_EQUAL_INT(0, fake_pin.checks); /* refused before the PIN counts */
    TEST_ASSERT_EQUAL_UINT32(0, fake_pin.guard.fails);
}

static void test_bad_targets(void)
{
    setup(PIN, true, 0);
    const char *bad[] = {"", "api/v1/status", "/api/v1/status x", "/api/v1/st\x01tus", "/caf\xc3\xa9"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        get(bad[i]);
        assert_error(400, "BAD_REQUEST");
    }
    TEST_ASSERT_EQUAL_INT(0, bk.calls);
    static char longt[WEB_REQUEST_MAX + 100];
    memset(longt, 'a', sizeof longt - 1);
    memcpy(longt, "/api/v1/status?", 15);
    longt[sizeof longt - 1] = '\0';
    get(longt); /* longer than the line buffer */
    assert_error(400, "BAD_REQUEST");
}

static void test_bundle(void)
{
    setup(PIN, true, 0);
    get("/");
    TEST_ASSERT_EQUAL_INT(200, o.status);
    TEST_ASSERT_EQUAL_PTR(INDEX_GZ, o.body);
    TEST_ASSERT_EQUAL_size_t(sizeof INDEX_GZ, o.body_len);
    TEST_ASSERT_EQUAL_STRING("text/html; charset=utf-8", o.content_type);
    TEST_ASSERT_EQUAL_STRING("gzip", hdr("Content-Encoding"));
    TEST_ASSERT_EQUAL_STRING("DENY", hdr("X-Frame-Options"));
    TEST_ASSERT_NOT_NULL(strstr(hdr("Content-Security-Policy"), "connect-src 'self'"));
    TEST_ASSERT_NOT_NULL(strstr(hdr("Content-Security-Policy"), "frame-ancestors 'none'"));
    assert_no_cors();
    get("/index.html?v=2");
    TEST_ASSERT_EQUAL_PTR(INDEX_GZ, o.body);
    get("/js/app.js");
    TEST_ASSERT_EQUAL_PTR(APP_GZ, o.body);
    TEST_ASSERT_EQUAL_STRING("text/javascript; charset=utf-8", o.content_type);
    get("/index.html.gz"); /* served as /index.html only */
    assert_error(404, "NOT_FOUND");
    get("/nothing");
    assert_error(404, "NOT_FOUND");
    get("/../www/index.html");
    assert_error(404, "NOT_FOUND");
    post("/", "a=1", "t/1", PIN);
    assert_error(404, "NOT_FOUND");
    TEST_ASSERT_EQUAL_INT(0, bk.calls);

    TEST_ASSERT_EQUAL_STRING("text/css; charset=utf-8", web_content_type("a.css.gz"));
    TEST_ASSERT_EQUAL_STRING("image/svg+xml", web_content_type("logo.SVG.gz"));
    TEST_ASSERT_EQUAL_STRING("image/x-icon", web_content_type("favicon.ico.gz"));
    TEST_ASSERT_EQUAL_STRING("application/json", web_content_type("m.json.gz"));
    TEST_ASSERT_EQUAL_STRING("text/plain; charset=utf-8", web_content_type("r.txt.gz"));
    TEST_ASSERT_EQUAL_STRING("image/png", web_content_type("p.png.gz"));
    TEST_ASSERT_EQUAL_STRING("application/octet-stream", web_content_type("x.bin.gz"));
}

static void test_events(void)
{
    setup(PIN, true, 0);
    get("/api/v1/events");
    TEST_ASSERT_TRUE(o.stream);
    TEST_ASSERT_EQUAL_INT(200, o.status);
    TEST_ASSERT_EQUAL_STRING("text/event-stream", o.content_type);
    TEST_ASSERT_EQUAL_STRING("no-store", hdr("Cache-Control"));
    TEST_ASSERT_EQUAL_INT(0, bk.calls);

    bk.answer = "{\"status\":200,\"body\":{\"api\":1}}";
    const char *frame;
    size_t len;
    TEST_ASSERT_TRUE(web_event_frame(&w, &BUF, &frame, &len));
    TEST_ASSERT_EQUAL_STRING("GET /api/v1/status", bk.line);
    TEST_ASSERT_FALSE(bk.had_who); /* the server's own read: no journal */
    TEST_ASSERT_EQUAL_size_t(strlen("event: status\ndata: {\"api\":1}\n\n"), len);
    TEST_ASSERT_EQUAL_MEMORY("event: status\ndata: {\"api\":1}\n\n", frame, len);
    bk.answer = "{\"status\":503,\"body\":{\"ok\":false}}";
    TEST_ASSERT_FALSE(web_event_frame(&w, &BUF, &frame, &len));

    setup(PIN, false, 0);
    get("/api/v1/events");
    TEST_ASSERT_FALSE(o.stream);
    assert_error(501, "NOT_SUPPORTED");
}

/* setup() with hub_ctl's now-playing counter. */
static void setup_np(void)
{
    setup(PIN, true, 0);
    web_config_t cfg = w.cfg;
    cfg.np_changes = fake_np_changes;
    web_init(&w, &cfg);
}

static void test_now_playing_post(void)
{
    /* A report that only moves the position: no extra status event (control-api.md "Events, RAM and
     * the journal"). */
    setup_np();
    fake_np.value = 7;
    post("/api/v1/action/now_playing", "state=playing&item_id=a&position_ms=2000", "show-player/0.9", PIN);
    TEST_ASSERT_EQUAL_INT(200, o.status);
    TEST_ASSERT_EQUAL_STRING("POST /api/v1/action/now_playing state=playing&item_id=a&position_ms=2000", bk.line);
    TEST_ASSERT_EQUAL_STRING("lan 192.168.50.20 show-player/0.9", bk.who);
    TEST_ASSERT_EQUAL_INT(2, fake_np.calls); /* before and after */
    TEST_ASSERT_FALSE(o.changed);

    /* A change of state moves the counter: the events go out at once. */
    fake_np.bump = 1;
    post("/api/v1/action/now_playing", "state=paused&item_id=a&position_ms=2100", "show-player/0.9", PIN);
    TEST_ASSERT_EQUAL_INT(200, o.status);
    TEST_ASSERT_TRUE(o.changed);
    TEST_ASSERT_EQUAL_UINT32(8, fake_np.value);

    /* Every other action as before, without asking the counter. */
    fake_np.bump = 0;
    fake_np.calls = 0;
    post("/api/v1/action/start", NULL, "op-app/0.2", PIN);
    TEST_ASSERT_TRUE(o.changed);
    TEST_ASSERT_EQUAL_INT(0, fake_np.calls);

    /* A refused report (BUSY: more than 2 a second) changes nothing. */
    bk.answer = "{\"status\":503,\"body\":{\"ok\":false,\"error\":\"BUSY\",\"retry_after_ms\":400}}";
    post("/api/v1/action/now_playing", "state=paused", "show-player/0.9", PIN);
    TEST_ASSERT_EQUAL_INT(503, o.status);
    TEST_ASSERT_FALSE(o.changed);

    /* No counter (a build without one): a report sends no extra status event either. */
    setup(PIN, true, 0);
    post("/api/v1/action/now_playing", "state=playing", "show-player/0.9", PIN);
    TEST_ASSERT_EQUAL_INT(200, o.status);
    TEST_ASSERT_FALSE(o.changed);
}

static void member(const char *json, const char *key, const char *want)
{
    const char *v = NULL;
    size_t vl = 0;
    const bool found = web_json_member(json, strlen(json), key, &v, &vl);
    if (want == NULL) {
        TEST_ASSERT_FALSE_MESSAGE(found, key);
        return;
    }
    TEST_ASSERT_TRUE_MESSAGE(found, key);
    TEST_ASSERT_EQUAL_size_t(strlen(want), vl);
    TEST_ASSERT_EQUAL_MEMORY(want, v, vl);
}

static void test_json_member(void)
{
    const char *j = "{\"api\": 1, \"s\":\"x\\\"}, \\\"now_playing\\\": 1\", \"c\":{\"d\":[1,{\"e\":\"}]\"}],"
                    "\"now_playing\":0}, \"now\" : true,\n \"now_playing\" : {\"state\": \"paused\", "
                    "\"item\": {\"title\": \"Ο δρόμος {του} νερού\"}, \"next\": null} }";
    member(j, "api", "1");
    member(j, "s", "\"x\\\"}, \\\"now_playing\\\": 1\"");
    member(j, "c", "{\"d\":[1,{\"e\":\"}]\"}],\"now_playing\":0}");
    member(j, "now", "true");
    member(j, "now_playing", "{\"state\": \"paused\", \"item\": {\"title\": \"Ο δρόμος {του} νερού\"}, \"next\": null}");
    member(j, "state", NULL); /* not at the top level */
    member(j, "d", NULL);
    member(j, "no", NULL);
    member("{}", "a", NULL);
    member("[1]", "a", NULL);
    member("{\"a\":1", "a", "1");          /* found before the cut */
    member("{\"a\":{\"b\":1", "a", NULL);  /* the value is cut */
    member("{\"a\":\"open", "a", NULL);
    member("{\"a\" 1}", "a", NULL);
    member("{\"a\":1 \"b\":2}", "b", NULL);
    member("{\"a\":null}", "a", "null");
}

#define NP_STATUS "{\"api\":1,\"now_playing\":{\"state\":\"paused\",\"item\":null}}"
#define STATUS_FRAME(json) "event: status\ndata: " json "\n\n"

static void test_now_playing_events(void)
{
    setup_np();
    fake_np.value = 5;
    bk.answer = "{\"status\":200,\"body\":" NP_STATUS "}";
    web_stream_t a, b;
    web_stream_start(&w, &a);
    TEST_ASSERT_TRUE(a.np_have);
    TEST_ASSERT_EQUAL_UINT32(5, a.np_sent);

    /* The counter as when the stream started: the status alone. */
    web_frames_t f;
    const char *data;
    size_t len;
    TEST_ASSERT_TRUE(web_event_frames(&w, &BUF, &f));
    TEST_ASSERT_EQUAL_STRING("GET /api/v1/status", bk.line);
    TEST_ASSERT_FALSE(bk.had_who);
    TEST_ASSERT_TRUE(f.np_have);
    TEST_ASSERT_EQUAL_UINT32(5, f.np_changes);
    web_stream_next(&a, &f, &data, &len);
    TEST_ASSERT_EQUAL_size_t(strlen(STATUS_FRAME(NP_STATUS)), len);
    TEST_ASSERT_EQUAL_MEMORY(STATUS_FRAME(NP_STATUS), data, len);

    /* A change (the counter read before the snapshot): now_playing first, then the status, as api_sim. */
    fake_np.value = 6;
    web_stream_start(&w, &b); /* a second stream that started after the change */
    TEST_ASSERT_TRUE(web_event_frames(&w, &BUF, &f));
    static const char BOTH[] = "event: now_playing\ndata: {\"state\":\"paused\",\"item\":null}\n\n" STATUS_FRAME(NP_STATUS);
    web_stream_next(&a, &f, &data, &len);
    TEST_ASSERT_EQUAL_size_t(sizeof BOTH - 1, len);
    TEST_ASSERT_EQUAL_MEMORY(BOTH, data, len);
    TEST_ASSERT_EQUAL_UINT32(6, a.np_sent);
    web_stream_next(&b, &f, &data, &len); /* it has seen it */
    TEST_ASSERT_EQUAL_MEMORY(STATUS_FRAME(NP_STATUS), data, len);
    TEST_ASSERT_EQUAL_PTR(f.status, data);
    TEST_ASSERT_EQUAL_PTR(f.np + f.np_len, f.status);

    /* Once only. */
    TEST_ASSERT_TRUE(web_event_frames(&w, &BUF, &f));
    web_stream_next(&a, &f, &data, &len);
    TEST_ASSERT_EQUAL_MEMORY(STATUS_FRAME(NP_STATUS), data, len);

    /* Off: no report held, status.now_playing absent: the event says null. */
    fake_np.value = 7;
    bk.answer = "{\"status\":200,\"body\":{\"api\":1}}";
    TEST_ASSERT_TRUE(web_event_frames(&w, &BUF, &f));
    web_stream_next(&a, &f, &data, &len);
    static const char OFF[] = "event: now_playing\ndata: null\n\n" STATUS_FRAME("{\"api\":1}");
    TEST_ASSERT_EQUAL_size_t(sizeof OFF - 1, len);
    TEST_ASSERT_EQUAL_MEMORY(OFF, data, len);

    /* No status: no frames. */
    bk.answer = "{\"status\":503,\"body\":{\"ok\":false}}";
    TEST_ASSERT_FALSE(web_event_frames(&w, &BUF, &f));

    /* Both frames must fit the buffer. */
    char line[64], out[50];
    const web_buf_t small = {line, sizeof line, out, sizeof out, NULL, 0};
    bk.answer = "{\"status\":200,\"body\":{\"now_playing\":null}}";
    TEST_ASSERT_FALSE(web_event_frames(&w, &small, &f));

    /* Without a counter: never an event now_playing. */
    setup(PIN, true, 0);
    bk.answer = "{\"status\":200,\"body\":" NP_STATUS "}";
    web_stream_start(&w, &a);
    TEST_ASSERT_FALSE(a.np_have);
    TEST_ASSERT_TRUE(web_event_frames(&w, &BUF, &f));
    TEST_ASSERT_FALSE(f.np_have);
    web_stream_next(&a, &f, &data, &len);
    TEST_ASSERT_EQUAL_MEMORY(STATUS_FRAME(NP_STATUS), data, len);
}

static void test_rate_limit(void)
{
    setup(PIN, true, 10); /* 10 a second, 20 in a burst */
    now_ms = 5000;
    for (int i = 0; i < 20; i++) {
        get("/api/v1/status");
        TEST_ASSERT_EQUAL_INT(200, o.status);
    }
    get("/api/v1/status");
    assert_error(503, "BUSY");
    now_ms += 100; /* one more request's worth */
    get("/api/v1/status");
    TEST_ASSERT_EQUAL_INT(200, o.status);
    get("/api/v1/status");
    assert_error(503, "BUSY");
    now_ms += 60000; /* full again, never more than the burst */
    for (int i = 0; i < 20; i++) {
        get("/");
        TEST_ASSERT_EQUAL_INT(200, o.status);
    }
    get("/");
    assert_error(503, "BUSY");
}

static void test_status_text(void)
{
    TEST_ASSERT_EQUAL_STRING("429 Too Many Requests", web_status_text(429));
    TEST_ASSERT_EQUAL_STRING("202 Accepted", web_status_text(202));
    TEST_ASSERT_EQUAL_STRING("422 Unprocessable Content", web_status_text(422));
}

/* ------------------------------------------------------------------------- */
/* Through hubctl's console_api, with a fake hub                              */
/* ------------------------------------------------------------------------- */

static struct {
    console_snapshot_t snap;
    int acts;
    hub_api_req_t rq; /* the last action */
    char who[96];     /* hub_api_who_text() of who asked it */
    size_t text_len;  /* profile_save's text */
    bool text_ok;     /* ... and it arrived as sent */
    char journal[256];
} hub;

static char big_profile[HUB_STORAGE_PROFILE_MAX_BYTES + 1];

static void hub_snapshot(console_snapshot_t *out)
{
    /* the snapshot's part only, as console_hub.c: not the answers' scratch */
    memcpy(out, &hub.snap, offsetof(console_snapshot_t, files));
}

/* hub_ctl_do()'s shape: field checks, guards and texts are hub_ctl's; this fake has a few. */
static hub_api_err_t hub_act(const hub_api_who_t *who, const hub_api_req_t *rq, console_result_t *res)
{
    hub.acts++;
    hub.rq = *rq;
    hub_api_who_text(who, hub.who, sizeof hub.who);
    memset(res, 0, sizeof *res);
    res->err = HUB_API_OK;
    switch (rq->cmd) {
    case HUB_API_CMD_ROUTE:
        if (rq->broadcast < 0 || rq->broadcast >= SHOW_MAX_BROADCASTS) {
            res->err = HUB_API_ERR_BAD_ARG;
            res->field = "broadcast";
            break;
        }
        hub.snap.route[rq->broadcast] = (hub_api_route_t){(int8_t)rq->ch, (int8_t)rq->ch2};
        res->route = hub.snap.route[rq->broadcast];
        break;
    case HUB_API_CMD_SHOW_MODE: /* leaving it from the LAN waits for a tap on the hub */
        if (!rq->on) {
            res->pending_id = 7;
        }
        break;
    case HUB_API_CMD_PROFILE_SAVE:
        hub.text_len = rq->text_len;
        hub.text_ok = rq->text_len == strlen(big_profile) && memcmp(rq->text, big_profile, rq->text_len) == 0;
        res->bytes = (uint32_t)rq->text_len;
        break;
    default:
        break;
    }
    return res->err;
}

static hub_api_err_t hub_profile_list(hub_storage_profile_info_t *out, int max, int *total)
{
    *total = 0;
    return HUB_API_OK;
}

static hub_api_err_t hub_profile_read(const char *name, char *buf, size_t cap, size_t *len)
{
    if (strcmp(name, "big.ini") != 0) {
        return HUB_API_ERR_NOT_FOUND;
    }
    *len = strlen(big_profile);
    TEST_ASSERT_TRUE(cap > *len);
    memcpy(buf, big_profile, *len + 1);
    return HUB_API_OK;
}

static void hub_journal(const char *line)
{
    snprintf(hub.journal, sizeof hub.journal, "%s", line);
}

static const console_hub_t HUB = {
    .snapshot = hub_snapshot,
    .journal = hub_journal,
    .act = hub_act,
    .profile_list = hub_profile_list,
    .profile_read = hub_profile_read,
};

static console_snapshot_t scratch;

static int console_backend(void *ctx, const hub_api_who_t *who, char *line, char *out, size_t cap)
{
    return console_api_answer_as(&HUB, who, &scratch, line, out, cap);
}

/* An 8192-byte profile (the largest the hub takes) with quotes, UTF-8 and blank lines to escape. */
static void make_big_profile(void)
{
    static const char LINE[] = "name = \"Caf\xc3\xa9 \\ 1\"\n\n";
    size_t n = 0;
    while (n + sizeof LINE - 1 <= HUB_STORAGE_PROFILE_MAX_BYTES) {
        memcpy(big_profile + n, LINE, sizeof LINE - 1);
        n += sizeof LINE - 1;
    }
    while (n < HUB_STORAGE_PROFILE_MAX_BYTES) {
        big_profile[n++] = '#';
    }
    big_profile[n] = '\0';
}

static void test_through_console_api(void)
{
    memset(&hub, 0, sizeof hub);
    hub.snap.firmware = "0.1.0";
    hub.snap.usb_card = "Inclusia Hub 4ch"; /* the card's name since p4-usb/card-name (U15) */
    hub.snap.usb_channels = 4;
    hub.snap.state = HUB_API_SETUP;
    hub.snap.profile_source = "default";
    hub.snap.pin_set = false; /* console_api's own pin_set; the LAN's comes from the PIN check */
    show_profile_default_ch(&hub.snap.profile, "Cinema", 4);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        hub.snap.route[i] = (hub_api_route_t){(int8_t)i, -1};
        hub.snap.tx[i % CONSOLE_LINKS].state = "offline";
    }
    memset(&fake_pin, 0, sizeof fake_pin);
    fake_pin.pin = PIN;
    const web_config_t cfg = {.pin_check = fake_pin_check, .pin_set = fake_pin_set, .events = true,
                              .backend = console_backend};
    web_init(&w, &cfg);

    get("/api/v1/info");
    TEST_ASSERT_EQUAL_INT(200, o.status);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body(), "\"needs_pin\":true"), body());
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body(), "\"pin_set\":true"), body());
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body(), "\"events\":true"), body());
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body(), "\"profiles\":true"), body());
    /* the card's name is display text, passed through as the hub reports it: the new name and the
       one of a kit flashed before 2026-10-04 alike */
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body(), "\"usb_card\":\"Inclusia Hub 4ch\""), body());
    hub.snap.usb_card = "Auracast Hub 4ch";
    get("/api/v1/info");
    TEST_ASSERT_EQUAL_INT(200, o.status);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body(), "\"usb_card\":\"Auracast Hub 4ch\""), body());
    get("/api/v1/status");
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body(), "\"card\":\"Auracast Hub 4ch\""), body());
    hub.snap.usb_card = "Inclusia Hub 4ch";

    get("/api/v1/status");
    TEST_ASSERT_EQUAL_INT(200, o.status);
    TEST_ASSERT_EQUAL_CHAR('{', body()[0]);
    TEST_ASSERT_EQUAL_CHAR('}', body()[o.body_len - 1]);
    TEST_ASSERT_NOT_NULL(strstr(body(), "\"state\":\"setup\""));
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body(), "\"card\":\"Inclusia Hub 4ch\""), body());

    /* every action through act (hub_ctl_do()) with who asks; hub_ctl journals it, console_api does not */
    post("/api/v1/action/route", "broadcast=2&ch=3&confirm=1", "op-app/0.2", PIN);
    TEST_ASSERT_EQUAL_INT_MESSAGE(200, o.status, body());
    TEST_ASSERT_EQUAL_INT(1, hub.acts);
    TEST_ASSERT_EQUAL_INT(HUB_API_CMD_ROUTE, hub.rq.cmd);
    TEST_ASSERT_EQUAL_INT(1, hub.rq.broadcast);
    TEST_ASSERT_EQUAL_INT(3, hub.rq.ch);
    TEST_ASSERT_TRUE(hub.rq.confirmed);
    TEST_ASSERT_EQUAL_STRING("lan 192.168.50.20 op-app/0.2", hub.who);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body(), "\"route\":{\"ch\":3,\"ch2\":-1}"), body());
    TEST_ASSERT_EQUAL_STRING("", hub.journal);

    post("/api/v1/action/route", "broadcast=9&ch=3", "op-app/0.2", PIN);
    assert_error(400, "BAD_ARG");
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body(), "\"field\":\"broadcast\""), body());

    /* leaving show mode from the LAN: 202 with pending */
    post("/api/v1/action/show_mode", "on=0", "op-app/0.2", PIN);
    TEST_ASSERT_EQUAL_INT_MESSAGE(202, o.status, body());
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body(), "\"pending\":{\"id\":7"), body());

    /* console_api's own refusal: journaled with who asks */
    const int acts = hub.acts;
    post("/api/v1/action/no_such_action", NULL, "op-app/0.2", PIN);
    assert_error(404, "NOT_FOUND");
    TEST_ASSERT_EQUAL_INT(acts, hub.acts);
    TEST_ASSERT_EQUAL_STRING("lan 192.168.50.20 op-app/0.2 no_such_action -> NOT_FOUND", hub.journal);

    /* a wrong PIN never reaches the hub */
    post("/api/v1/action/start", NULL, "op-app/0.2", "111111");
    assert_error(403, "PIN_WRONG");
    TEST_ASSERT_EQUAL_INT(acts, hub.acts);

    /* an 8192-byte profile both ways, at the hub's buffer sizes: saved with every byte URL-encoded... */
    make_big_profile();
    static char form[WEB_BODY_MAX];
    int n = snprintf(form, sizeof form, "name=big.ini&text=");
    for (const char *p = big_profile; *p != '\0'; p++) {
        n += snprintf(form + n, sizeof form - (size_t)n, "%%%02X", (unsigned char)*p);
    }
    TEST_ASSERT_TRUE((size_t)n < sizeof form);
    post("/api/v1/action/profile_save", form, "op-app/0.2", PIN);
    TEST_ASSERT_EQUAL_INT_MESSAGE(200, o.status, body());
    TEST_ASSERT_EQUAL_size_t(HUB_STORAGE_PROFILE_MAX_BYTES, hub.text_len);
    TEST_ASSERT_TRUE(hub.text_ok);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body(), "\"bytes\":8192"), body());
    /* ... and read back as text (the PIN again: it may hold a broadcast code) */
    get("/api/v1/profiles/big.ini");
    assert_error(401, "PIN_REQUIRED");
    get_pin("/api/v1/profiles/big.ini", PIN);
    TEST_ASSERT_EQUAL_INT_MESSAGE(200, o.status, o.status == 200 ? "" : body());
    TEST_ASSERT_EQUAL_STRING("text/plain; charset=utf-8", o.content_type);
    TEST_ASSERT_EQUAL_size_t(HUB_STORAGE_PROFILE_MAX_BYTES, o.body_len);
    TEST_ASSERT_EQUAL_MEMORY(big_profile, o.body, HUB_STORAGE_PROFILE_MAX_BYTES);
    get_pin("/api/v1/profiles/none.ini", PIN);
    assert_error(404, "NOT_FOUND");

    const char *frame;
    size_t len;
    TEST_ASSERT_TRUE(web_event_frame(&w, &BUF, &frame, &len));
    TEST_ASSERT_EQUAL_MEMORY("event: status\ndata: {\"api\":1,", frame, 28);
    TEST_ASSERT_EQUAL_MEMORY("}\n\n", frame + len - 3, 3);
}

/* ------------------------------------------------------------------------- */
/* Large statuses: hub_web's answer holds any status the cable gives (2026-10-08) */
/* ------------------------------------------------------------------------- */

static char big_answer[WEB_ANSWER_MAX];
static char old_out[20480]; /* hub_web's answer until 2026-10-08 */
static const web_buf_t OLD_BUF = {line_buf, sizeof line_buf, old_out, sizeof old_out, NULL, 0};

_Static_assert(WEB_ANSWER_MAX >= CONSOLE_STATUS_JSON_MAX + CONSOLE_ANSWER_OVERHEAD, "the cable's largest status");

static void test_status_30k(void)
{
    /* a 30 KB status (more than the 16-version status with status.audio and status.load escaped, 23 KB),
     * with a now_playing at its end, as console_api writes it */
    static const char NP[] = "{\"state\":\"playing\",\"title\":\"Caf\xc3\xa9 \\\"Noir\\\"\"}";
    static const char HEAD[] = "{\"status\":200,\"body\":{\"api\":1,\"pad\":\"";
    static const char TAIL_FMT[] = "\",\"now_playing\":%s}}";
    const size_t total = 30 * 1024;
    const size_t tail = strlen(TAIL_FMT) - 2 + strlen(NP);
    size_t n = 0;
    memcpy(big_answer, HEAD, sizeof HEAD - 1);
    n = sizeof HEAD - 1;
    memset(big_answer + n, 'x', total - n - tail);
    n = total - tail;
    snprintf(big_answer + n, sizeof big_answer - n, TAIL_FMT, NP);
    TEST_ASSERT_EQUAL_size_t(total, strlen(big_answer));
    const char *want = big_answer + strlen("{\"status\":200,\"body\":");
    const size_t want_len = total - strlen("{\"status\":200,\"body\":") - 1;

    /* GET /api/v1/status: answered whole */
    setup_np();
    bk.answer = big_answer;
    get("/api/v1/status");
    TEST_ASSERT_EQUAL_INT(200, o.status);
    TEST_ASSERT_EQUAL_STRING("application/json; charset=utf-8", o.content_type);
    TEST_ASSERT_EQUAL_size_t(want_len, o.body_len);
    TEST_ASSERT_EQUAL_MEMORY(want, o.body, want_len);

    /* an event tick: both frames whole in the same buffer */
    fake_np.value = 5;
    web_stream_t st;
    web_stream_start(&w, &st);
    fake_np.value = 6;
    web_frames_t f;
    TEST_ASSERT_TRUE(web_event_frames(&w, &BUF, &f));
    char np_frame[128];
    snprintf(np_frame, sizeof np_frame, "event: now_playing\ndata: %s\n\n", NP);
    TEST_ASSERT_EQUAL_size_t(strlen(np_frame), f.np_len);
    TEST_ASSERT_EQUAL_MEMORY(np_frame, f.np, f.np_len);
    TEST_ASSERT_EQUAL_size_t(strlen(WEB_EVENT_PREFIX) + want_len + 2, f.status_len);
    TEST_ASSERT_EQUAL_MEMORY(WEB_EVENT_PREFIX, f.status, strlen(WEB_EVENT_PREFIX));
    TEST_ASSERT_EQUAL_MEMORY(want, f.status + strlen(WEB_EVENT_PREFIX), want_len);
    TEST_ASSERT_EQUAL_MEMORY("\n\n", f.status + f.status_len - 2, 2);
    const char *data;
    size_t len;
    web_stream_next(&st, &f, &data, &len);
    TEST_ASSERT_EQUAL_PTR(f.np, data);
    TEST_ASSERT_EQUAL_size_t(f.np_len + f.status_len, len);
    /* the single-frame form too (the stream's first event) */
    TEST_ASSERT_TRUE(web_event_frame(&w, &BUF, &data, &len));
    TEST_ASSERT_EQUAL_size_t(strlen(WEB_EVENT_PREFIX) + want_len + 2, len);

    /* the old 20 KB answer could not hold it: 503 BUSY, the answer the Show Player saw */
    web_answer(&w, &(web_req_t){.method = WEB_GET, .target = "/api/v1/status", .host = "192.168.50.10",
                                .peer = "192.168.50.20", .now_ms = now_ms},
               &OLD_BUF, &o);
    TEST_ASSERT_EQUAL_INT(503, o.status);
    TEST_ASSERT_FALSE(web_event_frames(&w, &OLD_BUF, &f));
}

/* hubctl's console_api with a 16-channel hub, every name and program_info of its four broadcasts and twelve
 * phone-only streams at the byte limit and escaped (test_hub_console.c's test_api_status_largest_sixteen). */
static void hub_sixteen_escaped(void)
{
    memset(&hub, 0, sizeof hub);
    console_snapshot_t *sn = &hub.snap;
    sn->firmware = "0.1.0";
    sn->usb_card = "Inclusia Hub 16ch";
    sn->usb_channels = 16;
    sn->state = HUB_API_ON_AIR;
    sn->profile_source = "default";
    show_profile_default_mono16(&sn->profile, "Cinema");
    hub_api_profile_routes(&sn->profile, 16, sn->route);
    sn->profile.mcast.enabled = true;
    sn->mcast.running = true;
    for (int i = 0; i < CONSOLE_LINKS; i++) {
        sn->tx[i].state = "offline";
    }
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        show_broadcast_t *b = &sn->profile.bcast[i];
        memset(b->name, '"', sizeof b->name - 1);
        memset(b->program_info, '"', sizeof b->program_info - 1);
    }
    sn->phone_streams = true;
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        show_phone_stream_t *ph = &sn->profile.phone[i];
        ph->enabled = true;
        memset(ph->name, '"', sizeof ph->name - 1);
        memset(ph->program_info, '"', sizeof ph->program_info - 1);
        sn->phone[i] = (hub_api_phone_live_t){HUB_API_PHONE_ON_AIR, (uint16_t)(i + 1), 1000u + (uint32_t)i, 0};
    }
    sn->plan_fields = true;
    for (int i = 0; i < HUB_API_STREAMS_ALL; i++) {
        sn->stream[i] = (hub_api_stream_src_t){HUB_API_SOURCE_LAPTOP, HUB_API_HEALTH_UNMAPPED};
    }
    /* the other texts at their longest and escaped, every number at its widest */
    memset(sn->profile.name, '"', sizeof sn->profile.name - 1);
    for (int i = 0; i < CONSOLE_LINKS; i++) {
        memset(sn->tx[i].last_event, '\x01', sizeof sn->tx[i].last_event);
        sn->tx[i].status.slot_count = LINK_MAX_SLOTS;
    }
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        sn->finding[i] = (hub_api_finding_t){HUB_API_FINDING_MIX_NOT_PAIR, 2, 3, -1, -1, -1, true};
    }
    memset(sn->source, '"', sizeof sn->source);
    sn->apply = (console_apply_t){.id = 4294967295u, .started_ms = 4294967295u, .finished_ms = 4294967295u,
                                  .board = {"rejected", "rejected"}};
    memset(sn->apply.what, '"', sizeof sn->apply.what);
    sn->pending = (console_pending_t){.id = 4294967295u, .cmd = HUB_API_CMD_SHOW_MODE, .expires_ms = 60000};
    memset(sn->pending.what, '"', sizeof sn->pending.what);
    memset(sn->pending.who, '\x01', sizeof sn->pending.who);
    sn->result_id = 4294967295u;
    sn->result = "confirmed";
    sn->direct = (hub_api_direct_t){true, 65535, 65535, 65535, 65535, true, {65535, 65535, 65535, 65535},
                                    4294967295u, 4294967295u, 4294967295u, 4294967295u, 4294967295u};
    for (int c = 0; c < ROUTER_MAX_IN_CH_ALL; c++) {
        sn->in[c] = (console_meter_t){-120.5f, -120.5f, -120.5f, 4294967295u, true, true};
    }
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        sn->profile.phone[i].mix = true;
        sn->profile.phone[i].mix_with = 14;
        sn->profile.phone[i].group = (show_mcast_group_t){{255, 255, 255, 255}, 65535};
        sn->phone[i] = (hub_api_phone_live_t){HUB_API_PHONE_WAITING, 65535, 4294967295u, 4294967295u};
    }
    sn->laptop = (hub_api_laptop_t){true, true, true, true, 255, 255, 4294967295u, 0xFFFFFFFFu};
    sn->plan = (hub_api_plan_t){255, 255, 255, 255, 255, 65535, 255, 65535, HUB_API_PLAN_BUILD,
                                HUB_API_LAPTOP_UNMAPPED};
    sn->profile.mcast_hub_encode_max = 255;
    sn->profile.mcast_quality_kbps = 255;
    memset(sn->profile.ui_lang, 'x', sizeof sn->profile.ui_lang);
}

static void test_status_sixteen_through_console_api(void)
{
    hub_sixteen_escaped();
    memset(&fake_pin, 0, sizeof fake_pin);
    fake_pin.pin = PIN;
    const web_config_t cfg = {.pin_check = fake_pin_check, .pin_set = fake_pin_set, .events = true,
                              .backend = console_backend};
    web_init(&w, &cfg);

    get("/api/v1/status");
    TEST_ASSERT_EQUAL_INT_MESSAGE(200, o.status, o.status == 200 ? "" : body());
    printf("16-version status with every text escaped, through hub_web: %u bytes\n", (unsigned)o.body_len);
    TEST_ASSERT_TRUE(o.body_len + CONSOLE_ANSWER_OVERHEAD > sizeof old_out); /* the old answer could not hold it */
    TEST_ASSERT_EQUAL_CHAR('{', o.body[0]);
    TEST_ASSERT_EQUAL_CHAR('}', o.body[o.body_len - 1]);
    TEST_ASSERT_NOT_NULL(strstr(body(), "\"card\":\"Inclusia Hub 16ch\""));
    const char *frame;
    size_t len;
    TEST_ASSERT_TRUE(web_event_frame(&w, &BUF, &frame, &len));
    TEST_ASSERT_EQUAL_size_t(strlen(WEB_EVENT_PREFIX) + o.body_len + 2, len);

    /* the old 20 KB answer: BUSY (the Show Player's 503 over the LAN) */
    web_answer(&w, &(web_req_t){.method = WEB_GET, .target = "/api/v1/status", .host = "192.168.50.10",
                                .peer = "192.168.50.20", .now_ms = now_ms},
               &OLD_BUF, &o);
    assert_error(503, "BUSY");
}

/* ------------------------------------------------------------------------- */
/* The phones' reports: GET /api/v1/listeners (ADR-0034, 2026-10-20)           */
/* ------------------------------------------------------------------------- */

static char lsn_big[WEB_LISTENERS_ANSWER_MAX];
static char lsn_answer[WEB_LISTENERS_ANSWER_MAX + 64];
static const web_buf_t BIG_BUF = {line_buf, sizeof line_buf, out_buf, sizeof out_buf, lsn_big, sizeof lsn_big};

/* hubctl's answer shape with `phones` phone objects of the longest kind (about 390 bytes each; 16 streams with their worst phones add about 8 KB) after the
 * streams: {"status":200,"body":{...,"phones":[...],"listed":N,"more":0,"text":"..."}} */
static size_t lsn_make(int phones)
{
    static const char PHONE[] =
        "{\"id\":\"9f3ac210\",\"stream\":16,\"state\":\"playing\",\"path\":\"multicast\",\"reason\":\"not_arriving\","
        "\"age_ms\":3400,\"app\":\"1.0.0+52\",\"window_ms\":10000,\"received\":500,\"lost\":4,\"concealed\":4,"
        "\"late\":2,\"loss_pct\":100.0,\"behind_ms\":-140,\"output_ms\":45,\"delay_ms\":500,\"timing\":\"late_output\","
        "\"clock\":\"unknown\",\"clock_ppm\":-2.1,\"frames\":3,\"captions\":false,\"voice\":false,"
        "\"screen_off\":false,\"reports_lost\":4294967295}";
    size_t n = (size_t)snprintf(lsn_answer, sizeof lsn_answer,
                                "{\"status\":200,\"body\":{\"on\":true,\"uptime_ms\":754000,\"streams\":[],\"phones\":[");
    for (int i = 0; i < phones; i++) {
        n += (size_t)snprintf(lsn_answer + n, sizeof lsn_answer - n, "%s%s", i > 0 ? "," : "", PHONE);
    }
    n += (size_t)snprintf(lsn_answer + n, sizeof lsn_answer - n, "],\"listed\":%d,\"more\":0,\"text\":\"x\"}}", phones);
    return n;
}

static void get_with(const char *target, const web_buf_t *b)
{
    web_answer(&w, &(web_req_t){.method = WEB_GET, .target = target, .host = "192.168.50.10",
                                .peer = "192.168.50.20", .now_ms = now_ms},
               b, &o);
}

static void test_listeners_read(void)
{
    setup(PIN, true, 0);
    bk.answer = "{\"status\":200,\"body\":{\"on\":true,\"phones\":[],\"listed\":0,\"more\":0}}";
    fake_pin.checks = 0;
    bk.n_journal = 0;
    for (int i = 0; i < 2; i++) { /* without X-Hub-Client, without a PIN: a read */
        get(i == 0 ? "/api/v1/listeners" : "/api/v1/listeners?stream=3&n=20");
        TEST_ASSERT_EQUAL_INT(200, o.status);
        TEST_ASSERT_EQUAL_STRING(i == 0 ? "GET /api/v1/listeners" : "GET /api/v1/listeners?stream=3&n=20", bk.line);
        TEST_ASSERT_EQUAL_STRING("{\"on\":true,\"phones\":[],\"listed\":0,\"more\":0}", body());
        TEST_ASSERT_EQUAL_STRING("application/json; charset=utf-8", o.content_type);
        TEST_ASSERT_EQUAL_STRING("no-store", hdr("Cache-Control"));
        assert_no_cors();
        TEST_ASSERT_EQUAL_INT(HUB_API_FROM_LAN, bk.from);
    }
    TEST_ASSERT_EQUAL_INT(0, fake_pin.checks);
    TEST_ASSERT_EQUAL_INT(0, bk.n_journal); /* not journaled: hub_web writes no line for a read */

    /* the query goes through whole: console_api checks it (BAD_ARG with its field), hub_web adds nothing */
    bk.answer = "{\"status\":400,\"body\":{\"ok\":false,\"error\":\"BAD_ARG\",\"message\":\"n: 0..200\",\"field\":\"n\"}}";
    get("/api/v1/listeners?n=201");
    TEST_ASSERT_EQUAL_STRING("GET /api/v1/listeners?n=201", bk.line);
    assert_error(400, "BAD_ARG");
    TEST_ASSERT_NOT_NULL(strstr(body(), "\"field\":\"n\""));

    /* a build without phone streams and an older hub: console_api's answers as they are */
    bk.answer = "{\"status\":501,\"body\":{\"ok\":false,\"error\":\"NOT_SUPPORTED\",\"message\":\"x\"}}";
    get("/api/v1/listeners");
    assert_error(501, "NOT_SUPPORTED");
    bk.answer = "{\"status\":404,\"body\":{\"ok\":false,\"error\":\"NOT_FOUND\",\"message\":\"x\"}}";
    get("/api/v1/listeners");
    assert_error(404, "NOT_FOUND");

    /* the shared rate limit counts it like any read (1 a second, a burst of 2) */
    setup(PIN, true, 1);
    bk.answer = "{\"status\":200,\"body\":{}}";
    for (int i = 0; i < 2; i++) {
        get("/api/v1/listeners");
        TEST_ASSERT_EQUAL_INT(200, o.status);
    }
    get("/api/v1/listeners");
    assert_error(503, "BUSY");
}

static void test_listeners_large(void)
{
    /* n=200: about 80-90 KB, over the 32 KB answer: whole, in the large buffer */
    const size_t n = lsn_make(200);
    printf("GET /api/v1/listeners?n=200 with 200 longest phones: %u bytes\n", (unsigned)n);
    TEST_ASSERT_TRUE(n > 2 * WEB_ANSWER_MAX && n + 8192 < WEB_LISTENERS_ANSWER_MAX * 3 / 4); /* with the streams: a quarter to spare */
    const char *want = lsn_answer + strlen("{\"status\":200,\"body\":");
    const size_t want_len = n - strlen("{\"status\":200,\"body\":") - 1;

    setup(PIN, true, 0);
    bk.answer = lsn_answer;
    get_with("/api/v1/listeners?n=200", &BIG_BUF);
    TEST_ASSERT_EQUAL_INT(200, o.status);
    TEST_ASSERT_EQUAL_STRING("GET /api/v1/listeners?n=200", bk.line);
    TEST_ASSERT_EQUAL_size_t(want_len, o.body_len);
    TEST_ASSERT_EQUAL_MEMORY(want, o.body, want_len);
    TEST_ASSERT_EQUAL_PTR(lsn_big, o.body); /* the large buffer, not the 32 KB one */
    TEST_ASSERT_EQUAL_STRING("application/json; charset=utf-8", o.content_type);
    TEST_ASSERT_EQUAL_STRING("no-store", hdr("Cache-Control"));

    /* a hub that gave no answer: the small error, in the same buffer */
    bk.answer = "no answer";
    get_with("/api/v1/listeners?stream=1", &BIG_BUF);
    assert_error(503, "BUSY");

    /* the other reads keep the 32 KB answer: an 80 KB status is BUSY even where the large buffer exists */
    bk.answer = lsn_answer;
    get_with("/api/v1/status", &BIG_BUF);
    assert_error(503, "BUSY");
    TEST_ASSERT_TRUE(o.body != lsn_big);

    /* without a large buffer (no memory for it) the read answers in the normal one: BUSY over 32 KB, whole under */
    get_with("/api/v1/listeners?n=200", &BUF);
    assert_error(503, "BUSY");
    const size_t small = lsn_make(50); /* about 23 KB */
    TEST_ASSERT_TRUE(small < WEB_ANSWER_MAX);
    bk.answer = lsn_answer;
    get_with("/api/v1/listeners?n=50", &BUF);
    TEST_ASSERT_EQUAL_INT(200, o.status);
    TEST_ASSERT_EQUAL_size_t(small - strlen("{\"status\":200,\"body\":") - 1, o.body_len);

    /* a profile list or a POST never takes the large buffer */
    bk.answer = "{\"status\":200,\"body\":{\"profiles\":[]}}";
    get_with("/api/v1/profiles", &BIG_BUF);
    TEST_ASSERT_EQUAL_INT(200, o.status);
    TEST_ASSERT_TRUE(o.body != lsn_big);
}

/* ------------------------------------------------------------------------- */
/* The API's cost (added 2026-10-26, bench step 4 part A)                     */
/* ------------------------------------------------------------------------- */

/* hub_web's defaults (Kconfig): 8 a second, 12 in a burst, 2 kept for changes; 4 a second and 8 per client. */
static void setup_budget(void)
{
    setup(PIN, true, 8);
    fake_pin.lan_open = true;
    w.cfg.rate_burst = 12;
    w.cfg.client_rate_per_s = 4;
    w.cfg.client_burst = 8;
    w.cfg.post_reserve = 2;
}

static void ask(web_method_t m, const char *target, const char *peer)
{
    fake_pin.now_ms = now_ms;
    const web_req_t r = {.method = m, .target = target, .host = "192.168.50.10", .client = "op-app/0.3",
                         .peer = peer, .now_ms = now_ms};
    web_answer(&w, &r, &BUF, &o);
}

static void test_close_handling(void)
{
    TEST_ASSERT_FALSE(web_wants_close(NULL, false));
    TEST_ASSERT_FALSE(web_wants_close("keep-alive", false));
    TEST_ASSERT_TRUE(web_wants_close("close", false));
    TEST_ASSERT_TRUE(web_wants_close("Close", false));
    TEST_ASSERT_TRUE(web_wants_close(" keep-alive , CLOSE ", false));
    TEST_ASSERT_FALSE(web_wants_close("closed", false)); /* tokens, not prefixes */
    TEST_ASSERT_FALSE(web_wants_close("x-close", false));
    TEST_ASSERT_TRUE(web_wants_close(NULL, true));      /* HTTP/1.0 closes unless it asks to keep it */
    TEST_ASSERT_TRUE(web_wants_close("TE", true));
    TEST_ASSERT_FALSE(web_wants_close("Keep-Alive", true));
    TEST_ASSERT_TRUE(web_wants_close("keep-alive, close", true));

    setup(PIN, true, 0);
    const char *targets[] = {"/api/v1/status", "/", "/nope.js", "/api/v1/info"};
    for (size_t i = 0; i < 4; i++) {
        const web_req_t r = {.method = WEB_GET, .target = targets[i], .host = "192.168.50.10",
                             .peer = "192.168.50.20", .now_ms = now_ms, .connection = "close"};
        web_answer(&w, &r, &BUF, &o);
        TEST_ASSERT_TRUE_MESSAGE(o.close, targets[i]);
        TEST_ASSERT_EQUAL_STRING("close", hdr("Connection"));
    }
    /* an answer of every kind: a POST, an error, OPTIONS */
    const web_req_t p = {.method = WEB_POST, .target = "/api/v1/action/stop", .host = "192.168.50.10",
                         .peer = "192.168.50.20", .now_ms = now_ms, .http10 = true};
    web_answer(&w, &p, &BUF, &o);
    assert_error(400, "BAD_REQUEST"); /* no X-Hub-Client */
    TEST_ASSERT_TRUE(o.close);
    TEST_ASSERT_EQUAL_STRING("close", hdr("Connection"));
    const web_req_t opt = {.method = WEB_OPTIONS, .target = "/api/v1/status", .host = "192.168.50.10",
                           .now_ms = now_ms, .connection = "close"};
    web_answer(&w, &opt, &BUF, &o);
    TEST_ASSERT_EQUAL_INT(405, o.status);
    TEST_ASSERT_TRUE(o.close);
    /* kept: HTTP/1.1 by default, HTTP/1.0 with keep-alive */
    get("/api/v1/status");
    TEST_ASSERT_FALSE(o.close);
    TEST_ASSERT_NULL(hdr("Connection"));
    const web_req_t k = {.method = WEB_GET, .target = "/api/v1/status", .host = "192.168.50.10", .now_ms = now_ms,
                         .connection = "keep-alive", .http10 = true};
    web_answer(&w, &k, &BUF, &o);
    TEST_ASSERT_FALSE(o.close);
    /* an event stream never closes after its headers */
    const web_req_t ev = {.method = WEB_GET, .target = "/api/v1/events", .host = "192.168.50.10", .now_ms = now_ms,
                          .connection = "close"};
    web_answer(&w, &ev, &BUF, &o);
    TEST_ASSERT_TRUE(o.stream);
    TEST_ASSERT_FALSE(o.close);
    TEST_ASSERT_NULL(hdr("Connection"));
    /* the rate limit's BUSY too */
    setup(PIN, true, 1);
    const web_req_t b = {.method = WEB_GET, .target = "/api/v1/status", .host = "192.168.50.10", .now_ms = now_ms,
                         .connection = "close"};
    for (int i = 0; i < 3; i++) {
        web_answer(&w, &b, &BUF, &o);
    }
    assert_error(503, "BUSY");
    TEST_ASSERT_TRUE(o.close);
    TEST_ASSERT_EQUAL_STRING("close", hdr("Connection"));
    TEST_ASSERT_EQUAL_STRING("1", hdr("Retry-After"));
}

static void test_budget_retry_after(void)
{
    setup(PIN, true, 10);
    now_ms = 7000;
    for (int i = 0; i < 20; i++) {
        get("/api/v1/status");
        TEST_ASSERT_NULL(hdr("Retry-After"));
    }
    get("/api/v1/status");
    assert_error(503, "BUSY");
    TEST_ASSERT_NOT_NULL(strstr(body(), "\"message\":\"Too many requests: slow down.\"")); /* control-api.md */
    TEST_ASSERT_EQUAL_STRING("1", hdr("Retry-After")); /* 100 ms: whole seconds, at least 1 */
    TEST_ASSERT_EQUAL_STRING("no-store", hdr("Cache-Control"));

    /* the wait until this request passes: a read that must leave 3 for changes, 1 a second, waits 4 s */
    setup(PIN, true, 1);
    fake_pin.lan_open = true;
    w.cfg.rate_burst = 4;
    w.cfg.post_reserve = 3;
    now_ms = 9000;
    for (int i = 0; i < 4; i++) {
        post("/api/v1/action/start", NULL, "op-app/0.3", NULL);
        TEST_ASSERT_EQUAL_INT(200, o.status);
    }
    get("/api/v1/status");
    assert_error(503, "BUSY");
    TEST_ASSERT_EQUAL_STRING("4", hdr("Retry-After"));
    now_ms += 3999;
    get("/api/v1/status");
    assert_error(503, "BUSY");
    TEST_ASSERT_EQUAL_STRING("1", hdr("Retry-After"));
    now_ms += 1;
    get("/api/v1/status");
    TEST_ASSERT_EQUAL_INT(200, o.status);

    /* web_init keeps a read possible: a reserve as large as the burst becomes burst - 1 */
    setup(PIN, true, 1);
    w.cfg.rate_burst = 2;
    w.cfg.post_reserve = 5;
    const web_config_t cfg = w.cfg;
    web_init(&w, &cfg);
    TEST_ASSERT_EQUAL_UINT32(1, w.cfg.post_reserve);
    get("/api/v1/status");
    TEST_ASSERT_EQUAL_INT(200, o.status);
}

static void test_budget_per_client(void)
{
    setup_budget();
    now_ms = 20000;
    /* one client's burst is 8 of the 12, of which its reads leave 2 for its own changes (2026-10-27) */
    for (int i = 0; i < 6; i++) {
        ask(WEB_GET, "/api/v1/status", "192.168.50.31");
        TEST_ASSERT_EQUAL_INT(200, o.status);
    }
    ask(WEB_GET, "/api/v1/status", "192.168.50.31");
    assert_error(503, "BUSY");
    TEST_ASSERT_EQUAL_STRING("1", hdr("Retry-After"));
    ask(WEB_POST, "/api/v1/action/now_playing", "192.168.50.31"); /* its change passes */
    TEST_ASSERT_EQUAL_INT(200, o.status);
    /* another client gets the shared rest (5) but for the 2 kept for changes: 3 reads, then changes */
    for (int i = 0; i < 3; i++) {
        ask(WEB_GET, "/api/v1/status", "192.168.50.32");
        TEST_ASSERT_EQUAL_INT(200, o.status);
    }
    ask(WEB_GET, "/api/v1/status", "192.168.50.32");
    assert_error(503, "BUSY");
    ask(WEB_POST, "/api/v1/action/stop", "192.168.50.32");
    TEST_ASSERT_EQUAL_INT(200, o.status);
    ask(WEB_POST, "/api/v1/action/stop", "192.168.50.32");
    TEST_ASSERT_EQUAL_INT(200, o.status);
    ask(WEB_POST, "/api/v1/action/stop", "192.168.50.32");
    assert_error(503, "BUSY");
    /* a refusal takes nothing: the first client's own bucket is full again after 2 s, the shared one too */
    now_ms += 2000;
    for (int i = 0; i < 6; i++) {
        ask(WEB_GET, "/api/v1/status", "192.168.50.31");
        TEST_ASSERT_EQUAL_INT(200, o.status);
    }
    ask(WEB_POST, "/api/v1/action/stop", "192.168.50.31");
    TEST_ASSERT_EQUAL_INT(200, o.status);
    ask(WEB_POST, "/api/v1/action/stop", "192.168.50.31");
    TEST_ASSERT_EQUAL_INT(200, o.status);
    ask(WEB_POST, "/api/v1/action/stop", "192.168.50.31"); /* its own 8 are used up */
    assert_error(503, "BUSY");
}

/* Ten seconds at 50 Hz: what each client gets. */
static void flood(const char *const *flooders, size_t n_flood, const char *calm, web_method_t calm_m, int calm_every,
                  int *flood_ok, int *calm_ok, int *calm_asked)
{
    *flood_ok = *calm_ok = *calm_asked = 0;
    for (int tick = 0; tick < 500; tick++) {
        now_ms += 20;
        for (size_t f = 0; f < n_flood; f++) {
            ask(WEB_GET, "/api/v1/status", flooders[f]);
            *flood_ok += o.status == 200;
        }
        if (tick % calm_every == 0) {
            ask(calm_m, calm_m == WEB_POST ? "/api/v1/action/now_playing" : "/api/v1/status", calm);
            (*calm_asked)++;
            *calm_ok += o.status == 200;
        }
    }
}

static void test_budget_fairness(void)
{
    /* a phone polling as fast as it can takes its 4 a second, never the budget: the Show Player's
     * once-a-second report and the operator app's reads all pass */
    setup_budget();
    now_ms = 100000;
    const char *one[] = {"192.168.50.66"};
    int flood_ok, calm_ok, calm_asked;
    flood(one, 1, "192.168.50.10", WEB_POST, 50, &flood_ok, &calm_ok, &calm_asked);
    TEST_ASSERT_INT_WITHIN(8, 40, flood_ok); /* 4 a second for 10 s and its first burst */
    TEST_ASSERT_EQUAL_INT(calm_asked, calm_ok);
    flood(one, 1, "192.168.50.11", WEB_GET, 25, &flood_ok, &calm_ok, &calm_asked); /* 2 reads a second */
    TEST_ASSERT_EQUAL_INT(calm_asked, calm_ok);

    /* three such phones take the shared 8 a second together, and changes still pass (the reserve) */
    const char *three[] = {"192.168.50.66", "192.168.50.67", "192.168.50.68"};
    flood(three, 3, "192.168.50.10", WEB_POST, 50, &flood_ok, &calm_ok, &calm_asked);
    TEST_ASSERT_INT_WITHIN(12, 80, flood_ok + calm_ok); /* never more than the budget */
    TEST_ASSERT_EQUAL_INT(calm_asked, calm_ok);

    /* the clients the budget follows: a ninth takes the place of the one seen least recently, which comes
     * back with a full burst (nothing is lost but its count) */
    setup_budget();
    w.cfg.rate_per_s = 0; /* the per-client buckets alone */
    now_ms = 200000;
    char peer[32];
    for (int c = 0; c < WEB_RATE_CLIENTS + 1; c++) {
        snprintf(peer, sizeof peer, "192.168.50.%d", 100 + c);
        for (int i = 0; i < 6; i++) { /* 8 but the 2 its reads leave for its changes */
            ask(WEB_GET, "/api/v1/status", peer);
            TEST_ASSERT_EQUAL_INT(200, o.status);
        }
        ask(WEB_GET, "/api/v1/status", peer);
        assert_error(503, "BUSY");
        now_ms += 1;
    }
    ask(WEB_GET, "/api/v1/status", "192.168.50.101"); /* still followed: empty */
    assert_error(503, "BUSY");
    ask(WEB_GET, "/api/v1/status", "192.168.50.100"); /* was dropped for the ninth: full again */
    TEST_ASSERT_EQUAL_INT(200, o.status);
}

static void test_conns(void)
{
    web_conns_t t;
    web_conns_init(&t, 2000, 5000, 1000);
    TEST_ASSERT_EQUAL_size_t(0, web_conns_count(&t));
    TEST_ASSERT_TRUE(web_conn_io(&t, 55, 1000)); /* unknown: passes */
    TEST_ASSERT_TRUE(web_conn_open(&t, 54, 1000));
    TEST_ASSERT_TRUE(web_conn_open(&t, 55, 1000));
    TEST_ASSERT_EQUAL_size_t(2, web_conns_count(&t));

    /* a request read and answered within 2 s, then idle */
    TEST_ASSERT_TRUE(web_conn_io(&t, 54, 1100));
    TEST_ASSERT_TRUE(web_conn_io(&t, 54, 3099));
    web_conn_done(&t, 54, 3099);
    /* the next request has its own 2 s */
    TEST_ASSERT_TRUE(web_conn_io(&t, 54, 6000));
    TEST_ASSERT_TRUE(web_conn_io(&t, 54, 7999));
    /* a client that trickles a byte a second: every recv comes, the request does not */
    for (uint64_t ms = 8000; ms < 8010; ms++) {
        TEST_ASSERT_FALSE(web_conn_io(&t, 54, ms));
    }
    web_conn_done(&t, 54, 9000);

    /* idle connections close after 5 s; a request in progress is not idle, a stuck one goes after 2 s */
    int fds[WEB_CONN_MAX];
    TEST_ASSERT_EQUAL_size_t(0, web_conns_expired(&t, 5999, fds, WEB_CONN_MAX));
    TEST_ASSERT_EQUAL_size_t(1, web_conns_expired(&t, 6000, fds, WEB_CONN_MAX)); /* 55: opened at 1000 */
    TEST_ASSERT_EQUAL_INT(55, fds[0]);
    TEST_ASSERT_TRUE(web_conn_io(&t, 55, 6000));
    TEST_ASSERT_EQUAL_size_t(0, web_conns_expired(&t, 7999, fds, WEB_CONN_MAX));
    TEST_ASSERT_EQUAL_size_t(1, web_conns_expired(&t, 8000, fds, WEB_CONN_MAX));
    TEST_ASSERT_EQUAL_INT(55, fds[0]);
    TEST_ASSERT_EQUAL_size_t(2, web_conns_expired(&t, 14000, fds, WEB_CONN_MAX));
    TEST_ASSERT_EQUAL_size_t(1, web_conns_expired(&t, 14000, fds, 1)); /* at most max */

    /* an event stream: never idle, each frame within 1 s */
    TEST_ASSERT_TRUE(web_conn_io(&t, 54, 15000)); /* its request */
    web_conn_stream(&t, 54);
    TEST_ASSERT_TRUE(web_conn_io(&t, 54, 15500)); /* a frame starts its deadline */
    TEST_ASSERT_TRUE(web_conn_io(&t, 54, 16499));
    TEST_ASSERT_FALSE(web_conn_io(&t, 54, 16500)); /* a reader too slow for its frames */
    web_conn_done(&t, 54, 16500);
    web_conn_closed(&t, 55);
    TEST_ASSERT_EQUAL_size_t(0, web_conns_expired(&t, 99000, fds, WEB_CONN_MAX));
    TEST_ASSERT_EQUAL_size_t(1, web_conns_count(&t));

    /* the table is full at WEB_CONN_MAX; a number used again replaces its old entry */
    for (int fd = 60; fd < 60 + WEB_CONN_MAX - 1; fd++) {
        TEST_ASSERT_TRUE(web_conn_open(&t, fd, 20000));
    }
    TEST_ASSERT_FALSE(web_conn_open(&t, 99, 20000));
    TEST_ASSERT_TRUE(web_conn_open(&t, 54, 20000));
    TEST_ASSERT_EQUAL_size_t(WEB_CONN_MAX, web_conns_count(&t));
    web_conn_closed(&t, 60);
    TEST_ASSERT_TRUE(web_conn_open(&t, 99, 20000));

    /* no limits configured: nothing expires, nothing is dropped */
    web_conns_init(&t, 0, 0, 0);
    TEST_ASSERT_TRUE(web_conn_open(&t, 3, 0));
    TEST_ASSERT_TRUE(web_conn_io(&t, 3, 0));
    TEST_ASSERT_TRUE(web_conn_io(&t, 3, 1000000));
    TEST_ASSERT_EQUAL_size_t(0, web_conns_expired(&t, 9000000, fds, WEB_CONN_MAX));
}

static void rx(web_conns_t *t, int fd, const char *s)
{
    web_conn_rx(t, fd, s, strlen(s));
}

static void test_conns_http_version(void)
{
    web_conns_t t;
    web_conns_init(&t, 2000, 5000, 1000);
    TEST_ASSERT_TRUE(web_conn_open(&t, 7, 0));
    TEST_ASSERT_FALSE(web_conn_http10(&t, 7));
    rx(&t, 7, "GET /api/v1/status HTTP/1.0\r\nHost: 192.168.50.10\r\n\r\n");
    TEST_ASSERT_TRUE(web_conn_http10(&t, 7));
    rx(&t, 7, "GET / HTTP/1.1\r\n"); /* the same request's body or the next before done(): unchanged */
    TEST_ASSERT_TRUE(web_conn_http10(&t, 7));
    web_conn_done(&t, 7, 10);
    TEST_ASSERT_FALSE(web_conn_http10(&t, 7));
    rx(&t, 7, "GET /api/v1/status HTTP/1.1\r\n\r\n");
    TEST_ASSERT_FALSE(web_conn_http10(&t, 7));
    web_conn_done(&t, 7, 20);

    /* a byte at a time, empty lines before it, a bare LF, a long target */
    const char *req = "\r\n\r\nPOST /api/v1/action/profile_save?x=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa HTTP/1.0\nHost: h\n\n";
    for (const char *p = req; *p != '\0'; p++) {
        web_conn_rx(&t, 7, p, 1);
    }
    TEST_ASSERT_TRUE(web_conn_http10(&t, 7));
    web_conn_done(&t, 7, 30);
    /* not a version at the end of the line */
    rx(&t, 7, "GET /HTTP/1.0 HTTP/1.1\r\n");
    TEST_ASSERT_FALSE(web_conn_http10(&t, 7));
    web_conn_done(&t, 7, 40);
    rx(&t, 7, "GET / HTTP/1.0"); /* the line not ended yet */
    TEST_ASSERT_FALSE(web_conn_http10(&t, 7));
    rx(&t, 7, "\r\n");
    TEST_ASSERT_TRUE(web_conn_http10(&t, 7));
    /* unknown connections */
    rx(&t, 8, "GET / HTTP/1.0\r\n");
    TEST_ASSERT_FALSE(web_conn_http10(&t, 8));
}

/* ------------------------------------------------------------------------- */
/* Round 2 of the API's cost (added 2026-10-27: bench part C, soak, B run)     */
/* ------------------------------------------------------------------------- */

/* A deterministic jitter of up to +-150 ms around a period (the PC's timers). */
static uint64_t jitter(uint32_t *seed)
{
    *seed = *seed * 1103515245u + 12345u;
    return (*seed >> 16) % 301;
}

static void test_budget_post_reserve_per_client(void)
{
    /* part E: one laptop sent 3 status reads a second and the Show Player's now-playing report once a second;
     * 31-37 of the reports got 503 BUSY. Ten minutes of that, with jitter: every report passes */
    setup_budget();
    now_ms = 300000;
    uint32_t seed = 7;
    uint64_t next_read = now_ms, next_post = now_ms + 500;
    int reads = 0, reads_ok = 0, posts = 0, posts_ok = 0;
    const uint64_t end = now_ms + 600000;
    while (now_ms < end) {
        if (next_read <= next_post) {
            now_ms = next_read;
            ask(WEB_GET, "/api/v1/status", "192.168.50.5");
            reads++;
            reads_ok += o.status == 200;
            next_read += 333 - 150 + jitter(&seed);
        } else {
            now_ms = next_post;
            ask(WEB_POST, "/api/v1/action/now_playing", "192.168.50.5");
            posts++;
            posts_ok += o.status == 200;
            next_post += 1000 - 150 + jitter(&seed);
        }
    }
    TEST_ASSERT_EQUAL_INT(posts, posts_ok);
    TEST_ASSERT_GREATER_THAN_INT(reads * 9 / 10, reads_ok); /* the reads at 3 a second pass too, nearly all */

    /* the same laptop polling as fast as it can (50 a second): its reports still pass */
    setup_budget();
    now_ms = 1000000;
    const char *self[] = {"192.168.50.5"};
    int flood_ok, calm_ok, calm_asked;
    flood(self, 1, "192.168.50.5", WEB_POST, 50, &flood_ok, &calm_ok, &calm_asked);
    TEST_ASSERT_EQUAL_INT(calm_asked, calm_ok);
    TEST_ASSERT_INT_WITHIN(8, 36, flood_ok); /* its reads: 4 a second less its reports, and its first burst */

    /* a client whose burst is 1 keeps nothing back (a read must still pass) */
    setup_budget();
    w.cfg.client_burst = 1;
    now_ms = 2000000;
    ask(WEB_GET, "/api/v1/status", "192.168.50.6");
    TEST_ASSERT_EQUAL_INT(200, o.status);
}

static void test_admit(void)
{
    setup_budget();
    w.cfg.admit_ignored = 4;
    now_ms = 400000;
    const char *a = "192.168.50.70", *b = "192.168.50.71";
    TEST_ASSERT_TRUE(web_admit(&w, a, now_ms)); /* not seen yet */
    for (int i = 0; i < 6; i++) {
        ask(WEB_GET, "/api/v1/status", a);
        TEST_ASSERT_EQUAL_INT(200, o.status);
    }
    /* over its own budget: answered 503 with Retry-After 1, still admitted until it asked 4 times in that second */
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_TRUE_MESSAGE(web_admit(&w, a, now_ms), "admitted before its 4th refusal");
        ask(WEB_GET, "/api/v1/status", a);
        assert_error(503, "BUSY");
        TEST_ASSERT_EQUAL_STRING("1", hdr("Retry-After"));
        now_ms += 10;
    }
    TEST_ASSERT_FALSE(web_admit(&w, a, now_ms));
    TEST_ASSERT_FALSE(web_admit(&w, a, now_ms + 900));
    TEST_ASSERT_TRUE(web_admit(&w, b, now_ms)); /* another address */
    TEST_ASSERT_TRUE(web_admit(&w, "", now_ms));
    TEST_ASSERT_TRUE(web_admit(&w, NULL, now_ms));
    /* each refusal moved the wait on: it ends 1 s after the last one (400030 + 1000) */
    TEST_ASSERT_FALSE(web_admit(&w, a, 401029));
    TEST_ASSERT_TRUE(web_admit(&w, a, 401030));
    now_ms = 401030;
    ask(WEB_GET, "/api/v1/status", a); /* 4 a second for 1.03 s: 4 more, so it reads again */
    TEST_ASSERT_EQUAL_INT(200, o.status);

    /* a client that waits as told is never refused at accept: one 503 a second at most */
    setup_budget();
    w.cfg.admit_ignored = 2;
    now_ms = 500000;
    for (int s = 0; s < 30; s++) {
        bool told = false;
        for (int i = 0; i < 10 && !told; i++) { /* 10 a second until a 503, then quiet for its Retry-After */
            TEST_ASSERT_TRUE(web_admit(&w, a, now_ms));
            ask(WEB_GET, "/api/v1/status", a);
            told = o.status == 503;
            now_ms += 100;
        }
        if (told) {
            now_ms += 1000 * (uint64_t)atoi(hdr("Retry-After"));
        }
    }

    /* off (0), and without a per-client budget: everyone is admitted */
    setup_budget();
    now_ms = 600000;
    for (int i = 0; i < 20; i++) {
        ask(WEB_GET, "/api/v1/status", a);
    }
    TEST_ASSERT_TRUE(web_admit(&w, a, now_ms));
    w.cfg.admit_ignored = 4;
    w.cfg.client_rate_per_s = 0;
    TEST_ASSERT_TRUE(web_admit(&w, a, now_ms));
}

static void test_answer_head(void)
{
    char h[WEB_HEAD_MAX];
    /* an API answer: as esp_http_server writes it (status line, Content-Type, Content-Length, the headers) */
    setup(PIN, true, 0);
    get("/api/v1/status");
    size_t n = web_head(&o, h, sizeof h);
    TEST_ASSERT_EQUAL_STRING("HTTP/1.1 200 OK\r\nContent-Type: application/json; charset=utf-8\r\n"
                             "Content-Length: 11\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n\r\n",
                             h);
    TEST_ASSERT_EQUAL_size_t(strlen(h), n);
    /* the largest head: a bundle file with its security headers and Connection: close */
    const web_req_t r = {.method = WEB_GET, .target = "/", .host = "192.168.50.10", .peer = "192.168.50.20",
                         .now_ms = now_ms, .connection = "close"};
    web_answer(&w, &r, &BUF, &o);
    n = web_head(&o, h, sizeof h);
    TEST_ASSERT_GREATER_THAN_size_t(400, n);
    TEST_ASSERT_LESS_THAN_size_t(WEB_HEAD_MAX / 2 + 300, n);
    TEST_ASSERT_NOT_NULL(strstr(h, "Content-Length: 5\r\nContent-Encoding: gzip\r\n"));
    TEST_ASSERT_NOT_NULL(strstr(h, "Connection: close\r\n\r\n"));
    /* the rate limit's 503 with Retry-After */
    setup(PIN, true, 1);
    for (int i = 0; i < 3; i++) {
        get("/api/v1/status");
    }
    n = web_head(&o, h, sizeof h);
    TEST_ASSERT_NOT_NULL(strstr(h, "HTTP/1.1 503 Service Unavailable\r\n"));
    TEST_ASSERT_NOT_NULL(strstr(h, "Retry-After: 1\r\n"));
    /* an event stream: chunked, no length */
    setup(PIN, true, 0);
    get("/api/v1/events");
    n = web_head(&o, h, sizeof h);
    TEST_ASSERT_EQUAL_STRING("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nTransfer-Encoding: chunked\r\n"
                             "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n\r\n",
                             h);
    /* too small: 0, nothing promised */
    TEST_ASSERT_EQUAL_size_t(0, web_head(&o, h, 40));
    TEST_ASSERT_EQUAL_size_t(0, web_head(&o, h, n));
    TEST_ASSERT_EQUAL_size_t(n, web_head(&o, h, n + 1));
    /* a chunk's size line, as esp_http_server's */
    char c[WEB_CHUNK_HEAD_MAX];
    TEST_ASSERT_EQUAL_size_t(6, web_chunk_head(0x1f40, c, sizeof c));
    TEST_ASSERT_EQUAL_STRING("1f40\r\n", c);
    TEST_ASSERT_EQUAL_size_t(6, web_chunk_head(WEB_ANSWER_MAX, c, sizeof c));
    TEST_ASSERT_EQUAL_STRING("8000\r\n", c);
    TEST_ASSERT_EQUAL_size_t(0, web_chunk_head(0x12345, c, 4));
}

/* round2-fix: esp_http_server listens on IPv6, so an IPv4 client is ::ffff:a.b.c.d; every client was "?" and
 * shared one per-client budget and one web_admit() record (the final show soak's slow lines: "for ?"). */
static void test_peer_text(void)
{
    char p[WEB_PEER_MAX + 1];
    const uint8_t v4[4] = {192, 168, 1, 5};
    TEST_ASSERT_EQUAL_size_t(11, web_peer_text(v4, 4, p, sizeof p));
    TEST_ASSERT_EQUAL_STRING("192.168.1.5", p);
    const uint8_t mapped[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 192, 168, 1, 7};
    TEST_ASSERT_EQUAL_size_t(11, web_peer_text(mapped, 16, p, sizeof p));
    TEST_ASSERT_EQUAL_STRING("192.168.1.7", p);
    const uint8_t v6[16] = {0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0x12, 0x34, 0, 0, 0, 0, 0xab, 0xcd};
    TEST_ASSERT_EQUAL_size_t(24, web_peer_text(v6, 16, p, sizeof p));
    TEST_ASSERT_EQUAL_STRING("fe80:0:0:0:1234:0:0:abcd", p);
    const uint8_t full[16] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                              0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    TEST_ASSERT_EQUAL_size_t(39, web_peer_text(full, 16, p, sizeof p)); /* the longest fits WEB_PEER_MAX */
    /* two clients are two clients again: web_admit() and the budget key on this text */
    char q[WEB_PEER_MAX + 1];
    web_peer_text(v4, 4, q, sizeof q);
    web_peer_text(mapped, 16, p, sizeof p);
    TEST_ASSERT_TRUE(strcmp(p, q) != 0);
    /* nothing usable: 0 and an empty text (hub_web then writes "?") */
    TEST_ASSERT_EQUAL_size_t(0, web_peer_text(v4, 6, p, sizeof p));
    TEST_ASSERT_EQUAL_STRING("", p);
    TEST_ASSERT_EQUAL_size_t(0, web_peer_text(v4, 4, p, 8));
    TEST_ASSERT_EQUAL_size_t(0, web_peer_text(v6, 16, p, 10));
    TEST_ASSERT_EQUAL_STRING("", p);
}

static void test_conns_round2(void)
{
    web_conns_t t;
    web_conns_init(&t, 2000, 3500, 5000);
    TEST_ASSERT_TRUE(web_conn_open(&t, 9, 100));
    char p[WEB_PEER_MAX + 1];
    TEST_ASSERT_FALSE(web_conn_peer(&t, 9, p, sizeof p)); /* unknown until set */
    web_conn_set_peer(&t, 9, "192.168.50.20");
    TEST_ASSERT_TRUE(web_conn_peer(&t, 9, p, sizeof p));
    TEST_ASSERT_EQUAL_STRING("192.168.50.20", p);
    TEST_ASSERT_FALSE(web_conn_peer(&t, 10, p, sizeof p)); /* not open */
    /* how long a request took from its first byte */
    TEST_ASSERT_EQUAL_UINT32(0, web_conn_done(&t, 9, 200)); /* idle */
    TEST_ASSERT_TRUE(web_conn_io(&t, 9, 1000));
    TEST_ASSERT_TRUE(web_conn_io(&t, 9, 2400));
    TEST_ASSERT_EQUAL_UINT32(1500, web_conn_done(&t, 9, 2500));
    TEST_ASSERT_EQUAL_UINT32(0, web_conn_done(&t, 11, 2500)); /* unknown */
    /* the peer stays for the connection's next requests; a number used again starts without one */
    TEST_ASSERT_TRUE(web_conn_peer(&t, 9, p, sizeof p));
    /* refused at accept: marked until the number is used again */
    TEST_ASSERT_FALSE(web_conn_refused(&t, 9));
    web_conn_refuse(&t, 9);
    TEST_ASSERT_TRUE(web_conn_refused(&t, 9));
    web_conn_refuse(&t, 12); /* not open: nothing */
    TEST_ASSERT_FALSE(web_conn_refused(&t, 12));
    TEST_ASSERT_TRUE(web_conn_open(&t, 9, 3000));
    TEST_ASSERT_FALSE(web_conn_peer(&t, 9, p, sizeof p));
    TEST_ASSERT_FALSE(web_conn_refused(&t, 9));
    /* an event stream's frame may wait 5 s now (lwIP's retransmissions), not 1 */
    web_conn_stream(&t, 9);
    TEST_ASSERT_TRUE(web_conn_io(&t, 9, 10000));
    TEST_ASSERT_TRUE(web_conn_io(&t, 9, 11500)); /* the first retransmission, 1.5 s */
    TEST_ASSERT_TRUE(web_conn_io(&t, 9, 14999)); /* and the second, 3 s more */
    TEST_ASSERT_FALSE(web_conn_io(&t, 9, 15000));
    TEST_ASSERT_EQUAL_UINT32(5000, web_conn_done(&t, 9, 15000));
}

void run_hub_web_tests(void)
{
    RUN_TEST(test_pin_check_gets_who);
    RUN_TEST(test_reads_forwarded);
    RUN_TEST(test_info_is_the_lans);
    RUN_TEST(test_open_lan);
    RUN_TEST(test_text_answers);
    RUN_TEST(test_post_needs_client);
    RUN_TEST(test_post_forwarded);
    RUN_TEST(test_pin_and_lockout);
    RUN_TEST(test_no_pin_set);
    RUN_TEST(test_profile_read_needs_pin);
    RUN_TEST(test_no_cors);
    RUN_TEST(test_host_and_origin);
    RUN_TEST(test_bad_targets);
    RUN_TEST(test_bundle);
    RUN_TEST(test_events);
    RUN_TEST(test_rate_limit);
    RUN_TEST(test_now_playing_post);
    RUN_TEST(test_json_member);
    RUN_TEST(test_now_playing_events);
    RUN_TEST(test_status_text);
    RUN_TEST(test_through_console_api);
    RUN_TEST(test_status_30k);
    RUN_TEST(test_status_sixteen_through_console_api);
    RUN_TEST(test_listeners_read);
    RUN_TEST(test_listeners_large);
    RUN_TEST(test_close_handling);
    RUN_TEST(test_budget_retry_after);
    RUN_TEST(test_budget_per_client);
    RUN_TEST(test_budget_fairness);
    RUN_TEST(test_conns);
    RUN_TEST(test_conns_http_version);
    RUN_TEST(test_budget_post_reserve_per_client);
    RUN_TEST(test_admit);
    RUN_TEST(test_answer_head);
    RUN_TEST(test_conns_round2);
    RUN_TEST(test_peer_text);
}
