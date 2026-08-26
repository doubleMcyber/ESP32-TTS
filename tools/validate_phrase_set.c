#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "phrases.h"
#include "snt_tts.h"

#define HOST_ARENA_BYTES (160U * 1024U)
#define MAX_SAMPLES (3 * 22050)

typedef struct {
    int samples;
    double sum_squares;
    float peak;
} signal_stats_t;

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
    const long size = ftell(file);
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

static int inspect_pcm(const float *pcm, int count, void *user)
{
    signal_stats_t *signal = (signal_stats_t *)user;
    if (!pcm || count <= 0) return 1;
    for (int i = 0; i < count; ++i) {
        const float magnitude = fabsf(pcm[i]);
        if (magnitude > signal->peak) signal->peak = magnitude;
        signal->sum_squares += (double)pcm[i] * pcm[i];
    }
    signal->samples += count;
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: %s FIXTURE_DIR PHRASE_INDEX\n", argv[0]);
        return 2;
    }
    char *end = NULL;
    const unsigned long index = strtoul(argv[2], &end, 10);
    if (!end || *end != '\0' || index >= snt_phrase_count()) {
        fprintf(stderr, "invalid phrase index: %s\n", argv[2]);
        return 2;
    }
    const snt_phrase_t *phrase = snt_phrase_at(index);
    const int expected_samples = phrase->expected_frames * 256;
    if (phrase->id_count < 3 || phrase->ids[0] != 1 ||
        phrase->ids[phrase->id_count - 1] != 2 || expected_samples <= 0 ||
        expected_samples > MAX_SAMPLES) {
        fprintf(stderr, "phrase %lu failed its static contract\n", index);
        return 1;
    }

    void *front = load_file(argv[1], "front_q8.bin");
    void *model = load_file(argv[1], "model_q8.bin");
    if (!front || !model) {
        fprintf(stderr, "failed to load model blobs from %s\n", argv[1]);
        free(front);
        free(model);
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
    signal_stats_t signal = {0};
    snt_stats stats = {0};
    const int rc = snt_synthesize(&config, phrase->ids, phrase->id_count,
                                  inspect_pcm, &signal, &stats);
    free(front);
    free(model);

    const double rms = signal.samples > 0
                           ? sqrt(signal.sum_squares / signal.samples)
                           : 0.0;
    if (rc != 0 || stats.frames != phrase->expected_frames ||
        stats.samples != expected_samples || signal.samples != expected_samples ||
        rms < 0.0001 || signal.peak < 0.001f) {
        fprintf(stderr,
                "phrase %lu failed: rc=%d frames=%d/%d samples=%d/%d "
                "sink=%d rms=%.8f peak=%.8f arena_peak=%zu\n",
                index, rc, stats.frames, phrase->expected_frames, stats.samples,
                expected_samples, signal.samples, rms, signal.peak,
                stats.arena_peak);
        return 1;
    }
    printf("phrase=%lu ids=%d frames=%d samples=%d duration=%.3f "
           "rms=%.6f peak=%.6f arena_peak=%zu text=\"%s\"\n",
           index, phrase->id_count, stats.frames, stats.samples,
           (double)stats.samples / 22050.0, rms, signal.peak,
           stats.arena_peak, phrase->text);
    return 0;
}
