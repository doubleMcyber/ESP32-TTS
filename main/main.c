#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_psram.h"
#include "esp_random.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "snt_tts.h"

#define ARENA_BYTES (160U * 1024U)
#define SAMPLE_RATE 22050U
#define FRAME_VERSION 1U
#define FRAME_BEGIN 1U
#define FRAME_PCM 2U
#define FRAME_END 3U
#define FRAME_ERROR 4U
#define MAX_PCM_BLOCK_SAMPLES 768

#define FRONT_SHA256 "921b1aea12a3c982ed0aacac2c3c13f2f627797f24203b6bd542c70a7a8964a8"
#define MODEL_SHA256 "e81c2c35572c58b9e94c218866d04acacb316441875ce82cea68bf87c58a7417"
#define IDS_SHA256 "da15059e144fc229dac2a88dd7eab0b0f27bd8c3c8da519c5acd69fe3b7d1f8a"

extern const unsigned char front_start[] asm("_binary_front_q8_bin_start");
extern const unsigned char front_end[] asm("_binary_front_q8_bin_end");
extern const unsigned char model_start[] asm("_binary_model_q8_bin_start");
extern const unsigned char model_end[] asm("_binary_model_q8_bin_end");
extern const unsigned char ids_start[] asm("_binary_e2e_ids_bin_start");
extern const unsigned char ids_end[] asm("_binary_e2e_ids_bin_end");
extern const unsigned char durs_start[] asm("_binary_e2e_durs_bin_start");
extern const unsigned char durs_end[] asm("_binary_e2e_durs_bin_end");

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
    uint32_t seq;
    uint32_t pcm_crc32;
    uint32_t samples;
    int failed;
} pcm_sink_t;

static uint8_t s_arena[ARENA_BYTES] __attribute__((aligned(16)));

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

static int write_frame(uint8_t type, uint32_t seq, const void *payload, uint32_t payload_len)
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

static int pcm_callback(const float *pcm, int n_samples, void *user)
{
    pcm_sink_t *sink = (pcm_sink_t *)user;
    int16_t block[MAX_PCM_BLOCK_SAMPLES];
    if (n_samples < 0 || n_samples > MAX_PCM_BLOCK_SAMPLES) {
        sink->failed = 1;
        return 1;
    }
    for (int i = 0; i < n_samples; ++i) {
        long value = lrintf(pcm[i] * 32767.0f);
        if (value > 32767) value = 32767;
        if (value < -32768) value = -32768;
        block[i] = (int16_t)value;
    }
    uint32_t bytes = (uint32_t)n_samples * sizeof(block[0]);
    sink->pcm_crc32 = crc32_update(sink->pcm_crc32, block, bytes);
    sink->samples += (uint32_t)n_samples;
    if (write_frame(FRAME_PCM, sink->seq++, block, bytes) != 0) {
        sink->failed = 1;
        return 1;
    }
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

static int send_error(uint32_t seq, const char *nonce, const char *message)
{
    char json[384];
    int n = snprintf(json, sizeof(json),
                     "{\"nonce\":\"%s\",\"error\":\"%s\"}", nonce, message);
    if (n < 0 || n >= (int)sizeof(json)) return -1;
    return write_frame(FRAME_ERROR, seq, json, (uint32_t)n);
}

static int run_golden(const char *nonce, const char *boot_id)
{
    const size_t front_bytes = (size_t)(front_end - front_start);
    const size_t model_bytes = (size_t)(model_end - model_start);
    const size_t ids_bytes = (size_t)(ids_end - ids_start);
    const size_t durs_bytes = (size_t)(durs_end - durs_start);
    if (front_bytes != 280288 || model_bytes != 399544 || ids_bytes != 320 || durs_bytes != 320) {
        return send_error(0, nonce, "embedded fixture size mismatch");
    }

    const int32_t *ids = (const int32_t *)ids_start;
    const int32_t *durs = (const int32_t *)durs_start;
    const int n_ids = (int)(ids_bytes / sizeof(ids[0]));
    uint32_t expected_frames = 0;
    for (int i = 0; i < n_ids; ++i) expected_frames += (uint32_t)durs[i];
    const uint32_t expected_samples = expected_frames * 256U;

    const size_t internal_before = internal_free();
    const size_t psram_before = psram_free();
    char begin[1024];
    int begin_len = snprintf(
        begin, sizeof(begin),
        "{\"nonce\":\"%s\",\"sample_rate\":%u,\"channels\":1,"
        "\"bits_per_sample\":16,\"expected_samples\":%" PRIu32 ","
        "\"input_ids_sha256\":\"%s\",\"front_sha256\":\"%s\","
        "\"model_sha256\":\"%s\",\"firmware_commit\":\"%s\","
        "\"boot_id\":\"%s\",\"reset_reason\":%d,"
        "\"arena_bytes\":%u,\"kernel_path\":\"simd-dualcore\","
        "\"duration_override\":true}",
        nonce, SAMPLE_RATE, expected_samples, IDS_SHA256, FRONT_SHA256,
        MODEL_SHA256, FIRMWARE_COMMIT, boot_id, (int)esp_reset_reason(), ARENA_BYTES);
    if (begin_len < 0 || begin_len >= (int)sizeof(begin)) return -1;

    pcm_sink_t sink = {.seq = 0, .pcm_crc32 = 0, .samples = 0, .failed = 0};
    if (write_frame(FRAME_BEGIN, sink.seq++, begin, (uint32_t)begin_len) != 0) return -1;

    snt_config config = {
        .front_blob = front_start,
        .dec_blob = model_start,
        .arena = s_arena,
        .arena_size = sizeof(s_arena),
        .dur_override = durs,
    };
    snt_stats stats = {0};
    int rc = snt_synthesize(&config, ids, n_ids, pcm_callback, &sink, &stats);
    const size_t internal_after = internal_free();
    const size_t psram_after = psram_free();
    if (rc != 0 || sink.failed) return send_error(sink.seq, nonce, "synthesis or serial stream failed");

    const double audio_ms = (double)stats.samples * 1000.0 / SAMPLE_RATE;
    const double rtf = audio_ms > 0.0 ? (double)stats.elapsed_us / (audio_ms * 1000.0) : 0.0;
    char end[768];
    int end_len = snprintf(
        end, sizeof(end),
        "{\"nonce\":\"%s\",\"frames\":%d,\"samples\":%d,"
        "\"elapsed_us\":%" PRId64 ",\"audio_ms\":%.3f,\"rtf\":%.6f,"
        "\"pcm_crc32\":%" PRIu32 ",\"internal_free_before\":%zu,"
        "\"internal_free_after\":%zu,\"psram_free_before\":%zu,"
        "\"psram_free_after\":%zu,\"arena_peak\":%zu}",
        nonce, stats.frames, stats.samples, stats.elapsed_us, audio_ms, rtf,
        sink.pcm_crc32, internal_before, internal_after, psram_before, psram_after,
        stats.arena_peak);
    if (end_len < 0 || end_len >= (int)sizeof(end)) return -1;
    return write_frame(FRAME_END, sink.seq++, end, (uint32_t)end_len);
}

void app_main(void)
{
    setvbuf(stdin, NULL, _IONBF, 0);
    setvbuf(stdout, NULL, _IONBF, 0);

    const size_t psram_size = esp_psram_is_initialized() ? esp_psram_get_size() : 0;
    printf("SNT READY commit=%s psram=%zu arena=%u path=simd-dualcore\n",
           FIRMWARE_COMMIT, psram_size, ARENA_BYTES);
    if (psram_size != 2U * 1024U * 1024U) {
        printf("SNT FATAL expected exactly 2097152 bytes Quad PSRAM\n");
        return;
    }

    snt_port_esp32s3_start_worker();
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
        if (sscanf(command, "S %16[0-9a-fA-F]", nonce) != 1 || strlen(nonce) != 16) {
            printf("SNT ERROR expected: S <16-hex-nonce>\n");
            continue;
        }
        esp_log_level_set("*", ESP_LOG_NONE);
        int rc = run_golden(nonce, boot_id);
        esp_log_level_set("*", ESP_LOG_ERROR);
        if (rc != 0) printf("SNT ERROR stream write failed rc=%d\n", rc);
        else printf("SNT READY nonce=%s\n", nonce);
    }
}
