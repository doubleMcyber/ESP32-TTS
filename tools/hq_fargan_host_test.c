#include "hq_fargan.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static void *read_file(const char *path, size_t *bytes)
{
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    if (fseek(file, 0, SEEK_END) || (*bytes = (size_t)ftell(file)) == 0 ||
        fseek(file, 0, SEEK_SET)) { fclose(file); return NULL; }
    void *data = malloc(*bytes);
    if (!data || fread(data, 1, *bytes, file) != *bytes) {
        free(data); fclose(file); return NULL;
    }
    fclose(file);
    return data;
}

int main(int argc, char **argv)
{
    if (argc != 5) {
        fprintf(stderr, "usage: %s weights params features reference\n", argv[0]);
        return 2;
    }
    size_t weight_bytes = 0, param_bytes = 0, feature_bytes = 0, reference_bytes = 0;
    int8_t *weights = read_file(argv[1], &weight_bytes);
    float *params = read_file(argv[2], &param_bytes);
    float *features = read_file(argv[3], &feature_bytes);
    float *reference = read_file(argv[4], &reference_bytes);
    if (!weights || !params || !features || !reference ||
        feature_bytes % (20 * sizeof(float)) ||
        reference_bytes != feature_bytes / 20 * 160) {
        fprintf(stderr, "invalid fixture input\n");
        return 2;
    }
    const int frames = (int)(feature_bytes / (20 * sizeof(float)));
    const size_t samples = (size_t)frames * 160;
    float *audio = calloc(samples, sizeof(float));
    const size_t workspace_bytes = hq_fargan_workspace_bytes();
    void *workspace = malloc(workspace_bytes);
    if (!audio || !workspace) {
        fprintf(stderr, "allocation failed\n");
        return 2;
    }
    hq_fargan_model model;
    int rc = hq_fargan_init(&model, weights, weight_bytes, params, param_bytes);
    if (!rc) rc = hq_fargan_synthesize(&model, features, frames, audio, samples,
                                        workspace, workspace_bytes);
    double square = 0.0, signal = 0.0, cross = 0.0, actual_square = 0.0;
    float maximum = 0.0f;
    int reference_finite = 1, audio_finite = 1;
    for (size_t i = 0; i < samples; ++i) {
        if (!isfinite(reference[i])) reference_finite = 0;
        if (!isfinite(audio[i])) audio_finite = 0;
        if (!isfinite(reference[i]) || !isfinite(audio[i])) continue;
        const float error = fabsf(audio[i] - reference[i]);
        if (error > maximum) maximum = error;
        square += (double)error * error;
        signal += (double)reference[i] * reference[i];
        actual_square += (double)audio[i] * audio[i];
        cross += (double)audio[i] * reference[i];
    }
    const int non_silent = signal > 0.0 && actual_square > 0.0;
    const double rmse = reference_finite && audio_finite
                            ? sqrt(square / samples) : NAN;
    const double correlation = reference_finite && audio_finite && non_silent
                                   ? cross / sqrt(signal * actual_square) : NAN;
    const int metrics_finite = isfinite(rmse) && isfinite(correlation);
    printf("frames=%d samples=%zu workspace=%zu rc=%d max_abs=%.9g "
           "rmse=%.9g corr=%.12f reference_finite=%s audio_finite=%s "
           "non_silent=%s\n",
           frames, samples, workspace_bytes, rc, maximum, rmse, correlation,
           reference_finite ? "yes" : "no", audio_finite ? "yes" : "no",
           non_silent ? "yes" : "no");
    free(weights); free(params); free(features); free(reference);
    free(audio); free(workspace);
    return rc || !reference_finite || !audio_finite || !non_silent ||
           !metrics_finite || maximum > 0.02f || rmse > 0.002 ||
           correlation < 0.999 ? 1 : 0;
}
