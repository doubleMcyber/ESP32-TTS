/* Hardware-first probe for an aligned two-GRU + order-16 LPC candidate. */
#include "spectral_probe.h"

#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "snt_port.h"

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

extern const unsigned char hq_weights_start[]
    asm("_binary_hq_vocoder_weights_q8_bin_start");
extern const unsigned char hq_weights_end[]
    asm("_binary_hq_vocoder_weights_q8_bin_end");
extern const unsigned char hq_params_start[]
    asm("_binary_hq_vocoder_params_f32_bin_start");
extern const unsigned char hq_params_end[]
    asm("_binary_hq_vocoder_params_f32_bin_end");
extern const unsigned char hq_acoustic_weights_start[]
    asm("_binary_hq_acoustic_weights_q8_bin_start");
extern const unsigned char hq_acoustic_weights_end[]
    asm("_binary_hq_acoustic_weights_q8_bin_end");
extern const unsigned char hq_acoustic_params_start[]
    asm("_binary_hq_acoustic_params_f32_bin_start");
extern const unsigned char hq_acoustic_params_end[]
    asm("_binary_hq_acoustic_params_f32_bin_end");
extern void sn_matvec_s8_f32_g(const int8_t *act, const int8_t *weights,
                               const float *scales, float *output,
                               int rows, int chunks);
#else
#include <stdlib.h>
#include <time.h>
#endif

#define HOT_Q8_BYTES 147904U
#define RESERVED_BYTES 12288U
#define PREDICTOR_Q8_BYTES 528U
#define REQUIRED_BYTES (HOT_Q8_BYTES + RESERVED_BYTES + PREDICTOR_Q8_BYTES)
#define LPC_ORDER 16
#define AUDIO_FRAMES 100
#define FRAME_SAMPLES 160
#define SUBFRAMES 400
#define SCALE_COUNT 2933

typedef struct {
    uint16_t rows;
    uint16_t logical_len;
    uint16_t stride;
} layer_t;

static const layer_t s_hot_layers[] = {
    {1, 80, 80}, {32, 328, 336}, {192, 32, 32},
    {16, 192, 192}, {192, 16, 16}, {4, 192, 192},
    {64, 272, 272}, {480, 64, 64}, {16, 160, 160},
    {480, 16, 16}, {8, 160, 160}, {160, 16, 16},
    {32, 240, 240}, {384, 32, 32}, {16, 128, 128},
    {384, 16, 16}, {8, 128, 128}, {128, 16, 16},
    {32, 560, 560}, {128, 32, 32}, {8, 128, 128},
    {128, 16, 16}, {40, 128, 128},
};

static const layer_t s_condition_layers[] = {
    {64, 32, 32}, {128, 192, 192}, {320, 128, 128},
};

static const float s_scales[SCALE_COUNT] = {
    [0 ... SCALE_COUNT - 1] = 0.00390625f,
};

static const float s_edge_scales[8] = {
    0.0f, 1.0f, -1.0f, 1e-6f, 0.0031415927f, 0.5f, 127.0f, -0.25f,
};

#ifdef ESP_PLATFORM
extern void snt_matvec_s8_f32(const int8_t *act, const int8_t *w,
                              const float *scale, float *out,
                              int rows, int len);
#else
static void snt_matvec_s8_f32(const int8_t *act, const int8_t *w,
                              const float *scale, float *out,
                              int rows, int len)
{
    for (int row = 0; row < rows; ++row) {
        int32_t acc = 0;
        for (int i = 0; i < len; ++i)
            acc += (int32_t)act[i] * w[(size_t)row * len + i];
        out[row] = (float)acc * scale[row];
    }
}
#endif

typedef struct {
    float lpc[LPC_ORDER];
    float prior[LPC_ORDER];
    float work[LPC_ORDER];
    unsigned cursor;
} lpc_state_t;

static int64_t now_us(void)
{
#ifdef ESP_PLATFORM
    return esp_timer_get_time();
#else
    struct timespec value;
    clock_gettime(CLOCK_MONOTONIC, &value);
    return (int64_t)value.tv_sec * 1000000 + value.tv_nsec / 1000;
#endif
}

static uint32_t next_random(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static void reflection_to_lpc(const float reflection[LPC_ORDER],
                              lpc_state_t *state)
{
    memset(state->lpc, 0, sizeof(state->lpc));
    for (int order = 0; order < LPC_ORDER; ++order) {
        memcpy(state->work, state->lpc, sizeof(state->work));
        state->lpc[order] = reflection[order];
        for (int i = 0; i < order; ++i)
            state->lpc[i] = state->work[i] +
                            reflection[order] * state->work[order - 1 - i];
    }
}

static float lpc_sample(lpc_state_t *state, float excitation)
{
    float value = excitation;
    for (int i = 0; i < LPC_ORDER; ++i)
        value -= state->lpc[i] *
                 state->prior[(state->cursor - 1U - (unsigned)i) & 15U];
    state->prior[state->cursor] = value;
    state->cursor = (state->cursor + 1U) & 15U;
    return value;
}

static int filter_self_test(void)
{
    float reflection[LPC_ORDER];
    lpc_state_t state = {0};
    double coefficients[LPC_ORDER] = {0}, work[LPC_ORDER];
    double history[LPC_ORDER] = {0};
    unsigned cursor = 0;
    uint32_t random = 0x13579bdfU;
    double maximum_error = 0.0;
    for (int i = 0; i < LPC_ORDER; ++i) reflection[i] = (float)(i - 8) / 256.0f;
    reflection_to_lpc(reflection, &state);
    for (int order = 0; order < LPC_ORDER; ++order) {
        memcpy(work, coefficients, sizeof(work));
        coefficients[order] = reflection[order];
        for (int i = 0; i < order; ++i)
            coefficients[i] = work[i] + reflection[order] * work[order - 1 - i];
    }
    for (int sample = 0; sample < 1024; ++sample) {
        float input = (int16_t)(next_random(&random) >> 16) / 32768.0f;
        float actual = lpc_sample(&state, input);
        double expected = input;
        for (int i = 0; i < LPC_ORDER; ++i)
            expected -= coefficients[i] * history[(cursor - 1U - (unsigned)i) & 15U];
        history[cursor] = expected;
        cursor = (cursor + 1U) & 15U;
        double error = fabs((double)actual - expected);
        if (error > maximum_error) maximum_error = error;
    }
    return maximum_error <= 2e-5;
}

static int validate_matvec(int8_t *act, const int8_t *weights,
                           int32_t *output, float *fused, float *reference,
                           const layer_t *layer)
{
    snt_matvec_s8(act, weights, output, layer->rows, layer->stride);
    for (int row = 0; row < layer->rows; ++row) {
        int32_t expected = 0;
        for (int i = 0; i < layer->stride; ++i)
            expected += (int32_t)act[i] * weights[(size_t)row * layer->stride + i];
        if (output[row] != expected) return 0;
    }
    if (layer->rows >= 8) {
        for (int row = 0; row < 8; ++row)
            reference[row] = (float)output[row] * s_edge_scales[row];
        snt_matvec_s8_f32(act, weights, s_edge_scales, fused,
                          8, layer->stride);
        if (memcmp(fused, reference, 8 * sizeof(*fused)) != 0) return 0;
    }
    return 1;
}

#ifdef ESP_PLATFORM
#define HQ_WEIGHT_BYTES 365664U
#define HQ_PARAM_BYTES 19272U
#define HQ_WEIGHT_CRC32 0x41cabc08U
#define HQ_PARAM_CRC32 0xd6222df2U
#define HQ_PADDED_MACS 124345600ULL
#define HQ_CACHE_BYTES HOT_Q8_BYTES
#define HQ_SCRATCH_BYTES (HQ_CACHE_BYTES + 704U + 480U * sizeof(float))

typedef struct {
    uint32_t weight_offset;
    uint32_t scale_offset;
    uint16_t rows;
    uint16_t stride;
    uint16_t repeats;
    uint8_t cache_internal;
} hq_layer_t;

static const hq_layer_t s_hq_layers[] = {
    {0U, 0U, 128, 192, 100, 0},
    {24592U, 516U, 1, 80, 400, 1},
    {24688U, 520U, 64, 32, 100, 0},
    {26752U, 776U, 320, 128, 100, 0},
    {67728U, 2056U, 64, 336, 400, 0},
    {89248U, 2312U, 192, 64, 400, 0},
    {101552U, 3080U, 32, 192, 400, 0},
    {107712U, 3208U, 192, 32, 400, 0},
    {113872U, 3976U, 96, 272, 400, 1},
    {140000U, 4360U, 480, 96, 400, 1},
    {186096U, 6280U, 32, 160, 400, 0},
    {191232U, 6408U, 480, 32, 400, 0},
    {206608U, 8328U, 16, 160, 400, 0},
    {209184U, 8392U, 160, 16, 400, 0},
    {211760U, 9032U, 48, 240, 400, 0},
    {223296U, 9224U, 384, 48, 400, 1},
    {241744U, 10760U, 24, 128, 400, 0},
    {244832U, 10856U, 384, 32, 400, 0},
    {257136U, 12392U, 16, 128, 400, 0},
    {259200U, 12456U, 128, 16, 400, 0},
    {261264U, 12968U, 32, 208, 400, 0},
    {267936U, 13096U, 384, 32, 400, 1},
    {280240U, 14632U, 24, 128, 400, 0},
    {283328U, 14728U, 384, 32, 400, 0},
    {295632U, 16264U, 16, 128, 400, 0},
    {297696U, 16328U, 128, 16, 400, 0},
    {303360U, 17752U, 4, 192, 400, 1},
    {304144U, 17768U, 64, 688, 400, 1},
    {348192U, 18024U, 128, 64, 400, 0},
    {356400U, 18536U, 16, 128, 400, 0},
    {358464U, 18600U, 128, 16, 400, 0},
    {360528U, 19112U, 40, 128, 400, 0},
};

static uint32_t crc32_bytes(const void *data, size_t size)
{
    const uint8_t *bytes = data;
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < size; ++i) {
        crc ^= bytes[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
    }
    return ~crc;
}

static int validate_hq_layer(const int8_t *activation, const int8_t *weights,
                             const float *scales, float *actual,
                             const hq_layer_t *layer)
{
    sn_matvec_s8_f32_g(activation, weights, scales, actual,
                       layer->rows, layer->stride / 16);
    for (int row = 0; row < layer->rows; ++row) {
        int32_t accumulator = 0;
        for (int column = 0; column < layer->stride; ++column)
            accumulator += (int32_t)activation[column] *
                           weights[(size_t)row * layer->stride + column];
        const float expected = (float)accumulator * scales[row];
        if (actual[row] != expected) return 0;
    }
    return 1;
}

static int hq_psram_probe(void *arena, size_t arena_bytes)
{
    const size_t embedded_weights = (size_t)(hq_weights_end - hq_weights_start);
    const size_t embedded_params = (size_t)(hq_params_end - hq_params_start);
    if (!arena || arena_bytes < HQ_SCRATCH_BYTES || embedded_weights != HQ_WEIGHT_BYTES ||
        embedded_params != HQ_PARAM_BYTES || ((uintptr_t)hq_params_start & 3U))
        return -1;

    const size_t psram_before =
        heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int8_t *weights = heap_caps_aligned_alloc(
        16, HQ_WEIGHT_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!weights) return -2;
    const int64_t copy_start = now_us();
    memcpy(weights, hq_weights_start, HQ_WEIGHT_BYTES);
    const int64_t copy_us = now_us() - copy_start;

    int8_t *cache = arena;
    int8_t *activation = cache + HQ_CACHE_BYTES;
    float *output = (float *)(activation + 704U);
    const int8_t *layer_weights[sizeof(s_hq_layers) / sizeof(s_hq_layers[0])];
    size_t cache_used = 0;
    uint64_t cached_macs = 0;
    const int64_t cache_copy_start = now_us();
    for (size_t i = 0; i < sizeof(s_hq_layers) / sizeof(s_hq_layers[0]); ++i) {
        const hq_layer_t *layer = &s_hq_layers[i];
        layer_weights[i] = weights + layer->weight_offset;
        if (!layer->cache_internal) continue;
        const size_t storage = (size_t)layer->rows * layer->stride + 16U;
        if (cache_used + storage > HQ_CACHE_BYTES) {
            heap_caps_free(weights);
            return -3;
        }
        memcpy(cache + cache_used, layer_weights[i], storage);
        layer_weights[i] = cache + cache_used;
        cache_used += storage;
        cached_macs += (uint64_t)layer->rows * layer->stride * layer->repeats;
    }
    const int64_t cache_copy_us = now_us() - cache_copy_start;
    uint32_t random = 0x5a17c0deU;
    for (int i = 0; i < 688; ++i)
        activation[i] = (int8_t)(next_random(&random) >> 24);

    const uint32_t weight_crc = crc32_bytes(weights, HQ_WEIGHT_BYTES);
    const uint32_t param_crc = crc32_bytes(hq_params_start, HQ_PARAM_BYTES);
    int correct = weight_crc == HQ_WEIGHT_CRC32 && param_crc == HQ_PARAM_CRC32;
    uint64_t padded_macs = 0;
    for (size_t i = 0; i < sizeof(s_hq_layers) / sizeof(s_hq_layers[0]); ++i) {
        const hq_layer_t *layer = &s_hq_layers[i];
        const float *scales = (const float *)(hq_params_start + layer->scale_offset);
        correct &= validate_hq_layer(activation, layer_weights[i],
                                     scales, output, layer);
        padded_macs += (uint64_t)layer->rows * layer->stride * layer->repeats;
    }
    correct &= padded_macs == HQ_PADDED_MACS && cache_used == HQ_CACHE_BYTES;

    volatile float sink = 0.0f;
    vTaskDelay(1);
    const int64_t start = now_us();
    for (int step = 0; step < 400; ++step) {
        for (size_t i = 0; i < sizeof(s_hq_layers) / sizeof(s_hq_layers[0]); ++i) {
            const hq_layer_t *layer = &s_hq_layers[i];
            if (layer->repeats != 400) continue;
            sn_matvec_s8_f32_g(activation, layer_weights[i],
                               (const float *)(hq_params_start + layer->scale_offset),
                               output, layer->rows, layer->stride / 16);
            sink += output[0];
        }
        if (step == 199) vTaskDelay(1);
    }
    for (int frame = 0; frame < 100; ++frame) {
        for (size_t i = 0; i < sizeof(s_hq_layers) / sizeof(s_hq_layers[0]); ++i) {
            const hq_layer_t *layer = &s_hq_layers[i];
            if (layer->repeats != 100) continue;
            sn_matvec_s8_f32_g(activation, layer_weights[i],
                               (const float *)(hq_params_start + layer->scale_offset),
                               output, layer->rows, layer->stride / 16);
            sink += output[0];
        }
    }
    const int64_t elapsed_us = now_us() - start;
    const size_t psram_during =
        heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    const size_t internal_free =
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    printf("SNT HQ_HYBRID_PROBE pass=%d weights=%u params=%u "
           "weight_crc=%08" PRIx32 " param_crc=%08" PRIx32
           " padded_mmac=%.6f cached_mmac=%.6f cache_bytes=%zu "
           "copy_us=%lld cache_copy_us=%lld "
           "matvec_us=%lld lower_bound_rtf=%.6f internal_free=%zu "
           "psram_before=%zu psram_during=%zu sink=%.9g\n",
           correct, (unsigned)HQ_WEIGHT_BYTES, (unsigned)HQ_PARAM_BYTES,
           weight_crc, param_crc, padded_macs / 1e6, cached_macs / 1e6,
           cache_used, (long long)copy_us, (long long)cache_copy_us,
           (long long)elapsed_us, elapsed_us / 1e6, internal_free,
           psram_before, psram_during, (double)sink);
    heap_caps_free(weights);
    return correct ? 0 : -3;
}

#define HQ_ACOUSTIC_WEIGHT_BYTES 773216U
#define HQ_ACOUSTIC_PARAM_BYTES 20920U
#define HQ_ACOUSTIC_WEIGHT_CRC32 0xd2b62314U
#define HQ_ACOUSTIC_PARAM_CRC32 0x6f528849U
#define HQ_ACOUSTIC_PADDED_MACS 55056640ULL
#define HQ_ACOUSTIC_MAX_PAYLOAD (64U * 320U)
#define HQ_ACOUSTIC_SCRATCH_BYTES \
    (HQ_ACOUSTIC_MAX_PAYLOAD + 320U * sizeof(float) + 2U * 64U * sizeof(float))

typedef struct {
    uint32_t weight_offset;
    uint32_t scale_offset;
    uint16_t rows;
    uint16_t stride;
    uint16_t repeats;
} hq_acoustic_layer_t;

static const hq_acoustic_layer_t s_hq_acoustic_layers[] = {
    {0U, 256U, 64, 192, 20}, {12304U, 516U, 1, 64, 20},
    {23792U, 1312U, 20, 64, 100}, {25088U, 1648U, 64, 320, 100},
    {45584U, 2164U, 64, 320, 100}, {66080U, 2676U, 64, 320, 100},
    {86576U, 3192U, 64, 320, 100}, {107072U, 3704U, 64, 320, 100},
    {127568U, 4220U, 64, 320, 100}, {148064U, 4732U, 64, 320, 100},
    {168560U, 5248U, 64, 320, 100}, {189056U, 5760U, 64, 320, 100},
    {209552U, 6276U, 64, 320, 100}, {230048U, 6788U, 64, 320, 100},
    {250544U, 7304U, 64, 320, 100}, {271040U, 7816U, 64, 320, 100},
    {291536U, 8332U, 64, 320, 100}, {312032U, 8844U, 64, 320, 100},
    {332528U, 9360U, 64, 320, 100}, {353024U, 9872U, 64, 320, 100},
    {373520U, 10388U, 64, 320, 100}, {394016U, 10900U, 64, 320, 100},
    {414512U, 11416U, 64, 320, 100}, {435008U, 11928U, 64, 320, 100},
    {455504U, 12444U, 64, 320, 100}, {476000U, 12956U, 64, 320, 100},
    {496496U, 13472U, 64, 320, 100}, {516992U, 13984U, 64, 80, 100},
    {522128U, 14496U, 64, 320, 20}, {542624U, 15012U, 64, 320, 20},
    {563120U, 15524U, 64, 320, 20}, {583616U, 16040U, 64, 320, 20},
    {604112U, 16552U, 64, 320, 20}, {624608U, 17068U, 64, 320, 20},
    {645104U, 17580U, 64, 320, 20}, {665600U, 18096U, 64, 320, 20},
    {686096U, 18608U, 64, 320, 20}, {706592U, 19124U, 64, 320, 20},
    {727088U, 19636U, 64, 320, 20}, {747584U, 20152U, 64, 320, 20},
    {768080U, 20664U, 64, 80, 20},
};

static void acoustic_matvec_f32_q8(const float *activation,
                                   const int8_t *weights,
                                   const float *scales, float *output,
                                   int rows, int stride)
{
    for (int row = 0; row < rows; ++row) {
        float accumulator = 0.0f;
        for (int column = 0; column < stride; ++column)
            accumulator += activation[column] *
                           (float)weights[(size_t)row * stride + column];
        output[row] = accumulator * scales[row];
    }
}

static int hq_acoustic_probe(void *arena, size_t arena_bytes)
{
    const size_t weight_bytes =
        (size_t)(hq_acoustic_weights_end - hq_acoustic_weights_start);
    const size_t param_bytes =
        (size_t)(hq_acoustic_params_end - hq_acoustic_params_start);
    if (!arena || arena_bytes < HQ_ACOUSTIC_SCRATCH_BYTES ||
        weight_bytes != HQ_ACOUSTIC_WEIGHT_BYTES ||
        param_bytes != HQ_ACOUSTIC_PARAM_BYTES ||
        ((uintptr_t)hq_acoustic_params_start & 3U))
        return -1;

    int8_t *stage = arena;
    float *activation = (float *)(stage + HQ_ACOUSTIC_MAX_PAYLOAD);
    float *direct = activation + 320;
    float *staged = direct + 64;
    uint32_t random = 0x7a11c057U;
    for (int i = 0; i < 320; ++i)
        activation[i] = (int16_t)(next_random(&random) >> 16) / 32768.0f;

    const uint32_t weight_crc = crc32_bytes(
        hq_acoustic_weights_start, HQ_ACOUSTIC_WEIGHT_BYTES);
    const uint32_t param_crc = crc32_bytes(
        hq_acoustic_params_start, HQ_ACOUSTIC_PARAM_BYTES);
    int correct = weight_crc == HQ_ACOUSTIC_WEIGHT_CRC32 &&
                  param_crc == HQ_ACOUSTIC_PARAM_CRC32;
    uint64_t padded_macs = 0;
    for (size_t i = 0; i < sizeof(s_hq_acoustic_layers) /
                            sizeof(s_hq_acoustic_layers[0]); ++i) {
        const hq_acoustic_layer_t *layer = &s_hq_acoustic_layers[i];
        const size_t payload = (size_t)layer->rows * layer->stride;
        const int8_t *weights = (const int8_t *)hq_acoustic_weights_start +
                                layer->weight_offset;
        const float *scales = (const float *)(hq_acoustic_params_start +
                                              layer->scale_offset);
        memcpy(stage, weights, payload);
        acoustic_matvec_f32_q8(activation, weights, scales, direct,
                               layer->rows, layer->stride);
        acoustic_matvec_f32_q8(activation, stage, scales, staged,
                               layer->rows, layer->stride);
        correct &= memcmp(direct, staged,
                          (size_t)layer->rows * sizeof(float)) == 0;
        padded_macs += (uint64_t)payload * layer->repeats;
    }
    correct &= padded_macs == HQ_ACOUSTIC_PADDED_MACS;

    volatile float sink = 0.0f;
    vTaskDelay(1);
    const int64_t flash_start = now_us();
    for (size_t i = 0; i < sizeof(s_hq_acoustic_layers) /
                            sizeof(s_hq_acoustic_layers[0]); ++i) {
        const hq_acoustic_layer_t *layer = &s_hq_acoustic_layers[i];
        const int8_t *weights = (const int8_t *)hq_acoustic_weights_start +
                                layer->weight_offset;
        const float *scales = (const float *)(hq_acoustic_params_start +
                                              layer->scale_offset);
        for (int repeat = 0; repeat < layer->repeats; ++repeat) {
            acoustic_matvec_f32_q8(activation, weights, scales, direct,
                                   layer->rows, layer->stride);
            sink += direct[0];
        }
        if ((i & 7U) == 7U) vTaskDelay(1);
    }
    const int64_t flash_us = now_us() - flash_start;

    vTaskDelay(1);
    const int64_t staged_start = now_us();
    for (size_t i = 0; i < sizeof(s_hq_acoustic_layers) /
                            sizeof(s_hq_acoustic_layers[0]); ++i) {
        const hq_acoustic_layer_t *layer = &s_hq_acoustic_layers[i];
        const size_t payload = (size_t)layer->rows * layer->stride;
        memcpy(stage, (const int8_t *)hq_acoustic_weights_start +
                      layer->weight_offset, payload);
        const float *scales = (const float *)(hq_acoustic_params_start +
                                              layer->scale_offset);
        for (int repeat = 0; repeat < layer->repeats; ++repeat) {
            acoustic_matvec_f32_q8(activation, stage, scales, staged,
                                   layer->rows, layer->stride);
            sink += staged[0];
        }
        if ((i & 7U) == 7U) vTaskDelay(1);
    }
    const int64_t staged_us = now_us() - staged_start;

    printf("SNT HQ_ACOUSTIC_PROBE pass=%d weights=%u params=%u "
           "weight_crc=%08" PRIx32 " param_crc=%08" PRIx32
           " padded_mmac=%.6f flash_us=%lld staged_us=%lld "
           "flash_rtf=%.6f staged_rtf=%.6f internal_free=%zu sink=%.9g\n",
           correct, (unsigned)HQ_ACOUSTIC_WEIGHT_BYTES,
           (unsigned)HQ_ACOUSTIC_PARAM_BYTES, weight_crc, param_crc,
           padded_macs / 1e6, (long long)flash_us, (long long)staged_us,
           flash_us / 1e6, staged_us / 1e6,
           heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
           (double)sink);
    return correct ? 0 : -2;
}
#endif

int snt_spectral_probe_run(void *arena, size_t arena_bytes)
{
    if (!arena || arena_bytes < REQUIRED_BYTES || ((uintptr_t)arena & 15U)) return -1;
    uint8_t *base = arena;
    int8_t *act = (int8_t *)(base + HOT_Q8_BYTES + PREDICTOR_Q8_BYTES);
    int32_t *output = (int32_t *)(act + 576);
    float *fused = (float *)(output + 480);
    float *reference = fused + 480;
    lpc_state_t *filter = (lpc_state_t *)(reference + 480);
    int8_t *predictor = (int8_t *)(base + HOT_Q8_BYTES);
    uint32_t random = 0x8128f00dU;
    size_t offset = 0;
    uint64_t padded_macs = 0;
    volatile float scale_sink = 0.0f;
    volatile float audio_sink = 0.0f;
    int correct = filter_self_test();

    memset(base, 0, REQUIRED_BYTES);
    for (size_t i = 0; i < HOT_Q8_BYTES; ++i)
        base[i] = (uint8_t)(next_random(&random) >> 24);
    for (int i = 0; i < 576; ++i) act[i] = (int8_t)(next_random(&random) >> 24);
    for (size_t i = 0; i < sizeof(s_hot_layers) / sizeof(s_hot_layers[0]); ++i) {
        const layer_t *layer = &s_hot_layers[i];
        correct &= validate_matvec(act, (int8_t *)base + offset, output,
                                   fused, reference, layer);
        padded_macs += (uint64_t)layer->rows * layer->stride;
        offset += (size_t)layer->rows * layer->stride + 16U;
    }
    correct &= offset == HOT_Q8_BYTES;

    int64_t start = now_us();
    for (int step = 0; step < SUBFRAMES; ++step) {
        offset = 0;
        size_t scale_offset = 0;
        for (size_t i = 0; i < sizeof(s_hot_layers) / sizeof(s_hot_layers[0]); ++i) {
            const layer_t *layer = &s_hot_layers[i];
            const int8_t *weights = (int8_t *)base + offset;
            snt_matvec_s8_f32(act, weights, s_scales + scale_offset,
                              fused, layer->rows, layer->stride);
            scale_offset += layer->rows;
            offset += (size_t)layer->rows * layer->stride + 16U;
        }
        correct &= scale_offset == SCALE_COUNT;
        scale_sink += fused[0];
    }
    int64_t hot_path_us = now_us() - start;
    int64_t tail_start = now_us();
    for (int frame = 0; frame < AUDIO_FRAMES; ++frame) {
        for (size_t i = 0; i < sizeof(s_condition_layers) / sizeof(s_condition_layers[0]); ++i) {
            const layer_t *layer = &s_condition_layers[i];
            snt_matvec_s8(act, (int8_t *)base, output,
                          layer->rows, layer->stride);
        }
        snt_matvec_s8(act, predictor, output, LPC_ORDER, 32);
        float reflection[LPC_ORDER];
        for (int i = 0; i < LPC_ORDER; ++i)
            reflection[i] = (float)((output[i] >> 8) & 31) / 256.0f - 0.0625f;
        reflection_to_lpc(reflection, filter);
        for (int sample = 0; sample < FRAME_SAMPLES; ++sample) {
            float input = (int16_t)(next_random(&random) >> 16) / 32768.0f;
            audio_sink += lpc_sample(filter, input);
        }
    }
    int64_t tail_us = now_us() - tail_start;
    int64_t elapsed = hot_path_us + tail_us;

    int64_t matvec_start = now_us();
    for (int step = 0; step < SUBFRAMES; ++step) {
        offset = 0;
        for (size_t i = 0; i < sizeof(s_hot_layers) / sizeof(s_hot_layers[0]); ++i) {
            const layer_t *layer = &s_hot_layers[i];
            snt_matvec_s8(act, (int8_t *)base + offset, output,
                          layer->rows, layer->stride);
            offset += (size_t)layer->rows * layer->stride + 16U;
        }
    }
    int64_t matvec_only_us = now_us() - matvec_start;
    int64_t scale_start = now_us();
    for (int step = 0; step < SUBFRAMES; ++step)
        for (int i = 0; i < SCALE_COUNT; ++i)
            scale_sink += ((volatile const float *)s_scales)[i] * output[i % 480];
    int64_t scale_only_us = now_us() - scale_start;
    double matvec_mmac = (double)padded_macs * SUBFRAMES / 1e6;
#ifdef ESP_PLATFORM
    size_t internal_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
#else
    size_t internal_free = 0;
#endif
    printf("SNT SPECTRAL_PROBE pass=%d required=%u headroom=%zu "
           "matvec_mmac=%.6f elapsed_us=%lld candidate_rtf=%.6f "
           "hot_path_us=%lld tail_us=%lld matvec_only_us=%lld "
           "scale_only_us=%lld internal_free=%zu sink=%.9g\n",
           correct, (unsigned)REQUIRED_BYTES, arena_bytes - REQUIRED_BYTES,
           matvec_mmac, (long long)elapsed, elapsed / 1e6,
           (long long)hot_path_us, (long long)tail_us,
           (long long)matvec_only_us, (long long)scale_only_us, internal_free,
           (double)(scale_sink + audio_sink));
#ifdef ESP_PLATFORM
    const int hq_result = hq_psram_probe(arena, arena_bytes);
    const int acoustic_result = hq_acoustic_probe(arena, arena_bytes);
    return correct && hq_result == 0 && acoustic_result == 0 ? 0 : -2;
#else
    return correct ? 0 : -2;
#endif
}

#ifdef SNT_SPECTRAL_PROBE_HOST
int main(void)
{
    void *arena = aligned_alloc(16, 163840);
    int result = snt_spectral_probe_run(arena, 163840);
    free(arena);
    return result != 0;
}
#endif
