#include "web.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "app.h"
#include "esp_heap_caps.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "g2p/esp_g2p.h"
#include "hq_acoustic.h"
#include "hq_fargan.h"
#include "model/hq_manifest.h"
#include "text_input.h"

#define SNT_LEGACY_MAX_HTTP_SAMPLES (SNT_LEGACY_MAX_FRAMES * 256U)
#define SNT_HQ_MAX_HTTP_SAMPLES \
    (SNT_HQ_MAX_FRAMES * HQ_FARGAN_FRAME_SAMPLES)
#define SNT_MAX_HTTP_SAMPLES                                           \
    (SNT_LEGACY_MAX_HTTP_SAMPLES > SNT_HQ_MAX_HTTP_SAMPLES            \
         ? SNT_LEGACY_MAX_HTTP_SAMPLES                                \
         : SNT_HQ_MAX_HTTP_SAMPLES)
#define SNT_WAV_HEADER_BYTES 44U
#define SNT_WAV_CAPACITY \
    (SNT_WAV_HEADER_BYTES + SNT_MAX_HTTP_SAMPLES * sizeof(int16_t))
#define SNT_TEXT_ID_CAP 80
#define SNT_DYNAMIC_PHRASE_ID (-1)
#define SNT_COMPLETED_RUNS 4U
#define SNT_MAX_RECV_TIMEOUTS 2U

_Static_assert(SNT_MAX_HTTP_SAMPLES >= SNT_LEGACY_MAX_HTTP_SAMPLES,
               "HTTP buffer is too small for legacy audio");
_Static_assert(SNT_MAX_HTTP_SAMPLES >= SNT_HQ_MAX_HTTP_SAMPLES,
               "HTTP buffer is too small for HQ audio");

extern const unsigned char index_html_start[] asm("_binary_index_html_start");
extern const unsigned char index_html_end[] asm("_binary_index_html_end");

typedef struct {
    uint32_t samples_buffered;
    bool failed;
} http_pcm_sink_t;

typedef struct {
    size_t free_before;
    size_t free_after;
    size_t largest_before;
    size_t largest_after;
    size_t minimum_before;
    size_t minimum_after;
} job_memory_t;

typedef struct {
    bool valid;
    uint32_t run_id;
    int phrase_id;
    int id_count;
    uint32_t ids_fnv1a32;
    char text[SNT_TEXT_MAX_BYTES + 1U];
    snt_run_metrics_t metrics;
    job_memory_t memory;
} completed_run_t;

typedef enum {
    WEB_JOB_FIXED,
    WEB_JOB_TEXT,
} web_job_kind_t;

typedef enum {
    WEB_RESULT_OK,
    WEB_RESULT_BUSY,
    WEB_RESULT_G2P,
    WEB_RESULT_ID_CAPACITY,
    WEB_RESULT_ID_STRUCTURE,
    WEB_RESULT_FRAME_LIMIT,
    WEB_RESULT_INVALID_INPUT,
    WEB_RESULT_CONTRACT,
    WEB_RESULT_SYNTHESIS,
} web_result_t;

typedef struct {
    web_job_kind_t kind;
    httpd_req_t *request;
    int phrase_id;
    const snt_phrase_t *phrase;
    char text[SNT_TEXT_MAX_BYTES + 1U];
    web_result_t result;
    int id_count;
    uint32_t ids_fnv1a32;
    snt_run_metrics_t metrics;
    job_memory_t memory;
    size_t wav_bytes;
} web_job_t;

static httpd_handle_t s_server;
static uint32_t s_next_run_id = 1;
static completed_run_t s_completed[SNT_COMPLETED_RUNS];
static size_t s_completed_cursor;
static portMUX_TYPE s_metrics_lock = portMUX_INITIALIZER_UNLOCKED;
static uint8_t *s_wav_buffer;
static SemaphoreHandle_t s_job_ready;
/* Binary token: HTTP takes it, the worker returns it after sending the WAV. */
static SemaphoreHandle_t s_job_available;
static TaskHandle_t s_worker_task;
static web_job_t s_job;

static uint32_t ids_fnv1a32(const int32_t *ids, int count)
{
    uint32_t hash = 2166136261U;
    for (int i = 0; i < count; ++i)
        for (unsigned shift = 0; shift < 32; shift += 8) {
            hash ^= ((uint32_t)ids[i] >> shift) & 0xffU;
            hash *= 16777619U;
        }
    return hash;
}

static void capture_job_memory(bool before)
{
    const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    size_t *free_value = before ? &s_job.memory.free_before : &s_job.memory.free_after;
    size_t *largest = before ? &s_job.memory.largest_before : &s_job.memory.largest_after;
    size_t *minimum = before ? &s_job.memory.minimum_before : &s_job.memory.minimum_after;
    *free_value = heap_caps_get_free_size(caps);
    *largest = heap_caps_get_largest_free_block(caps);
    *minimum = heap_caps_get_minimum_free_size(caps);
}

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

static void build_wav_header(uint8_t header[44], uint32_t samples,
                             uint32_t sample_rate)
{
    const uint32_t data_bytes = samples * 2U;
    memcpy(header + 0, "RIFF", 4);
    put_u32_le(header + 4, 36U + data_bytes);
    memcpy(header + 8, "WAVE", 4);
    memcpy(header + 12, "fmt ", 4);
    put_u32_le(header + 16, 16U);
    put_u16_le(header + 20, 1U);
    put_u16_le(header + 22, 1U);
    put_u32_le(header + 24, sample_rate);
    put_u32_le(header + 28, sample_rate * 2U);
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

static int format_model(char *out, size_t capacity, bool hq)
{
#ifdef ESP_PLATFORM
    const char *const legacy_simd = "true";
#else
    const char *const legacy_simd = "false";
#endif
#if (defined(ESP_PLATFORM) || defined(SNT_HQ_FARGAN_HOST_MATVEC)) && \
    defined(SNT_HQ_FARGAN_Q8_TILE)
    const char *const hq_simd = "true";
#else
    const char *const hq_simd = "false";
#endif
#ifdef SNT_PIPERLITE_Q8_PARALLEL
    const char *const legacy_dual_core = "true";
#else
    const char *const legacy_dual_core = "false";
#endif
    if (!hq)
        return snprintf(out, capacity,
            "{\"id\":\"legacy\",\"name\":\"Legacy sanoTTS\",\"sample_rate\":%u,"
            "\"max_frames\":%u,\"frame_samples\":256,\"kernel_path\":\"%s\","
            "\"simd\":%s,\"dual_core\":%s,"
            "\"artifacts\":[{\"name\":\"Frontend\",\"bytes\":%u,\"sha256\":\"%s\"},"
            "{\"name\":\"Decoder\",\"bytes\":%u,\"sha256\":\"%s\"}]}",
            SNT_SAMPLE_RATE, SNT_LEGACY_MAX_FRAMES, SNT_KERNEL_PATH,
            legacy_simd, legacy_dual_core,
            SNT_FRONT_BYTES, SNT_FRONT_SHA256,
            SNT_MODEL_BYTES, SNT_MODEL_SHA256);
    return snprintf(out, capacity,
        "{\"id\":\"hq\",\"name\":\"Width-64 / FARGAN\",\"sample_rate\":%u,"
        "\"max_frames\":%u,\"frame_samples\":%u,\"kernel_path\":\"%s\","
        "\"simd\":%s,\"dual_core\":false,"
        "\"artifacts\":[{\"name\":\"Acoustic weights\",\"bytes\":%u,\"sha256\":\"%s\"},"
        "{\"name\":\"Acoustic parameters\",\"bytes\":%u,\"sha256\":\"%s\"},"
        "{\"name\":\"Vocoder weights\",\"bytes\":%u,\"sha256\":\"%s\"},"
        "{\"name\":\"Vocoder parameters\",\"bytes\":%u,\"sha256\":\"%s\"},"
        "{\"name\":\"Activation LUT\",\"bytes\":%u,\"sha256\":\"%s\"}]}",
        SNT_HQ_SAMPLE_RATE, SNT_HQ_MAX_FRAMES, HQ_FARGAN_FRAME_SAMPLES,
        SNT_HQ_KERNEL_PATH, hq_simd,
        HQ_ACOUSTIC_WEIGHT_BYTES, SNT_HQ_ACOUSTIC_WEIGHTS_SHA256,
        HQ_ACOUSTIC_PARAM_BYTES, SNT_HQ_ACOUSTIC_PARAMS_SHA256,
        HQ_FARGAN_WEIGHT_BYTES, SNT_HQ_VOCODER_WEIGHTS_SHA256,
        HQ_FARGAN_PARAM_BYTES, SNT_HQ_VOCODER_PARAMS_SHA256,
        8193U * 4U, SNT_HQ_TANH_LUT_SHA256);
}

static esp_err_t catalog_handler(httpd_req_t *request)
{
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    char chunk[1200];
    int n = snprintf(
        chunk, sizeof(chunk),
        "{\"firmware_commit\":\"%s\","
        "\"text_input\":{\"endpoint\":\"/api/speak-text\","
        "\"content_type\":\"text/plain\",\"max_bytes\":%u,"
        "\"max_ids\":%u,\"max_frames\":%u,\"frame_samples\":%u,"
        "\"sample_rate\":%u,"
        "\"model\":\"width64-lowrank-fargan\",\"ascii_only\":true},"
        "\"hq_phrases\":[{\"text\":\"Hello.\",\"expected_frames\":142}],"
        "\"models\":{\"legacy\":",
        FIRMWARE_COMMIT,
        SNT_TEXT_MAX_BYTES, SNT_TEXT_ID_CAP, SNT_HQ_MAX_FRAMES,
        HQ_FARGAN_FRAME_SAMPLES, SNT_HQ_SAMPLE_RATE);
    if (n < 0 || n >= (int)sizeof(chunk) ||
        httpd_resp_send_chunk(request, chunk, n) != ESP_OK) {
        return ESP_FAIL;
    }
    n = format_model(chunk, sizeof(chunk), false);
    if (n < 0 || n >= (int)sizeof(chunk) ||
        httpd_resp_send_chunk(request, chunk, n) != ESP_OK ||
        httpd_resp_send_chunk(request, ",\"hq\":", 6) != ESP_OK) return ESP_FAIL;
    n = format_model(chunk, sizeof(chunk), true);
    if (n < 0 || n >= (int)sizeof(chunk) ||
        httpd_resp_send_chunk(request, chunk, n) != ESP_OK ||
        httpd_resp_send_chunk(request, "},\"phrases\":[", sizeof("},\"phrases\":[") - 1U) != ESP_OK) return ESP_FAIL;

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
    if (!pcm || n_samples <= 0 ||
        (uint32_t)n_samples > SNT_MAX_HTTP_SAMPLES - sink->samples_buffered) {
        sink->failed = true;
        return 1;
    }
    const size_t offset = SNT_WAV_HEADER_BYTES +
                          (size_t)sink->samples_buffered * sizeof(pcm[0]);
    memcpy(s_wav_buffer + offset, pcm,
           (size_t)n_samples * sizeof(pcm[0]));
    sink->samples_buffered += (uint32_t)n_samples;
    return 0;
}

static bool ids_have_kokoro_structure(const int *ids, int count)
{
    if (!ids || count < 3 || count > SNT_TEXT_ID_CAP ||
        ids[0] != 0 || ids[count - 1] != 0) {
        return false;
    }
    for (int i = 1; i < count - 1; ++i)
        if (ids[i] < 0 || ids[i] >= 178) return false;
    return true;
}

static web_result_t map_run_result(snt_run_result_t result)
{
    switch (result) {
    case SNT_RUN_OK:
        return WEB_RESULT_OK;
    case SNT_RUN_BUSY:
        return WEB_RESULT_BUSY;
    case SNT_RUN_FRAME_LIMIT:
        return WEB_RESULT_FRAME_LIMIT;
    case SNT_RUN_INVALID_INPUT:
        return WEB_RESULT_INVALID_INPUT;
    case SNT_RUN_CONTRACT_MISMATCH:
        return WEB_RESULT_CONTRACT;
    case SNT_RUN_FAILED:
    default:
        return WEB_RESULT_SYNTHESIS;
    }
}

static void run_worker_job(void)
{
    http_pcm_sink_t sink = {0};
    snt_run_result_t run_result = SNT_RUN_FAILED;

    memset(&s_job.metrics, 0, sizeof(s_job.metrics));
    memset(&s_job.memory, 0, sizeof(s_job.memory));
    s_job.id_count = 0;
    s_job.ids_fnv1a32 = 0;
    s_job.wav_bytes = 0;
    capture_job_memory(true);
    if (s_job.kind == WEB_JOB_FIXED) {
        s_job.id_count = s_job.phrase->id_count;
        s_job.ids_fnv1a32 = ids_fnv1a32(s_job.phrase->ids, s_job.id_count);
        run_result = snt_run_phrase(s_job.phrase, http_pcm_callback, &sink,
                                    &s_job.metrics, 0);
    } else {
        int g2p_ids[SNT_TEXT_ID_CAP];
        int32_t ids[SNT_TEXT_ID_CAP];
        const int count = esp_g2p_text_to_kokoro_ids(
            s_job.text, g2p_ids, SNT_TEXT_ID_CAP);
        if (count == ESP_G2P_ERR_CAPACITY) {
            s_job.result = WEB_RESULT_ID_CAPACITY;
            return;
        }
        if (count <= 0) {
            s_job.result = WEB_RESULT_G2P;
            return;
        }
        if (!ids_have_kokoro_structure(g2p_ids, count)) {
            s_job.result = WEB_RESULT_ID_STRUCTURE;
            return;
        }
        for (int i = 0; i < count; ++i) ids[i] = g2p_ids[i];
        s_job.id_count = count;
        s_job.ids_fnv1a32 = ids_fnv1a32(ids, count);
        run_result = snt_run_ids_hq(ids, count, SNT_HQ_MAX_FRAMES,
                                    http_pcm_callback, &sink, &s_job.metrics, 0);
    }

    capture_job_memory(false);
    s_job.result = map_run_result(run_result);
    if (s_job.result != WEB_RESULT_OK) return;
    if (sink.failed || sink.samples_buffered == 0 ||
        sink.samples_buffered > SNT_MAX_HTTP_SAMPLES ||
        sink.samples_buffered != (uint32_t)s_job.metrics.samples) {
        s_job.result = WEB_RESULT_SYNTHESIS;
        return;
    }
    build_wav_header(s_wav_buffer, sink.samples_buffered,
                     s_job.metrics.sample_rate);
    s_job.wav_bytes = SNT_WAV_HEADER_BYTES +
                      (size_t)sink.samples_buffered * sizeof(int16_t);
}

static esp_err_t send_job_error(httpd_req_t *request, web_result_t result)
{
    switch (result) {
    case WEB_RESULT_BUSY:
        return send_json_error(request, "409 Conflict", "neural runtime is busy");
    case WEB_RESULT_G2P:
        return send_json_error(request, "422 Unprocessable Content",
                               "text could not be phonemized");
    case WEB_RESULT_ID_CAPACITY:
        return send_json_error(request, "422 Unprocessable Content",
                               "phoneme sequence exceeds the 80 ID limit");
    case WEB_RESULT_ID_STRUCTURE:
    case WEB_RESULT_INVALID_INPUT:
        return send_json_error(request, "422 Unprocessable Content",
                               "phoneme sequence failed validation");
    case WEB_RESULT_FRAME_LIMIT: {
        char message[64];
        const int n = snprintf(message, sizeof(message),
                               "synthesis exceeds the %u frame limit",
                               SNT_HQ_MAX_FRAMES);
        if (n < 0 || n >= (int)sizeof(message)) return ESP_FAIL;
        return send_json_error(request, "422 Unprocessable Content",
                               message);
    }
    case WEB_RESULT_CONTRACT:
        return send_json_error(request, HTTPD_500,
                               "phrase duration contract mismatch");
    case WEB_RESULT_SYNTHESIS:
    default:
        return send_json_error(request, HTTPD_500, "neural synthesis failed");
    }
}

static esp_err_t send_wav_response(httpd_req_t *request, int phrase_id,
                                   const char *text)
{
    const size_t text_length = strnlen(text, SNT_TEXT_MAX_BYTES);
    uint32_t run_id;
    taskENTER_CRITICAL(&s_metrics_lock);
    run_id = s_next_run_id++;
    if (s_next_run_id == 0) s_next_run_id = 1;
    completed_run_t *completed = &s_completed[s_completed_cursor];
    s_completed_cursor = (s_completed_cursor + 1U) % SNT_COMPLETED_RUNS;
    completed->valid = true;
    completed->run_id = run_id;
    completed->phrase_id = phrase_id;
    completed->id_count = s_job.id_count;
    completed->ids_fnv1a32 = s_job.ids_fnv1a32;
    memcpy(completed->text, text, text_length);
    completed->text[text_length] = '\0';
    completed->metrics = s_job.metrics;
    completed->memory = s_job.memory;
    taskEXIT_CRITICAL(&s_metrics_lock);

    char run_header[16];
    snprintf(run_header, sizeof(run_header), "%" PRIu32, run_id);
    httpd_resp_set_type(request, "audio/wav");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_hdr(request, "X-SNT-Run", run_header);
    return httpd_resp_send(request, (const char *)s_wav_buffer,
                           (ssize_t)s_job.wav_bytes);
}

static void finish_job(void)
{
    httpd_req_t *request = s_job.request;
    const int socket = httpd_req_to_sockfd(request);
    const esp_err_t sent = s_job.result == WEB_RESULT_OK
        ? send_wav_response(request, s_job.phrase_id, s_job.text)
        : send_job_error(request, s_job.result);
    const esp_err_t completed = httpd_req_async_handler_complete(request);
    s_job.request = NULL;
    if (sent != ESP_OK || completed != ESP_OK)
        httpd_sess_trigger_close(s_server, socket);
    xSemaphoreGive(s_job_available);
}

static void web_worker(void *argument)
{
    (void)argument;
#ifdef CONFIG_HEAP_TASK_TRACKING
    uint32_t sequence = 0;
#endif
    for (;;) {
        xSemaphoreTake(s_job_ready, portMAX_DELAY);
#ifdef CONFIG_HEAP_TASK_TRACKING
        char token[13];
        if (++sequence == 0) ++sequence;
        snprintf(token, sizeof(token), "web-%08" PRIx32, sequence);
        snt_heap_checkpoint("before", token);
#endif
        run_worker_job();
        finish_job();
#ifdef CONFIG_HEAP_TASK_TRACKING
        snt_heap_checkpoint("after", token);
#endif
    }
}

static esp_err_t submit_job(httpd_req_t *request, const snt_phrase_t *phrase,
                             int phrase_id, const char *text)
{
    if (xSemaphoreTake(s_job_available, 0) != pdTRUE)
        return send_job_error(request, WEB_RESULT_BUSY);
    httpd_req_t *copy = NULL;
    if (httpd_req_async_handler_begin(request, &copy) != ESP_OK) {
        xSemaphoreGive(s_job_available);
        return send_json_error(request, HTTPD_500, "request allocation failed");
    }
    memset(&s_job, 0, sizeof(s_job));
    s_job.kind = phrase ? WEB_JOB_FIXED : WEB_JOB_TEXT;
    s_job.request = copy;
    s_job.phrase = phrase;
    s_job.phrase_id = phrase_id;
    memcpy(s_job.text, text, strlen(text) + 1U);
    xSemaphoreGive(s_job_ready);
    return ESP_OK;
}

static esp_err_t speak_handler(httpd_req_t *request)
{
    uint32_t phrase_index;
    if (!query_u32(request, "id", 10, &phrase_index)) {
        return send_json_error(request, HTTPD_400, "expected numeric phrase id");
    }
    const snt_phrase_t *phrase = snt_phrase_at(phrase_index);
    if (!phrase) return send_json_error(request, HTTPD_404, "unknown phrase id");

    if (phrase->expected_frames <= 0 ||
        phrase->expected_frames > SNT_LEGACY_MAX_FRAMES) {
        return send_json_error(request, "422 Unprocessable Content",
                               "phrase exceeds the device duration limit");
    }

    return submit_job(request, phrase, (int)phrase_index, phrase->text);
}

static bool content_type_is_text_plain(httpd_req_t *request)
{
    const size_t length = httpd_req_get_hdr_value_len(request, "Content-Type");
    if (length == 0 || length >= 64) return false;
    char value[64];
    if (httpd_req_get_hdr_value_str(request, "Content-Type", value,
                                    sizeof(value)) != ESP_OK) {
        return false;
    }
    if (strncasecmp(value, "text/plain", 10) != 0) return false;
    if (value[10] == '\0') return true;
    if (value[10] != ';') return false;
    const char *suffix = value + 11;
    while (*suffix == ' ' || *suffix == '\t') ++suffix;
    return strncasecmp(suffix, "charset=", 8) == 0 && suffix[8] != '\0';
}

static esp_err_t read_text_body(httpd_req_t *request,
                                char text[SNT_TEXT_MAX_BYTES + 1U],
                                bool *valid)
{
    *valid = false;
    text[0] = '\0';
    if (request->content_len == 0) {
        return send_json_error(request, HTTPD_400, "text body is empty");
    }
    if (request->content_len > SNT_TEXT_MAX_BYTES) {
        return send_json_error(request, "413 Content Too Large",
                               "text body exceeds 96 bytes");
    }
    if (!content_type_is_text_plain(request)) {
        return send_json_error(request, "415 Unsupported Media Type",
                               "Content-Type must be text/plain");
    }

    size_t received = 0;
    unsigned int timeouts = 0;
    while (received < request->content_len) {
        const int n = httpd_req_recv(request, text + received,
                                     request->content_len - received);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++timeouts < SNT_MAX_RECV_TIMEOUTS) continue;
            return send_json_error(request, "408 Request Timeout",
                                   "text body was not received in time");
        }
        if (n <= 0) return ESP_FAIL;
        received += (size_t)n;
    }
    text[received] = '\0';

    for (size_t i = 0; i < received; ++i) {
        const unsigned char c = (unsigned char)text[i];
        if (c < 0x20 || c > 0x7e) {
            return send_json_error(request, HTTPD_400,
                                   "text must use printable ASCII characters");
        }
    }

    size_t begin = 0;
    size_t end = received;
    while (begin < end && text[begin] == ' ') ++begin;
    while (end > begin && text[end - 1] == ' ') --end;
    if (begin == end) {
        return send_json_error(request, HTTPD_400,
                               "text is empty after trimming spaces");
    }
    if (begin > 0) memmove(text, text + begin, end - begin);
    text[end - begin] = '\0';
    *valid = true;
    return ESP_OK;
}

static esp_err_t speak_text_handler(httpd_req_t *request)
{
    char text[SNT_TEXT_MAX_BYTES + 1U];
    bool valid;
    const esp_err_t read_result = read_text_body(request, text, &valid);
    if (read_result != ESP_OK) return read_result;
    /* A sent error is transport success, not valid input. Closing also avoids
     * draining an unbounded rejected body on the HTTP server task. */
    if (!valid) return ESP_FAIL;

    return submit_job(request, NULL, SNT_DYNAMIC_PHRASE_ID, text);
}

static esp_err_t metrics_handler(httpd_req_t *request)
{
    uint32_t run_id;
    if (!query_u32(request, "run", 10, &run_id)) {
        return send_json_error(request, HTTPD_400, "expected numeric run id");
    }

    completed_run_t completed = {0};
    taskENTER_CRITICAL(&s_metrics_lock);
    for (size_t i = 0; i < SNT_COMPLETED_RUNS; ++i) {
        if (s_completed[i].valid && s_completed[i].run_id == run_id) {
            completed = s_completed[i];
            break;
        }
    }
    taskEXIT_CRITICAL(&s_metrics_lock);
    if (!completed.valid || completed.run_id != run_id) {
        return send_json_error(request, "409 Conflict",
                               "matching completed run is not available");
    }

    const snt_run_metrics_t *m = &completed.metrics;
    char escaped_text[SNT_TEXT_MAX_BYTES * 2U + 1U];
    if (!snt_json_escape_ascii(completed.text, escaped_text, sizeof(escaped_text)))
        return ESP_FAIL;
    char body[1536];
    const int n = snprintf(
        body, sizeof(body),
        "{\"run_id\":%" PRIu32 ",\"phrase_id\":%d,"
        "\"input_mode\":\"%s\",\"phrase\":\"%s\","
        "\"id_count\":%d,\"ids_fnv1a32\":\"%08" PRIx32 "\","
        "\"frames\":%d,\"samples\":%d,\"sample_rate\":%" PRIu32 ","
        "\"elapsed_us\":%" PRId64 ",\"audio_ms\":%.3f,\"rtf\":%.6f,"
        "\"pcm_crc32\":\"%08" PRIx32 "\",\"arena_bytes\":%u,"
        "\"arena_peak\":%zu,\"internal_free_before\":%zu,"
        "\"internal_free_after\":%zu,\"psram_free_before\":%zu,"
        "\"psram_free_after\":%zu,\"job_internal_free_before\":%zu,"
        "\"job_internal_free_after\":%zu,\"job_internal_largest_before\":%zu,"
        "\"job_internal_largest_after\":%zu,\"job_internal_minimum_before\":%zu,"
        "\"job_internal_minimum_after\":%zu,\"firmware_commit\":\"%s\","
        "\"workspace_bytes\":%zu,\"internal_cache_bytes\":%zu,\"model\":",
        completed.run_id, completed.phrase_id,
        completed.phrase_id == SNT_DYNAMIC_PHRASE_ID ? "text" : "stored",
        escaped_text, completed.id_count, completed.ids_fnv1a32,
        m->frames, m->samples, m->sample_rate,
        m->elapsed_us, m->audio_ms, m->rtf,
        m->pcm_crc32, SNT_ARENA_BYTES, m->arena_peak,
        m->internal_free_before, m->internal_free_after, m->psram_free_before,
        m->psram_free_after, completed.memory.free_before,
        completed.memory.free_after, completed.memory.largest_before,
        completed.memory.largest_after, completed.memory.minimum_before,
        completed.memory.minimum_after, FIRMWARE_COMMIT,
        m->workspace_bytes, m->internal_cache_bytes);
    if (n < 0 || n >= (int)sizeof(body)) return ESP_FAIL;
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    if (httpd_resp_send_chunk(request, body, n) != ESP_OK) return ESP_FAIL;
    const int model_length = format_model(body, sizeof(body),
        completed.phrase_id == SNT_DYNAMIC_PHRASE_ID);
    if (model_length < 0 || model_length >= (int)sizeof(body) ||
        httpd_resp_send_chunk(request, body, model_length) != ESP_OK ||
        httpd_resp_send_chunk(request, "}", 1) != ESP_OK) return ESP_FAIL;
    return httpd_resp_send_chunk(request, NULL, 0);
}

static void release_worker_resources(void)
{
    if (s_job_ready) {
        vSemaphoreDelete(s_job_ready);
        s_job_ready = NULL;
    }
    if (s_job_available) {
        vSemaphoreDelete(s_job_available);
        s_job_available = NULL;
    }
    if (s_wav_buffer) {
        heap_caps_free(s_wav_buffer);
        s_wav_buffer = NULL;
    }
    s_worker_task = NULL;
}

static esp_err_t start_worker(void)
{
    /* SPIFFS initialization freezes the flash cache and therefore must run on
     * app_main's internal stack, before the long-lived PSRAM worker exists. */
    if (esp_g2p_init() != 0) return ESP_FAIL;

    s_wav_buffer = heap_caps_malloc(
        SNT_WAV_CAPACITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_wav_buffer) return ESP_ERR_NO_MEM;

    s_job_ready = xSemaphoreCreateBinary();
    s_job_available = xSemaphoreCreateBinary();
    if (!s_job_ready || !s_job_available) {
        release_worker_resources();
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreGive(s_job_available);

    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        web_worker, "snt-web", SNT_WORKER_STACK_BYTES, NULL, tskIDLE_PRIORITY + 5,
        &s_worker_task, 0, MALLOC_CAP_SPIRAM);
    if (created != pdPASS) {
        release_worker_resources();
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}

static esp_err_t start_server(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 8192;
    config.core_id = 0;
    config.max_open_sockets = 5;
    config.max_uri_handlers = 5;
    config.lru_purge_enable = true;
    config.send_wait_timeout = 10;
    esp_err_t rc = httpd_start(&s_server, &config);
    if (rc != ESP_OK) return rc;

    const httpd_uri_t routes[] = {
        {.uri = "/", .method = HTTP_GET, .handler = index_handler},
        {.uri = "/api/catalog", .method = HTTP_GET, .handler = catalog_handler},
        {.uri = "/api/speak", .method = HTTP_GET, .handler = speak_handler},
        {.uri = "/api/speak-text", .method = HTTP_POST,
         .handler = speak_text_handler},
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
    esp_err_t rc = start_worker();
    if (rc != ESP_OK) return rc;

    rc = esp_netif_init();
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
