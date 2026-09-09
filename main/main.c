#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "app.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_heap_caps.h"
#ifdef CONFIG_HEAP_TASK_TRACKING
#include "esp_heap_task_info.h"
#endif
#include "esp_log.h"
#include "esp_psram.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "g2p/esp_g2p.h"
#include "hq_acoustic.h"
#include "hq_fargan.h"
#include "model/front_q8_meta.h"
#include "model/hq_manifest.h"
#include "snt_kristin_q8.h"
#include "snt_tts.h"
#include "spectral_probe.h"
#include "text_input.h"
#include "web.h"

_Static_assert((int)HQ_FARGAN_CALLBACK != (int)HQ_ACOUSTIC_FRAME_LIMIT,
               "HQ callback error collides with acoustic frame limit");

#define FRAME_VERSION 1U
#define FRAME_BEGIN 1U
#define FRAME_PCM 2U
#define FRAME_END 3U
#define FRAME_ERROR 4U
#define FRAME_STAGE 5U
#define SERIAL_TX_CHUNK_BYTES 512U
#define SERIAL_FRAME_TIMEOUT_MS 2000U

extern const unsigned char front_start[] asm("_binary_front_q8_bin_start");
extern const unsigned char front_end[] asm("_binary_front_q8_bin_end");
extern const unsigned char model_start[] asm("_binary_model_q8_bin_start");
extern const unsigned char model_end[] asm("_binary_model_q8_bin_end");
extern const unsigned char kristin_front_start[]
    asm("_binary_front_f32_bin_start");
extern const unsigned char kristin_front_end[]
    asm("_binary_front_f32_bin_end");
extern const unsigned char kristin_meta_start[]
    asm("_binary_meta_q8_bin_start");
extern const unsigned char kristin_meta_end[]
    asm("_binary_meta_q8_bin_end");
extern const unsigned char kristin_weights_start[]
    asm("_binary_weights_q8_bin_start");
extern const unsigned char kristin_weights_end[]
    asm("_binary_weights_q8_bin_end");
extern const unsigned char hq_vocoder_weights_start[]
    asm("_binary_hq_vocoder_weights_q8_bin_start");
extern const unsigned char hq_vocoder_weights_end[]
    asm("_binary_hq_vocoder_weights_q8_bin_end");
extern const unsigned char hq_vocoder_params_start[]
    asm("_binary_hq_vocoder_params_f32_bin_start");
extern const unsigned char hq_vocoder_params_end[]
    asm("_binary_hq_vocoder_params_f32_bin_end");
extern const unsigned char hq_acoustic_weights_start[]
    asm("_binary_hq_acoustic_weights_q8_bin_start");
extern const unsigned char hq_acoustic_weights_end[]
    asm("_binary_hq_acoustic_weights_q8_bin_end");
extern const unsigned char hq_acoustic_params_start[]
    asm("_binary_hq_acoustic_params_f32_bin_start");
extern const unsigned char hq_acoustic_params_end[]
    asm("_binary_hq_acoustic_params_f32_bin_end");
extern const unsigned char hq_tanh_lut_start[]
    asm("_binary_hq_tanh_lut_f32_bin_start");
extern const unsigned char hq_tanh_lut_end[]
    asm("_binary_hq_tanh_lut_f32_bin_end");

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
    const char *nonce;
} serial_sink_t;

static uint8_t s_arena[SNT_ARENA_BYTES] __attribute__((aligned(16)));
static SemaphoreHandle_t s_synth_mutex;
static snt_kristin_q8_model s_kristin;
static bool s_kristin_ready;
static hq_acoustic_model s_hq_acoustic;
static hq_fargan_model s_hq_fargan;
static bool s_hq_ready;

#ifdef CONFIG_HEAP_TASK_TRACKING
void snt_heap_checkpoint(const char *phase, const char *nonce)
{
    TaskHandle_t current = xTaskGetCurrentTaskHandle();
    heap_task_totals_t total = {.task = current};
    size_t count = 1;
    heap_task_info_params_t params = {
        .caps = {MALLOC_CAP_INTERNAL, MALLOC_CAP_SPIRAM},
        .mask = {MALLOC_CAP_INTERNAL, MALLOC_CAP_SPIRAM},
        .totals = &total,
        .num_totals = &count,
        .max_totals = 1,
    };
    (void)heap_caps_get_per_task_info(&params);
    flockfile(stdout);
    printf("SNT TASK_HEAP task=%s phase=%s nonce=%s "
           "internal_bytes=%zu internal_blocks=%zu "
           "psram_bytes=%zu psram_blocks=%zu\n",
           pcTaskGetName(current), phase, nonce, total.size[0], total.count[0],
           total.size[1], total.count[1]);
    fflush(stdout);
    (void)fsync(fileno(stdout));
    funlockfile(stdout);
}
#endif

static size_t align16_size(size_t value)
{
    return (value + 15U) & ~(size_t)15U;
}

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

static TickType_t serial_tx_ticks_left(int64_t deadline_us)
{
    const int64_t remaining_us = deadline_us - esp_timer_get_time();
    if (remaining_us <= 0) return 0;
    TickType_t ticks = pdMS_TO_TICKS((uint64_t)(remaining_us + 999) / 1000U);
    return ticks > 0 ? ticks : 1;
}

static int write_all(const void *data, size_t size, int64_t deadline_us)
{
    const uint8_t *cursor = data;
    while (size > 0) {
        const size_t chunk = size < SERIAL_TX_CHUNK_BYTES
                                 ? size : SERIAL_TX_CHUNK_BYTES;
        const TickType_t ticks = serial_tx_ticks_left(deadline_us);
        if (ticks == 0) return -1;
        const int written = usb_serial_jtag_write_bytes(cursor, chunk, ticks);
        if (written <= 0 || (size_t)written > chunk) return -1;
        cursor += (size_t)written;
        size -= (size_t)written;
    }
    return 0;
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
    int result = -1;
    flockfile(stdout);
    if (fflush(stdout) != 0) goto done;
    const int64_t deadline_us = esp_timer_get_time() +
                                (int64_t)SERIAL_FRAME_TIMEOUT_MS * 1000;
    if (write_all(&header, sizeof(header), deadline_us) != 0) goto done;
    if (payload_len && write_all(payload, payload_len, deadline_us) != 0)
        goto done;
    const TickType_t ticks = serial_tx_ticks_left(deadline_us);
    if (ticks > 0 && usb_serial_jtag_wait_tx_done(ticks) == ESP_OK) result = 0;
done:
    funlockfile(stdout);
    return result;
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
    if (!s_kristin_ready &&
        (size_t)(kristin_front_end - kristin_front_start) ==
            SNT_KRISTIN_FRONT_BYTES &&
        (size_t)(kristin_meta_end - kristin_meta_start) ==
            SNT_KRISTIN_META_BYTES &&
        (size_t)(kristin_weights_end - kristin_weights_start) ==
            SNT_KRISTIN_WEIGHT_BYTES) {
        s_kristin_ready = snt_kristin_q8_init(
            &s_kristin, kristin_front_start, SNT_KRISTIN_FRONT_BYTES,
            kristin_meta_start, SNT_KRISTIN_META_BYTES,
            (const int8_t *)kristin_weights_start,
            SNT_KRISTIN_WEIGHT_BYTES) == SNT_KRISTIN_Q8_OK;
    }
    if (!s_hq_ready &&
        hq_acoustic_init(&s_hq_acoustic, hq_acoustic_weights_start,
                         hq_acoustic_weights_end - hq_acoustic_weights_start,
                         hq_acoustic_params_start,
                         hq_acoustic_params_end - hq_acoustic_params_start) == 0 &&
        hq_fargan_init(&s_hq_fargan, hq_vocoder_weights_start,
                       hq_vocoder_weights_end - hq_vocoder_weights_start,
                       hq_vocoder_params_start,
                       hq_vocoder_params_end - hq_vocoder_params_start) == 0 &&
        hq_fargan_set_tanh_lut(
            &s_hq_fargan, hq_tanh_lut_start,
            hq_tanh_lut_end - hq_tanh_lut_start) == 0 &&
        hq_fargan_cache_float_weights(&s_hq_fargan, s_arena,
                                      sizeof(s_arena)) == 0) {
        s_hq_ready = true;
    }
}

#ifdef SNT_SPECTRAL_PROBE
static int run_spectral_probe_locked(void)
{
    if (xSemaphoreTake(s_synth_mutex, portMAX_DELAY) != pdTRUE) return -1;
    const int rc = snt_spectral_probe_run(s_arena, sizeof(s_arena));
    xSemaphoreGive(s_synth_mutex);
    return rc;
}
#endif

static bool input_ids_valid(const int32_t *ids, int id_count)
{
    if (!ids || id_count <= 0 || id_count > FRONT_DUR_MAX_TOKENS) return false;
    for (int i = 0; i < id_count; ++i)
        if (ids[i] < 0 || ids[i] >= FRONT_AC_VOCAB) return false;
    return true;
}

static snt_run_result_t run_ids(const int32_t *ids,
                                int id_count,
                                int max_frames,
                                int expected_frames,
                                snt_pcm16_cb callback,
                                void *user,
                                snt_run_metrics_t *metrics,
                                TickType_t wait_ticks)
{
    if (!callback || !metrics || !s_synth_mutex) return SNT_RUN_FAILED;
    if (!input_ids_valid(ids, id_count)) return SNT_RUN_INVALID_INPUT;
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
        .max_frames = max_frames,
    };
    snt_stats stats = {0};
    const int rc = snt_synthesize(&config, ids, id_count,
                                  float_pcm_callback, &sink, &stats);

    metrics->internal_free_after = internal_free();
    metrics->psram_free_after = psram_free();
    metrics->frames = stats.frames;
    metrics->samples = stats.samples;
    metrics->sample_rate = SNT_SAMPLE_RATE;
    metrics->elapsed_us = stats.elapsed_us;
    metrics->audio_ms = (double)stats.samples * 1000.0 / SNT_SAMPLE_RATE;
    metrics->rtf = metrics->audio_ms > 0.0
                       ? (double)stats.elapsed_us / (metrics->audio_ms * 1000.0)
                       : 0.0;
    metrics->pcm_crc32 = sink.pcm_crc32;
    metrics->arena_peak = stats.arena_peak;

    snt_run_result_t result = SNT_RUN_OK;
    if (rc == SNT_ERR_FRAME_LIMIT) {
        result = SNT_RUN_FRAME_LIMIT;
    } else if (rc == SNT_ERR_INVALID_INPUT) {
        result = SNT_RUN_INVALID_INPUT;
    } else if (rc != SNT_OK || sink.failed ||
               sink.samples != (uint32_t)stats.samples) {
        result = SNT_RUN_FAILED;
    } else if (expected_frames > 0 &&
               (stats.frames != expected_frames ||
                stats.samples != expected_frames * 256)) {
        result = SNT_RUN_CONTRACT_MISMATCH;
    }
    xSemaphoreGive(s_synth_mutex);
    return result;
}

snt_run_result_t snt_run_ids_kristin(const int32_t *ids,
                                     int id_count,
                                     int max_frames,
                                     snt_pcm16_cb callback,
                                     void *user,
                                     snt_run_metrics_t *metrics,
                                     TickType_t wait_ticks)
{
    size_t workspace_bytes;
    void *workspace;
    snt_kristin_q8_stats stats = {0};
    runtime_sink_t sink;
    int rc;
    int64_t start_us;
    if (max_frames <= 0 || max_frames > SNT_LEGACY_MAX_FRAMES)
        return SNT_RUN_INVALID_INPUT;
    if (!callback || !metrics || !s_synth_mutex || !s_kristin_ready ||
        !ids || id_count <= 0 || id_count > s_kristin.front.d_max_tokens)
        return SNT_RUN_INVALID_INPUT;
    for (int i = 0; i < id_count; ++i)
        if (ids[i] < 0 || ids[i] >= s_kristin.front.d_vocab ||
            ids[i] >= s_kristin.front.a_vocab)
            return SNT_RUN_INVALID_INPUT;
    if (xSemaphoreTake(s_synth_mutex, wait_ticks) != pdTRUE)
        return SNT_RUN_BUSY;

    memset(metrics, 0, sizeof(*metrics));
    metrics->internal_free_before = internal_free();
    metrics->psram_free_before = psram_free();
    workspace_bytes = snt_kristin_q8_workspace_bytes(
        &s_kristin, id_count, max_frames);
    workspace = heap_caps_malloc(workspace_bytes,
                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!workspace) {
        metrics->internal_free_after = internal_free();
        metrics->psram_free_after = psram_free();
        xSemaphoreGive(s_synth_mutex);
        return SNT_RUN_FAILED;
    }
    sink = (runtime_sink_t){
        .callback = callback,
        .user = user,
    };
    start_us = esp_timer_get_time();
    rc = snt_kristin_q8_synthesize(
        &s_kristin, ids, id_count, 1.08f, max_frames,
        float_pcm_callback, &sink, workspace, workspace_bytes, &stats);
    metrics->elapsed_us = esp_timer_get_time() - start_us;
    heap_caps_free(workspace);
    metrics->internal_free_after = internal_free();
    metrics->psram_free_after = psram_free();
    metrics->frames = stats.frames;
    metrics->samples = stats.samples;
    metrics->sample_rate = SNT_SAMPLE_RATE;
    metrics->audio_ms = (double)stats.samples * 1000.0 / SNT_SAMPLE_RATE;
    metrics->rtf = metrics->audio_ms > 0.0
                       ? (double)metrics->elapsed_us /
                             (metrics->audio_ms * 1000.0)
                       : 0.0;
    metrics->pcm_crc32 = sink.pcm_crc32;
    metrics->arena_peak = stats.workspace_peak;
    xSemaphoreGive(s_synth_mutex);
    if (rc == SNT_KRISTIN_Q8_FRAME_LIMIT) return SNT_RUN_FRAME_LIMIT;
    if (rc == SNT_KRISTIN_Q8_INVALID) return SNT_RUN_INVALID_INPUT;
    if (rc != SNT_KRISTIN_Q8_OK || sink.failed ||
        sink.samples != (uint32_t)stats.samples)
        return SNT_RUN_FAILED;
    return SNT_RUN_OK;
}

static snt_run_result_t run_ids_hq(const int32_t *ids, int id_count,
                                   int max_frames, snt_pcm16_cb callback,
                                   void *user,
                                   snt_hq_stage_cb stage_callback,
                                   void *stage_user, bool progressive,
                                   snt_run_metrics_t *metrics,
                                   TickType_t wait_ticks)
{
    if (!callback || !metrics || !s_synth_mutex || !s_hq_ready || !ids ||
        id_count <= 0 || id_count > 80 || max_frames <= 0 ||
        max_frames > SNT_HQ_MAX_FRAMES)
        return SNT_RUN_INVALID_INPUT;
    for (int i = 0; i < id_count; ++i)
        if ((unsigned)ids[i] >= HQ_ACOUSTIC_VOCAB) return SNT_RUN_INVALID_INPUT;
    if (xSemaphoreTake(s_synth_mutex, wait_ticks) != pdTRUE) return SNT_RUN_BUSY;

    memset(metrics, 0, sizeof(*metrics));
    metrics->internal_free_before = internal_free();
    metrics->psram_free_before = psram_free();
    const size_t acoustic_bytes = align16_size(
        hq_acoustic_workspace_bytes(id_count, max_frames));
    const size_t feature_bytes = align16_size(
        (size_t)max_frames * HQ_ACOUSTIC_CHANNELS * sizeof(float));
    const size_t vocoder_bytes = align16_size(hq_fargan_workspace_bytes());
    const size_t audio_bytes = align16_size(
        (size_t)max_frames * HQ_FARGAN_FRAME_SAMPLES * sizeof(float));
#ifdef SNT_HQ_ACOUSTIC_SRAM
    const bool acoustic_in_arena = acoustic_bytes <= sizeof(s_arena);
#else
    const bool acoustic_in_arena = false;
#endif
    const size_t total_bytes = (acoustic_in_arena ? 0 : acoustic_bytes) +
                               feature_bytes + vocoder_bytes + audio_bytes;
    uint8_t *allocation = heap_caps_aligned_alloc(
        16, total_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!allocation) {
        metrics->internal_free_after = internal_free();
        metrics->psram_free_after = psram_free();
        xSemaphoreGive(s_synth_mutex);
        return SNT_RUN_FAILED;
    }
    const size_t acoustic_offset = acoustic_in_arena ? 0 : acoustic_bytes;
    void *acoustic_workspace = acoustic_in_arena ? (void *)s_arena : allocation;
    float *features = (float *)(allocation + acoustic_offset);
    void *vocoder_workspace = allocation + acoustic_offset + feature_bytes;
    float *audio = (float *)(allocation + acoustic_offset + feature_bytes +
                             vocoder_bytes);
    int32_t durations[80];
    int frames = 0;
    size_t cached_bytes = 0;
    runtime_sink_t sink = {.callback = callback, .user = user};
    const int64_t start_us = esp_timer_get_time();
    int rc = hq_acoustic_predict(&s_hq_acoustic, ids, id_count, 80, max_frames,
                                 durations, features, &frames,
                                 acoustic_workspace, acoustic_bytes);
    const int64_t acoustic_end_us = esp_timer_get_time();
    printf("SNT HQ_STAGE acoustic_us=%" PRId64 " frames=%d\n",
           acoustic_end_us - start_us, frames);
    if (rc == HQ_ACOUSTIC_OK) {
        /* Acoustic SRAM and legacy synthesis share s_arena; rebuild before use. */
        rc = hq_fargan_cache_float_weights(&s_hq_fargan, s_arena,
                                            sizeof(s_arena));
        if (rc == HQ_FARGAN_OK) {
#ifdef SNT_HQ_FARGAN_Q8_TILE
            /* The arena reserves cache storage and reusable SIMD staging. */
            cached_bytes = sizeof(s_arena);
#elif defined(SNT_HQ_FARGAN_FLOAT_CACHE_LIMIT)
            cached_bytes = SNT_HQ_FARGAN_FLOAT_CACHE_LIMIT;
#else
            cached_bytes = HQ_FARGAN_FLOAT_CACHE_BYTES;
#endif
            if (stage_callback &&
                stage_callback(frames, frames * HQ_FARGAN_FRAME_SAMPLES,
                               acoustic_end_us - start_us, stage_user) != 0) {
                rc = HQ_FARGAN_CALLBACK;
            } else if (progressive) {
                rc = hq_fargan_synthesize_streaming(
                    &s_hq_fargan, features, frames, audio,
                    (size_t)frames * HQ_FARGAN_FRAME_SAMPLES,
                    float_pcm_callback, &sink,
                    vocoder_workspace, vocoder_bytes);
            } else {
                rc = hq_fargan_synthesize(
                    &s_hq_fargan, features, frames, audio,
                    (size_t)frames * HQ_FARGAN_FRAME_SAMPLES,
                    vocoder_workspace, vocoder_bytes);
            }
        }
    }
    const int64_t vocoder_end_us = esp_timer_get_time();
    printf("SNT HQ_STAGE vocoder_us=%" PRId64 " rc=%d\n",
           vocoder_end_us - acoustic_end_us, rc);
    if (rc == HQ_FARGAN_OK && !progressive) {
        const int samples = frames * HQ_FARGAN_FRAME_SAMPLES;
        for (int at = 0; at < samples && !sink.failed;
             at += SNT_MAX_PCM_BLOCK_SAMPLES) {
            int count = samples - at;
            if (count > SNT_MAX_PCM_BLOCK_SAMPLES) count = SNT_MAX_PCM_BLOCK_SAMPLES;
            float_pcm_callback(audio + at, count, &sink);
        }
    }
    metrics->elapsed_us = esp_timer_get_time() - start_us;
    metrics->frames = frames;
    metrics->samples = (int)sink.samples;
    metrics->sample_rate = SNT_HQ_SAMPLE_RATE;
    metrics->audio_ms = (double)sink.samples * 1000.0 / SNT_HQ_SAMPLE_RATE;
    metrics->rtf = metrics->audio_ms > 0.0
                       ? (double)metrics->elapsed_us /
                             (metrics->audio_ms * 1000.0)
                       : 0.0;
    metrics->pcm_crc32 = sink.pcm_crc32;
    metrics->arena_peak = cached_bytes;
    metrics->internal_cache_bytes = cached_bytes;
    metrics->workspace_bytes = total_bytes;
    heap_caps_free(allocation);
    metrics->internal_free_after = internal_free();
    metrics->psram_free_after = psram_free();
    xSemaphoreGive(s_synth_mutex);
    if (rc == HQ_ACOUSTIC_FRAME_LIMIT) return SNT_RUN_FRAME_LIMIT;
    if (rc == HQ_ACOUSTIC_INVALID || rc == HQ_FARGAN_INVALID)
        return SNT_RUN_INVALID_INPUT;
    if (rc != HQ_FARGAN_OK || sink.failed ||
        sink.samples != (uint32_t)frames * HQ_FARGAN_FRAME_SAMPLES)
        return SNT_RUN_FAILED;
    return SNT_RUN_OK;
}

snt_run_result_t snt_run_ids_hq(const int32_t *ids, int id_count,
                                int max_frames, snt_pcm16_cb callback,
                                void *user, snt_run_metrics_t *metrics,
                                TickType_t wait_ticks)
{
    return run_ids_hq(ids, id_count, max_frames, callback, user,
                      NULL, NULL, false, metrics, wait_ticks);
}

snt_run_result_t snt_run_ids_hq_progressive(
    const int32_t *ids, int id_count, int max_frames,
    snt_pcm16_cb callback, void *user,
    snt_hq_stage_cb stage_callback, void *stage_user,
    snt_run_metrics_t *metrics, TickType_t wait_ticks)
{
    return run_ids_hq(ids, id_count, max_frames, callback, user,
                      stage_callback, stage_user, true, metrics, wait_ticks);
}

snt_run_result_t snt_run_ids(const int32_t *ids,
                             int id_count,
                             int max_frames,
                             snt_pcm16_cb callback,
                             void *user,
                             snt_run_metrics_t *metrics,
                             TickType_t wait_ticks)
{
    if (max_frames <= 0 || max_frames > SNT_LEGACY_MAX_FRAMES)
        return SNT_RUN_INVALID_INPUT;
    return run_ids(ids, id_count, max_frames, 0, callback, user, metrics,
                   wait_ticks);
}

snt_run_result_t snt_run_phrase(const snt_phrase_t *phrase,
                                snt_pcm16_cb callback,
                                void *user,
                                snt_run_metrics_t *metrics,
                                TickType_t wait_ticks)
{
    if (!phrase) return SNT_RUN_FAILED;
    return run_ids(phrase->ids, phrase->id_count, 0, phrase->expected_frames,
                   callback, user, metrics, wait_ticks);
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

static int serial_hq_stage_callback(int frames, int samples,
                                    int64_t elapsed_us, void *user)
{
    serial_sink_t *sink = (serial_sink_t *)user;
    char json[192];
    int n = snprintf(json, sizeof(json),
                     "{\"nonce\":\"%s\",\"stage\":\"acoustic_complete\","
                     "\"frames\":%d,\"samples\":%d,\"elapsed_us\":%" PRId64 "}",
                     sink->nonce, frames, samples, elapsed_us);
    if (n < 0 || n >= (int)sizeof(json) ||
        write_frame(FRAME_STAGE, sink->seq++, json, (uint32_t)n) != 0) {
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

static int run_hq_text_demo(const char *nonce, const char *boot_id,
                            const char *text)
{
    if (!snt_printable_ascii(text, strlen(text)))
        return send_error(0, nonce, "expected 1-96 printable ASCII bytes");
    char escaped_text[SNT_TEXT_MAX_BYTES * 2U + 1U];
    if (!snt_json_escape_ascii(text, escaped_text, sizeof(escaped_text)))
        return send_error(0, nonce, "invalid HQ text");
    int raw_ids[80];
    int32_t ids[80];
    const int id_count = esp_g2p_text_to_kokoro_ids(text, raw_ids, 80);
    if (id_count <= 0) return send_error(0, nonce, "HQ phonemization failed");
    for (int i = 0; i < id_count; ++i) ids[i] = raw_ids[i];
    printf("SNT HQ_IDS");
    for (int i = 0; i < id_count; ++i) printf(" %" PRId32, ids[i]);
    printf("\n");

    char begin[1536];
    int begin_len = snprintf(
        begin, sizeof(begin),
        "{\"nonce\":\"%s\",\"sample_rate\":%u,\"channels\":1,"
        "\"bits_per_sample\":16,\"expected_samples\":0,"
        "\"progressive_pcm\":true,"
        "\"id_count\":%d,\"firmware_commit\":\"%s\","
        "\"phrase\":\"%s\",\"boot_id\":\"%s\",\"reset_reason\":%d,"
        "\"kernel_path\":\"%s\",\"acoustic_weights_sha256\":\"%s\","
        "\"acoustic_params_sha256\":\"%s\",\"vocoder_weights_sha256\":\"%s\","
        "\"vocoder_params_sha256\":\"%s\",\"lut_sha256\":\"%s\"}",
        nonce, SNT_HQ_SAMPLE_RATE, id_count, FIRMWARE_COMMIT, escaped_text, boot_id,
        (int)esp_reset_reason(), SNT_HQ_KERNEL_PATH,
        SNT_HQ_ACOUSTIC_WEIGHTS_SHA256, SNT_HQ_ACOUSTIC_PARAMS_SHA256,
        SNT_HQ_VOCODER_WEIGHTS_SHA256, SNT_HQ_VOCODER_PARAMS_SHA256,
        SNT_HQ_TANH_LUT_SHA256);
    if (begin_len < 0 || begin_len >= (int)sizeof(begin)) return -1;
    serial_sink_t sink = {.nonce = nonce};
    if (write_frame(FRAME_BEGIN, sink.seq++, begin, (uint32_t)begin_len) != 0)
        return -1;

    snt_run_metrics_t metrics;
    const snt_run_result_t rc = snt_run_ids_hq_progressive(
        ids, id_count, SNT_HQ_MAX_FRAMES, serial_pcm_callback, &sink,
        serial_hq_stage_callback, &sink, &metrics, portMAX_DELAY);
    if (rc != SNT_RUN_OK || sink.failed)
        return send_error(sink.seq, nonce,
                          rc == SNT_RUN_FRAME_LIMIT ? "HQ frame limit" :
                                                     "HQ synthesis failed");
    char end[768];
    int end_len = snprintf(
        end, sizeof(end),
        "{\"nonce\":\"%s\",\"id_count\":%d,\"frames\":%d,\"samples\":%d,"
        "\"elapsed_us\":%" PRId64 ",\"audio_ms\":%.3f,\"rtf\":%.6f,"
        "\"pcm_crc32\":%" PRIu32 ",\"internal_free_before\":%zu,"
        "\"internal_free_after\":%zu,\"psram_free_before\":%zu,"
        "\"psram_free_after\":%zu,\"arena_peak\":%zu,"
        "\"workspace_bytes\":%zu,\"internal_cache_bytes\":%zu}",
        nonce, id_count, metrics.frames, metrics.samples, metrics.elapsed_us,
        metrics.audio_ms, metrics.rtf, metrics.pcm_crc32,
        metrics.internal_free_before, metrics.internal_free_after,
        metrics.psram_free_before, metrics.psram_free_after,
        metrics.arena_peak, metrics.workspace_bytes, metrics.internal_cache_bytes);
    if (end_len < 0 || end_len >= (int)sizeof(end)) return -1;
    return write_frame(FRAME_END, sink.seq++, end, (uint32_t)end_len);
}

static int run_kristin_demo(const char *nonce, const char *boot_id)
{
    static const int32_t ids[] = {
        1,0,25,0,120,0,51,0,122,0,88,0,24,0,52,0,26,0,3,0,15,0,120,0,
        54,0,122,0,32,0,3,0,32,0,35,0,120,0,61,0,24,0,34,0,3,0,15,0,
        24,0,120,0,33,0,122,0,3,0,120,0,14,0,28,0,59,0,24,0,38,0,10,0,2
    };
    const size_t arena_bytes = snt_kristin_q8_workspace_bytes(
        &s_kristin, sizeof(ids) / sizeof(ids[0]), SNT_LEGACY_MAX_FRAMES);
    char begin[1024];
    int begin_len = snprintf(
        begin, sizeof(begin),
        "{\"nonce\":\"%s\",\"sample_rate\":%u,\"channels\":1,"
        "\"bits_per_sample\":16,\"expected_samples\":46848,"
        "\"input_ids_sha256\":\"e587d8577a32c4cfadb9fdf5fb160d7c8d184534a4a33dd67710ba420fab45ed\","
        "\"front_sha256\":\"%s\",\"model_sha256\":\"%s\","
        "\"firmware_commit\":\"%s\","
        "\"phrase\":\"Marlon bought 12 blue apples.\","
        "\"boot_id\":\"%s\",\"reset_reason\":%d,"
        "\"arena_bytes\":%zu,\"kernel_path\":\"%s\","
        "\"duration_override\":false}",
        nonce, SNT_SAMPLE_RATE, SNT_KRISTIN_FRONT_SHA256,
        SNT_KRISTIN_WEIGHT_SHA256, FIRMWARE_COMMIT, boot_id,
        (int)esp_reset_reason(), arena_bytes, SNT_KRISTIN_KERNEL_PATH);
    if (begin_len < 0 || begin_len >= (int)sizeof(begin)) return -1;

    serial_sink_t sink = {.seq = 0, .failed = 0};
    if (write_frame(FRAME_BEGIN, sink.seq++, begin, (uint32_t)begin_len) != 0)
        return -1;
    snt_run_metrics_t metrics;
    const snt_run_result_t rc = snt_run_ids_kristin(
        ids, sizeof(ids) / sizeof(ids[0]), SNT_LEGACY_MAX_FRAMES,
        serial_pcm_callback, &sink, &metrics, portMAX_DELAY);
    if (rc != SNT_RUN_OK || sink.failed)
        return send_error(sink.seq, nonce,
                          rc == SNT_RUN_FRAME_LIMIT
                              ? "Kristin duration exceeds frame limit"
                              : "Kristin synthesis or serial stream failed");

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
                                 size_t *phrase_index, bool *kristin)
{
    char *save = NULL;
    const char *verb = strtok_r(command, " \t\r\n", &save);
    const char *nonce_token = strtok_r(NULL, " \t\r\n", &save);
    const char *phrase_token = strtok_r(NULL, " \t\r\n", &save);
    const char *extra = strtok_r(NULL, " \t\r\n", &save);
    if (!verb || (strcmp(verb, "S") != 0 && strcmp(verb, "K") != 0) ||
        !nonce_token || extra ||
        strlen(nonce_token) != 16 ||
        strspn(nonce_token, "0123456789abcdefABCDEF") != 16) {
        return false;
    }

    size_t selected = 0;
    *kristin = strcmp(verb, "K") == 0;
    if (*kristin && phrase_token) return false;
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

static void serial_worker(void *argument)
{
    (void)argument;
    char boot_id[17];
    snprintf(boot_id, sizeof(boot_id), "%08" PRIx32 "%08" PRIx32,
             esp_random(), esp_random());

    snt_command_buffer command_buffer = {0};
    char *command = command_buffer.data;
    for (;;) {
        const int byte = fgetc(stdin);
        if (byte == EOF) {
            clearerr(stdin);
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        const int line = snt_command_feed(&command_buffer, (unsigned char)byte);
        if (line == 0) continue;
        if (line < 0) {
            printf("SNT ERROR command too long or contains NUL\n");
            continue;
        }
        if (command[0] == 'H' && command[1] == ' ' && strlen(command) > 19 &&
            command[18] == ' ') {
            char nonce[17];
            memcpy(nonce, command + 2, 16); nonce[16] = '\0';
            if (strspn(nonce, "0123456789abcdefABCDEF") == 16) {
                snt_heap_checkpoint("before", nonce);
                run_hq_text_demo(nonce, boot_id, command + 19);
                snt_heap_checkpoint("after", nonce);
                printf("SNT SERIAL stack_free_min=%u\n",
                       (unsigned)uxTaskGetStackHighWaterMark(NULL));
            }
            continue;
        }
#ifdef SNT_SPECTRAL_PROBE
        if (strcmp(command, "P") == 0) {
            if (run_spectral_probe_locked() != 0)
                printf("SNT ERROR spectral candidate hardware probe failed\n");
            continue;
        }
#endif
        char nonce[17] = {0};
        size_t phrase_index = 0;
        bool kristin = false;
        if (!parse_serial_command(command, nonce, &phrase_index, &kristin)) {
            printf("SNT ERROR expected: S <16-hex-nonce> [phrase-id 0-%zu] "
                   "or K <16-hex-nonce>\n",
                   snt_phrase_count() - 1U);
            continue;
        }
        snt_heap_checkpoint("before", nonce);
        esp_log_level_set("*", ESP_LOG_NONE);
        const int rc = kristin ? run_kristin_demo(nonce, boot_id)
                               : run_demo(nonce, boot_id, phrase_index);
        esp_log_level_set("*", ESP_LOG_ERROR);
        snt_heap_checkpoint("after", nonce);
        if (rc != 0) printf("SNT ERROR stream write failed rc=%d\n", rc);
        else printf("SNT READY nonce=%s\n", nonce);
    }
}

void app_main(void)
{
    usb_serial_jtag_driver_config_t usb_config = {
        .tx_buffer_size = 2048,
        .rx_buffer_size = 256,
    };
    if (usb_serial_jtag_driver_install(&usb_config) != ESP_OK) {
        printf("SNT FATAL failed to install USB Serial/JTAG driver\n");
        return;
    }
    usb_serial_jtag_vfs_use_driver();
    setvbuf(stdin, NULL, _IONBF, 0);
    setvbuf(stdout, NULL, _IONBF, 0);
    /* Preserve interior CR bytes for validation; the parser accepts CRLF. */
    usb_serial_jtag_vfs_set_rx_line_endings(ESP_LINE_ENDINGS_LF);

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
    /* SPIFFS/cache initialization must finish on this internal stack. */
    const esp_err_t web_rc = snt_web_start();
    if (web_rc == ESP_OK) {
        printf("SNT AP ssid=%s password=%s url=%s\n",
               SNT_AP_SSID, SNT_AP_PASSWORD, SNT_AP_URL);
    } else {
        printf("SNT WEB unavailable rc=%s; serial checkpoint remains active\n",
               esp_err_to_name(web_rc));
    }
#ifdef SNT_SPECTRAL_PROBE
    if (run_spectral_probe_locked() != 0) {
        printf("SNT FATAL spectral candidate hardware probe failed\n");
        return;
    }
#endif
    /* eSpeak's nested frames exceed app_main's 10 KiB stack. Keep the serial
     * frontend/inference path on the same stack budget as the HTTP worker. */
    if (xTaskCreatePinnedToCoreWithCaps(serial_worker, "snt-serial", SNT_WORKER_STACK_BYTES,
            NULL, tskIDLE_PRIORITY + 1, NULL, 0, MALLOC_CAP_SPIRAM) != pdPASS)
        printf("SNT FATAL failed to create serial worker\n");
}
