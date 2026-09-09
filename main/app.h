#ifndef ESP32_TTS_APP_H
#define ESP32_TTS_APP_H

#include <stddef.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "hq_fargan.h"
#include "phrases.h"

#define SNT_ARENA_BYTES HQ_FARGAN_INTERNAL_CACHE_BYTES
#define SNT_WORKER_STACK_BYTES (64U * 1024U)
#define SNT_SAMPLE_RATE 22050U
#define SNT_MAX_PCM_BLOCK_SAMPLES 1280
#define SNT_LEGACY_MAX_FRAMES 184
#define SNT_HQ_MAX_FRAMES 294
#define SNT_FRONT_BYTES 280288U
#define SNT_MODEL_BYTES 399544U
#define SNT_FRONT_SHA256 \
    "921b1aea12a3c982ed0aacac2c3c13f2f627797f24203b6bd542c70a7a8964a8"
#define SNT_MODEL_SHA256 \
    "e81c2c35572c58b9e94c218866d04acacb316441875ce82cea68bf87c58a7417"
#define SNT_KERNEL_PATH "simd-dualcore"
#define SNT_KRISTIN_FRONT_BYTES 1581712U
#define SNT_KRISTIN_META_BYTES 12468U
#define SNT_KRISTIN_WEIGHT_BYTES 999480U
#define SNT_KRISTIN_FRONT_SHA256 \
    "b1b099ae95e9e30c04559023dd92027780ef937179d317e974beaf17526beab6"
#define SNT_KRISTIN_META_SHA256 \
    "a610867606df2a0f47834c24fa25c06011d6d3d9a190cf21e8ae38d7ed2d9914"
#define SNT_KRISTIN_WEIGHT_SHA256 \
    "9081a9a92c6ad7216530ecdc0bef87e30cc797f1e1481f7b9da95a395779c997"
#define SNT_KRISTIN_KERNEL_PATH \
    "kristin-w8a12-dualcore-chunk5-context11"
#define SNT_HQ_SAMPLE_RATE 16000U
#define SNT_HQ_KERNEL_PATH "width64-q8-f32-lowrank-fargan-lut"

typedef int (*snt_pcm16_cb)(const int16_t *pcm, int n_samples, void *user);
typedef int (*snt_hq_stage_cb)(int frames, int samples, int64_t elapsed_us,
                               void *user);

typedef struct {
    int frames;
    int samples;
    uint32_t sample_rate;
    int64_t elapsed_us;
    double audio_ms;
    double rtf;
    uint32_t pcm_crc32;
    size_t internal_free_before;
    size_t internal_free_after;
    size_t psram_free_before;
    size_t psram_free_after;
    size_t arena_peak;
    size_t workspace_bytes;
    size_t internal_cache_bytes;
} snt_run_metrics_t;

typedef enum {
    SNT_RUN_OK = 0,
    SNT_RUN_BUSY,
    SNT_RUN_FAILED,
    SNT_RUN_CONTRACT_MISMATCH,
    SNT_RUN_FRAME_LIMIT,
    SNT_RUN_INVALID_INPUT,
} snt_run_result_t;

#ifdef CONFIG_HEAP_TASK_TRACKING
void snt_heap_checkpoint(const char *phase, const char *nonce);
#else
static inline void snt_heap_checkpoint(const char *phase, const char *nonce)
{
    (void)phase;
    (void)nonce;
}
#endif

void snt_runtime_init(void);
snt_run_result_t snt_run_ids(const int32_t *ids,
                             int id_count,
                             int max_frames,
                             snt_pcm16_cb callback,
                             void *user,
                             snt_run_metrics_t *metrics,
                             TickType_t wait_ticks);
snt_run_result_t snt_run_ids_kristin(const int32_t *ids,
                                     int id_count,
                                     int max_frames,
                                     snt_pcm16_cb callback,
                                     void *user,
                                     snt_run_metrics_t *metrics,
                                     TickType_t wait_ticks);
snt_run_result_t snt_run_ids_hq(const int32_t *ids,
                                int id_count,
                                int max_frames,
                                snt_pcm16_cb callback,
                                void *user,
                                snt_run_metrics_t *metrics,
                                TickType_t wait_ticks);
snt_run_result_t snt_run_ids_hq_progressive(const int32_t *ids,
                                            int id_count,
                                            int max_frames,
                                            snt_pcm16_cb callback,
                                            void *user,
                                            snt_hq_stage_cb stage_callback,
                                            void *stage_user,
                                            snt_run_metrics_t *metrics,
                                            TickType_t wait_ticks);
snt_run_result_t snt_run_phrase(const snt_phrase_t *phrase,
                                snt_pcm16_cb callback,
                                void *user,
                                snt_run_metrics_t *metrics,
                                TickType_t wait_ticks);

#endif
