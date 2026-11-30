#include "net.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <sys/stat.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_random.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_app_desc.h"
#include "esp_mac.h"
#include "esp_ota_ops.h"
#include "esp_netif.h"
#include "psa/crypto.h"
#include "lwip/sockets.h"
#include "nvs.h"
#include "settings.h"
#include "webui.h"

static const char *TAG = "web";

#define AUTH_FILE "/data/auth.json"
#define DEFAULT_USER "meowbox"
/* Shared defaults of older firmware, published in the repo: a speaker still on one gets a random first password */
#define OLD_DEFAULT_PASS    "m3owb0x2026"
#define LEGACY_DEFAULT_PASS "meowbox"
#define MAX_SESS 4
#define SESS_TTL_US (24LL * 3600 * 1000000)
#define MAX_BODY 8192
#define MAX_PASS 64 /* longer passwords are refused before hashing (new ones: 6-32) */

static httpd_handle_t s_srv;
static web_json_hook_t s_status_hook;
static struct { char group[12]; web_json_hook_t hook; } s_cfg_hooks[8];
static struct {
    char group[12];
    web_put_hook_t hook;
} s_put_hooks[8];

/* ================= helpers ================= */
esp_err_t web_send_json(httpd_req_t *req, cJSON *json)
{
    char *txt = cJSON_PrintUnformatted(json);
    cJSON_Delete(json);
    if (!txt) return httpd_resp_send_500(req);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t r = httpd_resp_send(req, txt, HTTPD_RESP_USE_STRLEN);
    cJSON_free(txt);
    return r;
}

esp_err_t web_send_ok(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

esp_err_t web_send_err(httpd_req_t *req, int status, const char *code)
{
    static const struct { int s; const char *t; } st[] = {
        {400, "400 Bad Request"}, {401, "401 Unauthorized"}, {403, "403 Forbidden"}, {404, "404 Not Found"},
        {408, "408 Request Timeout"}, {413, "413 Payload Too Large"}, {429, "429 Too Many Requests"},
        {500, "500 Internal Server Error"}, {503, "503 Service Unavailable"}};
    const char *line = "500 Internal Server Error";
    for (size_t i = 0; i < sizeof(st) / sizeof(st[0]); i++)
        if (st[i].s == status) line = st[i].t;
    char body[48];
    snprintf(body, sizeof(body), "{\"err\":\"%s\"}", code);
    httpd_resp_set_status(req, line);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, body);
}

int64_t web_body_deadline(httpd_req_t *req)
{
    return esp_timer_get_time() + (5LL + (int64_t)(req->content_len / 16384)) * 1000000;
}

int web_recv(httpd_req_t *req, char *buf, size_t len, int64_t deadline)
{
    int r;
    do {
        if (esp_timer_get_time() >= deadline) return HTTPD_SOCK_ERR_TIMEOUT;
        r = httpd_req_recv(req, buf, len);
    } while (r == HTTPD_SOCK_ERR_TIMEOUT);
    return r;
}

cJSON *web_read_json(httpd_req_t *req)
{
    if (req->content_len > MAX_BODY) {
        web_send_err(req, 413, "too_large");
        return NULL;
    }
    char *buf = malloc(req->content_len + 1);
    if (!buf) {
        web_send_err(req, 503, "busy");
        return NULL;
    }
    int64_t deadline = web_body_deadline(req);
    int got = 0;
    while (got < (int)req->content_len) {
        int r = web_recv(req, buf + got, req->content_len - got, deadline);
        if (r <= 0) {
            free(buf);
            if (r == HTTPD_SOCK_ERR_TIMEOUT) web_send_err(req, 408, "timeout");
            return NULL;
        }
        got += r;
    }
    buf[got] = 0;
    cJSON *j = got ? cJSON_Parse(buf) : cJSON_CreateObject();
    free(buf);
    if (!j || !cJSON_IsObject(j)) {
        cJSON_Delete(j);
        web_send_err(req, 400, "bad_json");
        return NULL;
    }
    return j;
}

static void url_decode(char *s)
{
    char *o = s;
    for (; *s; s++) {
        if (*s == '+') *o++ = ' ';
        else if (*s == '%' && isxdigit((int)s[1]) && isxdigit((int)s[2])) {
            char h[3] = {s[1], s[2], 0};
            *o++ = (char)strtol(h, NULL, 16);
            s += 2;
        } else *o++ = *s;
    }
    *o = 0;
}

bool web_query(httpd_req_t *req, const char *key, char *out, size_t len)
{
    size_t ql = httpd_req_get_url_query_len(req);
    if (!ql) return false;
    char *q = malloc(ql + 1);
    if (!q) return false;
    bool ok = httpd_req_get_url_query_str(req, q, ql + 1) == ESP_OK && httpd_query_key_value(q, key, out, len) == ESP_OK;
    free(q);
    if (ok) url_decode(out);
    return ok;
}

void web_set_status_hook(web_json_hook_t hook) { s_status_hook = hook; }

bool web_num_ok(const cJSON *o, const char *key, double lo, double hi, bool need)
{
    const cJSON *v = cJSON_GetObjectItem(o, key);
    if (!v) return !need;
    return cJSON_IsNumber(v) && v->valuedouble >= lo && v->valuedouble <= hi;
}
bool web_bool_ok(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItem(o, key);
    return !v || cJSON_IsBool(v);
}
bool web_str_ok(const cJSON *o, const char *key, size_t max)
{
    const cJSON *v = cJSON_GetObjectItem(o, key);
    return !v || (cJSON_IsString(v) && strlen(v->valuestring) <= max);
}

void web_set_put_hook(const char *group, web_put_hook_t hook)
{
    for (int i = 0; i < 4; i++) {
        if (!s_put_hooks[i].hook) {
            snprintf(s_put_hooks[i].group, sizeof(s_put_hooks[i].group), "%s", group);
            s_put_hooks[i].hook = hook;
            return;
        }
    }
}

void web_set_config_hook(const char *group, web_json_hook_t hook)
{
    for (int i = 0; i < 8; i++) {
        if (!s_cfg_hooks[i].hook) {
            snprintf(s_cfg_hooks[i].group, sizeof(s_cfg_hooks[i].group), "%s", group);
            s_cfg_hooks[i].hook = hook;
            return;
        }
    }
}

/* ================= auth ================= */
typedef struct { char id[33]; int64_t last; } sess_t;
static sess_t s_sess[MAX_SESS];
static char s_salt[33], s_hash[65];
/* The first password: random per speaker (at first boot, after a factory reset or a reset on the speaker), shown on
 * its System screen and kept in auth.json until the owner sets their own. "" once they have. */
static char s_init[12];
static SemaphoreHandle_t s_auth_lock; /* httpd and the reset from the speaker (its own task) */
static uint32_t s_iter;  /* PBKDF2-HMAC-SHA256 rounds of s_hash; 0 = one round of SHA-256 (before 0.3.3) */
#define PBKDF2_ITER 4000 /* ~0.45 s on the S3 (10000 took 1.1 s and holds the only httpd task): slow for a guesser */
static bool s_def_pw;

/* Login lockout per client address, so another device on the network cannot lock the owner out: 5 wrong passwords
 * lock that address for 30 s, each further one doubles the wait (up to 15 min); 15 min without a failure forgets it. */
#define LOCK_SLOTS 8
#define LOCK_FORGET_US (15LL * 60 * 1000000)
typedef struct { uint8_t ip[16]; uint8_t fails; int64_t until, last; } lock_t; /* last == 0: free */
static lock_t s_locks[LOCK_SLOTS];

/* All clients together: past 10 wrong passwords within a minute, only an address that has logged in since boot may try
 * (a client changing its address for every guess got 5 fresh tries each time, which bypassed the per-address lock). */
#define GLOBAL_FAILS  10
#define GLOBAL_WIN_US (60LL * 1000000)
#define KNOWN_SLOTS   4
static int64_t s_fail_at[GLOBAL_FAILS]; /* ring of the latest failures; s_fail_at[s_fail_i] is the oldest */
static int s_fail_i;
static uint8_t s_known[KNOWN_SLOTS][16];
static int s_known_n, s_known_i;

static bool global_locked(int64_t now)
{
    int64_t oldest = s_fail_at[s_fail_i];
    return oldest && now - oldest < GLOBAL_WIN_US;
}

/* 429 with the seconds to wait, so the login page can say how long (30 s up to 15 min) */
static esp_err_t send_locked(httpd_req_t *req, int64_t us)
{
    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "err", "too_many");
    cJSON_AddNumberToObject(r, "retry", (double)(us / 1000000 + 1));
    httpd_resp_set_status(req, "429 Too Many Requests");
    return web_send_json(req, r);
}

static bool known_peer(const uint8_t key[16])
{
    for (int i = 0; i < s_known_n; i++)
        if (!memcmp(s_known[i], key, 16)) return true;
    return false;
}

static void remember_peer(const uint8_t key[16])
{
    if (known_peer(key)) return;
    memcpy(s_known[s_known_i], key, 16);
    s_known_i = (s_known_i + 1) % KNOWN_SLOTS;
    if (s_known_n < KNOWN_SLOTS) s_known_n++;
}

static void peer_key(httpd_req_t *req, uint8_t key[16]) /* IPv4 as IPv4-mapped IPv6 */
{
    struct sockaddr_storage a;
    socklen_t al = sizeof(a);
    memset(key, 0, 16);
    if (getpeername(httpd_req_to_sockfd(req), (struct sockaddr *)&a, &al) != 0) return;
    if (a.ss_family == AF_INET6) memcpy(key, &((struct sockaddr_in6 *)&a)->sin6_addr, 16);
    else if (a.ss_family == AF_INET) {
        key[10] = key[11] = 0xff;
        memcpy(key + 12, &((struct sockaddr_in *)&a)->sin_addr, 4);
    }
}

static lock_t *lock_find(const uint8_t key[16], int64_t now)
{
    for (int i = 0; i < LOCK_SLOTS; i++) {
        lock_t *l = &s_locks[i];
        if (!l->last || memcmp(l->ip, key, 16)) continue;
        if (now >= l->until && now - l->last > LOCK_FORGET_US) {
            l->last = 0;
            return NULL;
        }
        return l;
    }
    return NULL;
}

/* The client's slot, else a new one: a free or the least recently used unlocked one (all locked: the soonest free) */
static lock_t *lock_get(const uint8_t key[16], int64_t now)
{
    lock_t *l = lock_find(key, now);
    if (l) return l;
    lock_t *free_slot = NULL, *oldest = NULL, *soonest = NULL;
    for (int i = 0; i < LOCK_SLOTS && !free_slot; i++) {
        lock_t *c = &s_locks[i];
        if (!c->last) free_slot = c;
        else if (now >= c->until) { if (!oldest || c->last < oldest->last) oldest = c; }
        else if (!soonest || c->until < soonest->until) soonest = c;
    }
    l = free_slot ? free_slot : oldest ? oldest : soonest;
    memset(l, 0, sizeof(*l));
    memcpy(l->ip, key, 16);
    return l;
}

static void hex(const uint8_t *in, size_t n, char *out)
{
    for (size_t i = 0; i < n; i++) sprintf(out + i * 2, "%02x", in[i]);
}

static void random_hex(char *out, size_t bytes)
{
    uint8_t b[32];
    esp_fill_random(b, bytes);
    hex(b, bytes, out);
}

/* false (out = "") if salt + password do not fit or hashing failed: a password never matches then */
static bool hash_pw_sha(const char *salt, const char *pw, char out[65])
{
    char buf[128];
    int n = snprintf(buf, sizeof(buf), "%s%s", salt, pw);
    uint8_t h[32];
    size_t hl = 0;
    out[0] = 0;
    if (n < 0 || n >= (int)sizeof(buf)) return false;
    if (psa_hash_compute(PSA_ALG_SHA_256, (const uint8_t *)buf, n, h, sizeof(h), &hl) != PSA_SUCCESS || hl != 32)
        return false;
    hex(h, 32, out);
    return true;
}

static bool hash_pw(const char *salt, const char *pw, uint32_t iter, char out[65])
{
    if (!iter) return hash_pw_sha(salt, pw, out);
    out[0] = 0;
    uint8_t h[32];
    psa_key_derivation_operation_t op = PSA_KEY_DERIVATION_OPERATION_INIT;
    bool ok =
        psa_key_derivation_setup(&op, PSA_ALG_PBKDF2_HMAC(PSA_ALG_SHA_256)) == PSA_SUCCESS &&
        psa_key_derivation_input_integer(&op, PSA_KEY_DERIVATION_INPUT_COST, iter) == PSA_SUCCESS &&
        psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_SALT, (const uint8_t *)salt, strlen(salt)) == PSA_SUCCESS &&
        psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_PASSWORD, (const uint8_t *)pw, strlen(pw)) == PSA_SUCCESS &&
        psa_key_derivation_output_bytes(&op, h, sizeof(h)) == PSA_SUCCESS;
    psa_key_derivation_abort(&op);
    if (ok) hex(h, 32, out);
    return ok;
}

static bool hash_eq(const char *a, const char *b) /* same time whatever matches */
{
    uint8_t d = 0;
    for (int i = 0; i < 64; i++) d |= (uint8_t)(a[i] ^ b[i]);
    return d == 0 && a[0];
}

static void auth_save(void)
{
    char txt[200];
    int n = snprintf(txt, sizeof(txt), "{\"salt\":\"%s\",\"hash\":\"%s\",\"iter\":%lu,\"init\":\"%s\"}", s_salt, s_hash,
                     (unsigned long)s_iter, s_init);
    settings_write_file(AUTH_FILE, txt, n);
}

static void auth_set_password(const char *pw)
{
    char salt[33], h[65];
    random_hex(salt, 16);
    if (!hash_pw(salt, pw, PBKDF2_ITER, h)) {
        ESP_LOGE(TAG, "password hash failed, keeping the old password");
        return;
    }
    strcpy(s_salt, salt);
    strcpy(s_hash, h);
    s_iter = PBKDF2_ITER;
    if (strcmp(pw, s_init) != 0) s_init[0] = 0; /* the owner's own password: the first one is forgotten */
    s_def_pw = s_init[0] != 0;
    auth_save();
}

/* A new random first password (8 characters without look-alikes such as 0/O, 1/l), shown on the speaker */
static void auth_new_initial(void)
{
    static const char al[] = "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnpqrstuvwxyz23456789";
    char pw[9];
    for (int i = 0; i < 8; i++) pw[i] = al[esp_random() % (sizeof(al) - 1)];
    pw[8] = 0;
    strcpy(s_init, pw);
    auth_set_password(pw);
    ESP_LOGW(TAG, "new first web password (shown on the System screen)");
}

static void auth_init(void)
{
    psa_crypto_init();
    s_auth_lock = xSemaphoreCreateRecursiveMutex();
    char *txt = settings_read_file(AUTH_FILE, NULL);
    cJSON *j = txt ? cJSON_Parse(txt) : NULL;
    free(txt);
    const char *salt = cJSON_GetStringValue(cJSON_GetObjectItem(j, "salt"));
    const char *hash = cJSON_GetStringValue(cJSON_GetObjectItem(j, "hash"));
    if (salt && hash && strlen(salt) < sizeof(s_salt) && strlen(hash) == 64) {
        strcpy(s_salt, salt);
        strcpy(s_hash, hash);
        const cJSON *it = cJSON_GetObjectItem(j, "iter");
        s_iter = cJSON_IsNumber(it) && it->valuedouble > 0 ? (uint32_t)it->valuedouble : 0;
        const char *init = cJSON_GetStringValue(cJSON_GetObjectItem(j, "init"));
        char h[65];
        if (init && *init && strlen(init) < sizeof(s_init) && hash_pw(s_salt, init, s_iter, h) && hash_eq(h, s_hash)) {
            strcpy(s_init, init); /* still the first password */
            s_def_pw = true;
        } else if ((hash_pw(s_salt, OLD_DEFAULT_PASS, s_iter, h) && hash_eq(h, s_hash)) ||
                   (!s_iter && hash_pw(s_salt, LEGACY_DEFAULT_PASS, 0, h) && hash_eq(h, s_hash))) {
            auth_new_initial(); /* a published default: anyone on the network could log in */
        }
    } else {
        auth_new_initial();
    }
    cJSON_Delete(j);

    /* notify token: generate on first boot */
    char tok[24];
    settings_get_str("notify", "token", tok, sizeof(tok), "");
    if (!tok[0]) {
        static const char al[] = "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789";
        for (int i = 0; i < 16; i++) tok[i] = al[esp_random() % (sizeof(al) - 1)];
        tok[16] = 0;
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "token", tok);
        settings_update("notify", p);
        cJSON_Delete(p);
    }
}

static bool auth_check_pw(const char *pw)
{
    char h[65];
    if (strlen(pw) > MAX_PASS) return false;
    xSemaphoreTakeRecursive(s_auth_lock, portMAX_DELAY);
    bool ok = hash_pw(s_salt, pw, s_iter, h) && hash_eq(h, s_hash);
    if (ok && s_iter != PBKDF2_ITER) auth_set_password(pw); /* SHA-256 from before 0.3.3, or other rounds: store again */
    xSemaphoreGiveRecursive(s_auth_lock);
    return ok;
}

bool web_first_password(char *out, size_t len)
{
    xSemaphoreTakeRecursive(s_auth_lock, portMAX_DELAY);
    bool on = s_def_pw && s_init[0];
    if (on) snprintf(out, len, "%s", s_init);
    xSemaphoreGiveRecursive(s_auth_lock);
    return on;
}

void web_reset_password(void)
{
    xSemaphoreTakeRecursive(s_auth_lock, portMAX_DELAY);
    auth_new_initial();
    memset(s_sess, 0, sizeof(s_sess));   /* everyone logs in again */
    memset(s_locks, 0, sizeof(s_locks)); /* and nobody stays locked out (S5: a lockout attack ends here) */
    memset(s_fail_at, 0, sizeof(s_fail_at));
    xSemaphoreGiveRecursive(s_auth_lock);
}

static sess_t *find_session(httpd_req_t *req)
{
    char cookie[40];
    size_t l = sizeof(cookie);
    if (httpd_req_get_cookie_val(req, "sid", cookie, &l) != ESP_OK) return NULL;
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < MAX_SESS; i++) {
        if (s_sess[i].id[0] && strcmp(s_sess[i].id, cookie) == 0) {
            if (now - s_sess[i].last > SESS_TTL_US) {
                s_sess[i].id[0] = 0;
                return NULL;
            }
            s_sess[i].last = now;
            return &s_sess[i];
        }
    }
    return NULL;
}

bool web_token_matches(const char *got)
{
    char tok[24];
    settings_get_str("notify", "token", tok, sizeof(tok), "");
    size_t n = strlen(tok);
    if (!n || !got || strlen(got) != n) return false;
    uint8_t d = 0; /* same time whatever matches */
    for (size_t i = 0; i < n; i++) d |= (uint8_t)(tok[i] ^ got[i]);
    return d == 0;
}

static bool token_ok(httpd_req_t *req)
{
    char got[80];
    size_t l = httpd_req_get_hdr_value_len(req, "Authorization");
    if (l && l < sizeof(got) && httpd_req_get_hdr_value_str(req, "Authorization", got, sizeof(got)) == ESP_OK) {
        if (strncmp(got, "Bearer ", 7) == 0 && web_token_matches(got + 7)) return true;
    }
    return false; /* not ?token=: a URL ends up in browser history and logs */
}

/* A host name a browser may use for this speaker: its IP, the setup hotspot's 192.168.4.1, or its name (meowbox-xxxx
 * or meowbox, as mDNS / the router's DNS give it) with an optional local suffix; any port. */
static bool name_is_us(const char *h, size_t n)
{
    char name[64];
    if (n >= sizeof(name)) return false;
    memcpy(name, h, n);
    name[n] = 0;
    char *colon = strchr(name, ':');
    if (colon) *colon = 0;
    for (char *p = name; *p; p++) *p = (char)tolower((unsigned char)*p);
    if (strcmp(name, "192.168.4.1") == 0) return true;
    esp_netif_ip_info_t ip;
    char ips[16];
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (sta && esp_netif_get_ip_info(sta, &ip) == ESP_OK && ip.ip.addr) {
        snprintf(ips, sizeof(ips), IPSTR, IP2STR(&ip.ip));
        if (strcmp(name, ips) == 0) return true;
    }
    static const char *const sfx[] = {"", ".local", ".lan", ".home", ".home.arpa", ".localdomain", ".internal"};
    const char *const names[] = {wifi_mgr_hostname(), "meowbox"};
    for (int k = 0; k < 2; k++) {
        size_t l = strlen(names[k]);
        if (strncmp(name, names[k], l) != 0) continue;
        for (size_t i = 0; i < sizeof(sfx) / sizeof(sfx[0]); i++)
            if (strcmp(name + l, sfx[i]) == 0) return true;
    }
    return false;
}

/* The API answers only requests addressed to this speaker: a web page on another site whose name was made to point at
 * the speaker still sends its own name as Host / Origin. Clients without these headers (curl, the PC agent) pass. */
static bool request_is_for_us(httpd_req_t *req)
{
    char v[80];
    size_t l = httpd_req_get_hdr_value_len(req, "Host");
    if (l && (l >= sizeof(v) || httpd_req_get_hdr_value_str(req, "Host", v, sizeof(v)) != ESP_OK || !name_is_us(v, l)))
        return false;
    l = httpd_req_get_hdr_value_len(req, "Origin");
    if (l) {
        if (l >= sizeof(v) || httpd_req_get_hdr_value_str(req, "Origin", v, sizeof(v)) != ESP_OK) return false;
        if (strncmp(v, "http://", 7) != 0 || !name_is_us(v + 7, strlen(v + 7))) return false;
    }
    return true;
}

/* Handler wrapper storing the auth mode in user_ctx */
typedef struct { esp_err_t (*fn)(httpd_req_t *); web_auth_t auth; bool def_pw_ok; } route_t;

static esp_err_t h_session(httpd_req_t *req);
static esp_err_t h_password(httpd_req_t *req);

static esp_err_t route_dispatch(httpd_req_t *req)
{
    route_t *rt = req->user_ctx;
    if (!request_is_for_us(req)) return web_send_err(req, 403, "forbidden");
    bool token = rt->auth == WEB_AUTH_TOKEN && token_ok(req);
    if (rt->auth == WEB_AUTH_SESSION || (rt->auth == WEB_AUTH_TOKEN && !token)) {
        if (!find_session(req)) return web_send_err(req, 401, "auth");
        /* still on the published default password: only changing it (and the session check) until it is changed */
        if (s_def_pw && !rt->def_pw_ok) return web_send_err(req, 403, "def_pw");
    }
    return rt->fn(req);
}

esp_err_t web_register(const char *uri, httpd_method_t method, esp_err_t (*handler)(httpd_req_t *), web_auth_t auth)
{
    route_t *rt = malloc(sizeof(route_t));
    if (!rt) return ESP_ERR_NO_MEM;
    rt->fn = handler;
    rt->auth = auth;
    rt->def_pw_ok = handler == h_session || handler == h_password;
    httpd_uri_t u = {.uri = uri, .method = method, .handler = route_dispatch, .user_ctx = rt};
    esp_err_t r = httpd_register_uri_handler(s_srv, &u);
    if (r != ESP_OK) ESP_LOGE(TAG, "register %s failed: %s", uri, esp_err_to_name(r));
    return r;
}

#if !CONFIG_HTTPD_WS_PRE_HANDSHAKE_CB_SUPPORT
#error "CONFIG_HTTPD_WS_PRE_HANDSHAKE_CB_SUPPORT must be on (sdkconfig.defaults; delete sdkconfig or run idf.py reconfigure)"
#endif
esp_err_t web_register_ws(const char *uri, esp_err_t (*handler)(httpd_req_t *), esp_err_t (*pre_handshake)(httpd_req_t *))
{
    httpd_uri_t u = {.uri = uri, .method = HTTP_GET, .handler = handler, .is_websocket = true,
                     .handle_ws_control_frames = false, .ws_pre_handshake_cb = pre_handshake};
    return httpd_register_uri_handler(s_srv, &u);
}

httpd_handle_t web_server(void) { return s_srv; }

/* ================= session endpoints ================= */
static esp_err_t h_login(httpd_req_t *req)
{
    int64_t now = esp_timer_get_time();
    uint8_t key[16];
    peer_key(req, key);
    lock_t *l = lock_find(key, now);
    if (l && now < l->until) return send_locked(req, l->until - now);
    if (global_locked(now) && !known_peer(key)) return send_locked(req, GLOBAL_WIN_US - (now - s_fail_at[s_fail_i]));
    cJSON *j = web_read_json(req);
    if (!j) return ESP_OK;
    const char *user = cJSON_GetStringValue(cJSON_GetObjectItem(j, "user"));
    const char *pass = cJSON_GetStringValue(cJSON_GetObjectItem(j, "pass"));
    bool ok = user && pass && strcmp(user, DEFAULT_USER) == 0 && auth_check_pw(pass);
    cJSON_Delete(j);
    now = esp_timer_get_time();
    if (!ok) {
        s_fail_at[s_fail_i] = now;
        s_fail_i = (s_fail_i + 1) % GLOBAL_FAILS;
        l = lock_get(key, now);
        l->last = now;
        if (l->fails < 100) l->fails++;
        if (l->fails >= 5) {
            int64_t s = 30LL << (l->fails - 5 < 5 ? l->fails - 5 : 5);
            l->until = now + (s < 900 ? s : 900) * 1000000;
        }
        return web_send_err(req, 401, "auth");
    }
    l = lock_find(key, now);
    if (l) l->last = 0;
    remember_peer(key);
    int slot = 0;
    for (int i = 0; i < MAX_SESS; i++) {
        if (!s_sess[i].id[0]) { slot = i; break; }
        if (s_sess[i].last < s_sess[slot].last) slot = i;
    }
    random_hex(s_sess[slot].id, 16);
    s_sess[slot].last = now;
    char hdr[96];
    snprintf(hdr, sizeof(hdr), "sid=%s; Path=/; HttpOnly; SameSite=Strict", s_sess[slot].id);
    httpd_resp_set_hdr(req, "Set-Cookie", hdr);
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "ok", true);
    cJSON_AddBoolToObject(r, "def_pw", s_def_pw);
    return web_send_json(req, r);
}

static esp_err_t h_logout(httpd_req_t *req)
{
    sess_t *s = find_session(req);
    if (s) s->id[0] = 0;
    httpd_resp_set_hdr(req, "Set-Cookie", "sid=; Path=/; Max-Age=0");
    return web_send_ok(req);
}

static esp_err_t h_session(httpd_req_t *req)
{
    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "user", DEFAULT_USER);
    cJSON_AddBoolToObject(r, "def_pw", s_def_pw);
    return web_send_json(req, r);
}

static esp_err_t h_password(httpd_req_t *req)
{
    cJSON *j = web_read_json(req);
    if (!j) return ESP_OK;
    const char *old = cJSON_GetStringValue(cJSON_GetObjectItem(j, "old"));
    const char *nw = cJSON_GetStringValue(cJSON_GetObjectItem(j, "new"));
    esp_err_t r;
    if (!old || !auth_check_pw(old)) r = web_send_err(req, 403, "bad_old");
    else if (!nw || strlen(nw) < 6 || strlen(nw) > 32) r = web_send_err(req, 400, "bad_value");
    else {
        xSemaphoreTakeRecursive(s_auth_lock, portMAX_DELAY);
        s_init[0] = 0; /* the owner's own password, even if it happens to equal the first one */
        auth_set_password(nw);
        xSemaphoreGiveRecursive(s_auth_lock);
        sess_t *me = find_session(req);
        for (int i = 0; i < MAX_SESS; i++)
            if (&s_sess[i] != me) s_sess[i].id[0] = 0;
        r = web_send_ok(req);
    }
    cJSON_Delete(j);
    return r;
}

/* ================= ping (no auth) ================= */
/* GET /api/ping: lets the PC agent check that an IP really is a MeowBox, and which one, before using it. */
static esp_err_t h_ping(httpd_req_t *req)
{
    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "name", wifi_mgr_ap_ssid());
    cJSON_AddStringToObject(r, "host", wifi_mgr_hostname());
    cJSON_AddStringToObject(r, "ver", esp_app_get_description()->version);
    cJSON_AddNumberToObject(r, "proto", MB_PROTO);
    cJSON_AddNumberToObject(r, "proto_min", MB_PROTO_MIN);
    return web_send_json(req, r); /* no MAC without a login: /api/status has it */
}

/* ================= status / config ================= */
static esp_err_t h_status(httpd_req_t *req)
{
    const esp_app_desc_t *app = esp_app_get_description();
    char ssid[33], ip[16], build[24];
    int rssi;
    wifi_mgr_info(ssid, sizeof(ssid), ip, sizeof(ip), &rssi);
    snprintf(build, sizeof(build), "%s %.5s", app->date, app->time);
    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "ver", app->version);
    cJSON_AddStringToObject(r, "build", build);
    char elf[10];
    esp_app_get_elf_sha256(elf, sizeof(elf)); /* changes with every build, unlike the compile time above */
    cJSON_AddStringToObject(r, "elf", elf);
    cJSON_AddNumberToObject(r, "up", (double)(esp_timer_get_time() / 1000000));
    cJSON_AddStringToObject(r, "mode", wifi_mgr_mode_str());
    cJSON_AddStringToObject(r, "ssid", ssid);
    cJSON_AddStringToObject(r, "ip", ip);
    uint8_t m[6];
    char mac[18];
    esp_read_mac(m, ESP_MAC_WIFI_STA);
    snprintf(mac, sizeof(mac), "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
    cJSON_AddStringToObject(r, "mac", mac); /* for a DHCP reservation on the router */
    cJSON_AddNumberToObject(r, "rssi", rssi);
    cJSON_AddNumberToObject(r, "heap", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(r, "heap_min", heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(r, "psram", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    cJSON_AddNumberToObject(r, "psram_tot", heap_caps_get_total_size(MALLOC_CAP_SPIRAM));
    cJSON_AddNumberToObject(r, "time", net_time_valid() ? (double)time(NULL) : 0);
    cJSON_AddBoolToObject(r, "def_pw", s_def_pw);
    /* defaults that feature modules override through the hook */
    cJSON_AddNumberToObject(r, "bat", -1);
    cJSON_AddBoolToObject(r, "chg", false);
    cJSON_AddBoolToObject(r, "usb", false);
    cJSON_AddNumberToObject(r, "vol", 0);
    cJSON_AddNumberToObject(r, "sleep", 0);
    cJSON_AddBoolToObject(r, "pc", false);
    cJSON *play = cJSON_AddObjectToObject(r, "play");
    cJSON_AddStringToObject(play, "st", "stop");
    cJSON_AddNumberToObject(play, "id", 0);
    cJSON_AddStringToObject(play, "name", "");
    cJSON_AddStringToObject(play, "title", "");
    if (s_status_hook) s_status_hook(r);
    return web_send_json(req, r);
}

/* GET /api/debug: memory and per-task numbers for tools/memwatch.py (docs/firmware_v0.2.0.md, 5.1).
 * Task "rt" is the raw run-time counter; CPU % = delta(rt) / delta(rt_total) between two calls. */
static void add_caps(cJSON *r, const char *name, uint32_t caps)
{
    cJSON *o = cJSON_AddObjectToObject(r, name);
    cJSON_AddNumberToObject(o, "free", heap_caps_get_free_size(caps));
    cJSON_AddNumberToObject(o, "min", heap_caps_get_minimum_free_size(caps));
    cJSON_AddNumberToObject(o, "big", heap_caps_get_largest_free_block(caps));
    cJSON_AddNumberToObject(o, "tot", heap_caps_get_total_size(caps));
}

static esp_err_t h_debug(httpd_req_t *req)
{
    cJSON *r = cJSON_CreateObject();
    cJSON_AddNumberToObject(r, "up_ms", (double)(esp_timer_get_time() / 1000));
    add_caps(r, "int", MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    add_caps(r, "dma", MALLOC_CAP_DMA);
    add_caps(r, "psram", MALLOC_CAP_SPIRAM);
    UBaseType_t n = uxTaskGetNumberOfTasks() + 4;
    TaskStatus_t *ts = heap_caps_malloc(n * sizeof(TaskStatus_t), MALLOC_CAP_SPIRAM);
    if (ts) {
        configRUN_TIME_COUNTER_TYPE total = 0;
        n = uxTaskGetSystemState(ts, n, &total);
        cJSON_AddNumberToObject(r, "rt_total", (double)total);
        cJSON *a = cJSON_AddArrayToObject(r, "tasks");
        for (UBaseType_t i = 0; i < n; i++) {
            cJSON *t = cJSON_CreateObject();
            cJSON_AddStringToObject(t, "name", ts[i].pcTaskName);
            cJSON_AddNumberToObject(t, "prio", ts[i].uxCurrentPriority);
            BaseType_t core = xTaskGetCoreID(ts[i].xHandle);
            cJSON_AddNumberToObject(t, "core", core == tskNO_AFFINITY ? -1 : (int)core);
            cJSON_AddNumberToObject(t, "stack_free", ts[i].usStackHighWaterMark); /* bytes on ESP-IDF */
            cJSON_AddBoolToObject(t, "stack_ext", esp_ptr_external_ram(ts[i].pxStackBase));
            cJSON_AddNumberToObject(t, "rt", (double)ts[i].ulRunTimeCounter);
            cJSON_AddItemToArray(a, t);
        }
        free(ts);
    }
    return web_send_json(req, r);
}

static const char *group_from_uri(httpd_req_t *req, char *buf, size_t len)
{
    const char *g = req->uri + strlen("/api/config/");
    size_t n = strcspn(g, "?/");
    if (n == 0 || n >= len) return NULL;
    memcpy(buf, g, n);
    buf[n] = 0;
    return buf;
}

static void apply_cfg_hook(const char *group, cJSON *doc)
{
    for (int i = 0; i < 8; i++)
        if (s_cfg_hooks[i].hook && strcmp(s_cfg_hooks[i].group, group) == 0) s_cfg_hooks[i].hook(doc);
}

static esp_err_t send_group(httpd_req_t *req, const char *group)
{
    if (strcmp(group, "wifi") == 0) return web_send_json(req, wifi_mgr_get_config());
    cJSON *doc = settings_get(group);
    if (!doc) return web_send_err(req, 404, "not_found");
    if (strcmp(group, "display") == 0) cJSON_AddStringToObject(doc, "tz", "ICT-7");
    apply_cfg_hook(group, doc);
    return web_send_json(req, doc);
}

static esp_err_t h_cfg_get(httpd_req_t *req)
{
    char g[16];
    if (!group_from_uri(req, g, sizeof(g))) return web_send_err(req, 404, "not_found");
    return send_group(req, g);
}

static esp_err_t h_cfg_put(httpd_req_t *req)
{
    char g[16];
    if (!group_from_uri(req, g, sizeof(g))) return web_send_err(req, 404, "not_found");
    cJSON *j = web_read_json(req);
    if (!j) return ESP_OK;
    esp_err_t r = ESP_OK;
    if (strcmp(g, "wifi") == 0) {
        r = wifi_mgr_set_config(j);
    } else {
        for (int i = 0; i < (int)(sizeof(s_put_hooks) / sizeof(s_put_hooks[0])); i++) {
            if (s_put_hooks[i].hook && strcmp(s_put_hooks[i].group, g) == 0 && !s_put_hooks[i].hook(j)) {
                cJSON_Delete(j);
                return web_send_err(req, 400, "bad_value");
            }
        }
        cJSON_DeleteItemFromObject(j, "token"); /* token only changes through regen */
        cJSON_DeleteItemFromObject(j, "max");
        if (strcmp(g, "notify") == 0 && cJSON_IsTrue(cJSON_GetObjectItem(j, "regen"))) {
            static const char al[] = "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789";
            char tok[17];
            for (int i = 0; i < 16; i++) tok[i] = al[esp_random() % (sizeof(al) - 1)];
            tok[16] = 0;
            cJSON_AddStringToObject(j, "token", tok);
        }
        r = settings_update(g, j);
    }
    cJSON_Delete(j);
    if (r == ESP_ERR_INVALID_ARG) return web_send_err(req, strcmp(g, "wifi") ? 404 : 400, strcmp(g, "wifi") ? "not_found" : "bad_value");
    if (r != ESP_OK) return web_send_err(req, 500, "busy");
    return send_group(req, g);
}

/* ================= wifi ================= */
static esp_err_t h_scan(httpd_req_t *req)
{
    cJSON *r = wifi_mgr_scan();
    if (!r) return web_send_err(req, 503, "busy");
    return web_send_json(req, r);
}

static esp_err_t h_connect(httpd_req_t *req)
{
    cJSON *j = web_read_json(req);
    if (!j) return ESP_OK;
    const char *ss = cJSON_GetStringValue(cJSON_GetObjectItem(j, "ssid"));
    const char *pw = cJSON_GetStringValue(cJSON_GetObjectItem(j, "pass"));
    esp_err_t r = wifi_mgr_connect(ss, pw);
    cJSON_Delete(j);
    if (r == ESP_ERR_NOT_FOUND) return web_send_err(req, 400, "bad_value");
    if (r != ESP_OK) return web_send_err(req, 400, "bad_value");
    return web_send_ok(req);
}

/* ================= system ================= */
static void reboot_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
}

static void reboot_later(void) { xTaskCreate(reboot_task, "reboot", 2048, NULL, 5, NULL); }

static esp_err_t h_reboot(httpd_req_t *req)
{
    web_send_ok(req);
    reboot_later();
    return ESP_OK;
}

/* POST /api/factory_reset {"confirm":true,"scope":"all"|"data"}.
 * "data": battery log, update outcome and the like go at the next boot; settings, Wi-Fi, stations, alarms, password stay.
 * "all" (default): /data is formatted, and the networks xiaozhi left in NVS are dropped too, or the next boot would
 * import them again instead of opening the setup hotspot. */
static esp_err_t h_factory(httpd_req_t *req)
{
    cJSON *j = web_read_json(req);
    if (!j) return ESP_OK;
    bool ok = cJSON_IsTrue(cJSON_GetObjectItem(j, "confirm"));
    const char *scope = cJSON_GetStringValue(cJSON_GetObjectItem(j, "scope"));
    bool data_only = scope && !strcmp(scope, "data");
    if (scope && !data_only && strcmp(scope, "all")) ok = false;
    cJSON_Delete(j);
    if (!ok) return web_send_err(req, 400, "bad_value");
    if (data_only) {
        if (settings_request_data_wipe() != ESP_OK) return web_send_err(req, 500, "busy");
        web_send_ok(req);
        reboot_later();
        return ESP_OK;
    }
    web_send_ok(req);
    nvs_handle_t h;
    if (nvs_open("wifi", NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
    settings_factory_reset();
    reboot_later();
    return ESP_OK;
}

/* "0.3.10" < "0.3.9"? Numbers compared one by one; anything after them (-dirty, -rc1) is ignored. */
static bool ver_older(const char *a, const char *b)
{
    while (*a || *b) {
        long x = strtol(a, (char **)&a, 10), y = strtol(b, (char **)&b, 10);
        if (x != y) return x < y;
        if (*a != '.' || *b != '.') return false;
        a++, b++;
    }
    return false;
}

static web_ota_gate_fn s_ota_gate;
static void (*s_ota_busy)(bool on);
void web_set_ota_gate(web_ota_gate_fn gate, void (*busy)(bool on))
{
    s_ota_gate = gate;
    s_ota_busy = busy;
}

static esp_err_t ota_upload(httpd_req_t *req);
static esp_err_t h_ota(httpd_req_t *req)
{
    /* not next to an update from GitHub (both write the same slot), not on a low battery */
    const char *no = s_ota_gate ? s_ota_gate() : NULL;
    if (no) return web_send_err(req, 409, no);
    if (s_ota_busy) s_ota_busy(true);
    esp_err_t r = ota_upload(req);
    if (s_ota_busy) s_ota_busy(false);
    return r;
}

static esp_err_t ota_upload(httpd_req_t *req)
{
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part) return web_send_err(req, 500, "busy");
    if (req->content_len == 0 || req->content_len > part->size) return web_send_err(req, 413, "too_large");
    esp_ota_handle_t h;
    if (esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &h) != ESP_OK) return web_send_err(req, 500, "busy");
    char *buf = malloc(4096);
    if (!buf) {
        esp_ota_abort(h);
        return web_send_err(req, 503, "busy");
    }
    int64_t deadline = web_body_deadline(req);
    int left = req->content_len;
    bool first = true, ok = true;
    while (left > 0) {
        int r = web_recv(req, buf, left < 4096 ? left : 4096, deadline);
        if (r <= 0) { ok = false; break; }
        if (first && (uint8_t)buf[0] != 0xE9) { ok = false; break; }
        first = false;
        if (esp_ota_write(h, buf, r) != ESP_OK) { ok = false; break; }
        left -= r;
    }
    free(buf);
    if (!ok || esp_ota_end(h) != ESP_OK) {
        if (ok == false) esp_ota_abort(h);
        return web_send_err(req, 400, "bad_image");
    }
    /* only a firmware signed with the release key (tools/sign_fw.py), and not an older version than this one */
    if (!web_ota_signed(part, req->content_len)) return web_send_err(req, 400, "unsigned");
    esp_app_desc_t nd;
    if (esp_ota_get_partition_description(part, &nd) == ESP_OK && ver_older(nd.version, esp_app_get_description()->version))
        return web_send_err(req, 409, "older");
    if (esp_ota_set_boot_partition(part) != ESP_OK) return web_send_err(req, 400, "bad_image");
    ESP_LOGI(TAG, "OTA ok -> %s, rebooting", part->label);
    web_send_ok(req);
    reboot_later();
    return ESP_OK;
}

/* ================= static files + captive portal ================= */
static const char *mime(const char *path)
{
    const char *e = strrchr(path, '.');
    if (!e) return "application/octet-stream";
    if (!strcmp(e, ".html")) return "text/html; charset=utf-8";
    if (!strcmp(e, ".css")) return "text/css";
    if (!strcmp(e, ".js")) return "application/javascript";
    if (!strcmp(e, ".json")) return "application/json";
    if (!strcmp(e, ".svg")) return "image/svg+xml";
    if (!strcmp(e, ".png")) return "image/png";
    if (!strcmp(e, ".ico")) return "image/x-icon";
    if (!strcmp(e, ".woff2")) return "font/woff2";
    if (!strcmp(e, ".bmp")) return "image/bmp";
    return "application/octet-stream";
}

static esp_err_t h_static(httpd_req_t *req)
{
    /* captive portal: in AP mode, send foreign hosts to our page */
    if (wifi_mgr_mode() == NET_MODE_AP || wifi_mgr_mode() == NET_MODE_CONNECTING) {
        char host[64] = "";
        httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host));
        if (host[0] && strcmp(host, "192.168.4.1") != 0 && strncmp(host, "meowbox", 7) != 0) {
            httpd_resp_set_status(req, "302 Found");
            httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
            return httpd_resp_send(req, NULL, 0);
        }
    }
    if (strncmp(req->uri, "/api/", 5) == 0) return web_send_err(req, 404, "not_found");

    /* files come from the pack embedded in the app (components/webui, built by web/build.py) */
    size_t ul = strcspn(req->uri, "?#");
    const char *path = ul <= 1 ? "index.html" : req->uri + 1;
    size_t pl = ul <= 1 ? strlen("index.html") : ul - 1;
    webui_file_t f;
    if (strstr(req->uri, "..") || !webui_find(path, pl, &f)) {
        if (ul <= 1) {
            httpd_resp_set_type(req, "text/html; charset=utf-8");
            return httpd_resp_sendstr(req, "<h1>MeowBox</h1><p>This firmware was built without the web UI "
                                           "(run web/build.py). API is up at /api/status.</p>");
        }
        return web_send_err(req, 404, "not_found");
    }
    char mpath[64];
    snprintf(mpath, sizeof(mpath), "%.*s", (int)pl, path);
    char etag[16], inm[24] = "";
    snprintf(etag, sizeof(etag), "\"%s\"", f.etag);
    httpd_resp_set_hdr(req, "ETag", etag);
    /* hashed names never change; fonts and theme previews rarely; index.html must be revalidated (ETag -> 304) */
    httpd_resp_set_hdr(req, "Cache-Control", f.immutable                      ? "public, max-age=31536000, immutable"
                                             : strncmp(mpath, "fonts/", 6) == 0 ||
                                                       strncmp(mpath, "themes/", 7) == 0
                                                 ? "max-age=604800"
                                                 : "no-cache");
    if (httpd_req_get_hdr_value_str(req, "If-None-Match", inm, sizeof(inm)) == ESP_OK && strcmp(inm, etag) == 0) {
        httpd_resp_set_status(req, "304 Not Modified");
        return httpd_resp_send(req, NULL, 0);
    }
    httpd_resp_set_type(req, mime(mpath));
    if (strcmp(mime(mpath), "text/html; charset=utf-8") == 0) { /* the page is never shown inside another site */
        httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
        httpd_resp_set_hdr(req, "Content-Security-Policy", "frame-ancestors 'none'"); /* the rest: meta tag (build.py) */
        httpd_resp_set_hdr(req, "Referrer-Policy", "no-referrer");
    }
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    if (f.gzip) httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    return httpd_resp_send(req, (const char *)f.data, f.len);
}

void web_ready(void)
{
    httpd_uri_t u = {.uri = "/*", .method = HTTP_GET, .handler = h_static};
    httpd_register_uri_handler(s_srv, &u);
    ESP_LOGI(TAG, "web server ready");
}

esp_err_t web_start(void)
{
    auth_init();
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.max_uri_handlers = 48;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    cfg.stack_size = 8192;
    cfg.lru_purge_enable = true;
    cfg.max_open_sockets = 7;
    /* One server task runs every handler: a client that sends half a request and goes quiet (lost Wi-Fi, a phone that
     * slept) holds everyone up this long, one such client after another (with 5 s, three of them stalled the page for
     * 15 s). 2 s still covers a TCP retransmission or two; bodies go through web_recv(), which retries until its own
     * deadline, so uploads over a slow link are not cut short. */
    cfg.recv_wait_timeout = 2;
    cfg.send_wait_timeout = 10;
    esp_err_t r = httpd_start(&s_srv, &cfg);
    if (r != ESP_OK) return r;

    web_register("/api/login", HTTP_POST, h_login, WEB_AUTH_NONE);
    web_register("/api/ping", HTTP_GET, h_ping, WEB_AUTH_NONE);
    web_register("/api/logout", HTTP_POST, h_logout, WEB_AUTH_NONE);
    web_register("/api/session", HTTP_GET, h_session, WEB_AUTH_SESSION);
    web_register("/api/password", HTTP_POST, h_password, WEB_AUTH_SESSION);
    web_register("/api/status", HTTP_GET, h_status, WEB_AUTH_SESSION);
    web_register("/api/debug", HTTP_GET, h_debug, WEB_AUTH_SESSION);
    web_register("/api/config/*", HTTP_GET, h_cfg_get, WEB_AUTH_SESSION);
    web_register("/api/config/*", HTTP_PUT, h_cfg_put, WEB_AUTH_SESSION);
    web_register("/api/wifi/scan", HTTP_GET, h_scan, WEB_AUTH_SESSION);
    web_register("/api/wifi/connect", HTTP_POST, h_connect, WEB_AUTH_SESSION);
    web_register("/api/reboot", HTTP_POST, h_reboot, WEB_AUTH_SESSION);
    web_register("/api/factory_reset", HTTP_POST, h_factory, WEB_AUTH_SESSION);
    web_register("/api/ota", HTTP_POST, h_ota, WEB_AUTH_SESSION);
    return ESP_OK;
}
