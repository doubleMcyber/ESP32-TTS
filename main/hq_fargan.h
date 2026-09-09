#ifndef ESP32_TTS_HQ_FARGAN_H
#define ESP32_TTS_HQ_FARGAN_H

#include <stddef.h>
#include <stdint.h>

#define HQ_FARGAN_WEIGHT_BYTES 365664U
#define HQ_FARGAN_PARAM_BYTES 19272U
#define HQ_FARGAN_FLOAT_CACHE_BYTES 154960U
#define HQ_FARGAN_INTERNAL_CACHE_BYTES (160U * 1024U)
#define HQ_FARGAN_RESIDENT_Q8_PAYLOAD_BYTES 141056U
#define HQ_FARGAN_RESIDENT_Q8_LAYER_COUNT 14U
#define HQ_FARGAN_Q8_GUARD_BYTES 16U
#define HQ_FARGAN_RESIDENT_Q8_BYTES \
    (HQ_FARGAN_RESIDENT_Q8_PAYLOAD_BYTES + \
     HQ_FARGAN_RESIDENT_Q8_LAYER_COUNT * HQ_FARGAN_Q8_GUARD_BYTES)
#define HQ_FARGAN_MIN_Q8_TILE_BYTES 208U
#define HQ_FARGAN_RESIDENT_FLOAT_CACHE_MAX 22352U
#define HQ_FARGAN_FEATURES 20
#define HQ_FARGAN_FRAME_SAMPLES 160
#define HQ_FARGAN_STREAM_BLOCK_SAMPLES 1280

typedef int (*hq_fargan_audio_cb)(const float *audio, int n_samples,
                                  void *user);

typedef struct {
    const int8_t *weights;
    const float *params;
    const float *tanh_lut;
    const int8_t *cached_float_weights;
#ifdef SNT_HQ_FARGAN_Q8_TILE
    int8_t *quantized_tile;
    size_t quantized_tile_bytes;
#ifdef SNT_HQ_FARGAN_Q8_RESIDENT
    const int8_t *resident_quantized_weights;
#endif
#endif
} hq_fargan_model;

enum {
    HQ_FARGAN_OK = 0,
    HQ_FARGAN_INVALID = -1,
    HQ_FARGAN_WORKSPACE = -2,
    HQ_FARGAN_CALLBACK = -4,
};

int hq_fargan_init(hq_fargan_model *model,
                   const void *weights, size_t weight_bytes,
                   const void *params, size_t param_bytes);
int hq_fargan_set_tanh_lut(hq_fargan_model *model,
                           const void *lut, size_t lut_bytes);
int hq_fargan_cache_float_weights(hq_fargan_model *model,
                                  void *cache, size_t cache_bytes);
size_t hq_fargan_workspace_bytes(void);
int hq_fargan_synthesize(const hq_fargan_model *model,
                         const float *features, int frame_count,
                         float *audio, size_t audio_samples,
                         void *workspace, size_t workspace_bytes);
int hq_fargan_synthesize_streaming(const hq_fargan_model *model,
                                   const float *features, int frame_count,
                                   float *audio, size_t audio_samples,
                                   hq_fargan_audio_cb callback, void *user,
                                   void *workspace, size_t workspace_bytes);

#endif
