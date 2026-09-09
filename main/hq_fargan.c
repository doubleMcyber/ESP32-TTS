#include "hq_fargan.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#ifdef SNT_HQ_FARGAN_PROFILE
#include "esp_timer.h"
#endif
#endif
#if defined(ESP_PLATFORM) || defined(SNT_HQ_FARGAN_HOST_MATVEC)
#define USE_SNT_MATVEC
extern void snt_matvec_s8_f32(const int8_t *act, const int8_t *weights,
                              const float *scales, float *output,
                              int rows, int length);
#endif

#ifdef SNT_HQ_FARGAN_PROFILE
#include <inttypes.h>
#include <stdio.h>
#ifndef ESP_PLATFORM
#include <time.h>
#endif
#endif

#define SUBFRAME 40
#define SUBFRAMES 4
#define PITCH_MEMORY 256
#define DEEMPHASIS 0.85f

#if defined(SNT_HQ_FARGAN_Q8_RESIDENT) && !defined(SNT_HQ_FARGAN_Q8_TILE)
#error "SNT_HQ_FARGAN_Q8_RESIDENT requires SNT_HQ_FARGAN_Q8_TILE"
#endif

typedef struct {
    uint32_t weight_offset;
    uint32_t scale_offset;
    uint16_t rows;
    uint16_t inputs;
    uint16_t stride;
    uint32_t cache_offset;
} layer_t;

#define LAYER(w, s, r, i, stride) {w##U, s##U, r, i, stride, UINT32_MAX}
#define CACHED_LAYER(w, s, r, i, stride, cache) \
    {w##U, s##U, r, i, stride, cache##U}
#define RESIDENT_Q8_LAYER_TABLE(X) \
    X(L_FWC_IN, 67728, 2056, 64, 328, 336) \
    X(L_FWC_GATE_IN, 101552, 3080, 32, 192, 192) \
    X(L_G1_IN_A, 113872, 3976, 96, 272, 272) \
    X(L_G1_REC_A, 186096, 6280, 32, 160, 160) \
    X(L_G1_GATE_A, 206608, 8328, 16, 160, 160) \
    X(L_G2_IN_A, 211760, 9032, 48, 240, 240) \
    X(L_G2_REC_A, 241744, 10760, 24, 128, 128) \
    X(L_G2_GATE_A, 257136, 12392, 16, 128, 128) \
    X(L_G3_IN_A, 261264, 12968, 32, 208, 208) \
    X(L_G3_REC_A, 280240, 14632, 24, 128, 128) \
    X(L_G3_GATE_A, 295632, 16264, 16, 128, 128) \
    X(L_SKIP_A, 304144, 17768, 64, 688, 688) \
    X(L_SKIP_GATE_A, 356400, 18536, 16, 128, 128) \
    X(L_WAVEFORM, 360528, 19112, 40, 128, 128)

#define DECLARE_RESIDENT_LAYER(name, w, s, r, i, stride) \
    static const layer_t name = LAYER(w, s, r, i, stride);
RESIDENT_Q8_LAYER_TABLE(DECLARE_RESIDENT_LAYER)
#undef DECLARE_RESIDENT_LAYER

enum {
#define RESIDENT_LAYER_BYTES(name, w, s, r, i, stride) \
    + (r * stride + HQ_FARGAN_Q8_GUARD_BYTES)
    RESIDENT_Q8_TABLE_BYTES = 0 RESIDENT_Q8_LAYER_TABLE(RESIDENT_LAYER_BYTES)
#undef RESIDENT_LAYER_BYTES
};
_Static_assert(RESIDENT_Q8_TABLE_BYTES == HQ_FARGAN_RESIDENT_Q8_BYTES,
               "resident q8 layout constants disagree");
_Static_assert(HQ_FARGAN_RESIDENT_FLOAT_CACHE_MAX ==
                   HQ_FARGAN_INTERNAL_CACHE_BYTES -
                       HQ_FARGAN_RESIDENT_Q8_BYTES -
                       HQ_FARGAN_MIN_Q8_TILE_BYTES,
               "resident float-cache boundary disagrees");

static const layer_t L_CONDITION_CONTEXT = LAYER(0, 0, 128, 192, 192);
static const layer_t L_CONDITION_GAIN = CACHED_LAYER(24592, 516, 1, 80, 80, 0);
static const layer_t L_CONDITION_INPUT = CACHED_LAYER(24688, 520, 64, 32, 32, 80);
static const layer_t L_CONDITION_OUTPUT = LAYER(26752, 776, 320, 128, 128);
static const layer_t L_FWC_OUT = CACHED_LAYER(89248, 2312, 192, 64, 64, 2128);
static const layer_t L_FWC_GATE_OUT = CACHED_LAYER(107712, 3208, 192, 32, 32, 14416);
static const layer_t L_G1_IN_B = CACHED_LAYER(140000, 4360, 480, 96, 96, 20560);
static const layer_t L_G1_REC_B = CACHED_LAYER(191232, 6408, 480, 32, 32, 66640);
static const layer_t L_G1_GATE_B = CACHED_LAYER(209184, 8392, 160, 16, 16, 82000);
static const layer_t L_G2_IN_B = CACHED_LAYER(223296, 9224, 384, 48, 48, 84560);
static const layer_t L_G2_REC_B = CACHED_LAYER(244832, 10856, 384, 24, 32, 102992);
static const layer_t L_G2_GATE_B = CACHED_LAYER(259200, 12456, 128, 16, 16, 115280);
static const layer_t L_G3_IN_B = CACHED_LAYER(267936, 13096, 384, 32, 32, 117328);
static const layer_t L_G3_REC_B = CACHED_LAYER(283328, 14728, 384, 24, 32, 129616);
static const layer_t L_G3_GATE_B = CACHED_LAYER(297696, 16328, 128, 16, 16, 141904);
static const layer_t L_PITCH_GAINS = CACHED_LAYER(303360, 17752, 4, 192, 192, 143952);
static const layer_t L_SKIP_B = CACHED_LAYER(348192, 18024, 128, 64, 64, 144720);
static const layer_t L_SKIP_GATE_B = CACHED_LAYER(358464, 18600, 128, 16, 16, 152912);

#ifdef SNT_HQ_FARGAN_FLOAT_CACHE_LIMIT
#if SNT_HQ_FARGAN_FLOAT_CACHE_LIMIT > HQ_FARGAN_FLOAT_CACHE_BYTES
#error "SNT_HQ_FARGAN_FLOAT_CACHE_LIMIT exceeds the production cache"
#endif
#define FLOAT_CACHE_LIMIT SNT_HQ_FARGAN_FLOAT_CACHE_LIMIT
#else
#define FLOAT_CACHE_LIMIT HQ_FARGAN_FLOAT_CACHE_BYTES
#endif
#if defined(SNT_HQ_FARGAN_Q8_RESIDENT) && \
    FLOAT_CACHE_LIMIT > HQ_FARGAN_RESIDENT_FLOAT_CACHE_MAX
#error "resident q8 layout leaves less than the minimum tile"
#endif

#ifdef SNT_HQ_FARGAN_Q8_RESIDENT
#define RESIDENT_LAYER_POINTER(name, w, s, r, i, stride) &name,
static const layer_t *const s_resident_q8_layers[] = {
    RESIDENT_Q8_LAYER_TABLE(RESIDENT_LAYER_POINTER)
};
#undef RESIDENT_LAYER_POINTER

#ifdef USE_SNT_MATVEC
static const int8_t *resident_q8_weights(const hq_fargan_model *model,
                                         const layer_t *layer)
{
    size_t offset = 0;
    for (size_t i = 0; i < sizeof(s_resident_q8_layers) /
                           sizeof(s_resident_q8_layers[0]); ++i) {
        const layer_t *candidate = s_resident_q8_layers[i];
        if (candidate == layer) return model->resident_quantized_weights + offset;
        offset += (size_t)candidate->rows * candidate->stride +
                  HQ_FARGAN_Q8_GUARD_BYTES;
    }
    return NULL;
}
#endif
#endif

#ifdef SNT_HQ_FARGAN_PROFILE
#define PROFILE_LAYER_COUNT 32
enum { PROFILE_FLASH, PROFILE_FLOAT_CACHE, PROFILE_Q8_TILE, PROFILE_Q8_RESIDENT };
typedef struct {
    uint32_t calls, source;
    uint64_t microseconds, weight_bytes, copy_microseconds, copy_bytes;
} layer_profile_t;

static const layer_t *const s_profile_layers[PROFILE_LAYER_COUNT] = {
    &L_CONDITION_CONTEXT, &L_CONDITION_GAIN, &L_CONDITION_INPUT,
    &L_CONDITION_OUTPUT, &L_FWC_IN, &L_FWC_OUT, &L_FWC_GATE_IN,
    &L_FWC_GATE_OUT, &L_G1_IN_A, &L_G1_IN_B, &L_G1_REC_A, &L_G1_REC_B,
    &L_G1_GATE_A, &L_G1_GATE_B, &L_G2_IN_A, &L_G2_IN_B, &L_G2_REC_A, &L_G2_REC_B,
    &L_G2_GATE_A, &L_G2_GATE_B, &L_G3_IN_A, &L_G3_IN_B, &L_G3_REC_A, &L_G3_REC_B,
    &L_G3_GATE_A, &L_G3_GATE_B, &L_PITCH_GAINS,
    &L_SKIP_A, &L_SKIP_B, &L_SKIP_GATE_A, &L_SKIP_GATE_B, &L_WAVEFORM,
};
static layer_profile_t s_layer_profiles[PROFILE_LAYER_COUNT];
static const hq_fargan_model *s_profile_cache_model;
static int s_profile_cache_ready;

static layer_profile_t *profile_for(const layer_t *layer)
{
    for (int i = 0; i < PROFILE_LAYER_COUNT; ++i)
        if (s_profile_layers[i] == layer) return &s_layer_profiles[i];
    return &s_layer_profiles[0];
}
static uint64_t profile_now_us(void)
{
#ifdef ESP_PLATFORM
    return (uint64_t)esp_timer_get_time();
#else
    return (uint64_t)clock() * 1000000U / CLOCKS_PER_SEC;
#endif
}
static void profile_begin(const hq_fargan_model *model, int cache_setup)
{
    if (cache_setup || !s_profile_cache_ready || s_profile_cache_model != model)
        memset(s_layer_profiles, 0, sizeof(s_layer_profiles));
    s_profile_cache_model = model;
    s_profile_cache_ready = cache_setup;
}

static void profile_copy(const layer_t *layer, uint64_t started, size_t bytes,
                         int preload)
{
    const uint64_t elapsed = profile_now_us() - started;
    layer_profile_t *profile = profile_for(layer);
    profile->copy_microseconds += elapsed;
    profile->copy_bytes += bytes;
    if (preload) profile->microseconds += elapsed;
}

static void profile_compute(const layer_t *layer, int source, uint64_t started)
{
    const uint64_t elapsed = profile_now_us() - started;
    layer_profile_t *profile = profile_for(layer);
    ++profile->calls;
    profile->microseconds += elapsed;
    profile->weight_bytes += (uint64_t)layer->rows * layer->stride;
    profile->source = source;
}

static void profile_report(const hq_fargan_model *model)
{
#ifdef SNT_HQ_FARGAN_Q8_TILE
    const size_t tile_bytes = model->quantized_tile_bytes;
#else
    const size_t tile_bytes = 0;
    (void)model;
#endif
    printf("SNT HQ_PROFILE float_cache_limit=%u q8_tile_bytes=%zu\n",
           (unsigned)FLOAT_CACHE_LIMIT, tile_bytes);
    for (int i = 0; i < PROFILE_LAYER_COUNT; ++i) {
        const layer_profile_t *profile = &s_layer_profiles[i];
        const layer_t *layer = s_profile_layers[i];
        const char *source = profile->source == PROFILE_FLOAT_CACHE ? "sram" :
            profile->source == PROFILE_Q8_TILE ? "tile" :
            profile->source == PROFILE_Q8_RESIDENT ? "resident" : "flash";
        printf("SNT HQ_LAYER weight_offset=%" PRIu32
               " type=%s source=%s calls=%" PRIu32 " "
               "us=%" PRIu64 " bytes=%" PRIu64 " copy_us=%" PRIu64
               " copy_bytes=%" PRIu64 "\n", layer->weight_offset,
               layer->cache_offset == UINT32_MAX ? "q8" : "float",
               source, profile->calls,
               profile->microseconds, profile->weight_bytes,
               profile->copy_microseconds, profile->copy_bytes);
    }
}
#endif

typedef struct {
    float condition_state[128];
    float memory[PITCH_MEMORY];
    float gru1[160];
    float gru2[128];
    float gru3[128];
    float fwc_state[164];
    float condition[320];
    float prediction[44];
    float previous[40];
    float fwc_output[192];
    float gru1_output[160];
    float gru2_output[128];
    float gru3_output[128];
    float input[688];
    float temporary0[480];
    float temporary1[480];
    float rank[96];
    int8_t quantized[688];
    float deemphasis;
} runtime_t;

static unsigned char *align16_ptr(void *pointer)
{
    uintptr_t value = (uintptr_t)pointer;
    return (unsigned char *)((value + 15U) & ~(uintptr_t)15U);
}

static float activation_tanh(const hq_fargan_model *model, float value)
{
    if (!model->tanh_lut) return tanhf(value);
    if (value <= -8.0f) return -1.0f;
    if (value >= 8.0f) return 1.0f;
    const float position = (value + 8.0f) * 512.0f;
    const int index = (int)position;
    const float fraction = position - index;
    return model->tanh_lut[index] +
           (model->tanh_lut[index + 1] - model->tanh_lut[index]) * fraction;
}

static float sigmoidf(const hq_fargan_model *model, float value)
{
    if (model->tanh_lut)
        return 0.5f * (activation_tanh(model, 0.5f * value) + 1.0f);
    return 1.0f / (1.0f + expf(-value));
}

static void dense_float_scalar(const float *input, const int8_t *weights,
                               const float *scales, float *output,
                               int rows, int inputs, int stride)
{
    for (int row = 0; row < rows; ++row) {
        float accumulator = 0.0f;
        const int8_t *weight = weights + (size_t)row * stride;
        for (int column = 0; column < inputs; ++column)
            accumulator += input[column] * (float)weight[column];
        output[row] = accumulator * scales[row];
    }
}

#if defined(SNT_HQ_FARGAN_FLOAT_ROWS4) || defined(SNT_HQ_FARGAN_TEST)
static void dense_float_rows4(const float *input, const int8_t *weights,
                              const float *scales, float *output,
                              int rows, int inputs, int stride)
{
    int row = 0;
    for (; row + 3 < rows; row += 4) {
        float accumulator0 = 0.0f, accumulator1 = 0.0f;
        float accumulator2 = 0.0f, accumulator3 = 0.0f;
        const int8_t *weight0 = weights + (size_t)row * stride;
        const int8_t *weight1 = weight0 + stride;
        const int8_t *weight2 = weight1 + stride;
        const int8_t *weight3 = weight2 + stride;
        for (int column = 0; column < inputs; ++column) {
            const float value = input[column];
            accumulator0 += value * (float)weight0[column];
            accumulator1 += value * (float)weight1[column];
            accumulator2 += value * (float)weight2[column];
            accumulator3 += value * (float)weight3[column];
        }
        output[row] = accumulator0 * scales[row];
        output[row + 1] = accumulator1 * scales[row + 1];
        output[row + 2] = accumulator2 * scales[row + 2];
        output[row + 3] = accumulator3 * scales[row + 3];
    }
    dense_float_scalar(input, weights + (size_t)row * stride, scales + row,
                       output + row, rows - row, inputs, stride);
}
#endif

static void dense_float(const hq_fargan_model *model, const layer_t *layer,
                        const float *input, float *output)
{
#ifdef SNT_HQ_FARGAN_PROFILE
    const uint64_t profile_started = profile_now_us();
#endif
#ifdef SNT_HQ_FARGAN_FLOAT_CACHE_LIMIT
    const size_t layer_bytes = (size_t)layer->rows * layer->stride;
    const int cached = layer->cache_offset != UINT32_MAX &&
                       model->cached_float_weights &&
                       layer->cache_offset + layer_bytes <= FLOAT_CACHE_LIMIT;
    const int8_t *weights = cached
                                ? model->cached_float_weights + layer->cache_offset
                                : model->weights + layer->weight_offset;
#else
    const int8_t *weights = layer->cache_offset == UINT32_MAX ||
                                    !model->cached_float_weights
                                ? model->weights + layer->weight_offset
                                : model->cached_float_weights + layer->cache_offset;
#ifdef SNT_HQ_FARGAN_PROFILE
    const int cached = weights != model->weights + layer->weight_offset;
#endif
#endif
    const float *scales = (const float *)((const unsigned char *)model->params +
                                          layer->scale_offset);
#ifdef SNT_HQ_FARGAN_FLOAT_ROWS4
    dense_float_rows4(input, weights, scales, output, layer->rows,
                      layer->inputs, layer->stride);
#else
    dense_float_scalar(input, weights, scales, output, layer->rows,
                       layer->inputs, layer->stride);
#endif
#ifdef SNT_HQ_FARGAN_PROFILE
    profile_compute(layer, cached ? PROFILE_FLOAT_CACHE : PROFILE_FLASH,
                    profile_started);
#endif
}

static void dense_quantized(const hq_fargan_model *model, const layer_t *layer,
                            const float *input, float *output, int8_t *quantized)
{
#ifdef SNT_HQ_FARGAN_PROFILE
    const uint64_t profile_started = profile_now_us();
#endif
    for (int column = 0; column < layer->inputs; ++column) {
        int value = (int)floorf(127.0f * input[column] + 0.5f);
        if (value < -127) value = -127;
        if (value > 127) value = 127;
        quantized[column] = (int8_t)value;
    }
#ifdef USE_SNT_MATVEC
    memset(quantized + layer->inputs, 0, layer->stride - layer->inputs);
#ifdef SNT_HQ_FARGAN_Q8_TILE
#ifdef SNT_HQ_FARGAN_Q8_RESIDENT
    const int8_t *resident_weights = model->resident_quantized_weights
        ? resident_q8_weights(model, layer) : NULL;
#else
    const int8_t *resident_weights = NULL;
#endif
    const int use_tile = !resident_weights && model->quantized_tile &&
                         model->quantized_tile_bytes >=
                             layer->stride + HQ_FARGAN_Q8_GUARD_BYTES;
    if (resident_weights) {
        snt_matvec_s8_f32(quantized, resident_weights, (const float *)(
                          (const unsigned char *)model->params + layer->scale_offset),
                          output, layer->rows, layer->stride);
    } else if (use_tile) {
        const size_t rows_per_tile =
            (model->quantized_tile_bytes - HQ_FARGAN_Q8_GUARD_BYTES) /
            layer->stride;
        for (size_t row = 0; row < layer->rows; row += rows_per_tile) {
            size_t rows = layer->rows - row;
            if (rows > rows_per_tile) rows = rows_per_tile;
            const size_t bytes = rows * layer->stride;
#ifdef SNT_HQ_FARGAN_PROFILE
            const uint64_t copy_started = profile_now_us();
#endif
            memcpy(model->quantized_tile, model->weights + layer->weight_offset +
                   row * layer->stride, bytes);
            memset(model->quantized_tile + bytes, 0,
                   HQ_FARGAN_Q8_GUARD_BYTES);
#ifdef SNT_HQ_FARGAN_PROFILE
            profile_copy(layer, copy_started, bytes, 0);
#endif
            snt_matvec_s8_f32(quantized, model->quantized_tile, (const float *)(
                              (const unsigned char *)model->params + layer->scale_offset) + row,
                              output + row, (int)rows, layer->stride);
        }
    } else {
        const float *scales = (const float *)((const unsigned char *)model->params +
                                              layer->scale_offset);
        for (int row = 0; row < layer->rows; ++row) {
            int32_t accumulator = 0;
            const int8_t *weight = model->weights + layer->weight_offset +
                                   (size_t)row * layer->stride;
            for (int column = 0; column < layer->stride; ++column)
                accumulator += (int32_t)quantized[column] * weight[column];
            output[row] = (float)accumulator * scales[row];
        }
    }
#else
    snt_matvec_s8_f32(quantized, model->weights + layer->weight_offset,
                      (const float *)((const unsigned char *)model->params +
                                      layer->scale_offset),
                      output, layer->rows, layer->stride);
#endif
    for (int row = 0; row < layer->rows; ++row) output[row] /= 127.0f;
#else
    const int8_t *weights = model->weights + layer->weight_offset;
    const float *scales = (const float *)((const unsigned char *)model->params +
                                          layer->scale_offset);
    for (int row = 0; row < layer->rows; ++row) {
        int32_t accumulator = 0;
        const int8_t *weight = weights + (size_t)row * layer->stride;
        for (int column = 0; column < layer->inputs; ++column)
            accumulator += (int32_t)quantized[column] * weight[column];
        output[row] = (float)accumulator * (scales[row] / 127.0f);
    }
#endif
#ifdef SNT_HQ_FARGAN_PROFILE
#if defined(SNT_HQ_FARGAN_Q8_TILE) && defined(USE_SNT_MATVEC)
    const int profile_source = resident_weights ? PROFILE_Q8_RESIDENT :
                               use_tile ? PROFILE_Q8_TILE : PROFILE_FLASH;
#else
    const int profile_source = PROFILE_FLASH;
#endif
    profile_compute(layer, profile_source, profile_started);
#endif
}

static void factorized(const hq_fargan_model *model,
                       const layer_t *first, const layer_t *second,
                       const float *input, float *output, runtime_t *runtime)
{
    dense_quantized(model, first, input, runtime->rank, runtime->quantized);
    dense_float(model, second, runtime->rank, output);
}

static int period_from_features(const float *features)
{
    int period = (int)floorf(0.5f + 256.0f / exp2f(features[18] + 1.5f));
    if (period < 1) period = 1;
    if (period > 255) period = 255;
    return period;
}

static void condition_frame(const hq_fargan_model *model,
                            const float *features, int period,
                            runtime_t *runtime)
{
    memcpy(runtime->input, features, 20 * sizeof(float));
    int embedding_row = period - 32;
    if (embedding_row < 0) embedding_row = 0;
    if (embedding_row > 223) embedding_row = 223;
    const int8_t *embedding = model->weights + 299760U + embedding_row * 16;
    const float scale = *(const float *)((const unsigned char *)model->params +
                                         16840U + embedding_row * sizeof(float));
    for (int i = 0; i < 12; ++i)
        runtime->input[20 + i] = embedding[i] * scale;
    dense_float(model, &L_CONDITION_INPUT, runtime->input, runtime->temporary0);
    for (int i = 0; i < 64; ++i) runtime->temporary0[i] = activation_tanh(model, runtime->temporary0[i]);

    memcpy(runtime->input, runtime->condition_state, 128 * sizeof(float));
    memcpy(runtime->input + 128, runtime->temporary0, 64 * sizeof(float));
    dense_quantized(model, &L_CONDITION_CONTEXT, runtime->input,
                    runtime->temporary0, runtime->quantized);
    for (int i = 0; i < 128; ++i) runtime->temporary0[i] = activation_tanh(model, runtime->temporary0[i]);
    dense_quantized(model, &L_CONDITION_OUTPUT, runtime->temporary0,
                    runtime->condition, runtime->quantized);
    for (int i = 0; i < 320; ++i) runtime->condition[i] = activation_tanh(model, runtime->condition[i]);
    memcpy(runtime->condition_state, runtime->input + 64, 128 * sizeof(float));
}

static void glu(const hq_fargan_model *model,
                const layer_t *first, const layer_t *second,
                const float *value, float *output, int width,
                runtime_t *runtime)
{
    factorized(model, first, second, value, output, runtime);
    for (int i = 0; i < width; ++i) output[i] = value[i] * sigmoidf(model, output[i]);
}

static void gru(const hq_fargan_model *model,
                const layer_t *input_first, const layer_t *input_second,
                const layer_t *rec_first, const layer_t *rec_second,
                const float *input, float *state, int width,
                runtime_t *runtime)
{
    factorized(model, input_first, input_second, input,
               runtime->temporary0, runtime);
    factorized(model, rec_first, rec_second, state,
               runtime->temporary1, runtime);
    for (int i = 0; i < width; ++i) {
        const float z = sigmoidf(model, runtime->temporary0[i] + runtime->temporary1[i]);
        const float reset = sigmoidf(model, runtime->temporary0[width + i] +
                                     runtime->temporary1[width + i]);
        const float candidate = activation_tanh(model,
            runtime->temporary0[2 * width + i] +
            reset * runtime->temporary1[2 * width + i]);
        state[i] = z * state[i] + (1.0f - z) * candidate;
    }
}

static void run_subframe(const hq_fargan_model *model, const float *condition,
                         int period, runtime_t *runtime, float output[SUBFRAME])
{
    dense_float(model, &L_CONDITION_GAIN, condition, runtime->temporary0);
    const float gain_bias = *(const float *)((const unsigned char *)model->params + 512U);
    const float gain = expf(runtime->temporary0[0] + gain_bias);
    const float denominator = 1e-5f + gain;
    float *prediction = runtime->prediction;
    float *previous = runtime->previous;
    for (int i = 0; i < 44; ++i) {
        int index = PITCH_MEMORY - period + i - 2;
        if (index >= PITCH_MEMORY) index -= period;
        if (index < 0) index = 0;
        float value = runtime->memory[index] / denominator;
        prediction[i] = fmaxf(-1.0f, fminf(1.0f, value));
    }
    for (int i = 0; i < SUBFRAME; ++i) {
        float value = runtime->memory[PITCH_MEMORY - SUBFRAME + i] / denominator;
        previous[i] = fmaxf(-1.0f, fminf(1.0f, value));
    }
    memcpy(runtime->input, runtime->fwc_state, 164 * sizeof(float));
    memcpy(runtime->input + 164, condition, 80 * sizeof(float));
    memcpy(runtime->input + 244, prediction, 44 * sizeof(float));
    memcpy(runtime->input + 288, previous, 40 * sizeof(float));
    factorized(model, &L_FWC_IN, &L_FWC_OUT, runtime->input,
               runtime->temporary0, runtime);
    for (int i = 0; i < 192; ++i) runtime->temporary0[i] = activation_tanh(model, runtime->temporary0[i]);
    glu(model, &L_FWC_GATE_IN, &L_FWC_GATE_OUT, runtime->temporary0,
        runtime->temporary1, 192, runtime);
    memcpy(runtime->fwc_output, runtime->temporary1, 192 * sizeof(float));

    dense_float(model, &L_PITCH_GAINS, runtime->fwc_output, runtime->temporary1);
    const float *pitch_bias = (const float *)((const unsigned char *)model->params + 17736U);
    float pitch_gains[4];
    for (int i = 0; i < 4; ++i)
        pitch_gains[i] = sigmoidf(model, runtime->temporary1[i] + pitch_bias[i]);

    memcpy(runtime->input, runtime->fwc_output, 192 * sizeof(float));
    for (int i = 0; i < SUBFRAME; ++i) {
        runtime->input[192 + i] = pitch_gains[0] * prediction[2 + i];
        runtime->input[232 + i] = previous[i];
    }
    gru(model, &L_G1_IN_A, &L_G1_IN_B, &L_G1_REC_A, &L_G1_REC_B,
        runtime->input, runtime->gru1, 160, runtime);
    glu(model, &L_G1_GATE_A, &L_G1_GATE_B, runtime->gru1,
        runtime->gru1_output, 160, runtime);

    memcpy(runtime->input, runtime->gru1_output, 160 * sizeof(float));
    for (int i = 0; i < SUBFRAME; ++i) {
        runtime->input[160 + i] = pitch_gains[1] * prediction[2 + i];
        runtime->input[200 + i] = previous[i];
    }
    gru(model, &L_G2_IN_A, &L_G2_IN_B, &L_G2_REC_A, &L_G2_REC_B,
        runtime->input, runtime->gru2, 128, runtime);
    glu(model, &L_G2_GATE_A, &L_G2_GATE_B, runtime->gru2,
        runtime->gru2_output, 128, runtime);

    memcpy(runtime->input, runtime->gru2_output, 128 * sizeof(float));
    for (int i = 0; i < SUBFRAME; ++i) {
        runtime->input[128 + i] = pitch_gains[2] * prediction[2 + i];
        runtime->input[168 + i] = previous[i];
    }
    gru(model, &L_G3_IN_A, &L_G3_IN_B, &L_G3_REC_A, &L_G3_REC_B,
        runtime->input, runtime->gru3, 128, runtime);
    glu(model, &L_G3_GATE_A, &L_G3_GATE_B, runtime->gru3,
        runtime->gru3_output, 128, runtime);

    float *cursor = runtime->input;
    memcpy(cursor, runtime->gru1_output, 160 * sizeof(float)); cursor += 160;
    memcpy(cursor, runtime->gru2_output, 128 * sizeof(float)); cursor += 128;
    memcpy(cursor, runtime->gru3_output, 128 * sizeof(float)); cursor += 128;
    memcpy(cursor, runtime->fwc_output, 192 * sizeof(float)); cursor += 192;
    for (int i = 0; i < SUBFRAME; ++i) *cursor++ = pitch_gains[3] * prediction[2 + i];
    memcpy(cursor, previous, SUBFRAME * sizeof(float));
    factorized(model, &L_SKIP_A, &L_SKIP_B, runtime->input,
               runtime->temporary1, runtime);
    for (int i = 0; i < 128; ++i) runtime->temporary1[i] = activation_tanh(model, runtime->temporary1[i]);
    glu(model, &L_SKIP_GATE_A, &L_SKIP_GATE_B, runtime->temporary1,
        runtime->temporary0, 128, runtime);
    dense_quantized(model, &L_WAVEFORM, runtime->temporary0,
                    runtime->temporary1, runtime->quantized);

    memmove(runtime->memory, runtime->memory + SUBFRAME,
            (PITCH_MEMORY - SUBFRAME) * sizeof(float));
    for (int i = 0; i < SUBFRAME; ++i) {
        const float excitation = activation_tanh(model, runtime->temporary1[i]) * gain;
        runtime->memory[PITCH_MEMORY - SUBFRAME + i] = excitation;
        runtime->deemphasis = excitation + DEEMPHASIS * runtime->deemphasis;
        output[i] = runtime->deemphasis;
    }
    memcpy(runtime->fwc_state, condition, 80 * sizeof(float));
    memcpy(runtime->fwc_state + 80, prediction, 44 * sizeof(float));
    memcpy(runtime->fwc_state + 124, previous, 40 * sizeof(float));
}

static const float *padded_feature(const float *features, int frames, int index)
{
    if (index < 5) return features;
    if (index < frames + 4) return features + (size_t)(index - 4) * 20;
    return features + (size_t)(frames - 1) * 20;
}

int hq_fargan_init(hq_fargan_model *model,
                   const void *weights, size_t weight_bytes,
                   const void *params, size_t param_bytes)
{
    if (!model || !weights || !params || ((uintptr_t)params & 3U) ||
        weight_bytes != HQ_FARGAN_WEIGHT_BYTES ||
        param_bytes != HQ_FARGAN_PARAM_BYTES)
        return HQ_FARGAN_INVALID;
    model->weights = weights;
    model->params = params;
    model->tanh_lut = NULL;
    model->cached_float_weights = NULL;
#ifdef SNT_HQ_FARGAN_Q8_TILE
    model->quantized_tile = NULL;
    model->quantized_tile_bytes = 0;
#ifdef SNT_HQ_FARGAN_Q8_RESIDENT
    model->resident_quantized_weights = NULL;
#endif
#endif
    return HQ_FARGAN_OK;
}

int hq_fargan_cache_float_weights(hq_fargan_model *model,
                                  void *cache, size_t cache_bytes)
{
    static const layer_t *const layers[] = {
        &L_CONDITION_GAIN, &L_CONDITION_INPUT, &L_FWC_OUT, &L_FWC_GATE_OUT,
        &L_G1_IN_B, &L_G1_REC_B, &L_G1_GATE_B, &L_G2_IN_B, &L_G2_REC_B,
        &L_G2_GATE_B, &L_G3_IN_B, &L_G3_REC_B, &L_G3_GATE_B, &L_PITCH_GAINS,
        &L_SKIP_B, &L_SKIP_GATE_B,
    };
#ifdef SNT_HQ_FARGAN_Q8_RESIDENT
    if (!model || !model->weights) return HQ_FARGAN_INVALID;
    model->cached_float_weights = NULL;
    model->quantized_tile = NULL;
    model->quantized_tile_bytes = 0;
    model->resident_quantized_weights = NULL;
#ifdef SNT_HQ_FARGAN_PROFILE
    profile_begin(model, 1);
#endif
    if (!cache || cache_bytes < HQ_FARGAN_FLOAT_CACHE_BYTES)
        return HQ_FARGAN_INVALID;
    const size_t resident_bytes = HQ_FARGAN_RESIDENT_Q8_BYTES;
    unsigned char *resident = align16_ptr((unsigned char *)cache + FLOAT_CACHE_LIMIT);
    const size_t resident_offset = (uintptr_t)resident - (uintptr_t)cache;
    if (resident_offset > cache_bytes ||
        resident_bytes > cache_bytes - resident_offset ||
        HQ_FARGAN_MIN_Q8_TILE_BYTES >
            cache_bytes - resident_offset - resident_bytes)
        return HQ_FARGAN_INVALID;
#else
    if (!model || !model->weights || !cache ||
        cache_bytes < HQ_FARGAN_FLOAT_CACHE_BYTES)
        return HQ_FARGAN_INVALID;
#endif
#if defined(SNT_HQ_FARGAN_PROFILE) || defined(SNT_HQ_FARGAN_Q8_TILE) || \
    defined(SNT_HQ_FARGAN_FLOAT_CACHE_LIMIT)
#if defined(SNT_HQ_FARGAN_PROFILE) && !defined(SNT_HQ_FARGAN_Q8_RESIDENT)
    profile_begin(model, 1);
#endif
    for (size_t i = 0; i < sizeof(layers) / sizeof(layers[0]); ++i) {
        const layer_t *layer = layers[i];
        const size_t bytes = (size_t)layer->rows * layer->stride;
        if (layer->cache_offset + bytes > FLOAT_CACHE_LIMIT) continue;
#ifdef SNT_HQ_FARGAN_PROFILE
        const uint64_t copy_started = profile_now_us();
#endif
        memcpy((int8_t *)cache + layer->cache_offset,
               model->weights + layer->weight_offset,
               bytes);
#ifdef SNT_HQ_FARGAN_PROFILE
        profile_copy(layer, copy_started, bytes, 1);
#endif
    }
#ifdef SNT_HQ_FARGAN_Q8_RESIDENT
    unsigned char *cursor = resident;
    for (size_t i = 0; i < sizeof(s_resident_q8_layers) /
                           sizeof(s_resident_q8_layers[0]); ++i) {
        const layer_t *layer = s_resident_q8_layers[i];
        const size_t bytes = (size_t)layer->rows * layer->stride;
#ifdef SNT_HQ_FARGAN_PROFILE
        const uint64_t copy_started = profile_now_us();
#endif
        memcpy(cursor, model->weights + layer->weight_offset, bytes);
        memset(cursor + bytes, 0, HQ_FARGAN_Q8_GUARD_BYTES);
#ifdef SNT_HQ_FARGAN_PROFILE
        profile_copy(layer, copy_started, bytes, 1);
#endif
        cursor += bytes + HQ_FARGAN_Q8_GUARD_BYTES;
    }
#endif
#ifdef SNT_HQ_FARGAN_Q8_TILE
#ifdef SNT_HQ_FARGAN_Q8_RESIDENT
    unsigned char *tile = resident + resident_bytes;
    model->resident_quantized_weights = (int8_t *)resident;
#else
    unsigned char *tile = align16_ptr((unsigned char *)cache + FLOAT_CACHE_LIMIT);
#endif
    const size_t tile_offset = (size_t)(tile - (unsigned char *)cache);
    model->quantized_tile = tile_offset < cache_bytes ? (int8_t *)tile : NULL;
    model->quantized_tile_bytes = tile_offset < cache_bytes
                                      ? cache_bytes - tile_offset : 0;
#endif
#else
    for (size_t i = 0; i < sizeof(layers) / sizeof(layers[0]); ++i) {
        const layer_t *layer = layers[i];
        memcpy((int8_t *)cache + layer->cache_offset,
               model->weights + layer->weight_offset,
               (size_t)layer->rows * layer->stride);
    }
#endif
    model->cached_float_weights = cache;
    return HQ_FARGAN_OK;
}

int hq_fargan_set_tanh_lut(hq_fargan_model *model,
                           const void *lut, size_t lut_bytes)
{
    if (!model || !lut || lut_bytes != 8193U * sizeof(float) ||
        ((uintptr_t)lut & 3U))
        return HQ_FARGAN_INVALID;
    model->tanh_lut = lut;
    return HQ_FARGAN_OK;
}

size_t hq_fargan_workspace_bytes(void)
{
    return sizeof(runtime_t) + 15U;
}

int hq_fargan_synthesize(const hq_fargan_model *model,
                         const float *features, int frame_count,
                         float *audio, size_t audio_samples,
                         void *workspace, size_t workspace_bytes)
{
    return hq_fargan_synthesize_streaming(
        model, features, frame_count, audio, audio_samples, NULL, NULL,
        workspace, workspace_bytes);
}

int hq_fargan_synthesize_streaming(const hq_fargan_model *model,
                                   const float *features, int frame_count,
                                   float *audio, size_t audio_samples,
                                   hq_fargan_audio_cb callback, void *user,
                                   void *workspace, size_t workspace_bytes)
{
    if (!model || !model->weights || !model->params || !features ||
        !audio || frame_count < 1 || !workspace ||
        audio_samples < (size_t)frame_count * HQ_FARGAN_FRAME_SAMPLES)
        return HQ_FARGAN_INVALID;
    if (workspace_bytes < hq_fargan_workspace_bytes()) return HQ_FARGAN_WORKSPACE;
    runtime_t *runtime = (runtime_t *)align16_ptr(workspace);
    memset(runtime, 0, sizeof(*runtime));
#ifdef SNT_HQ_FARGAN_PROFILE
    profile_begin(model, 0);
#endif

    int period = 0;
    int last_period = 0;
    for (int frame = 0; frame < 5; ++frame) {
        last_period = period;
        const float *value = padded_feature(features, frame_count, frame);
        period = period_from_features(value);
        condition_frame(model, value, period, runtime);
    }
    float subframe[SUBFRAME];
    for (int sub = 0; sub < SUBFRAMES; ++sub) {
        run_subframe(model, runtime->condition + sub * 80,
                     last_period, runtime, subframe);
        memset(runtime->memory + PITCH_MEMORY - SUBFRAME, 0,
               SUBFRAME * sizeof(float));
    }
    runtime->deemphasis = 0.0f;

    size_t raw_sample = 0;
    size_t retained_samples = 0;
    size_t emitted_samples = 0;
    const size_t keep_begin = 80;
    const size_t keep_end = keep_begin + (size_t)frame_count * 160;
    for (int frame = 5; frame < frame_count + 6; ++frame) {
        const float *value = padded_feature(features, frame_count, frame);
        period = period_from_features(value);
        condition_frame(model, value, period, runtime);
        for (int sub = 0; sub < SUBFRAMES; ++sub) {
            run_subframe(model, runtime->condition + sub * 80,
                         last_period, runtime, subframe);
            for (int i = 0; i < SUBFRAME; ++i, ++raw_sample) {
                if (raw_sample >= keep_begin && raw_sample < keep_end) {
                    audio[retained_samples++] = subframe[i];
                }
            }
            if (callback && retained_samples - emitted_samples >=
                                HQ_FARGAN_STREAM_BLOCK_SAMPLES) {
                if (callback(audio + emitted_samples,
                             HQ_FARGAN_STREAM_BLOCK_SAMPLES, user) != 0)
                    return HQ_FARGAN_CALLBACK;
                emitted_samples += HQ_FARGAN_STREAM_BLOCK_SAMPLES;
            }
        }
        last_period = period;
#ifdef ESP_PLATFORM
        vTaskDelay(1);
#endif
    }
    if (callback && emitted_samples < retained_samples &&
        callback(audio + emitted_samples,
                 (int)(retained_samples - emitted_samples), user) != 0)
        return HQ_FARGAN_CALLBACK;
#ifdef SNT_HQ_FARGAN_PROFILE
    profile_report(model);
#endif
    return HQ_FARGAN_OK;
}
