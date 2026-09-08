#include "hq_fargan.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define TANH_LUT_VALUES 8193U
#define TANH_LUT_STEP (1.0f / 512.0f)
#define TANH_LUT_MAX_ERROR 0.00001f

static void *load(const char *path, size_t *bytes)
{
    FILE *file = fopen(path, "rb");
    if (!file || fseek(file, 0, SEEK_END)) return NULL;
    *bytes = (size_t)ftell(file);
    if (fseek(file, 0, SEEK_SET)) return NULL;
    void *data = malloc(*bytes);
    if (!data || fread(data, 1, *bytes, file) != *bytes) return NULL;
    fclose(file);
    return data;
}

static int check_lut(const float *lut, size_t bytes, float *maximum)
{
    if (!lut || bytes != TANH_LUT_VALUES * sizeof(*lut)) return 0;
    *maximum = 0.0f;
    for (size_t i = 0; i < TANH_LUT_VALUES; ++i) {
        if (!isfinite(lut[i])) return 0;
        const float input = -8.0f + (float)i * TANH_LUT_STEP;
        const float error = fabsf(lut[i] - tanhf(input));
        if (!isfinite(error)) return 0;
        if (error > *maximum) *maximum = error;
        if (i + 1U < TANH_LUT_VALUES) {
            const float midpoint = 0.5f * (lut[i] + lut[i + 1U]);
            const float expected = tanhf(input + 0.5f * TANH_LUT_STEP);
            const float midpoint_error = fabsf(midpoint - expected);
            if (!isfinite(midpoint) || !isfinite(midpoint_error)) return 0;
            if (midpoint_error > *maximum) *maximum = midpoint_error;
        }
    }
    return *maximum <= TANH_LUT_MAX_ERROR;
}

int main(int argc, char **argv)
{
    if (argc != 6) return 2;
    size_t wb = 0, pb = 0, fb = 0, rb = 0, lb = 0;
    int8_t *weights = load(argv[1], &wb);
    float *params = load(argv[2], &pb);
    float *features = load(argv[3], &fb);
    float *reference = load(argv[4], &rb);
    float *lut = load(argv[5], &lb);
    if (!weights || !params || !features || !reference || !lut ||
        fb % 80 || rb != fb / 20 * 160) return 2;
    float lut_maximum = INFINITY;
    if (!check_lut(lut, lb, &lut_maximum)) {
        printf("lut_integrity=fail lut_max_error=%.9g\n", lut_maximum);
        return 3;
    }
    const int frames = (int)(fb / 80);
    const size_t samples = (size_t)frames * 160;
    float *audio = calloc(samples, sizeof(float));
    size_t workspace_bytes = hq_fargan_workspace_bytes();
    void *workspace = malloc(workspace_bytes);
    if (!audio || !workspace) return 2;
    hq_fargan_model model;
    int rc = hq_fargan_init(&model, weights, wb, params, pb);
    if (!rc) rc = hq_fargan_set_tanh_lut(&model, lut, lb);
    if (!rc) rc = hq_fargan_synthesize(&model, features, frames, audio, samples,
                                        workspace, workspace_bytes);
    double error2 = 0, reference2 = 0, audio2 = 0, cross = 0;
    float maximum = 0;
    int reference_finite = 1, audio_finite = 1;
    for (size_t i = 0; i < samples; ++i) {
        if (!isfinite(reference[i])) reference_finite = 0;
        if (!isfinite(audio[i])) audio_finite = 0;
        if (!isfinite(reference[i]) || !isfinite(audio[i])) continue;
        float error = fabsf(audio[i] - reference[i]);
        if (error > maximum) maximum = error;
        error2 += (double)error * error;
        reference2 += (double)reference[i] * reference[i];
        audio2 += (double)audio[i] * audio[i];
        cross += (double)audio[i] * reference[i];
    }
    const int non_silent = reference2 > 0.0 && audio2 > 0.0;
    double rmse = reference_finite && audio_finite
                      ? sqrt(error2 / samples) : NAN;
    double correlation = reference_finite && audio_finite && non_silent
                             ? cross / sqrt(reference2 * audio2) : NAN;
    const int metrics_finite = isfinite(rmse) && isfinite(correlation);
    printf("frames=%d samples=%zu rc=%d max_abs=%.9g rmse=%.9g corr=%.12f "
           "lut_integrity=ok lut_max_error=%.9g reference_finite=%s "
           "audio_finite=%s non_silent=%s\n",
           frames, samples, rc, maximum, rmse, correlation, lut_maximum,
           reference_finite ? "yes" : "no", audio_finite ? "yes" : "no",
           non_silent ? "yes" : "no");
    if (rc || !reference_finite || !audio_finite || !non_silent ||
        !metrics_finite)
        return 4;
    return maximum > 0.02f || rmse > 0.002 || correlation < 0.999;
}
