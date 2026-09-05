#include "hq_fargan.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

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

int main(int argc, char **argv)
{
    if (argc != 6) return 2;
    size_t wb, pb, fb, rb, lb;
    int8_t *weights = load(argv[1], &wb);
    float *params = load(argv[2], &pb);
    float *features = load(argv[3], &fb);
    float *reference = load(argv[4], &rb);
    float *lut = load(argv[5], &lb);
    if (!weights || !params || !features || !reference || !lut ||
        fb % 80 || rb != fb / 20 * 160) return 2;
    const int frames = (int)(fb / 80);
    const size_t samples = (size_t)frames * 160;
    float *audio = calloc(samples, sizeof(float));
    size_t workspace_bytes = hq_fargan_workspace_bytes();
    void *workspace = malloc(workspace_bytes);
    hq_fargan_model model;
    int rc = hq_fargan_init(&model, weights, wb, params, pb);
    if (!rc) rc = hq_fargan_set_tanh_lut(&model, lut, lb);
    if (!rc) rc = hq_fargan_synthesize(&model, features, frames, audio, samples,
                                        workspace, workspace_bytes);
    double error2 = 0, reference2 = 0, audio2 = 0, cross = 0;
    float maximum = 0;
    for (size_t i = 0; i < samples; ++i) {
        float error = fabsf(audio[i] - reference[i]);
        if (error > maximum) maximum = error;
        error2 += (double)error * error;
        reference2 += (double)reference[i] * reference[i];
        audio2 += (double)audio[i] * audio[i];
        cross += (double)audio[i] * reference[i];
    }
    double rmse = sqrt(error2 / samples);
    double correlation = cross / sqrt(reference2 * audio2);
    printf("frames=%d samples=%zu rc=%d max_abs=%.9g rmse=%.9g corr=%.12f\n",
           frames, samples, rc, maximum, rmse, correlation);
    return rc || maximum > 0.02f || rmse > 0.002 || correlation < 0.999;
}
