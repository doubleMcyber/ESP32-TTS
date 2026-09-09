#include "hq_fargan.h"
#include "hq_acoustic.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(HQ_FARGAN_CALLBACK != HQ_ACOUSTIC_FRAME_LIMIT,
               "callback failure must not map to frame limit");

typedef struct {
    float *audio;
    size_t capacity;
    size_t samples;
    int calls;
    int fail_call;
    int invalid_block;
    int last_block;
} capture_t;

static void *read_file(const char *path, size_t *bytes)
{
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    if (fseek(file, 0, SEEK_END) || (*bytes = (size_t)ftell(file)) == 0 ||
        fseek(file, 0, SEEK_SET)) {
        fclose(file);
        return NULL;
    }
    void *data = malloc(*bytes);
    if (!data || fread(data, 1, *bytes, file) != *bytes) {
        free(data);
        fclose(file);
        return NULL;
    }
    fclose(file);
    return data;
}

static int capture_audio(const float *audio, int n_samples, void *user)
{
    capture_t *capture = (capture_t *)user;
    ++capture->calls;
    if (n_samples <= 0 || n_samples > HQ_FARGAN_STREAM_BLOCK_SAMPLES ||
        capture->samples + (size_t)n_samples > capture->capacity) {
        capture->invalid_block = 1;
        return 1;
    }
    memcpy(capture->audio + capture->samples, audio,
           (size_t)n_samples * sizeof(*audio));
    capture->samples += (size_t)n_samples;
    capture->last_block = n_samples;
    return capture->calls == capture->fail_call;
}

static int check_case(const hq_fargan_model *model, const float *features,
                      int frames, int expected_calls, int expected_tail,
                      void *plain_workspace, void *stream_workspace,
                      size_t workspace_bytes)
{
    const size_t samples = (size_t)frames * HQ_FARGAN_FRAME_SAMPLES;
    float *plain = calloc(samples, sizeof(*plain));
    float *streamed = calloc(samples, sizeof(*streamed));
    float *captured = calloc(samples, sizeof(*captured));
    if (!plain || !streamed || !captured) return 1;
    int rc = hq_fargan_synthesize(model, features, frames, plain, samples,
                                  plain_workspace, workspace_bytes);
    capture_t capture = {.audio = captured, .capacity = samples};
    if (!rc) rc = hq_fargan_synthesize_streaming(
        model, features, frames, streamed, samples, capture_audio, &capture,
        stream_workspace, workspace_bytes);
    const int failed = rc != HQ_FARGAN_OK || capture.invalid_block ||
        capture.calls != expected_calls || capture.last_block != expected_tail ||
        capture.samples != samples ||
        memcmp(plain, streamed, samples * sizeof(*plain)) != 0 ||
        memcmp(plain, captured, samples * sizeof(*plain)) != 0;
    free(plain);
    free(streamed);
    free(captured);
    return failed;
}

int main(int argc, char **argv)
{
    if (argc != 4) {
        fprintf(stderr, "usage: %s weights params features\n", argv[0]);
        return 2;
    }
    size_t weight_bytes = 0, param_bytes = 0, feature_bytes = 0;
    int8_t *weights = read_file(argv[1], &weight_bytes);
    float *params = read_file(argv[2], &param_bytes);
    float *features = read_file(argv[3], &feature_bytes);
    if (!weights || !params || !features ||
        feature_bytes % (HQ_FARGAN_FEATURES * sizeof(float))) {
        fprintf(stderr, "invalid fixture input\n");
        return 2;
    }
    const int fixture_frames =
        (int)(feature_bytes / (HQ_FARGAN_FEATURES * sizeof(float)));
    const size_t workspace_bytes = hq_fargan_workspace_bytes();
    void *plain_workspace = malloc(workspace_bytes);
    void *stream_workspace = malloc(workspace_bytes);
    hq_fargan_model model;
    int failed = !plain_workspace || !stream_workspace || fixture_frames < 16 ||
        hq_fargan_init(&model, weights, weight_bytes, params, param_bytes);
    if (!failed) failed = check_case(&model, features, 1, 1, 160,
                                     plain_workspace, stream_workspace,
                                     workspace_bytes);
    if (!failed) failed = check_case(&model, features, 8, 1, 1280,
                                     plain_workspace, stream_workspace,
                                     workspace_bytes);
    if (!failed) failed = check_case(&model, features, 9, 2, 160,
                                     plain_workspace, stream_workspace,
                                     workspace_bytes);
    if (!failed) {
        const int calls = (fixture_frames + 7) / 8;
        int tail = fixture_frames % 8 * HQ_FARGAN_FRAME_SAMPLES;
        if (!tail) tail = HQ_FARGAN_STREAM_BLOCK_SAMPLES;
        failed = check_case(&model, features, fixture_frames, calls, tail,
                            plain_workspace, stream_workspace, workspace_bytes);
    }
    if (!failed) {
        const int frames = 16;
        const size_t samples = (size_t)frames * HQ_FARGAN_FRAME_SAMPLES;
        float *audio = calloc(samples, sizeof(*audio));
        float *captured = calloc(samples, sizeof(*captured));
        capture_t capture = {
            .audio = captured, .capacity = samples, .fail_call = 1,
        };
        const int rc = !audio || !captured ? HQ_FARGAN_INVALID :
            hq_fargan_synthesize_streaming(
                &model, features, frames, audio, samples, capture_audio,
                &capture, stream_workspace, workspace_bytes);
        failed = rc != HQ_FARGAN_CALLBACK || capture.calls != 1 ||
                 capture.samples != HQ_FARGAN_STREAM_BLOCK_SAMPLES;
        free(audio);
        free(captured);
    }
    free(weights);
    free(params);
    free(features);
    free(plain_workspace);
    free(stream_workspace);
    if (failed) {
        fprintf(stderr, "HQ progressive callback contract FAIL\n");
        return 1;
    }
    puts("HQ progressive callback parity, crop, boundaries, failure PASS");
    return 0;
}
