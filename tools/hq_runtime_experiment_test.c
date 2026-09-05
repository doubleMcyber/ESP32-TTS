#include "hq_fargan.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define INTERNAL_ARENA_BYTES 163840U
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
int main(int argc, char **argv)
{
    if (argc != 4) {
        fprintf(stderr, "usage: %s weights params features\n", argv[0]);
        return 2;
    }
    size_t weight_bytes = 0, param_bytes = 0, feature_bytes = 0;
    int8_t *weights = load(argv[1], &weight_bytes);
    float *params = load(argv[2], &param_bytes);
    float *features = load(argv[3], &feature_bytes);
    const int frames = (int)(feature_bytes / (HQ_FARGAN_FEATURES * sizeof(float)));
    const size_t samples = (size_t)frames * HQ_FARGAN_FRAME_SAMPLES;
    const size_t workspace_bytes = hq_fargan_workspace_bytes();
    float *plain = malloc(samples * sizeof(*plain)),
          *experiment = malloc(samples * sizeof(*experiment));
    void *workspace = malloc(workspace_bytes), *arena = malloc(INTERNAL_ARENA_BYTES);
    hq_fargan_model baseline, candidate;
    int rc = !weights || !params || !features || !plain || !experiment || !workspace || !arena ||
             feature_bytes % (HQ_FARGAN_FEATURES * sizeof(float));
    if (!rc) rc = hq_fargan_init(&baseline, weights, weight_bytes, params, param_bytes);
    if (!rc) rc = hq_fargan_init(&candidate, weights, weight_bytes, params, param_bytes);
    if (!rc) rc = hq_fargan_synthesize(&baseline, features, frames, plain,
                                        samples, workspace, workspace_bytes);
    if (!rc) rc = hq_fargan_cache_float_weights(
        &candidate, arena, INTERNAL_ARENA_BYTES);
    if (!rc) rc = hq_fargan_synthesize(&candidate, features, frames, experiment,
                                        samples, workspace, workspace_bytes);
    const int equal = !rc && !memcmp(plain, experiment, samples * sizeof(*plain));
#ifdef SNT_HQ_FARGAN_Q8_TILE
    const size_t tile_bytes = candidate.quantized_tile_bytes;
#else
    const size_t tile_bytes = 0;
#endif
    printf("frames=%d samples=%zu float_cache_limit=%u tile_bytes=%zu "
           "equal=%s rc=%d\n", frames, samples,
           (unsigned)SNT_HQ_FARGAN_FLOAT_CACHE_LIMIT, tile_bytes,
           equal ? "yes" : "no", rc);
    free(weights); free(params); free(features); free(plain);
    free(experiment); free(workspace); free(arena);
    return rc || !equal;
}
