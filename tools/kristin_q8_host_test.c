#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "snt_kristin_q8.h"

static const int32_t k_ids[] = {
    1,0,25,0,120,0,51,0,122,0,88,0,24,0,52,0,26,0,3,0,15,0,120,0,
    54,0,122,0,32,0,3,0,32,0,35,0,120,0,61,0,24,0,34,0,3,0,15,0,
    24,0,120,0,33,0,122,0,3,0,120,0,14,0,28,0,59,0,24,0,38,0,10,0,2
};

typedef struct { float *out; int count; int capacity; } sink_t;

static void *load_file(const char *path, size_t *size) {
    FILE *file = fopen(path, "rb");
    long length;
    void *data;
    if (!file) return NULL;
    fseek(file, 0, SEEK_END);
    length = ftell(file);
    fseek(file, 0, SEEK_SET);
    data = length > 0 ? malloc((size_t)length) : NULL;
    if (!data || fread(data, 1, (size_t)length, file) != (size_t)length) {
        free(data);
        data = NULL;
    }
    fclose(file);
    *size = data ? (size_t)length : 0;
    return data;
}

static int collect(const float *samples, int count, void *user) {
    sink_t *sink = (sink_t *)user;
    if (count <= 0 || count > sink->capacity - sink->count) return 1;
    memcpy(sink->out + sink->count, samples, (size_t)count * sizeof(float));
    sink->count += count;
    return 0;
}

int main(int argc, char **argv) {
    size_t front_bytes, meta_bytes, weight_bytes, duration_floats;
    size_t latent_floats, arena_bytes, workspace_bytes;
    unsigned char *front, *meta;
    int8_t *weights;
    snt_kristin_q8_model model;
    snt_kristin_q8_stats stats;
    int32_t durations[sizeof(k_ids) / sizeof(k_ids[0])];
    float *arena, *latent, *whole, *chunked;
    void *workspace;
    long frames, samples, i;
    long pcm_diff = 0;
    float max_abs = 0.0f;
    sink_t sink;
    int rc;
    if (argc != 4) return 2;
    front = load_file(argv[1], &front_bytes);
    meta = load_file(argv[2], &meta_bytes);
    weights = load_file(argv[3], &weight_bytes);
    if (!front || !meta || !weights) return 3;
    if (snt_kristin_q8_init(&model, front, front_bytes, meta, meta_bytes,
                            weights, weight_bytes) != 0)
        return 4;
    duration_floats = snt_front_duration_arena_floats(
        &model.front, (int)(sizeof(k_ids) / sizeof(k_ids[0])));
    arena = malloc(duration_floats * sizeof(float));
    frames = snt_front_durations(&model.front, k_ids,
        (int)(sizeof(k_ids) / sizeof(k_ids[0])), 1.08f, durations, arena,
        duration_floats);
    free(arena);
    if (frames <= 0) return 5;
    latent_floats = snt_front_latent_arena_floats(
        &model.front, (int)(sizeof(k_ids) / sizeof(k_ids[0])), frames);
    arena = malloc(latent_floats * sizeof(float));
    latent = malloc((size_t)model.front.a_out * frames * sizeof(float));
    if (!arena || !latent || snt_front_latent(&model.front, k_ids, durations,
        (int)(sizeof(k_ids) / sizeof(k_ids[0])), frames, latent, arena,
        latent_floats) != 0)
        return 6;
    free(arena);
    samples = frames * SNT_PIPERLITE_Q8_HOP;
    whole = malloc((size_t)samples * sizeof(float));
    chunked = malloc((size_t)samples * sizeof(float));
    arena_bytes = snt_piperlite_q8_arena_bytes(&model.decoder, (int)frames);
    arena = malloc(arena_bytes);
    if (!whole || !chunked || !arena || snt_piperlite_q8_synthesize(
        &model.decoder, latent, (int)frames, whole, arena, arena_bytes) != 0)
        return 7;
    free(arena);
    workspace_bytes = snt_kristin_q8_workspace_bytes(
        &model, (int)(sizeof(k_ids) / sizeof(k_ids[0])), 184);
    workspace = malloc(workspace_bytes);
    sink = (sink_t){.out = chunked, .capacity = (int)samples};
    rc = snt_kristin_q8_synthesize(&model, k_ids,
        (int)(sizeof(k_ids) / sizeof(k_ids[0])), 1.08f, 184, collect, &sink,
        workspace, workspace_bytes, &stats);
    if (rc != 0 || sink.count != samples || stats.frames != frames) return 8;
    for (i = 0; i < samples; i++) {
        float error = fabsf(whole[i] - chunked[i]);
        if (error > max_abs) max_abs = error;
        if (lrintf(whole[i] * 32767.0f) !=
            lrintf(chunked[i] * 32767.0f))
            pcm_diff++;
    }
    rc = snt_kristin_q8_synthesize(&model, k_ids,
        (int)(sizeof(k_ids) / sizeof(k_ids[0])), 1.08f, (int)frames - 1,
        collect, &sink, workspace, workspace_bytes, &stats);
    printf("frames=%ld workspace=%zu whole_arena=%zu maxabs=%.9g pcm_diff=%ld "
           "frame_limit_rc=%d\n", frames, workspace_bytes, arena_bytes,
           max_abs, pcm_diff, rc);
    return max_abs == 0.0f && pcm_diff == 0 &&
                   rc == SNT_KRISTIN_Q8_FRAME_LIMIT ? 0 : 1;
}
