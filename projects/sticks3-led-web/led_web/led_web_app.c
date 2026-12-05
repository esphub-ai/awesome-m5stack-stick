// SPDX-License-Identifier: MIT
// StickS3 LED Web: the screen is a virtual lamp and its backlight the brightness.
// KEY1 cycles the effects and colors, KEY2 the brightness, and a web page, the led
// command and EspHub messages change the effect, color and brightness.
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "eh_agent.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "led_board.h"
#include "led_logic.h"
#include "led_ui.h"
#include "led_web.h"
#include "nvs.h"

#define LED_TASK_PERIOD_MS 10
#define SAVE_DELAY_MS 2000 // Wait for the last change before writing flash
#define MAX_BODY_BYTES 256
#define NVS_NAMESPACE "led_web"
#define NVS_KEY "settings"
#define NVS_VERSION 1

static const char *TAG = "led_web";

extern const char web_ui_html_start[] asm("_binary_web_ui_html_start");
extern const char web_ui_html_end[] asm("_binary_web_ui_html_end");

static SemaphoreHandle_t s_lock;
static led_settings_t s_settings; // Guarded by s_lock
static led_rgb_t s_live;          // Guarded by s_lock
static bool s_unsaved;            // Guarded by s_lock
static int64_t s_changed_ms;      // Guarded by s_lock

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

// ------------------------------------------------------------- settings ---

typedef struct {
    uint8_t version;
    uint8_t effect;
    uint8_t r, g, b;
    uint8_t brightness;
} saved_settings_t;

static void settings_load(void)
{
    s_settings = LED_SETTINGS_DEFAULT();
    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) return;
    saved_settings_t saved;
    size_t size = sizeof(saved);
    if (nvs_get_blob(nvs, NVS_KEY, &saved, &size) == ESP_OK && size == sizeof(saved) &&
        saved.version == NVS_VERSION && saved.effect < LED_EFFECT_COUNT && saved.brightness <= 100) {
        s_settings = (led_settings_t){
            .effect = (led_effect_t)saved.effect,
            .color = {saved.r, saved.g, saved.b},
            .brightness = saved.brightness,
        };
    }
    nvs_close(nvs);
}

static void settings_save(const led_settings_t *settings)
{
    saved_settings_t saved = {
        .version = NVS_VERSION,
        .effect = (uint8_t)settings->effect,
        .r = settings->color.r,
        .g = settings->color.g,
        .b = settings->color.b,
        .brightness = settings->brightness,
    };
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        err = nvs_set_blob(nvs, NVS_KEY, &saved, sizeof(saved));
        if (err == ESP_OK) err = nvs_commit(nvs);
        nvs_close(nvs);
    }
    if (err != ESP_OK) ESP_LOGW(TAG, "Saving the settings failed: %s", esp_err_to_name(err));
}

static led_settings_t settings_get(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    led_settings_t copy = s_settings;
    xSemaphoreGive(s_lock);
    return copy;
}

static void settings_changed(const led_settings_t *before, const led_settings_t *after, const char *source)
{
    if (memcmp(before, after, sizeof(*after)) == 0) return;
    char color[8];
    led_color_to_hex(after->color, color);
    ESP_LOGI(TAG, "%s: effect=%s color=%s brightness=%u%%", source, led_effect_id(after->effect), color,
             (unsigned)after->brightness);
    char event[128];
    snprintf(event, sizeof(event), "{\"effect\":\"%s\",\"color\":\"%s\",\"brightness\":%u,\"source\":\"%s\"}",
             led_effect_id(after->effect), color, (unsigned)after->brightness, source);
    eh_event("led_state", event);
}

// Applies a JSON update under the lock. source names the caller in the log and event.
static bool settings_apply_json(const char *json, const char *source, char *err, size_t err_len)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    led_settings_t before = s_settings;
    bool ok = led_settings_apply_json(&s_settings, json, err, err_len);
    led_settings_t after = s_settings;
    if (ok && memcmp(&before, &after, sizeof(after)) != 0) {
        s_unsaved = true;
        s_changed_ms = now_ms();
    }
    xSemaphoreGive(s_lock);
    if (ok) settings_changed(&before, &after, source);
    return ok;
}

static void get_ip(char *buf, size_t len)
{
    buf[0] = '\0';
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t info;
    if (sta && esp_netif_get_ip_info(sta, &info) == ESP_OK && info.ip.addr != 0) {
        snprintf(buf, len, IPSTR, IP2STR(&info.ip));
    }
}

static int status_json(char *buf, size_t len)
{
    char ip[16];
    get_ip(ip, sizeof(ip));
    led_settings_t settings = settings_get();
    led_status_info_t info = {.board = BOARD_NAME, .ip = ip, .hub_connected = eh_connected()};
    return led_status_json(&settings, &info, buf, len);
}

// ----------------------------------------------------- EspHub messages ---

// devices_send payloads: "status", "next", or an object for led_settings_apply_json().
// Every message with an ID gets the status, or {"ok":false,"error":...}, as the reply.
static void handle_hub_messages(void)
{
    char *raw;
    while ((raw = eh_message_receive()) != NULL) {
        cJSON *envelope = cJSON_Parse(raw);
        free(raw);
        if (!envelope) continue;
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(envelope, "id"));
        const cJSON *payload = cJSON_GetObjectItemCaseSensitive(envelope, "payload");
        char err[64] = "";
        bool ok = true;
        if (cJSON_IsString(payload) && strcmp(payload->valuestring, "next") == 0) {
            ok = settings_apply_json("{\"next\":\"effect\"}", "esphub", err, sizeof(err));
        } else if (cJSON_IsObject(payload)) {
            char *text = cJSON_PrintUnformatted(payload);
            ok = text && settings_apply_json(text, "esphub", err, sizeof(err));
            cJSON_free(text);
        }
        if (id) {
            char *reply = malloc(LED_STATUS_JSON_MAX);
            if (reply) {
                if (ok) {
                    status_json(reply, LED_STATUS_JSON_MAX);
                } else {
                    snprintf(reply, LED_STATUS_JSON_MAX, "{\"ok\":false,\"error\":\"%s\"}", err);
                }
                eh_message_send(reply, id);
                free(reply);
            }
        }
        cJSON_Delete(envelope);
    }
}

// ------------------------------------------------------ LED and button ---

static void led_task(void *arg)
{
    (void)arg;
    led_button_t key1, key2;
    led_button_init(&key1, led_board_key1_pressed(), (uint64_t)now_ms());
    led_button_init(&key2, led_board_key2_pressed(), (uint64_t)now_ms());
    uint16_t duty = UINT16_MAX;
    unsigned tick = 0;
    while (1) {
        int64_t now = now_ms();
        const char *action =
            led_button_action(false, led_button_update(&key1, led_board_key1_pressed(), (uint64_t)now));
        if (action) settings_apply_json(action, "button", NULL, 0);
        action = led_button_action(true, led_button_update(&key2, led_board_key2_pressed(), (uint64_t)now));
        if (action) settings_apply_json(action, "button", NULL, 0);

        xSemaphoreTake(s_lock, portMAX_DELAY);
        led_settings_t settings = s_settings;
        bool save = s_unsaved && now - s_changed_ms >= SAVE_DELAY_MS;
        if (save) s_unsaved = false;
        xSemaphoreGive(s_lock);

        led_rgb_t color = led_effect_color(&settings, (uint64_t)now);
        uint16_t next_duty = led_backlight_duty(&settings);
        if (next_duty != duty) {
            led_board_set_backlight(next_duty);
            duty = next_duty;
        }

        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_live = color;
        xSemaphoreGive(s_lock);

        if (save) settings_save(&settings);
        if (++tick % 5 == 0) handle_hub_messages();
        vTaskDelay(pdMS_TO_TICKS(LED_TASK_PERIOD_MS));
    }
}

static void read_ui_status(led_ui_status_t *status)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    status->settings = s_settings;
    status->live = s_live;
    xSemaphoreGive(s_lock);
    get_ip(status->ip, sizeof(status->ip));
}

// ------------------------------------------------------------ web server ---

static esp_err_t send_json(httpd_req_t *req, const char *status, const char *body)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, body);
}

static esp_err_t send_status(httpd_req_t *req)
{
    char *body = malloc(LED_STATUS_JSON_MAX);
    if (!body) return httpd_resp_send_500(req);
    int n = status_json(body, LED_STATUS_JSON_MAX);
    esp_err_t err = (n > 0 && n < LED_STATUS_JSON_MAX) ? send_json(req, "200 OK", body) : httpd_resp_send_500(req);
    free(body);
    return err;
}

static esp_err_t handle_index(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, web_ui_html_start, web_ui_html_end - web_ui_html_start - 1);
}

static esp_err_t handle_get_state(httpd_req_t *req)
{
    return send_status(req);
}

static esp_err_t handle_post_state(httpd_req_t *req)
{
    if (req->content_len == 0 || req->content_len > MAX_BODY_BYTES) {
        return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"body must be 1..256 bytes\"}");
    }
    char body[MAX_BODY_BYTES + 1];
    size_t received = 0;
    while (received < req->content_len) {
        int r = httpd_req_recv(req, body + received, req->content_len - received);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (r <= 0) return ESP_FAIL;
        received += (size_t)r;
    }
    body[received] = '\0';
    char err[64];
    if (!settings_apply_json(body, "web", err, sizeof(err))) {
        char reply[96];
        snprintf(reply, sizeof(reply), "{\"ok\":false,\"error\":\"%s\"}", err);
        return send_json(req, "400 Bad Request", reply);
    }
    return send_status(req);
}

static esp_err_t start_web_server(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 80;
    config.max_open_sockets = 5;
    config.lru_purge_enable = true;
    config.stack_size = 5120;
    httpd_handle_t server;
    esp_err_t err = httpd_start(&server, &config);
    if (err != ESP_OK) return err;
    static const httpd_uri_t routes[] = {
        {.uri = "/", .method = HTTP_GET, .handler = handle_index},
        {.uri = "/api/state", .method = HTTP_GET, .handler = handle_get_state},
        {.uri = "/api/state", .method = HTTP_POST, .handler = handle_post_state},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]) && err == ESP_OK; ++i) {
        err = httpd_register_uri_handler(server, &routes[i]);
    }
    return err;
}

static void on_got_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    (void)id;
    const ip_event_got_ip_t *event = data;
    char ip[16], payload[64];
    snprintf(ip, sizeof(ip), IPSTR, IP2STR(&event->ip_info.ip));
    ESP_LOGI(TAG, "Web page: http://%s/", ip);
    snprintf(payload, sizeof(payload), "{\"url\":\"http://%s/\"}", ip);
    eh_event("web_ready", payload);
}

// ----------------------------------------------------------- led command ---

#define LED_USAGE "usage: led [status|next|effect <name>|color <#rrggbb|next>|brightness <0..100|next>]\n"

static int cmd_led(int argc, char **argv, eh_out_t *out)
{
    char json[64] = "";
    if (argc >= 2 && strcmp(argv[1], "next") == 0) {
        snprintf(json, sizeof(json), "{\"next\":\"effect\"}");
    } else if (argc == 3 && strcmp(argv[1], "effect") == 0) {
        snprintf(json, sizeof(json), "{\"effect\":\"%.16s\"}", argv[2]);
    } else if (argc == 3 && strcmp(argv[1], "color") == 0) {
        if (strcmp(argv[2], "next") == 0) {
            snprintf(json, sizeof(json), "{\"next\":\"color\"}");
        } else {
            snprintf(json, sizeof(json), "{\"color\":\"%.8s\"}", argv[2]);
        }
    } else if (argc == 3 && strcmp(argv[1], "brightness") == 0 && strcmp(argv[2], "next") == 0) {
        snprintf(json, sizeof(json), "{\"next\":\"brightness\"}");
    } else if (argc == 3 && strcmp(argv[1], "brightness") == 0) {
        char *end;
        long value = strtol(argv[2], &end, 10);
        if (*end || value < 0 || value > 100) {
            eh_outf(out, LED_USAGE);
            return 1;
        }
        snprintf(json, sizeof(json), "{\"brightness\":%ld}", value);
    } else if (argc > 2 || (argc == 2 && strcmp(argv[1], "status") != 0)) {
        eh_outf(out, LED_USAGE);
        return 1;
    }
    char err[64];
    if (json[0] && !settings_apply_json(json, "command", err, sizeof(err))) {
        eh_outf(out, "%s\n", err);
        return 1;
    }
    led_settings_t settings = settings_get();
    char color[8], ip[16];
    led_color_to_hex(settings.color, color);
    get_ip(ip, sizeof(ip));
    eh_outf(out, "effect=%s color=%s brightness=%u%%\n", led_effect_id(settings.effect), color,
            (unsigned)settings.brightness);
    eh_outf(out, "web: %s%s%s\n", ip[0] ? "http://" : "", ip[0] ? ip : "offline", ip[0] ? "/" : "");
    return 0;
}

// ----------------------------------------------------------------- start ---

void led_web_hardware_init(void)
{
    led_board_init();
}

esp_err_t led_web_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return ESP_ERR_NO_MEM;
    settings_load();
    char color[8];
    led_color_to_hex(s_settings.color, color);
    ESP_LOGI(TAG, "%s: effect=%s color=%s brightness=%u%%", BOARD_NAME, led_effect_id(s_settings.effect), color,
             (unsigned)s_settings.brightness);

    led_ui_create(read_ui_status);
    led_board_start_lvgl();
    if (xTaskCreate(led_task, "led", 4096, NULL, 5, NULL) != pdPASS) return ESP_ERR_NO_MEM;

    esp_err_t err = eh_cmd_register("led", "Screen light: led [status|next|effect|color|brightness]", cmd_led);
    if (err != ESP_OK) ESP_LOGW(TAG, "led command not registered: %s", esp_err_to_name(err));

    err = start_web_server();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Web server failed: %s", esp_err_to_name(err));
        return err;
    }
    err = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_got_ip, NULL);
    if (err != ESP_OK) ESP_LOGW(TAG, "IP event handler not registered: %s", esp_err_to_name(err));
    ESP_LOGI(TAG, "Web server on port 80");
    return ESP_OK;
}
