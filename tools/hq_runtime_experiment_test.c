#include "hq_fargan.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define INTERNAL_ARENA_BYTES 163840U
#define MINIMUM_TILE_BYTES 208U
#ifdef SNT_HQ_FARGAN_HOST_MATVEC
void snt_matvec_s8_f32(const int8_t *act, const int8_t *weights,
                       const float *scales, float *output, int rows, int length)
{
    if ((uintptr_t)weights & 15U) abort();
    volatile int8_t guard = weights[(size_t)rows * length + 15U]; (void)guard;
    for (int row = 0; row < rows; ++row) {
        int32_t accumulator = 0;
        for (int column = 0; column < length; ++column)
            accumulator += (int32_t)act[column] * weights[(size_t)row * length + column];
        output[row] = (float)accumulator * scales[row];
    }
}
#endif
#ifndef SNT_HQ_FARGAN_FLOAT_CACHE_LIMIT
#define SNT_HQ_FARGAN_FLOAT_CACHE_LIMIT HQ_FARGAN_FLOAT_CACHE_BYTES
#endif

static void *load(const char *path, size_t *bytes)
{
    FILE *file = fopen(path, "rb");
    if (!file || fseek(file, 0, SEEK_END)) return NULL;
    long length = ftell(file);
    if (length <= 0 || fseek(file, 0, SEEK_SET)) return NULL;
    void *data = malloc((size_t)length);
    if (!data || fread(data, 1, (size_t)length, file) != (size_t)length)
        free(data), data = NULL;
    fclose(file);
    *bytes = data ? (size_t)length : 0;
    return data;
}

static int audio_is_finite_and_non_silent(const float *audio, size_t samples)
{
    double energy = 0.0;
    for (size_t i = 0; i < samples; ++i) {
        if (!isfinite(audio[i])) return 0;
        energy += (double)audio[i] * audio[i];
    }
    return isfinite(energy) && energy > 0.0;
}

static int compare_mode(const char *name, int use_lut,
                        const int8_t *weights, size_t weight_bytes,
                        const float *params, size_t param_bytes,
                        const float *features, int frames,
                        const float *lut, size_t lut_bytes)
{
    const size_t samples = (size_t)frames * HQ_FARGAN_FRAME_SAMPLES;
    const size_t workspace_bytes = hq_fargan_workspace_bytes();
    float *plain = malloc(samples * sizeof(*plain)),
          *experiment = malloc(samples * sizeof(*experiment));
    void *workspace = malloc(workspace_bytes), *arena = malloc(INTERNAL_ARENA_BYTES);
    hq_fargan_model baseline = {0}, candidate = {0};
    int rc = !weights || !params || !features || !plain || !experiment || !workspace || !arena ||
             !lut;
    if (!rc) rc = hq_fargan_init(&baseline, weights, weight_bytes, params, param_bytes);
    if (!rc) rc = hq_fargan_init(&candidate, weights, weight_bytes, params, param_bytes);
    if (!rc && use_lut) rc = hq_fargan_set_tanh_lut(&baseline, lut, lut_bytes);
    if (!rc && use_lut) rc = hq_fargan_set_tanh_lut(&candidate, lut, lut_bytes);
    const int invalid_capacity = !rc && hq_fargan_cache_float_weights(
        &candidate, arena, HQ_FARGAN_FLOAT_CACHE_BYTES - 1U) == HQ_FARGAN_INVALID;
    if (!rc && !invalid_capacity) rc = 1;
    if (!rc) rc = hq_fargan_synthesize(&baseline, features, frames, plain,
                                        samples, workspace, workspace_bytes);
    if (!rc) rc = hq_fargan_cache_float_weights(
        &candidate, arena, INTERNAL_ARENA_BYTES);
    if (!rc) rc = hq_fargan_synthesize(&candidate, features, frames, experiment,
                                        samples, workspace, workspace_bytes);
    const int finite = !rc && audio_is_finite_and_non_silent(plain, samples) &&
                       audio_is_finite_and_non_silent(experiment, samples);
    const int equal = finite && !memcmp(plain, experiment, samples * sizeof(*plain));
#ifdef SNT_HQ_FARGAN_Q8_TILE
    const size_t tile_bytes = candidate.quantized_tile_bytes;
    const int tile_ready = tile_bytes >= MINIMUM_TILE_BYTES;
#else
    const size_t tile_bytes = 0;
    const int tile_ready = 1;
#endif
    printf("mode=%s frames=%d samples=%zu float_cache_limit=%u tile_bytes=%zu "
           "invalid_capacity=%s finite=%s equal=%s rc=%d\n", name, frames, samples,
           (unsigned)SNT_HQ_FARGAN_FLOAT_CACHE_LIMIT, tile_bytes,
           invalid_capacity ? "rejected" : "accepted", finite ? "yes" : "no",
           equal ? "yes" : "no", rc);
    free(plain); free(experiment); free(workspace); free(arena);
    return rc || !invalid_capacity || !tile_ready || !equal;
}

int main(int argc, char **argv)
{
    if (argc != 5) {
        fprintf(stderr, "usage: %s weights params features tanh_lut\n", argv[0]);
        return 2;
    }
    size_t weight_bytes = 0, param_bytes = 0, feature_bytes = 0, lut_bytes = 0;
    int8_t *weights = load(argv[1], &weight_bytes);
    float *params = load(argv[2], &param_bytes);
    float *features = load(argv[3], &feature_bytes);
    float *lut = load(argv[4], &lut_bytes);
    if (!weights || !params || !features || !lut ||
        feature_bytes % (HQ_FARGAN_FEATURES * sizeof(float)))
        return 2;
    const int frames = (int)(feature_bytes /
                             (HQ_FARGAN_FEATURES * sizeof(float)));
    int failed = compare_mode("exact", 0, weights, weight_bytes, params,
                              param_bytes, features, frames, lut, lut_bytes);
    failed |= compare_mode("lut", 1, weights, weight_bytes, params,
                           param_bytes, features, frames, lut, lut_bytes);
    free(weights); free(params); free(features); free(lut);
    return failed ? 1 : 0;
}
