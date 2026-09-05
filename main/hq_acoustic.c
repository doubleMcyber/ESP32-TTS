#include "hq_acoustic.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

#define KERNEL 5
#define MAX_STRIDE 320
#define CORRELATION_CHANNEL 19
#define CORRELATION_LOWER (-1.3037366827040633f)
#define CORRELATION_UPPER 1.6535121637343038f
#define BOUND_BETA 20.0f

typedef struct {
    uint32_t weight_offset;
    uint32_t scale_offset;
    uint32_t bias_offset;
    uint16_t rows;
    uint16_t stride;
    uint16_t inputs;
    uint8_t kernel;
    uint8_t dilation;
} layer_t;

typedef struct {
    layer_t first;
    layer_t second;
    uint32_t residual_scale_offset;
} block_t;

#define LAYER(w, s, b, r, stride, in, k, d) \
    {w##U, s##U, b##U, r, stride, in, k, d}

static const layer_t s_duration_hidden =
    LAYER(0, 256, 0, 64, 192, 64, 3, 1);
static const layer_t s_duration_output =
    LAYER(12304, 516, 512, 1, 64, 64, 1, 1);
static const layer_t s_feature_output =
    LAYER(23792, 1312, 1232, 20, 64, 64, 1, 1);
static const layer_t s_frame_input =
    LAYER(516992, 13984, 13728, 64, 80, 67, 1, 1);
static const layer_t s_token_input =
    LAYER(768080, 20664, 20408, 64, 80, 66, 1, 1);

#define BLOCK(w1, s1, b1, w2, s2, b2, rs, d) \
    {LAYER(w1, s1, b1, 64, 320, 64, 5, d), \
     LAYER(w2, s2, b2, 64, 320, 64, 5, d), rs##U}

static const block_t s_token_blocks[] = {
    BLOCK(522128, 14496, 14240, 542624, 15012, 14756, 14752, 1),
    BLOCK(563120, 15524, 15268, 583616, 16040, 15784, 15780, 2),
    BLOCK(604112, 16552, 16296, 624608, 17068, 16812, 16808, 4),
    BLOCK(645104, 17580, 17324, 665600, 18096, 17840, 17836, 8),
    BLOCK(686096, 18608, 18352, 706592, 19124, 18868, 18864, 16),
    BLOCK(727088, 19636, 19380, 747584, 20152, 19896, 19892, 32),
};

static const block_t s_frame_blocks[] = {
    BLOCK(25088, 1648, 1392, 45584, 2164, 1908, 1904, 1),
    BLOCK(66080, 2676, 2420, 86576, 3192, 2936, 2932, 2),
    BLOCK(189056, 5760, 5504, 209552, 6276, 6020, 6016, 4),
    BLOCK(230048, 6788, 6532, 250544, 7304, 7048, 7044, 8),
    BLOCK(271040, 7816, 7560, 291536, 8332, 8076, 8072, 1),
    BLOCK(312032, 8844, 8588, 332528, 9360, 9104, 9100, 2),
    BLOCK(353024, 9872, 9616, 373520, 10388, 10132, 10128, 4),
    BLOCK(394016, 10900, 10644, 414512, 11416, 11160, 11156, 8),
    BLOCK(435008, 11928, 11672, 455504, 12444, 12188, 12184, 1),
    BLOCK(476000, 12956, 12700, 496496, 13472, 13216, 13212, 2),
    BLOCK(107072, 3704, 3448, 127568, 4220, 3964, 3960, 4),
    BLOCK(148064, 4732, 4476, 168560, 5248, 4992, 4988, 8),
};

static const float s_mean[HQ_ACOUSTIC_CHANNELS] = {
    1.8413623571f, 0.2218334079f, 0.1227750853f, 0.6637033224f,
    -0.3593873680f, -0.2062553763f, -0.3703756034f, -0.01770365797f,
    -0.01918001473f, -0.3642279804f, -0.2914562225f, -0.1012666225f,
    -0.1251988709f, -0.1480149925f, -0.02630820312f, -0.1090145707f,
    -0.03761105984f, -0.007940085605f, 0.1358511448f, -0.05913854390f,
};

static const float s_std[HQ_ACOUSTIC_CHANNELS] = {
    7.8771562576f, 2.8530156612f, 1.4484087229f, 1.2405749559f,
    0.8762590885f, 0.6537492871f, 0.6476525068f, 0.5453534126f,
    0.4598127007f, 0.4315792620f, 0.3452445865f, 0.3380959034f,
    0.2678673863f, 0.2349611521f, 0.2210051417f, 0.1904935380f,
    0.1850338578f, 0.1671689898f, 0.2911011875f, 0.3381514549f,
};

static size_t align16(size_t value)
{
    return (value + 15U) & ~(size_t)15U;
}

static unsigned char *align16_ptr(void *pointer)
{
    uintptr_t value = (uintptr_t)pointer;
    return (unsigned char *)((value + 15U) & ~(uintptr_t)15U);
}

#if defined(ESP_PLATFORM) || defined(HQ_ACOUSTIC_FAST_MATH)
static float s_exp2_lut[65];
static int s_exp2_ready;

static float acoustic_fast_exp(float value)
{
    if (!s_exp2_ready) {
        for (int i = 0; i <= 64; ++i) s_exp2_lut[i] = powf(2.0f, i / 64.0f);
        s_exp2_ready = 1;
    }
    if (value < -87.0f) return 0.0f;
    if (value > 88.0f) value = 88.0f;
    const float base2 = value * 1.44269504088896f;
    const float integral = floorf(base2);
    const float fraction = base2 - integral;
    const int index = (int)(fraction * 64.0f);
    const float position = fraction * 64.0f - index;
    const float mantissa = s_exp2_lut[index] +
        (s_exp2_lut[index + 1] - s_exp2_lut[index]) * position;
    union { float value; int32_t bits; } exponent;
    exponent.bits = (int32_t)((integral + 127.0f) * 8388608.0f);
    return exponent.value * mantissa;
}
#endif

static float silu(float value)
{
#if defined(ESP_PLATFORM) || defined(HQ_ACOUSTIC_FAST_MATH)
    const float denominator = 1.0f + acoustic_fast_exp(-value);
    union { float value; int32_t bits; } seed = {.value = denominator};
    seed.bits = 0x7EF311C3 - seed.bits;
    float reciprocal = seed.value;
    reciprocal *= 2.0f - denominator * reciprocal;
    reciprocal *= 2.0f - denominator * reciprocal;
    return value * reciprocal;
#else
    return value / (1.0f + expf(-value));
#endif
}

static float softplus(float value)
{
    const float scaled = value * BOUND_BETA;
    if (scaled > 20.0f) return value;
    if (scaled < -20.0f) return expf(scaled) / BOUND_BETA;
    return log1pf(expf(scaled)) / BOUND_BETA;
}

static void linear(const hq_acoustic_model *model, const layer_t *layer,
                   const float *input, float *output)
{
    const int8_t *weights = model->weights + layer->weight_offset;
    const float *scales = (const float *)((const unsigned char *)model->params +
                                          layer->scale_offset);
    const float *bias = (const float *)((const unsigned char *)model->params +
                                        layer->bias_offset);
    for (int row = 0; row < layer->rows; ++row) {
        float accumulator = 0.0f;
        for (int column = 0; column < layer->inputs; ++column)
            accumulator += input[column] *
                           (float)weights[(size_t)row * layer->stride + column];
        output[row] = accumulator * scales[row] + bias[row];
    }
}

static void conv1d(const hq_acoustic_model *model, const layer_t *layer,
                   const float *input, float *output, int length)
{
    const int8_t *weights = model->weights + layer->weight_offset;
    const float *scales = (const float *)((const unsigned char *)model->params +
                                          layer->scale_offset);
    const float *bias = (const float *)((const unsigned char *)model->params +
                                        layer->bias_offset);
    const int radius = layer->kernel / 2;
    for (int row = 0; row < layer->rows; ++row) {
        const int8_t *row_weights = weights + (size_t)row * layer->stride;
        for (int time = 0; time < length; ++time) {
            float accumulator = 0.0f;
            for (int channel = 0; channel < layer->inputs; ++channel) {
                const float *source = input + (size_t)channel * length;
                for (int tap = 0; tap < layer->kernel; ++tap) {
                    const int at = time + (tap - radius) * layer->dilation;
                    if ((unsigned)at < (unsigned)length)
                        accumulator += source[at] *
                            (float)row_weights[channel * layer->kernel + tap];
                }
            }
            output[(size_t)row * length + time] =
                accumulator * scales[row] + bias[row];
        }
    }
}

static void residual_blocks(const hq_acoustic_model *model,
                            const block_t *blocks, size_t count,
                            float *value, float *temporary, int length)
{
    const unsigned char *params = (const unsigned char *)model->params;
    for (size_t block = 0; block < count; ++block) {
        conv1d(model, &blocks[block].first, value, temporary, length);
        for (int i = 0; i < HQ_ACOUSTIC_WIDTH * length; ++i)
            temporary[i] = silu(temporary[i]);
        const float scale = *(const float *)(params +
                                             blocks[block].residual_scale_offset);
        const layer_t *layer = &blocks[block].second;
        const int8_t *weights = model->weights + layer->weight_offset;
        const float *scales = (const float *)(params + layer->scale_offset);
        const float *bias = (const float *)(params + layer->bias_offset);
        const int radius = layer->kernel / 2;
        for (int row = 0; row < layer->rows; ++row) {
            const int8_t *row_weights = weights + (size_t)row * layer->stride;
            for (int time = 0; time < length; ++time) {
                float accumulator = 0.0f;
                for (int channel = 0; channel < layer->inputs; ++channel) {
                    const float *source = temporary + (size_t)channel * length;
                    for (int tap = 0; tap < layer->kernel; ++tap) {
                        const int at = time + (tap - radius) * layer->dilation;
                        if ((unsigned)at < (unsigned)length)
                            accumulator += source[at] *
                                (float)row_weights[channel * layer->kernel + tap];
                    }
                }
                value[(size_t)row * length + time] += scale *
                    (accumulator * scales[row] + bias[row]);
            }
        }
#ifdef ESP_PLATFORM
        vTaskDelay(1);
#endif
    }
}

int hq_acoustic_init(hq_acoustic_model *model,
                     const void *weights, size_t weight_bytes,
                     const void *params, size_t param_bytes)
{
    if (!model || !weights || !params ||
        weight_bytes != HQ_ACOUSTIC_WEIGHT_BYTES ||
        param_bytes != HQ_ACOUSTIC_PARAM_BYTES || ((uintptr_t)params & 3U))
        return HQ_ACOUSTIC_INVALID;
    model->weights = weights;
    model->params = params;
    return HQ_ACOUSTIC_OK;
}

size_t hq_acoustic_workspace_bytes(int max_ids, int max_frames)
{
    if (max_ids <= 0 || max_frames <= 0) return 0;
    const size_t element_bytes = HQ_ACOUSTIC_WIDTH * sizeof(float);
    if ((size_t)max_ids > (SIZE_MAX - 15U) / element_bytes ||
        (size_t)max_frames > (SIZE_MAX - 15U) / element_bytes)
        return 0;
    const size_t context = (size_t)max_ids * element_bytes;
    const size_t frame = (size_t)max_frames * element_bytes;
    if (frame > (SIZE_MAX - context - 15U) / 2U) return 0;
    return align16(context) + 2U * align16(frame) + 15U;
}

int hq_acoustic_predict(const hq_acoustic_model *model,
                        const int32_t *ids, int id_count,
                        int max_duration, int max_frames,
                        int32_t *durations, float *features,
                        int *frames_out,
                        void *workspace, size_t workspace_bytes)
{
    if (!model || !model->weights || !model->params || !ids || !durations ||
        !features || !frames_out || !workspace || id_count <= 0 ||
        max_duration <= 0 || max_frames <= 0)
        return HQ_ACOUSTIC_INVALID;
    if ((int64_t)id_count * 5 / 2 > max_frames)
        return HQ_ACOUSTIC_FRAME_LIMIT;
    for (int i = 0; i < id_count; ++i)
        if ((unsigned)ids[i] >= HQ_ACOUSTIC_VOCAB) return HQ_ACOUSTIC_INVALID;
    const size_t need = hq_acoustic_workspace_bytes(id_count, max_frames);
    if (!need || workspace_bytes < need) return HQ_ACOUSTIC_WORKSPACE;

    unsigned char *cursor = align16_ptr(workspace);
    float *context = (float *)cursor;
    cursor += align16((size_t)HQ_ACOUSTIC_WIDTH * id_count * sizeof(float));
    float *value = (float *)cursor;
    cursor += align16((size_t)HQ_ACOUSTIC_WIDTH * max_frames * sizeof(float));
    float *temporary = (float *)cursor;

    const int8_t *embedding = model->weights + 12384U;
    const float *embedding_scales =
        (const float *)((const unsigned char *)model->params + 520U);
    const float length_value = fminf(1.0f, log1pf((float)id_count) /
                                           log1pf(512.0f));
    float input[80] = {0};
    float output[HQ_ACOUSTIC_WIDTH];
    for (int time = 0; time < id_count; ++time) {
        const int id = ids[time];
        const int8_t *row = embedding + (size_t)id * HQ_ACOUSTIC_WIDTH;
        for (int channel = 0; channel < HQ_ACOUSTIC_WIDTH; ++channel)
            input[channel] = (float)row[channel] * embedding_scales[id];
        input[64] = id_count == 1 ? -1.0f :
                    -1.0f + 2.0f * time / (float)(id_count - 1);
        input[65] = length_value;
        linear(model, &s_token_input, input, output);
        for (int channel = 0; channel < HQ_ACOUSTIC_WIDTH; ++channel)
            value[(size_t)channel * id_count + time] = output[channel];
    }
    residual_blocks(model, s_token_blocks,
                    sizeof(s_token_blocks) / sizeof(s_token_blocks[0]),
                    value, temporary, id_count);
    memcpy(context, value,
           (size_t)HQ_ACOUSTIC_WIDTH * id_count * sizeof(float));

    conv1d(model, &s_duration_hidden, context, temporary, id_count);
    for (int i = 0; i < HQ_ACOUSTIC_WIDTH * id_count; ++i)
        temporary[i] = silu(temporary[i]);
    int64_t duration_sum = 0;
    for (int time = 0; time < id_count; ++time) {
        for (int channel = 0; channel < HQ_ACOUSTIC_WIDTH; ++channel)
            input[channel] = temporary[(size_t)channel * id_count + time];
        linear(model, &s_duration_output, input, output);
        long duration = lrintf(expm1f(output[0]));
        if (duration < 1) duration = 1;
        if (duration > max_duration) duration = max_duration;
        durations[time] = (int32_t)duration;
        duration_sum += duration;
        if (duration_sum > max_frames) return HQ_ACOUSTIC_FRAME_LIMIT;
    }
    const int64_t frame_count = 5 * duration_sum / 2;
    if (frame_count <= 0 || frame_count > max_frames)
        return HQ_ACOUSTIC_FRAME_LIMIT;
    const int frames = (int)frame_count;

    int owner = 0;
    int boundary = durations[0];
    for (int time = 0; time < frames; ++time) {
        const float center = ((float)time + 0.5f) / 2.5f;
        while (owner + 1 < id_count && center >= boundary) {
            ++owner;
            boundary += durations[owner];
        }
        const int start = boundary - durations[owner];
        const float phase = (center - start) / durations[owner];
        for (int channel = 0; channel < HQ_ACOUSTIC_WIDTH; ++channel)
            input[channel] = context[(size_t)channel * id_count + owner];
        input[64] = 2.0f * phase - 1.0f;
        input[65] = frames == 1 ? -1.0f :
                    -1.0f + 2.0f * time / (float)(frames - 1);
        input[66] = log1pf((float)durations[owner]) / log1pf(80.0f);
        linear(model, &s_frame_input, input, output);
        for (int channel = 0; channel < HQ_ACOUSTIC_WIDTH; ++channel)
            value[(size_t)channel * frames + time] = output[channel];
    }
    residual_blocks(model, s_frame_blocks,
                    sizeof(s_frame_blocks) / sizeof(s_frame_blocks[0]),
                    value, temporary, frames);

    for (int time = 0; time < frames; ++time) {
        for (int channel = 0; channel < HQ_ACOUSTIC_WIDTH; ++channel)
            input[channel] = silu(value[(size_t)channel * frames + time]);
        linear(model, &s_feature_output, input, output);
        output[CORRELATION_CHANNEL] = CORRELATION_LOWER +
            softplus(output[CORRELATION_CHANNEL] - CORRELATION_LOWER) -
            softplus(output[CORRELATION_CHANNEL] - CORRELATION_UPPER);
        for (int channel = 0; channel < HQ_ACOUSTIC_CHANNELS; ++channel)
            features[(size_t)time * HQ_ACOUSTIC_CHANNELS + channel] =
                output[channel] * s_std[channel] + s_mean[channel];
        float *correlation = features +
            (size_t)time * HQ_ACOUSTIC_CHANNELS + CORRELATION_CHANNEL;
        if (*correlation < -0.5f) *correlation = -0.5f;
        if (*correlation > 0.5f) *correlation = 0.5f;
    }
    *frames_out = frames;
    return HQ_ACOUSTIC_OK;
}
