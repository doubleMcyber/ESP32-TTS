#include "hq_fargan.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void *load(const char *path, size_t *bytes)
{
    FILE *file = fopen(path, "rb");
    if (!file || fseek(file, 0, SEEK_END)) return NULL;
    long length = ftell(file);
    if (length <= 0 || fseek(file, 0, SEEK_SET)) return NULL;
    void *data = malloc((size_t)length);
    if (!data || fread(data, 1, (size_t)length, file) != (size_t)length) {
        free(data);
        data = NULL;
    }
    fclose(file);
    *bytes = data ? (size_t)length : 0;
    return data;
}

static int compare_mode(const char *name, int use_lut,
                        const int8_t *weights, size_t weight_bytes,
                        const float *params, size_t param_bytes,
                        const float *features, int frames,
                        const float *lut, size_t lut_bytes)
{
    const size_t samples = (size_t)frames * HQ_FARGAN_FRAME_SAMPLES;
    const size_t workspace_bytes = hq_fargan_workspace_bytes();
    float *plain = malloc(samples * sizeof(*plain));
    float *cached = malloc(samples * sizeof(*cached));
    void *workspace = malloc(workspace_bytes);
    void *cache = malloc(HQ_FARGAN_FLOAT_CACHE_BYTES);
    hq_fargan_model first, second;
    int rc = !plain || !cached || !workspace || !cache;
    if (!rc) rc = hq_fargan_init(&first, weights, weight_bytes,
                                  params, param_bytes);
    if (!rc) rc = hq_fargan_init(&second, weights, weight_bytes,
                                  params, param_bytes);
    if (!rc && use_lut) rc = hq_fargan_set_tanh_lut(&first, lut, lut_bytes);
    if (!rc && use_lut) rc = hq_fargan_set_tanh_lut(&second, lut, lut_bytes);
    if (!rc && hq_fargan_cache_float_weights(
                   &second, cache, HQ_FARGAN_FLOAT_CACHE_BYTES - 1) !=
                   HQ_FARGAN_INVALID)
        rc = 1;
    if (!rc) rc = hq_fargan_cache_float_weights(
        &second, cache, HQ_FARGAN_FLOAT_CACHE_BYTES);
    if (!rc) rc = hq_fargan_synthesize(&first, features, frames, plain,
                                        samples, workspace, workspace_bytes);
    if (!rc) rc = hq_fargan_synthesize(&second, features, frames, cached,
                                        samples, workspace, workspace_bytes);
    const int equal = !rc && memcmp(plain, cached, samples * sizeof(*plain)) == 0;
    printf("mode=%s frames=%d samples=%zu cache_bytes=%u equal=%s rc=%d\n",
           name, frames, samples, HQ_FARGAN_FLOAT_CACHE_BYTES,
           equal ? "yes" : "no", rc);
    free(plain); free(cached); free(workspace); free(cache);
    return rc || !equal;
}

int main(int argc, char **argv)
{
    if (argc != 5) {
        fprintf(stderr, "usage: %s weights params features tanh_lut\n", argv[0]);
        return 2;
    }
    size_t wb, pb, fb, lb;
    int8_t *weights = load(argv[1], &wb);
    float *params = load(argv[2], &pb);
    float *features = load(argv[3], &fb);
    float *lut = load(argv[4], &lb);
    if (!weights || !params || !features || !lut ||
        fb % (HQ_FARGAN_FEATURES * sizeof(float))) {
        fprintf(stderr, "invalid cache fixture input\n");
        return 2;
    }
    const int frames = (int)(fb / (HQ_FARGAN_FEATURES * sizeof(float)));
    int failed = compare_mode("exact", 0, weights, wb, params, pb,
                              features, frames, lut, lb);
    failed |= compare_mode("lut", 1, weights, wb, params, pb,
                           features, frames, lut, lb);
    free(weights); free(params); free(features); free(lut);
    return failed ? 1 : 0;
}
