#include "web.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define SNT_MAX_HTTP_SAMPLES (3U * SNT_SAMPLE_RATE)

extern const unsigned char index_html_start[] asm("_binary_index_html_start");
extern const unsigned char index_html_end[] asm("_binary_index_html_end");

typedef struct {
    httpd_req_t *request;
    uint32_t expected_samples;
    uint32_t samples_sent;
    bool header_sent;
    bool failed;
} http_pcm_sink_t;

typedef struct {
    bool valid;
    uint32_t run_id;
    size_t phrase_index;
    snt_run_metrics_t metrics;
} completed_run_t;

static httpd_handle_t s_server;
static uint32_t s_next_run_id = 1;
static completed_run_t s_completed;
static portMUX_TYPE s_metrics_lock = portMUX_INITIALIZER_UNLOCKED;

static void put_u16_le(uint8_t *out, uint16_t value)
{
    out[0] = (uint8_t)value;
    out[1] = (uint8_t)(value >> 8);
}

static void put_u32_le(uint8_t *out, uint32_t value)
{
    out[0] = (uint8_t)value;
    out[1] = (uint8_t)(value >> 8);
    out[2] = (uint8_t)(value >> 16);
    out[3] = (uint8_t)(value >> 24);
}

static void build_wav_header(uint8_t header[44], uint32_t samples)
{
    const uint32_t data_bytes = samples * 2U;
    memcpy(header + 0, "RIFF", 4);
    put_u32_le(header + 4, 36U + data_bytes);
    memcpy(header + 8, "WAVE", 4);
    memcpy(header + 12, "fmt ", 4);
    put_u32_le(header + 16, 16U);
    put_u16_le(header + 20, 1U);
    put_u16_le(header + 22, 1U);
    put_u32_le(header + 24, SNT_SAMPLE_RATE);
    put_u32_le(header + 28, SNT_SAMPLE_RATE * 2U);
    put_u16_le(header + 32, 2U);
    put_u16_le(header + 34, 16U);
    memcpy(header + 36, "data", 4);
    put_u32_le(header + 40, data_bytes);
}

static esp_err_t send_json_error(httpd_req_t *request, const char *status,
                                 const char *message)
{
    char body[192];
    const int n = snprintf(body, sizeof(body), "{\"error\":\"%s\"}", message);
    if (n < 0 || n >= (int)sizeof(body)) return ESP_FAIL;
    httpd_resp_set_status(request, status);
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_send(request, body, n);
}

static bool query_u32(httpd_req_t *request, const char *key, int base,
                      uint32_t *value)
{
    const size_t query_len = httpd_req_get_url_query_len(request);
    if (query_len == 0 || query_len >= 96) return false;
    char query[96];
    char raw[24];
    if (httpd_req_get_url_query_str(request, query, sizeof(query)) != ESP_OK ||
        httpd_query_key_value(query, key, raw, sizeof(raw)) != ESP_OK) {
        return false;
    }
    char *end = NULL;
    const unsigned long parsed = strtoul(raw, &end, base);
    if (!end || *end != '\0' || end == raw || parsed > UINT32_MAX) return false;
    *value = (uint32_t)parsed;
    return true;
}

static esp_err_t index_handler(httpd_req_t *request)
{
    size_t size = (size_t)(index_html_end - index_html_start);
    if (size > 0 && index_html_start[size - 1] == 0) --size;
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_hdr(request, "X-Content-Type-Options", "nosniff");
    return httpd_resp_send(request, (const char *)index_html_start, size);
}

static esp_err_t catalog_handler(httpd_req_t *request)
{
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    char chunk[640];
    int n = snprintf(
        chunk, sizeof(chunk),
        "{\"sample_rate\":%u,\"max_samples\":%u,"
        "\"model_parameters\":\"~745k\","
        "\"front_bytes\":%u,\"model_bytes\":%u,"
        "\"front_sha256\":\"%s\",\"model_sha256\":\"%s\","
        "\"firmware_commit\":\"%s\",\"kernel_path\":\"%s\","
        "\"scalar_fallback\":true,\"simd\":true,\"dual_core\":true,"
        "\"phrases\":[",
        SNT_SAMPLE_RATE, SNT_MAX_HTTP_SAMPLES, SNT_FRONT_BYTES, SNT_MODEL_BYTES,
        SNT_FRONT_SHA256, SNT_MODEL_SHA256, FIRMWARE_COMMIT, SNT_KERNEL_PATH);
    if (n < 0 || n >= (int)sizeof(chunk) ||
        httpd_resp_send_chunk(request, chunk, n) != ESP_OK) {
        return ESP_FAIL;
    }

    for (size_t i = 0; i < snt_phrase_count(); ++i) {
        const snt_phrase_t *phrase = snt_phrase_at(i);
        n = snprintf(chunk, sizeof(chunk),
                     "%s{\"id\":%zu,\"text\":\"%s\",\"id_count\":%d,"
                     "\"ids_sha256\":\"%s\",\"expected_frames\":%d,"
                     "\"expected_samples\":%d}",
                     i ? "," : "", i, phrase->text, phrase->id_count,
                     phrase->ids_sha256, phrase->expected_frames,
                     phrase->expected_frames * 256);
        if (n < 0 || n >= (int)sizeof(chunk) ||
            httpd_resp_send_chunk(request, chunk, n) != ESP_OK) {
            return ESP_FAIL;
        }
    }
    return httpd_resp_send_chunk(request, "]}", 2) == ESP_OK &&
                   httpd_resp_send_chunk(request, NULL, 0) == ESP_OK
               ? ESP_OK
               : ESP_FAIL;
}

static int http_pcm_callback(const int16_t *pcm, int n_samples, void *user)
{
    http_pcm_sink_t *sink = (http_pcm_sink_t *)user;
    if (!sink->header_sent) {
        uint8_t header[44];
        build_wav_header(header, sink->expected_samples);
        if (httpd_resp_send_chunk(sink->request, (const char *)header,
                                  sizeof(header)) != ESP_OK) {
            sink->failed = true;
            return 1;
        }
        sink->header_sent = true;
    }
    if (httpd_resp_send_chunk(sink->request, (const char *)pcm,
                              (size_t)n_samples * sizeof(pcm[0])) != ESP_OK) {
        sink->failed = true;
        return 1;
    }
    sink->samples_sent += (uint32_t)n_samples;
    return 0;
}

static esp_err_t speak_handler(httpd_req_t *request)
{
    uint32_t phrase_index;
    if (!query_u32(request, "id", 10, &phrase_index)) {
        return send_json_error(request, HTTPD_400, "expected numeric phrase id");
    }
    const snt_phrase_t *phrase = snt_phrase_at(phrase_index);
    if (!phrase) return send_json_error(request, HTTPD_404, "unknown phrase id");

    const uint32_t expected_samples = (uint32_t)phrase->expected_frames * 256U;
    if (expected_samples == 0 || expected_samples > SNT_MAX_HTTP_SAMPLES) {
        return send_json_error(request, "422 Unprocessable Content",
                               "phrase exceeds the device duration limit");
    }

    uint32_t run_id;
    taskENTER_CRITICAL(&s_metrics_lock);
    run_id = s_next_run_id++;
    if (s_next_run_id == 0) s_next_run_id = 1;
    taskEXIT_CRITICAL(&s_metrics_lock);

    char run_header[16];
    snprintf(run_header, sizeof(run_header), "%" PRIu32, run_id);
    httpd_resp_set_type(request, "audio/wav");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_hdr(request, "X-SNT-Run", run_header);

    http_pcm_sink_t sink = {
        .request = request,
        .expected_samples = expected_samples,
        .samples_sent = 0,
        .header_sent = false,
        .failed = false,
    };
    snt_run_metrics_t metrics;
    const snt_run_result_t rc = snt_run_phrase(
        phrase, http_pcm_callback, &sink, &metrics, 0);
    if (rc == SNT_RUN_BUSY) {
        return send_json_error(request, "409 Conflict", "neural runtime is busy");
    }
    if (rc != SNT_RUN_OK || sink.failed || !sink.header_sent ||
        sink.samples_sent != expected_samples) {
        if (!sink.header_sent) {
            return send_json_error(request, HTTPD_500,
                                   rc == SNT_RUN_CONTRACT_MISMATCH
                                       ? "phrase duration contract mismatch"
                                       : "neural synthesis failed");
        }
        return ESP_FAIL;
    }
    if (httpd_resp_send_chunk(request, NULL, 0) != ESP_OK) return ESP_FAIL;

    taskENTER_CRITICAL(&s_metrics_lock);
    s_completed.valid = true;
    s_completed.run_id = run_id;
    s_completed.phrase_index = phrase_index;
    s_completed.metrics = metrics;
    taskEXIT_CRITICAL(&s_metrics_lock);
    return ESP_OK;
}

static esp_err_t metrics_handler(httpd_req_t *request)
{
    uint32_t run_id;
    if (!query_u32(request, "run", 10, &run_id)) {
        return send_json_error(request, HTTPD_400, "expected numeric run id");
    }

    completed_run_t completed;
    taskENTER_CRITICAL(&s_metrics_lock);
    completed = s_completed;
    taskEXIT_CRITICAL(&s_metrics_lock);
    if (!completed.valid || completed.run_id != run_id) {
        return send_json_error(request, "409 Conflict",
                               "matching completed run is not available");
    }

    const snt_phrase_t *phrase = snt_phrase_at(completed.phrase_index);
    const snt_run_metrics_t *m = &completed.metrics;
    char body[1536];
    const int n = snprintf(
        body, sizeof(body),
        "{\"run_id\":%" PRIu32 ",\"phrase_id\":%zu,\"phrase\":\"%s\","
        "\"frames\":%d,\"samples\":%d,\"sample_rate\":%u,"
        "\"elapsed_us\":%" PRId64 ",\"audio_ms\":%.3f,\"rtf\":%.6f,"
        "\"pcm_crc32\":\"%08" PRIx32 "\",\"arena_bytes\":%u,"
        "\"arena_peak\":%zu,\"internal_free_before\":%zu,"
        "\"internal_free_after\":%zu,\"psram_free_before\":%zu,"
        "\"psram_free_after\":%zu,\"front_bytes\":%u,\"model_bytes\":%u,"
        "\"front_sha256\":\"%s\",\"model_sha256\":\"%s\","
        "\"firmware_commit\":\"%s\",\"kernel_path\":\"%s\","
        "\"scalar_fallback\":true,\"simd\":true,\"dual_core\":true}",
        completed.run_id, completed.phrase_index, phrase->text, m->frames,
        m->samples, SNT_SAMPLE_RATE, m->elapsed_us, m->audio_ms, m->rtf,
        m->pcm_crc32, SNT_ARENA_BYTES, m->arena_peak,
        m->internal_free_before, m->internal_free_after, m->psram_free_before,
        m->psram_free_after, SNT_FRONT_BYTES, SNT_MODEL_BYTES,
        SNT_FRONT_SHA256, SNT_MODEL_SHA256, FIRMWARE_COMMIT, SNT_KERNEL_PATH);
    if (n < 0 || n >= (int)sizeof(body)) return ESP_FAIL;
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_send(request, body, n);
}

static esp_err_t start_server(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 8192;
    config.core_id = 0;
    config.max_open_sockets = 5;
    config.max_uri_handlers = 4;
    config.lru_purge_enable = true;
    config.send_wait_timeout = 10;
    esp_err_t rc = httpd_start(&s_server, &config);
    if (rc != ESP_OK) return rc;

    const httpd_uri_t routes[] = {
        {.uri = "/", .method = HTTP_GET, .handler = index_handler},
        {.uri = "/api/catalog", .method = HTTP_GET, .handler = catalog_handler},
        {.uri = "/api/speak", .method = HTTP_GET, .handler = speak_handler},
        {.uri = "/api/metrics", .method = HTTP_GET, .handler = metrics_handler},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        rc = httpd_register_uri_handler(s_server, &routes[i]);
        if (rc != ESP_OK) return rc;
    }
    return ESP_OK;
}

esp_err_t snt_web_start(void)
{
    esp_err_t rc = esp_netif_init();
    if (rc != ESP_OK) return rc;
    rc = esp_event_loop_create_default();
    if (rc != ESP_OK) return rc;
    if (!esp_netif_create_default_wifi_ap()) return ESP_ERR_NO_MEM;

    wifi_init_config_t wifi_init = WIFI_INIT_CONFIG_DEFAULT();
    wifi_init.nvs_enable = 0;
    rc = esp_wifi_init(&wifi_init);
    if (rc != ESP_OK) return rc;
    rc = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (rc != ESP_OK) return rc;

    wifi_config_t ap = {
        .ap = {
            .ssid = SNT_AP_SSID,
            .password = SNT_AP_PASSWORD,
            .ssid_len = sizeof(SNT_AP_SSID) - 1,
            .channel = 6,
            .authmode = WIFI_AUTH_WPA2_PSK,
            .max_connection = 2,
            .pmf_cfg = {.required = true},
        },
    };
    rc = esp_wifi_set_mode(WIFI_MODE_AP);
    if (rc != ESP_OK) return rc;
    rc = esp_wifi_set_config(WIFI_IF_AP, &ap);
    if (rc != ESP_OK) return rc;
    rc = esp_wifi_start();
    if (rc != ESP_OK) return rc;
    return start_server();
}
