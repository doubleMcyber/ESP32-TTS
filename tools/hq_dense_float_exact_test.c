#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SNT_HQ_FARGAN_TEST
#define SNT_HQ_FARGAN_Q8_TILE
#define SNT_HQ_FARGAN_Q8_RESIDENT
#ifndef SNT_HQ_FARGAN_FLOAT_CACHE_LIMIT
#define SNT_HQ_FARGAN_FLOAT_CACHE_LIMIT HQ_FARGAN_RESIDENT_FLOAT_CACHE_MAX
#endif
#include "../main/hq_fargan.c"

static uint32_t s_random = 0x4a6f7921U;

static uint32_t random_u32(void)
{
    s_random = s_random * 1664525U + 1013904223U;
    return s_random;
}

static void *load(const char *path, size_t expected)
{
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    void *data = malloc(expected);
    const int valid = data && fread(data, 1, expected, file) == expected &&
                      fgetc(file) == EOF;
    fclose(file);
    if (!valid) free(data), data = NULL;
    return data;
}

static int compare(const char *name, int rows, int inputs, int stride,
                   const int8_t *weights, const float *scales)
{
    float *input = malloc((size_t)inputs * sizeof(*input));
    float *scalar = malloc((size_t)rows * sizeof(*scalar));
    float *blocked = malloc((size_t)rows * sizeof(*blocked));
    if (!input || !scalar || !blocked) {
        free(input); free(scalar); free(blocked);
        return 1;
    }
    for (int column = 0; column < inputs; ++column)
        input[column] = (float)(int32_t)(random_u32() >> 8) / 8388608.0f;
    dense_float_scalar(input, weights, scales, scalar,
                       rows, inputs, stride);
    dense_float_rows4(input, weights, scales, blocked,
                      rows, inputs, stride);
    const int failed = memcmp(scalar, blocked,
                              (size_t)rows * sizeof(*scalar)) != 0;
    printf("dense_float case=%s rows=%d inputs=%d exact=%s\n",
           name, rows, inputs, failed ? "no" : "yes");
    free(input); free(scalar); free(blocked);
    return failed;
}

static int random_case(const char *name, int rows, int inputs, int stride)
{
    int8_t *weights = malloc((size_t)rows * stride);
    float *scales = malloc((size_t)rows * sizeof(*scales));
    if (!weights || !scales) {
        free(weights); free(scales);
        return 1;
    }
    for (int i = 0; i < rows * stride; ++i)
        weights[i] = (int8_t)(random_u32() >> 24);
    for (int row = 0; row < rows; ++row)
        scales[row] = (float)(random_u32() & 0xffffU) / 65536.0f;
    const int failed = compare(name, rows, inputs, stride, weights, scales);
    free(weights); free(scales);
    return failed;
}

static int real_case(const char *name, int rows, int inputs, int stride,
                     size_t weight_offset, size_t scale_offset,
                     const int8_t *weights, const float *params)
{
    const float *scales = (const float *)((const uint8_t *)params + scale_offset);
    return compare(name, rows, inputs, stride,
                   weights + weight_offset, scales);
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: %s weights params\n", argv[0]);
        return 2;
    }
    int8_t *weights = load(argv[1], HQ_FARGAN_WEIGHT_BYTES);
    float *params = load(argv[2], HQ_FARGAN_PARAM_BYTES);
    if (!weights || !params) {
        fprintf(stderr, "invalid FARGAN model input\n");
        free(weights); free(params);
        return 2;
    }
    void *cache = malloc(HQ_FARGAN_INTERNAL_CACHE_BYTES);
    hq_fargan_model model;
    int failed = !cache || hq_fargan_init(
        &model, weights, HQ_FARGAN_WEIGHT_BYTES,
        params, HQ_FARGAN_PARAM_BYTES) != HQ_FARGAN_OK ||
        hq_fargan_cache_float_weights(
            &model, cache, HQ_FARGAN_INTERNAL_CACHE_BYTES) != HQ_FARGAN_OK ||
        model.quantized_tile_bytes < HQ_FARGAN_MIN_Q8_TILE_BYTES;
    printf("resident_cache prefix=%u tile=%zu valid=%s\n",
           (unsigned)SNT_HQ_FARGAN_FLOAT_CACHE_LIMIT,
           failed || !cache ? 0U : model.quantized_tile_bytes,
           failed ? "no" : "yes");
    failed |= random_case("random-four", 8, 19, 23);
    failed |= random_case("random-tail", 7, 19, 23);
    failed |= real_case("condition-gain", 1, 80, 80, 24592, 516,
                        weights, params);
    failed |= real_case("condition-input", 64, 32, 32, 24688, 520,
                        weights, params);
    failed |= real_case("g1-input-b", 480, 96, 96, 140000, 4360,
                        weights, params);
    free(weights); free(params); free(cache);
    return failed ? 1 : 0;
}
