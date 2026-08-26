#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "demo_phrase.h"
#include "snt_tts.h"

#define HOST_ARENA_BYTES (160U * 1024U)

typedef struct {
    FILE *output;
    int samples;
    int failed;
} file_sink_t;

static void *load_file(const char *directory, const char *name)
{
    char path[1024];
    if (snprintf(path, sizeof(path), "%s/%s", directory, name) >= (int)sizeof(path)) {
        return NULL;
    }
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return NULL;
    }
    long size = ftell(file);
    if (size <= 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }
    void *data = malloc((size_t)size);
    if (!data || fread(data, 1, (size_t)size, file) != (size_t)size) {
        free(data);
        fclose(file);
        return NULL;
    }
    fclose(file);
    return data;
}

static int write_pcm(const float *pcm, int count, void *user)
{
    file_sink_t *sink = (file_sink_t *)user;
    if (count <= 0 || fwrite(pcm, sizeof(*pcm), (size_t)count, sink->output) != (size_t)count) {
        sink->failed = 1;
        return 1;
    }
    sink->samples += count;
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: %s FIXTURE_DIR OUTPUT_F32\n", argv[0]);
        return 2;
    }
    void *front = load_file(argv[1], "front_q8.bin");
    void *model = load_file(argv[1], "model_q8.bin");
    if (!front || !model) {
        fprintf(stderr, "failed to load model blobs from %s\n", argv[1]);
        return 1;
    }
    FILE *output = fopen(argv[2], "wb");
    if (!output) {
        perror(argv[2]);
        return 1;
    }

    static uint8_t arena[HOST_ARENA_BYTES] __attribute__((aligned(16)));
    snt_config config = {
        .front_blob = front,
        .dec_blob = model,
        .arena = arena,
        .arena_size = sizeof(arena),
        .dur_override = NULL,
    };
    file_sink_t sink = {.output = output};
    snt_stats stats = {0};
    int rc = snt_synthesize(&config, DEMO_PHRASE_IDS, DEMO_PHRASE_ID_COUNT,
                            write_pcm, &sink, &stats);
    if (fclose(output) != 0) sink.failed = 1;
    free(front);
    free(model);

    if (rc != 0 || sink.failed || stats.frames != DEMO_EXPECTED_FRAMES ||
        stats.samples != DEMO_EXPECTED_SAMPLES || sink.samples != DEMO_EXPECTED_SAMPLES) {
        fprintf(stderr, "reference render failed: rc=%d frames=%d samples=%d sink=%d failed=%d\n",
                rc, stats.frames, stats.samples, sink.samples, sink.failed);
        return 1;
    }
    printf("reference: phrase=\"%s\" ids=%d frames=%d samples=%d arena_peak=%zu\n",
           DEMO_PHRASE_TEXT, DEMO_PHRASE_ID_COUNT, stats.frames, stats.samples,
           stats.arena_peak);
    return 0;
}
