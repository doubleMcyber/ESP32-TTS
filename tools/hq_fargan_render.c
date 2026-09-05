#include "hq_fargan.h"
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
    if (argc != 5 && argc != 6) return 2;
    size_t wb, pb, fb, lb = 0;
    int8_t *weights = load(argv[1], &wb);
    float *params = load(argv[2], &pb);
    float *features = load(argv[3], &fb);
    float *lut = argc == 6 ? load(argv[4], &lb) : NULL;
    const char *output_path = argv[argc - 1];
    if (!weights || !params || !features || fb % 80 || (argc == 6 && !lut))
        return 2;
    const int frames = (int)(fb / 80);
    const size_t samples = (size_t)frames * 160;
    float *audio = calloc(samples, sizeof(float));
    size_t workspace_bytes = hq_fargan_workspace_bytes();
    void *workspace = malloc(workspace_bytes);
    hq_fargan_model model;
    int rc = hq_fargan_init(&model, weights, wb, params, pb);
    if (!rc && lut) rc = hq_fargan_set_tanh_lut(&model, lut, lb);
    if (!rc) rc = hq_fargan_synthesize(&model, features, frames, audio, samples,
                                        workspace, workspace_bytes);
    FILE *output = rc ? NULL : fopen(output_path, "wb");
    if (!output || fwrite(audio, sizeof(float), samples, output) != samples) rc = 1;
    if (output) fclose(output);
    fprintf(stderr, "frames=%d samples=%zu lut=%d rc=%d\n",
            frames, samples, lut != NULL, rc);
    return rc != 0;
}
