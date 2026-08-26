#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_psram.h"
#include "esp_random.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "snt_tts.h"
#include "web.h"

#define FRAME_VERSION 1U
#define FRAME_BEGIN 1U
#define FRAME_PCM 2U
#define FRAME_END 3U
#define FRAME_ERROR 4U

extern const unsigned char front_start[] asm("_binary_front_q8_bin_start");
extern const unsigned char front_end[] asm("_binary_front_q8_bin_end");
extern const unsigned char model_start[] asm("_binary_model_q8_bin_start");
extern const unsigned char model_end[] asm("_binary_model_q8_bin_end");

extern void snt_port_esp32s3_start_worker(void);

typedef struct __attribute__((packed)) {
    uint8_t magic[8];
    uint8_t version;
    uint8_t type;
    uint16_t flags;
    uint32_t seq;
    uint32_t payload_len;
    uint32_t crc32;
} wire_header_t;

typedef struct {
    snt_pcm16_cb callback;
    void *user;
    uint32_t pcm_crc32;
    uint32_t samples;
    int failed;
} runtime_sink_t;

typedef struct {
    uint32_t seq;
    int failed;
} serial_sink_t;

static uint8_t s_arena[SNT_ARENA_BYTES] __attribute__((aligned(16)));
static SemaphoreHandle_t s_synth_mutex;

static uint32_t crc32_update(uint32_t crc, const void *data, size_t size)
{
    const uint8_t *p = (const uint8_t *)data;
    crc = ~crc;
    while (size-- > 0) {
        crc ^= *p++;
        for (int bit = 0; bit < 8; ++bit) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1U);
            crc = (crc >> 1) ^ (0xEDB88320U & mask);
        }
    }
    return ~crc;
}

static int write_frame(uint8_t type, uint32_t seq, const void *payload,
                       uint32_t payload_len)
{
    static const uint8_t magic[8] = {'S', 'N', 'T', '1', 'F', 'R', 'M', 0};
    wire_header_t header = {
        .version = FRAME_VERSION,
        .type = type,
        .flags = 0,
        .seq = seq,
        .payload_len = payload_len,
        .crc32 = crc32_update(0, payload, payload_len),
    };
    memcpy(header.magic, magic, sizeof(magic));
    if (fwrite(&header, 1, sizeof(header), stdout) != sizeof(header)) return -1;
    if (payload_len && fwrite(payload, 1, payload_len, stdout) != payload_len) return -1;
    fflush(stdout);
    return 0;
}

static size_t internal_free(void)
{
    return heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

static size_t psram_free(void)
{
    return heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static int float_pcm_callback(const float *pcm, int n_samples, void *user)
{
    runtime_sink_t *sink = (runtime_sink_t *)user;
    int16_t block[SNT_MAX_PCM_BLOCK_SAMPLES];
    if (n_samples < 0 || n_samples > SNT_MAX_PCM_BLOCK_SAMPLES) {
        sink->failed = 1;
        return 1;
    }
    for (int i = 0; i < n_samples; ++i) {
        long value = lrintf(pcm[i] * 32767.0f);
        if (value > 32767) value = 32767;
        if (value < -32768) value = -32768;
        block[i] = (int16_t)value;
    }
    const size_t bytes = (size_t)n_samples * sizeof(block[0]);
    sink->pcm_crc32 = crc32_update(sink->pcm_crc32, block, bytes);
    sink->samples += (uint32_t)n_samples;
    if (sink->callback && sink->callback(block, n_samples, sink->user) != 0) {
        sink->failed = 1;
        return 1;
    }
    return 0;
}

void snt_runtime_init(void)
{
    if (!s_synth_mutex) s_synth_mutex = xSemaphoreCreateMutex();
}

snt_run_result_t snt_run_phrase(const snt_phrase_t *phrase,
                                snt_pcm16_cb callback,
                                void *user,
                                snt_run_metrics_t *metrics,
                                TickType_t wait_ticks)
{
    if (!phrase || !callback || !metrics || !s_synth_mutex) return SNT_RUN_FAILED;
    if (xSemaphoreTake(s_synth_mutex, wait_ticks) != pdTRUE) return SNT_RUN_BUSY;

    memset(metrics, 0, sizeof(*metrics));
    metrics->internal_free_before = internal_free();
    metrics->psram_free_before = psram_free();

    runtime_sink_t sink = {
        .callback = callback,
        .user = user,
        .pcm_crc32 = 0,
        .samples = 0,
        .failed = 0,
    };
    snt_config config = {
        .front_blob = front_start,
        .dec_blob = model_start,
        .arena = s_arena,
        .arena_size = sizeof(s_arena),
        .dur_override = NULL,
    };
    snt_stats stats = {0};
    const int rc = snt_synthesize(&config, phrase->ids, phrase->id_count,
                                  float_pcm_callback, &sink, &stats);

    metrics->internal_free_after = internal_free();
    metrics->psram_free_after = psram_free();
    metrics->frames = stats.frames;
    metrics->samples = stats.samples;
    metrics->elapsed_us = stats.elapsed_us;
    metrics->audio_ms = (double)stats.samples * 1000.0 / SNT_SAMPLE_RATE;
    metrics->rtf = metrics->audio_ms > 0.0
                       ? (double)stats.elapsed_us / (metrics->audio_ms * 1000.0)
                       : 0.0;
    metrics->pcm_crc32 = sink.pcm_crc32;
    metrics->arena_peak = stats.arena_peak;

    snt_run_result_t result = SNT_RUN_OK;
    if (rc != 0 || sink.failed || sink.samples != (uint32_t)stats.samples) {
        result = SNT_RUN_FAILED;
    } else if (stats.frames != phrase->expected_frames ||
               stats.samples != phrase->expected_frames * 256) {
        result = SNT_RUN_CONTRACT_MISMATCH;
    }
    xSemaphoreGive(s_synth_mutex);
    return result;
}

static int serial_pcm_callback(const int16_t *pcm, int n_samples, void *user)
{
    serial_sink_t *sink = (serial_sink_t *)user;
    const uint32_t bytes = (uint32_t)n_samples * sizeof(pcm[0]);
    if (write_frame(FRAME_PCM, sink->seq++, pcm, bytes) != 0) {
        sink->failed = 1;
        return 1;
    }
    return 0;
}

static int send_error(uint32_t seq, const char *nonce, const char *message)
{
    char json[384];
    int n = snprintf(json, sizeof(json),
                     "{\"nonce\":\"%s\",\"error\":\"%s\"}", nonce, message);
    if (n < 0 || n >= (int)sizeof(json)) return -1;
    return write_frame(FRAME_ERROR, seq, json, (uint32_t)n);
}

static int run_demo(const char *nonce, const char *boot_id, size_t phrase_index)
{
    const snt_phrase_t *phrase = snt_phrase_at(phrase_index);
    const size_t front_bytes = (size_t)(front_end - front_start);
    const size_t model_bytes = (size_t)(model_end - model_start);
    if (!phrase || front_bytes != SNT_FRONT_BYTES || model_bytes != SNT_MODEL_BYTES) {
        return send_error(0, nonce, "embedded model or phrase contract mismatch");
    }

    char begin[1024];
    const uint32_t expected_samples = (uint32_t)phrase->expected_frames * 256U;
    int begin_len = snprintf(
        begin, sizeof(begin),
        "{\"nonce\":\"%s\",\"sample_rate\":%u,\"channels\":1,"
        "\"bits_per_sample\":16,\"expected_samples\":%" PRIu32 ","
        "\"input_ids_sha256\":\"%s\",\"front_sha256\":\"%s\","
        "\"model_sha256\":\"%s\",\"firmware_commit\":\"%s\","
        "\"phrase\":\"%s\","
        "\"boot_id\":\"%s\",\"reset_reason\":%d,"
        "\"arena_bytes\":%u,\"kernel_path\":\"%s\","
        "\"duration_override\":false}",
        nonce, SNT_SAMPLE_RATE, expected_samples, phrase->ids_sha256,
        SNT_FRONT_SHA256, SNT_MODEL_SHA256, FIRMWARE_COMMIT, phrase->text,
        boot_id, (int)esp_reset_reason(), SNT_ARENA_BYTES, SNT_KERNEL_PATH);
    if (begin_len < 0 || begin_len >= (int)sizeof(begin)) return -1;

    serial_sink_t sink = {.seq = 0, .failed = 0};
    if (write_frame(FRAME_BEGIN, sink.seq++, begin, (uint32_t)begin_len) != 0) return -1;

    snt_run_metrics_t metrics;
    const snt_run_result_t rc = snt_run_phrase(
        phrase, serial_pcm_callback, &sink, &metrics, portMAX_DELAY);
    if (rc != SNT_RUN_OK || sink.failed) {
        return send_error(sink.seq, nonce, rc == SNT_RUN_CONTRACT_MISMATCH
                                               ? "demo duration contract mismatch"
                                               : "synthesis or serial stream failed");
    }

    char end[768];
    int end_len = snprintf(
        end, sizeof(end),
        "{\"nonce\":\"%s\",\"frames\":%d,\"samples\":%d,"
        "\"elapsed_us\":%" PRId64 ",\"audio_ms\":%.3f,\"rtf\":%.6f,"
        "\"pcm_crc32\":%" PRIu32 ",\"internal_free_before\":%zu,"
        "\"internal_free_after\":%zu,\"psram_free_before\":%zu,"
        "\"psram_free_after\":%zu,\"arena_peak\":%zu}",
        nonce, metrics.frames, metrics.samples, metrics.elapsed_us,
        metrics.audio_ms, metrics.rtf, metrics.pcm_crc32,
        metrics.internal_free_before, metrics.internal_free_after,
        metrics.psram_free_before, metrics.psram_free_after,
        metrics.arena_peak);
    if (end_len < 0 || end_len >= (int)sizeof(end)) return -1;
    return write_frame(FRAME_END, sink.seq++, end, (uint32_t)end_len);
}

static bool parse_serial_command(char *command, char nonce[17],
                                 size_t *phrase_index)
{
    char *save = NULL;
    const char *verb = strtok_r(command, " \t\r\n", &save);
    const char *nonce_token = strtok_r(NULL, " \t\r\n", &save);
    const char *phrase_token = strtok_r(NULL, " \t\r\n", &save);
    const char *extra = strtok_r(NULL, " \t\r\n", &save);
    if (!verb || strcmp(verb, "S") != 0 || !nonce_token || extra ||
        strlen(nonce_token) != 16 ||
        strspn(nonce_token, "0123456789abcdefABCDEF") != 16) {
        return false;
    }

    size_t selected = 0;
    if (phrase_token) {
        char *end = NULL;
        const unsigned long parsed = strtoul(phrase_token, &end, 10);
        if (!end || *end != '\0' || parsed >= snt_phrase_count()) return false;
        selected = (size_t)parsed;
    }
    memcpy(nonce, nonce_token, 16);
    nonce[16] = '\0';
    *phrase_index = selected;
    return true;
}

void app_main(void)
{
    setvbuf(stdin, NULL, _IONBF, 0);
    setvbuf(stdout, NULL, _IONBF, 0);

    const size_t psram_size = esp_psram_is_initialized() ? esp_psram_get_size() : 0;
    printf("SNT READY commit=%s psram=%zu arena=%u path=%s\n",
           FIRMWARE_COMMIT, psram_size, SNT_ARENA_BYTES, SNT_KERNEL_PATH);
    if (psram_size != 2U * 1024U * 1024U) {
        printf("SNT FATAL expected exactly 2097152 bytes Quad PSRAM\n");
        return;
    }

    snt_port_esp32s3_start_worker();
    snt_runtime_init();
    if (!s_synth_mutex) {
        printf("SNT FATAL failed to create synthesis mutex\n");
        return;
    }

    const esp_err_t web_rc = snt_web_start();
    if (web_rc == ESP_OK) {
        printf("SNT AP ssid=%s password=%s url=%s\n",
               SNT_AP_SSID, SNT_AP_PASSWORD, SNT_AP_URL);
    } else {
        printf("SNT WEB unavailable rc=%s; serial checkpoint remains active\n",
               esp_err_to_name(web_rc));
    }

    char boot_id[17];
    snprintf(boot_id, sizeof(boot_id), "%08" PRIx32 "%08" PRIx32,
             esp_random(), esp_random());

    char command[64];
    for (;;) {
        if (fgets(command, sizeof(command), stdin) == NULL) {
            clearerr(stdin);
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        char nonce[17] = {0};
        size_t phrase_index = 0;
        if (!parse_serial_command(command, nonce, &phrase_index)) {
            printf("SNT ERROR expected: S <16-hex-nonce> [phrase-id 0-%zu]\n",
                   snt_phrase_count() - 1U);
            continue;
        }
        esp_log_level_set("*", ESP_LOG_NONE);
        const int rc = run_demo(nonce, boot_id, phrase_index);
        esp_log_level_set("*", ESP_LOG_ERROR);
        if (rc != 0) printf("SNT ERROR stream write failed rc=%d\n", rc);
        else printf("SNT READY nonce=%s\n", nonce);
    }
}
