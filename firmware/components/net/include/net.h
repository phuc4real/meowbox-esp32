/*
 * MeowBox networking: Wi-Fi manager (STA + SoftAP captive portal), mDNS, SNTP, HTTP server core.
 * REST contract: firmware/web/API.md.
 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "esp_http_server.h"
#include "esp_partition.h"
#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- Wi-Fi ---------- */
typedef enum { NET_MODE_CONNECTING, NET_MODE_STA, NET_MODE_AP } net_mode_t;

esp_err_t wifi_mgr_start(void);
net_mode_t wifi_mgr_mode(void);
const char *wifi_mgr_mode_str(void);        /* "conn" | "sta" | "ap" */
bool wifi_mgr_connected(void);
void wifi_mgr_info(char *ssid, size_t ssid_len, char *ip, size_t ip_len, int *rssi);
const char *wifi_mgr_ap_ssid(void);         /* MeowBox-XXXX: also the speaker's name (mDNS instance, /api/ping) */
const char *wifi_mgr_hostname(void);        /* meowbox-xxxx (mDNS: meowbox-xxxx.local) */

/* PC agent <-> speaker protocol (docs/firmware_v0.2.0.md, 2.6). Bump MB_PROTO when the WebSocket messages or the API
 * the agent uses change; raise MB_PROTO_MIN when older agents can no longer work. Agents before 0.2.0 send no proto (0). */
#define MB_PROTO          3 /* 2 (0.3.0): the hello carries the notify token; 3 (0.3.3): calls to the relay carry it too */
#define MB_PROTO_MIN      3
#define MB_DISCOVERY_PORT 8766              /* UDP: "MEOWBOX?" -> {"name","ip","ver","proto"}; the same JSON is broadcast to 8767 every 2 s */
const char *wifi_mgr_ap_pass(void);         /* WPA2 password of that hotspot */
cJSON *wifi_mgr_get_config(void);           /* API.md GET /api/config/wifi */
esp_err_t wifi_mgr_set_config(const cJSON *body);
cJSON *wifi_mgr_scan(void);                 /* NULL if busy */
esp_err_t wifi_mgr_connect(const char *ssid, const char *pass /* NULL = saved */);
void wifi_mgr_start_portal(void);           /* open the setup hotspot by hand */
bool wifi_mgr_stop_portal(void);            /* close it; refused (false) while offline */
bool wifi_mgr_portal_on(void);
int wifi_mgr_ap_clients(void); /* phones/PCs joined to the setup hotspot (0 when it is off) */
/* Seconds until a hand-opened hotspot closes on its own: -1 = not applicable (closed, or offline),
 * -2 = paused because a client is connected */
int wifi_mgr_portal_left_s(void);

/* Keep Wi-Fi out of power save while something streams (docs/firmware_v0.2.0.md, 4.1). Power save makes throughput
 * and latency jumpy on many routers. Each holder sets its own bit; power save returns 10 s after the last one lets go. */
typedef enum { WIFI_HOLD_RADIO = 1 << 0, WIFI_HOLD_OTA = 1 << 1 } wifi_hold_t;
void wifi_mgr_hold_awake(wifi_hold_t who, bool on);


/* ---------- time ---------- */
bool net_time_valid(void);

/* ---------- HTTP server ---------- */
typedef enum {
    WEB_AUTH_NONE,    /* public */
    WEB_AUTH_SESSION, /* web UI session cookie */
    WEB_AUTH_TOKEN,   /* notify token as "Authorization: Bearer", session also accepted */
} web_auth_t;

esp_err_t web_start(void);                  /* starts httpd + core endpoints */
esp_err_t web_register(const char *uri, httpd_method_t method, esp_err_t (*handler)(httpd_req_t *), web_auth_t auth);
/* pre_handshake (may be NULL) runs before the upgrade is answered; returning an error refuses it */
esp_err_t web_register_ws(const char *uri, esp_err_t (*handler)(httpd_req_t *), esp_err_t (*pre_handshake)(httpd_req_t *));
bool web_token_matches(const char *token); /* the notify token, compared in constant time */
void web_ready(void);                       /* call after all web_register(): adds the static/captive catch-all */
httpd_handle_t web_server(void);

/* Helpers for handlers */
esp_err_t web_send_json(httpd_req_t *req, cJSON *json); /* takes ownership */
esp_err_t web_send_ok(httpd_req_t *req);
esp_err_t web_send_err(httpd_req_t *req, int status, const char *code);
cJSON *web_read_json(httpd_req_t *req);     /* NULL + error already sent on failure */
/* Receiving a request body: web_body_deadline() when the handler starts, then web_recv() instead of httpd_req_recv().
 * It retries receive timeouts until the deadline (5 s + 1 s per 16 KB), so a stalled or trickling client cannot hold
 * the web server; returns the bytes read, or <= 0 on error (HTTPD_SOCK_ERR_TIMEOUT once the deadline passed). */
int64_t web_body_deadline(httpd_req_t *req);

/* POST /api/ota asks gate() first: NULL to go on, else an error code sent as 409 ("busy", "low_battery"). busy(true)
 * while the upload writes flash, busy(false) after (the update app registers both). */
/* The first password (random, see web.c) while the owner has not set their own: true and out = it. */
/* A network picked on the web page could not be joined (reason: wifi_err_reason_t, 0 = no answer): called from the
 * Wi-Fi task, so the speaker can say why. */
typedef void (*wifi_mgr_fail_fn)(const char *ssid, int reason);
void wifi_mgr_set_fail_hook(wifi_mgr_fail_fn fn);
bool web_first_password(char *out, size_t len);
/* Forgotten password, done on the speaker itself: a new first password, every session logged out and every login
 * lockout cleared. Writes flash: call it from a task with its stack in internal RAM. */
void web_reset_password(void);
typedef const char *(*web_ota_gate_fn)(void);
/* The firmware file written to p (len bytes, trailer included) carries a valid signature (ota_sig.c). */
bool web_ota_signed(const esp_partition_t *p, uint32_t len);
void web_set_ota_gate(web_ota_gate_fn gate, void (*busy)(bool on));
int web_recv(httpd_req_t *req, char *buf, size_t len, int64_t deadline);
bool web_query(httpd_req_t *req, const char *key, char *out, size_t len); /* URL-decoded */

/* Hooks so feature modules can add live data to core endpoints */
typedef void (*web_json_hook_t)(cJSON *obj);
void web_set_status_hook(web_json_hook_t hook);                     /* adds play/bat/... to /api/status */
void web_set_config_hook(const char *group, web_json_hook_t hook);  /* adds read-only fields to GET config */
/* Validates/normalises a PUT body before it is stored; return false to reject with 400 bad_value. */
typedef bool (*web_put_hook_t)(cJSON *body);
void web_set_put_hook(const char *group, web_put_hook_t hook);
/* For put hooks: the key is absent (when !need), or a number in [lo, hi] / a bool / a string of at most max bytes. */
bool web_num_ok(const cJSON *o, const char *key, double lo, double hi, bool need);
bool web_bool_ok(const cJSON *o, const char *key);
bool web_str_ok(const cJSON *o, const char *key, size_t max);

#ifdef __cplusplus
}
#endif
