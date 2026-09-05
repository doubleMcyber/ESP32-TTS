#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hq_acoustic.h"

#define MAX_ABS_GATE 0.01
#define RMSE_GATE 0.001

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
    if (argc != 6) return 2;
    size_t weight_bytes, param_bytes, id_bytes, duration_bytes, feature_bytes;
    int8_t *weights = load_file(argv[1], &weight_bytes);
    float *params = load_file(argv[2], &param_bytes);
    int32_t *ids = load_file(argv[3], &id_bytes);
    int32_t *expected_durations = load_file(argv[4], &duration_bytes);
    float *expected_features = load_file(argv[5], &feature_bytes);
    if (!weights || !params || !ids || !expected_durations ||
        !expected_features || id_bytes % sizeof(int32_t) ||
        duration_bytes != id_bytes ||
        feature_bytes % (HQ_ACOUSTIC_CHANNELS * sizeof(float)))
        return 3;

    const int id_count = (int)(id_bytes / sizeof(int32_t));
    const int expected_frames =
        (int)(feature_bytes / (HQ_ACOUSTIC_CHANNELS * sizeof(float)));
    hq_acoustic_model model;
    if (hq_acoustic_init(&model, weights, weight_bytes,
                         params, param_bytes) != HQ_ACOUSTIC_OK)
        return 4;
    const size_t workspace_bytes = hq_acoustic_workspace_bytes(id_count, 184);
    void *workspace = malloc(workspace_bytes);
    int32_t *durations = calloc((size_t)id_count, sizeof(*durations));
    float *features = calloc((size_t)184 * HQ_ACOUSTIC_CHANNELS,
                             sizeof(*features));
    if (!workspace || !durations || !features) return 5;

    int frames = 0;
    int rc = hq_acoustic_predict(&model, ids, id_count, 80, 184,
                                 durations, features, &frames,
                                 workspace, workspace_bytes);
    if (rc != HQ_ACOUSTIC_OK || frames != expected_frames ||
        memcmp(durations, expected_durations, duration_bytes) != 0)
        return 6;

    double square = 0.0;
    double maximum = 0.0;
    const size_t values = (size_t)frames * HQ_ACOUSTIC_CHANNELS;
    for (size_t i = 0; i < values; ++i) {
        if (!isfinite(features[i])) return 7;
        const double error = fabs((double)features[i] - expected_features[i]);
        square += error * error;
        if (error > maximum) maximum = error;
    }
    const double rmse = sqrt(square / values);
    const int limit_rc = hq_acoustic_predict(
        &model, ids, id_count, 80, expected_frames - 1,
        durations, features, &frames, workspace, workspace_bytes);
    printf("frames=%d workspace=%zu max_abs=%.9g rmse=%.9g "
           "limit_rc=%d\n", expected_frames, workspace_bytes,
           maximum, rmse, limit_rc);
    return maximum <= MAX_ABS_GATE && rmse <= RMSE_GATE &&
                   limit_rc == HQ_ACOUSTIC_FRAME_LIMIT ? 0 : 1;
}
