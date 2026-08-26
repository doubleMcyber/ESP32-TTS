#ifndef ESP32_TTS_APP_H
#define ESP32_TTS_APP_H

#include <stddef.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "phrases.h"

#define SNT_ARENA_BYTES (160U * 1024U)
#define SNT_SAMPLE_RATE 22050U
#define SNT_MAX_PCM_BLOCK_SAMPLES 768
#define SNT_FRONT_BYTES 280288U
#define SNT_MODEL_BYTES 399544U
#define SNT_FRONT_SHA256 \
    "921b1aea12a3c982ed0aacac2c3c13f2f627797f24203b6bd542c70a7a8964a8"
#define SNT_MODEL_SHA256 \
    "e81c2c35572c58b9e94c218866d04acacb316441875ce82cea68bf87c58a7417"
#define SNT_KERNEL_PATH "simd-dualcore"

typedef int (*snt_pcm16_cb)(const int16_t *pcm, int n_samples, void *user);

typedef struct {
    int frames;
    int samples;
    int64_t elapsed_us;
    double audio_ms;
    double rtf;
    uint32_t pcm_crc32;
    size_t internal_free_before;
    size_t internal_free_after;
    size_t psram_free_before;
    size_t psram_free_after;
    size_t arena_peak;
} snt_run_metrics_t;

typedef enum {
    SNT_RUN_OK = 0,
    SNT_RUN_BUSY,
    SNT_RUN_FAILED,
    SNT_RUN_CONTRACT_MISMATCH,
} snt_run_result_t;

void snt_runtime_init(void);
snt_run_result_t snt_run_phrase(const snt_phrase_t *phrase,
                                snt_pcm16_cb callback,
                                void *user,
                                snt_run_metrics_t *metrics,
                                TickType_t wait_ticks);

#endif
