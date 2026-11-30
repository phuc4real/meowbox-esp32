/* Battery runtime measurement.
 *  - samples every 30 s; while on battery a line per minute is appended to /data/batt/log.csv
 *    (ts,raw,mv,pct,bri,vol,play) — survives power loss, rotated at ~2000 lines
 *  - a "session" = from unplugging to plugging in / running empty / switching off; finished sessions are kept
 *    in /data/batt/sessions.json (last 10) with duration, % used and conditions. Each session starts a new log and
 *    the last kept one moves to log.old.csv; one under 2 min or that was really still charging is dropped with its log
 *  - remaining time is estimated from the discharge rate of the last 60 min (linear fit)
 *  - GET /api/battery: now + estimate + sessions + samples of the current/last session
 *  - USB power is also inferred from the voltage trend: the charge pin stays low through whole charges
 *  - under CUTOFF_MV on battery it warns, then turns the speaker off (deep sleep, timer wake-up) so the cell is not
 *    drained to the protection IC's ~2.8 V; it boots again once charging lifts the voltage past RESUME_MV
 *  - a gentle notification at LOW_PCT once per discharge, so the cut-off doesn't come as a surprise
 */
#include "apps.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "board.h"
#include "ui.h"
#include "net.h"
#include "settings.h"
#include "player.h"
#include "audio_hw.h"

static const char *TAG = "battery";

#define DIR "/data/batt"
#define LOG_FILE DIR "/log.csv"
#define LOG_OLD DIR "/log.old.csv"
#define SESS_FILE DIR "/sessions.json"
#define CUR_FILE DIR "/current.json"
#define MAX_LINES 2000
#define WIN 120 /* 60 min of 30 s samples */

/* Low-battery cut-off. Under load 3.3 V reads as ~0 %; left running, the speaker went on to 2.8-2.95 V. */
#define CUTOFF_MV      3300
#define CUTOFF_SAMPLES 4    /* 2 min under CUTOFF_MV: warn at the 2nd sample, sleep at the 4th */
#define RESUME_MV      3500 /* above the cell's rest recovery after the cut-off: only charging gets there */
#define WAKE_S         300  /* recheck the voltage every 5 min while off */
#define LOW_PCT        15   /* early warning */
#define FLAT_SHOW_MS   5000 /* "battery flat" screen after switching on with a flat battery */

/* USB power from the voltage trend: a least-squares slope of the smoothed voltage over the samples since the last
 * change. Raw readings are too noisy (-100..+39 mV between minutes, slopes up to +10 mV/min while discharging); on
 * the smoothed one, the 2026-11-29 log gives <= +1.1 mV/min over 6 min while discharging, >= +5 mV/min while
 * charging and ~+2.5 mV/min near full. Unplugging steps the voltage down: a steep negative slope. */
#define VT_N      20    /* 10 min */
#define VT_MIN    12    /* 6 min of samples before a decision */
#define VT_RISE   2.0f  /* mV/min: charging */
#define VT_FALL   -4.0f /* mV/min: unplugged */
#define VT_USB_MV 4205  /* above a loaded full cell (4170-4190 mV): on USB */
#define VT_SAG_MV 200   /* this far under the peak while "charging": unplugged after the charge had finished */
/* A load change (brightness, screen sleep, radio) steps the voltage too, and the smoothing turns the step into a
 * ramp. A rise is only taken as charging from samples 5 min or more after the last load change; a fall always
 * counts, because unplugging usually comes with a touch (a load change) and a late "unplugged" keeps the screen on. */
#define VT_SETTLE 10

typedef struct {
    time_t ts;
    float pct;
    int mv;
} samp_t;

static SemaphoreHandle_t s_lock;
EXT_RAM_BSS_ATTR static samp_t s_win[WIN]; /* PSRAM: internal RAM is scarce */
static int s_wn, s_wi;
static float s_pct_f = -1; /* smoothed percent */
static int s_mv = -1, s_raw = -1;
static bool s_chg;
static int s_eta_min = -1;
static float s_rate = 0; /* %/h */

/* current session */
static bool s_open;
static time_t s_start, s_last;
static float s_start_pct, s_last_pct;
static int s_start_mv, s_last_mv;
static double s_bri_sum, s_play_min, s_n_min;
static int s_lines;

/* voltage trend (battery task only) */
static int s_vt[VT_N], s_vtn;
static bool s_vchg;
static int s_vpeak;
static int s_low_n;
static bool s_warned; /* LOW_PCT notification sent in this discharge */
static int s_warn_n;
static int s_load = -1, s_quiet; /* samples since the last load change settled (<= 0: settling) */

static float raw_to_pct(int raw)
{
    static const int lvl[] = {1970, 2062, 2154, 2246, 2338, 2430};
    if (raw <= lvl[0]) return 0;
    if (raw >= lvl[5]) return 100;
    for (int i = 0; i < 5; i++)
        if (raw < lvl[i + 1]) return i * 20 + (raw - lvl[i]) * 20.0f / (lvl[i + 1] - lvl[i]);
    return 100;
}

/* ---------------- files ---------------- */
static void save_current(void)
{
    char t[256];
    int n = snprintf(t, sizeof(t),
                     "{\"open\":%s,\"start\":%lld,\"last\":%lld,\"sp\":%.1f,\"lp\":%.1f,\"smv\":%d,\"lmv\":%d,\"bri\":%.0f,\"play\":%.0f,\"n\":%.0f}",
                     s_open ? "true" : "false", (long long)s_start, (long long)s_last, s_start_pct, s_last_pct, s_start_mv,
                     s_last_mv, s_bri_sum, s_play_min, s_n_min);
    settings_write_file(CUR_FILE, t, n);
}

static void close_session(const char *reason)
{
    if (!s_open) return;
    s_open = false;
    int minutes = (int)(difftime(s_last, s_start) / 60);
    /* A load change while charging (a touch lighting the screen) steps the voltage down like unplugging does, and the
     * trend reports "unplugged" at once so the screen can sleep. If the voltage then never fell, it was still
     * charging: drop the session, and its log, so it does not push the last real discharge out of log.old.csv. */
    bool charging = strcmp(reason, "plugged") == 0 && s_last_mv >= s_start_mv;
    ESP_LOGI(TAG, "session closed (%s%s): %d min, %.0f%% -> %.0f%%, %d -> %d mV", reason,
             charging ? ", was charging: dropped" : "", minutes, s_start_pct, s_last_pct, s_start_mv, s_last_mv);
    if (minutes < 2 || charging) {
        unlink(LOG_FILE);
        s_lines = 0;
    } else {
        char *txt = settings_read_file(SESS_FILE, NULL);
        cJSON *arr = txt ? cJSON_Parse(txt) : NULL;
        free(txt);
        if (!cJSON_IsArray(arr)) {
            cJSON_Delete(arr);
            arr = cJSON_CreateArray();
        }
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "start", (double)s_start);
        cJSON_AddNumberToObject(o, "min", minutes);
        cJSON_AddNumberToObject(o, "from", (int)(s_start_pct + 0.5f));
        cJSON_AddNumberToObject(o, "to", (int)(s_last_pct + 0.5f));
        cJSON_AddNumberToObject(o, "mv_from", s_start_mv);
        cJSON_AddNumberToObject(o, "mv_to", s_last_mv);
        cJSON_AddNumberToObject(o, "bri", s_n_min > 0 ? (int)(s_bri_sum / s_n_min) : 0);
        cJSON_AddNumberToObject(o, "play_min", (int)s_play_min);
        cJSON_AddStringToObject(o, "end", reason);
        float used = s_start_pct - s_last_pct;
        /* projected full-charge runtime (100% -> 0%) from this session */
        if (used >= 5) cJSON_AddNumberToObject(o, "full_h", round(minutes / 60.0 * 100.0 / used * 10) / 10);
        cJSON_InsertItemInArray(arr, 0, o);
        while (cJSON_GetArraySize(arr) > 10) cJSON_DeleteItemFromArray(arr, 10);
        char *out = cJSON_PrintUnformatted(arr);
        settings_write_file(SESS_FILE, out, strlen(out));
        cJSON_free(out);
        cJSON_Delete(arr);
    }
    save_current();
}

static void open_session(time_t now)
{
    s_open = true;
    s_start = s_last = now;
    s_start_pct = s_last_pct = s_pct_f;
    s_start_mv = s_last_mv = s_mv;
    s_bri_sum = s_play_min = s_n_min = 0;
    /* new log for the new session; the last kept session's moves to log.old.csv (a dropped one left no log) */
    struct stat st;
    if (stat(LOG_FILE, &st) == 0) {
        unlink(LOG_OLD);
        rename(LOG_FILE, LOG_OLD);
    }
    s_lines = 0;
    save_current();
    ESP_LOGI(TAG, "on battery: session started at %.0f%%", s_pct_f);
}

static void append_log(time_t now, int raw)
{
    FILE *f = fopen(LOG_FILE, "a");
    if (!f) return;
    fprintf(f, "%lld,%d,%d,%.1f,%d,%d,%d\n", (long long)now, raw, s_mv, s_pct_f, board_get_brightness(),
            audio_hw_get_volume(), player_state() == PLAYER_PLAY);
    fclose(f);
    if (++s_lines >= MAX_LINES) { /* rotate */
        unlink(LOG_OLD);
        rename(LOG_FILE, LOG_OLD);
        s_lines = 0;
    }
}

/* Decide what happened to an open session while we were off. */
static void resume_from_disk(void)
{
    mkdir(DIR, 0775);
    char *txt = settings_read_file(CUR_FILE, NULL);
    cJSON *j = txt ? cJSON_Parse(txt) : NULL;
    free(txt);
    if (!j) return;
    s_open = cJSON_IsTrue(cJSON_GetObjectItem(j, "open"));
    s_start = (time_t)cJSON_GetNumberValue(cJSON_GetObjectItem(j, "start"));
    s_last = (time_t)cJSON_GetNumberValue(cJSON_GetObjectItem(j, "last"));
    s_start_pct = (float)cJSON_GetNumberValue(cJSON_GetObjectItem(j, "sp"));
    s_last_pct = (float)cJSON_GetNumberValue(cJSON_GetObjectItem(j, "lp"));
    s_start_mv = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(j, "smv"));
    s_last_mv = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(j, "lmv"));
    s_bri_sum = cJSON_GetNumberValue(cJSON_GetObjectItem(j, "bri"));
    s_play_min = cJSON_GetNumberValue(cJSON_GetObjectItem(j, "play"));
    s_n_min = cJSON_GetNumberValue(cJSON_GetObjectItem(j, "n"));
    cJSON_Delete(j);
    /* count existing log lines */
    FILE *f = fopen(LOG_FILE, "r");
    if (f) {
        int c;
        while ((c = fgetc(f)) != EOF)
            if (c == '\n') s_lines++;
        fclose(f);
    }
}

/* ---------------- sampling ---------------- */
static void estimate(void)
{
    /* least squares pct(t) over the window -> %/h */
    if (s_wn < 20) { s_eta_min = -1; return; }
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    time_t t0 = s_win[(s_wi - s_wn + WIN) % WIN].ts;
    for (int k = 0; k < s_wn; k++) {
        samp_t *p = &s_win[(s_wi - s_wn + k + WIN) % WIN];
        double x = difftime(p->ts, t0) / 3600.0, y = p->pct;
        sx += x; sy += y; sxx += x * x; sxy += x * y;
    }
    double den = s_wn * sxx - sx * sx;
    if (fabs(den) < 1e-9) return;
    double slope = (s_wn * sxy - sx * sy) / den; /* %/h, negative when discharging */
    s_rate = (float)-slope;
    s_eta_min = s_rate > 0.3 ? (int)(s_pct_f / s_rate * 60) : -1;
}

/* slope of the last n trend samples in mV/min (30 s apart); 0 with fewer than VT_MIN */
static float vt_slope(int n)
{
    if (n > s_vtn) n = s_vtn;
    if (n < VT_MIN) return 0;
    const int *v = s_vt + s_vtn - n;
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (int k = 0; k < n; k++) {
        double x = k * 0.5, y = v[k];
        sx += x; sy += y; sxx += x * x; sxy += x * y;
    }
    double den = n * sxx - sx * sx;
    return den > 1e-9 ? (float)((n * sxy - sx * sy) / den) : 0;
}

static void vt_set(bool chg, int mv, float slope)
{
    s_vchg = chg;
    s_vpeak = mv;
    s_vtn = 0; /* the next decision only looks at what came after this one */
    board_set_charging_by_voltage(chg);
    ESP_LOGI(TAG, "%s by voltage (%d mV, %+.1f mV/min)", chg ? "on USB" : "off USB", mv, slope);
}

static void voltage_trend(int mv)
{
    int load = board_get_brightness() * 2 + (player_state() == PLAYER_PLAY || player_state() == PLAYER_BUF);
    if (load != s_load) {
        s_load = load;
        s_quiet = -VT_SETTLE;
    }
    if (s_quiet < VT_N) s_quiet++;
    if (s_vtn == VT_N) memmove(s_vt, s_vt + 1, sizeof(int) * --s_vtn);
    s_vt[s_vtn++] = mv;
    if (s_vchg && mv > s_vpeak) s_vpeak = mv;
    if (!s_vchg) {
        float slope = vt_slope(s_quiet);
        if (mv >= VT_USB_MV || slope >= VT_RISE) vt_set(true, mv, slope);
    } else {
        float slope = vt_slope(VT_N);
        if (slope <= VT_FALL || s_vpeak - mv >= VT_SAG_MV) vt_set(false, mv, slope);
    }
}

/* Under CUTOFF_MV on battery: warn, then sleep. The trend's "on USB" doesn't veto it (a charge lifts the voltage
 * past CUTOFF_MV within a minute, so a mistaken one can't keep the speaker draining the cell); the charge pin and a
 * PC on USB do. A firmware update is let finish: it needs >= 30 % to start. */
static void low_battery(int mv, bool sure_usb)
{
    if (sure_usb || mv >= CUTOFF_MV) {
        s_low_n = 0;
        return;
    }
    if (s_low_n < CUTOFF_SAMPLES - 1 || !update_busy()) s_low_n++;
    ESP_LOGW(TAG, "battery low: %d mV (%d/%d)", mv, s_low_n, CUTOFF_SAMPLES);
    if (s_low_n == 2)
        notify_post(ui_tr("Pin yếu", "Battery low"),
                    ui_tr("Loa sẽ tắt sau 1 phút để bảo vệ pin. Nhạc, báo thức và Wi-Fi sẽ dừng. Cắm sạc để dùng tiếp.",
                          "The speaker turns off in a minute to protect the battery: music, alarms and Wi-Fi stop. "
                          "Plug it in to keep using it."),
                    "alert", "high", 60, "system");
    if (s_low_n < CUTOFF_SAMPLES) return;
    if (net_time_valid() && s_open) {
        s_last = time(NULL);
        s_last_pct = s_pct_f;
        s_last_mv = mv;
    }
    close_session("empty");
    xSemaphoreGive(s_lock);
    esp_wifi_stop();
    board_power_down(WAKE_S);
}

/* once per discharge, after two samples at or under LOW_PCT (the first smoothed percent can be off) */
static void early_warning(bool chg)
{
    int pct = battery_pct();
    if (chg || pct > LOW_PCT + 5) {
        s_warned = false;
        s_warn_n = 0;
        return;
    }
    /* the voltage trend needs VT_MIN samples (~6 min) to see a charge, and the charge pin stays low while charging:
     * after a low-battery wake on USB the reminder came while it was charging */
    if (s_vtn < VT_MIN) return;
    if (s_warned || pct > LOW_PCT || ++s_warn_n < 2) return;
    s_warned = true;
    char title[48];
    snprintf(title, sizeof(title), ui_tr("Pin còn %d%%", "Battery at %d%%"), pct);
    notify_post(title, ui_tr("Cắm sạc sớm để loa không tự tắt.", "Plug it in soon, or the speaker will turn itself off."),
                "chime", "high", 60, "system");
}

bool battery_boot_check(void) { return board_boot_battery_check(CUTOFF_MV, RESUME_MV, WAKE_S); }

/* Switched on with a flat battery: say so for a few seconds instead of staying dark, then sleep. Needs board_init()
 * and settings_init(), nothing else: no theme, no tiles. */
void battery_flat_screen(void)
{
    char lang[8];
    settings_get_str("display", "lang", lang, sizeof(lang), "vi");
    bool en = strcmp(lang, "en") == 0;
    if (board_lvgl_lock(1000)) {
        lv_obj_t *scr = lv_obj_create(NULL);
        lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
        lv_obj_t *body = lv_obj_create(scr); /* battery outline */
        lv_obj_remove_style_all(body);
        lv_obj_set_size(body, 96, 48);
        lv_obj_align(body, LV_ALIGN_CENTER, -4, -40);
        lv_obj_set_style_border_width(body, 4, 0);
        lv_obj_set_style_border_color(body, lv_color_white(), 0);
        lv_obj_set_style_radius(body, 8, 0);
        lv_obj_t *nub = lv_obj_create(scr);
        lv_obj_remove_style_all(nub);
        lv_obj_set_size(nub, 8, 20);
        lv_obj_align_to(nub, body, LV_ALIGN_OUT_RIGHT_MID, 0, 0);
        lv_obj_set_style_bg_color(nub, lv_color_white(), 0);
        lv_obj_set_style_bg_opa(nub, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(nub, 3, 0);
        lv_obj_t *fill = lv_obj_create(body); /* a sliver of red: empty */
        lv_obj_remove_style_all(fill);
        lv_obj_set_size(fill, 12, 28);
        lv_obj_align(fill, LV_ALIGN_LEFT_MID, 6, 0);
        lv_obj_set_style_bg_color(fill, lv_color_hex(0xE5484D), 0);
        lv_obj_set_style_bg_opa(fill, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(fill, 3, 0);
        lv_obj_t *t = lv_label_create(scr);
        lv_obj_set_style_text_font(t, &mb_font_20_bold, 0);
        lv_obj_set_style_text_color(t, lv_color_white(), 0);
        lv_label_set_text(t, en ? "Battery flat" : "Pin cạn");
        lv_obj_align(t, LV_ALIGN_CENTER, 0, 18);
        lv_obj_t *s = lv_label_create(scr);
        lv_obj_set_style_text_font(s, &mb_font_14, 0);
        lv_obj_set_style_text_color(s, lv_color_hex(0xB0B0B0), 0);
        lv_obj_set_style_text_align(s, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_text(s, en ? "Plug it in: it turns on by itself\nonce it has charged a little."
                                : "Hãy cắm sạc: loa sẽ tự bật lại\nkhi pin đã sạc được một ít.");
        lv_obj_align(s, LV_ALIGN_CENTER, 0, 54);
        lv_screen_load(scr);
        board_lvgl_unlock();
    }
    vTaskDelay(pdMS_TO_TICKS(150)); /* let it draw before the backlight comes on */
    board_set_brightness(60);
    vTaskDelay(pdMS_TO_TICKS(FLAT_SHOW_MS));
    board_power_down(WAKE_S);
}

/* For safety decisions (firmware update): not the trend alone, which a load change can fool for a few minutes */
bool battery_on_usb_sure(void) { return board_charge_pin() || board_usb_host() || (s_vchg && s_mv >= VT_USB_MV); }

static void battery_task(void *arg)
{
    int minute_tick = 0;
    bool resumed = false;
    while (1) {
        int raw = board_battery_raw();
        int mv = board_battery_mv();
        bool pin = board_charge_pin();
        time_t now = time(NULL);
        bool tv = net_time_valid();
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (raw > 0) {
            float p = raw_to_pct(raw);
            s_pct_f = s_pct_f < 0 ? p : s_pct_f * 0.8f + p * 0.2f; /* smooth ADC noise */
            s_raw = raw;
        }
        bool host = board_usb_host();
        if (mv > 0) {
            s_mv = s_mv < 0 ? mv : (s_mv * 4 + mv) / 5;
            voltage_trend(s_mv);
            low_battery(s_mv, pin || host); /* doesn't return when it turns the speaker off */
        }
        bool chg = pin || host || s_vchg;
        s_chg = chg;
        early_warning(chg);

        if (tv && !resumed) {
            resumed = true;
            if (s_open) {
                double gap = difftime(now, s_last);
                if (chg) close_session(s_last_pct <= 5 ? "empty" : "off");
                else if (gap > 600) close_session(s_last_pct <= 5 ? "empty" : "off");
                else ESP_LOGI(TAG, "continuing session after %.0f s off", gap);
            }
        }
        if (tv && resumed) {
            if (chg) {
                if (s_open) close_session("plugged");
                s_wn = 0;
                s_eta_min = -1;
            } else {
                if (!s_open) open_session(now);
                s_win[s_wi] = (samp_t){now, s_pct_f, s_mv};
                s_wi = (s_wi + 1) % WIN;
                if (s_wn < WIN) s_wn++;
                estimate();
                if (++minute_tick % 2 == 0) {
                    s_last = now;
                    s_last_pct = s_pct_f;
                    s_last_mv = s_mv;
                    s_bri_sum += board_get_brightness();
                    s_n_min += 1;
                    if (player_state() == PLAYER_PLAY) s_play_min += 1;
                    append_log(now, raw);
                    if (minute_tick % 10 == 0) save_current(); /* every 5 min */
                }
            }
        }
        xSemaphoreGive(s_lock);
        vTaskDelay(pdMS_TO_TICKS(30000));
    }
}

/* ---------------- public ---------------- */
int battery_eta_min(void) { return s_eta_min; }
int battery_mv(void) { return s_mv; }
int battery_pct(void) { return s_pct_f < 0 ? board_battery_percent() : (int)(s_pct_f + 0.5f); }

static void status_hook_bat(cJSON *r)
{
    cJSON_ReplaceItemInObject(r, "bat", cJSON_CreateNumber(battery_pct()));
    cJSON_AddNumberToObject(r, "bat_mv", s_mv);
    cJSON_AddNumberToObject(r, "bat_eta", s_eta_min);
}

static esp_err_t h_battery(httpd_req_t *req)
{
    cJSON *r = cJSON_CreateObject();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cJSON_AddNumberToObject(r, "pct", battery_pct());
    cJSON_AddNumberToObject(r, "raw", s_raw);
    cJSON_AddNumberToObject(r, "mv", s_mv);
    cJSON_AddBoolToObject(r, "chg", s_chg);
    cJSON_AddNumberToObject(r, "rate", round(s_rate * 10) / 10); /* %/h */
    cJSON_AddNumberToObject(r, "eta", s_eta_min);                 /* minutes, -1 unknown */
    cJSON *cur = cJSON_AddObjectToObject(r, "cur");
    cJSON_AddBoolToObject(cur, "open", s_open);
    cJSON_AddNumberToObject(cur, "start", (double)s_start);
    cJSON_AddNumberToObject(cur, "min", s_open ? (int)(difftime(time(NULL), s_start) / 60) : 0);
    cJSON_AddNumberToObject(cur, "from", (int)(s_start_pct + 0.5f));
    xSemaphoreGive(s_lock);

    char *txt = settings_read_file(SESS_FILE, NULL);
    cJSON *sess = txt ? cJSON_Parse(txt) : NULL;
    free(txt);
    cJSON_AddItemToObject(r, "sessions", cJSON_IsArray(sess) ? sess : cJSON_CreateArray());
    if (!cJSON_IsArray(sess)) cJSON_Delete(sess);

    /* samples of the current (or last) session for a chart: [ts, pct] every ~N lines, max 240 points */
    cJSON *pts = cJSON_AddArrayToObject(r, "pts");
    FILE *f = fopen(LOG_FILE, "r");
    if (!f) f = fopen(LOG_OLD, "r");
    if (f) {
        int lines = 0, c;
        while ((c = fgetc(f)) != EOF)
            if (c == '\n') lines++;
        rewind(f);
        int every = lines / 240 + 1, i = 0;
        char line[96];
        while (fgets(line, sizeof(line), f)) {
            if (i++ % every) continue;
            long long ts;
            int rw, mv;
            float pct;
            if (sscanf(line, "%lld,%d,%d,%f", &ts, &rw, &mv, &pct) == 4) {
                cJSON *p = cJSON_CreateArray();
                cJSON_AddItemToArray(p, cJSON_CreateNumber((double)ts));
                cJSON_AddItemToArray(p, cJSON_CreateNumber((int)(pct * 10) / 10.0));
                cJSON_AddItemToArray(p, cJSON_CreateNumber(mv));
                cJSON_AddItemToArray(pts, p);
            }
        }
        fclose(f);
    }
    return web_send_json(req, r);
}

static esp_err_t h_log(httpd_req_t *req)
{
    char *buf = malloc(2048);
    if (!buf) return web_send_err(req, 503, "busy");
    httpd_resp_set_type(req, "text/csv");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"meowbox-battery.csv\"");
    httpd_resp_sendstr_chunk(req, "ts,raw,mv,pct,brightness,volume,radio\n");
    const char *files[] = {LOG_OLD, LOG_FILE};
    for (int k = 0; k < 2; k++) {
        FILE *f = fopen(files[k], "r");
        if (!f) continue;
        size_t n;
        while ((n = fread(buf, 1, 2048, f)) > 0) httpd_resp_send_chunk(req, buf, n);
        fclose(f);
    }
    free(buf);
    return httpd_resp_send_chunk(req, NULL, 0);
}

void battery_app_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    resume_from_disk();
    web_register("/api/battery", HTTP_GET, h_battery, WEB_AUTH_SESSION);
    web_register("/api/battery/log.csv", HTTP_GET, h_log, WEB_AUTH_SESSION);
    xTaskCreate(battery_task, "battery", 4096, NULL, 2, NULL);
    (void)status_hook_bat;
}

void battery_status_hook(cJSON *r) { status_hook_bat(r); }
