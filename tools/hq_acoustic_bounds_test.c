#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "hq_acoustic.h"

static void *load_file(const char *path, size_t *size)
{
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    if (fseek(file, 0, SEEK_END) != 0) return NULL;
    const long length = ftell(file);
    if (length <= 0 || fseek(file, 0, SEEK_SET) != 0) return NULL;
    void *data = malloc((size_t)length);
    if (!data || fread(data, 1, (size_t)length, file) != (size_t)length) {
        free(data);
        data = NULL;
    }
    fclose(file);
    *size = data ? (size_t)length : 0;
    return data;
}

int main(int argc, char **argv)
{
    if (argc != 4) return 2;
    size_t weight_bytes, param_bytes, id_bytes;
    int8_t *weights = load_file(argv[1], &weight_bytes);
    float *params = load_file(argv[2], &param_bytes);
    int32_t *ids = load_file(argv[3], &id_bytes);
    if (!weights || !params || !ids || id_bytes % sizeof(*ids)) return 3;

    const int id_count = (int)(id_bytes / sizeof(*ids));
    if (id_count < 2) return 4;
    hq_acoustic_model model;
    if (hq_acoustic_init(&model, weights, weight_bytes,
                         params, param_bytes) != HQ_ACOUSTIC_OK)
        return 5;

    const int max_frames = id_count - 1;
    const size_t workspace_bytes =
        hq_acoustic_workspace_bytes(id_count, max_frames);
    void *workspace = malloc(workspace_bytes);
    int32_t *durations = malloc((size_t)id_count * sizeof(*durations));
    float *features = malloc((size_t)max_frames * HQ_ACOUSTIC_CHANNELS *
                             sizeof(*features));
    if (!workspace || !durations || !features) return 6;

    int frames = -1;
    const int rc = hq_acoustic_predict(&model, ids, id_count, 80, max_frames,
                                       durations, features, &frames,
                                       workspace, workspace_bytes);
    printf("ids=%d max_frames=%d rc=%d\n", id_count, max_frames, rc);
    free(features);
    free(durations);
    free(workspace);
    free(ids);
    free(params);
    free(weights);
    return rc == HQ_ACOUSTIC_FRAME_LIMIT ? 0 : 1;
}
