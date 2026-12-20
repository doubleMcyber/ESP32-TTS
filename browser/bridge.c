/* Local WebAssembly host for the firmware's unmodified C synthesis units.
   eSpeak-ng reads the board filesystem from Emscripten MEMFS. One worker,
   one request at a time. No ESP peripherals, network or playback code. */
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "esp_spiffs.h"
#include "g2p/esp_g2p.h"
#include "text_input.h"
#include "hq_acoustic.h"
#include "hq_fargan.h"

esp_err_t esp_vfs_spiffs_register(const esp_vfs_spiffs_conf_t *conf) {
    return strcmp(conf->base_path, "/espeak");
}
esp_err_t esp_spiffs_info(const char *label, size_t *total, size_t *used) {
    (void)label;
    *total = *used = 0;
    return ESP_OK;
}

enum { ID_LIMIT = 80, FRAME_LIMIT = 294 };
static hq_acoustic_model acoustic;
static hq_fargan_model vocoder;
static _Alignas(16) unsigned char cache[HQ_FARGAN_INTERNAL_CACHE_BYTES];
static _Alignas(16) signed char aw[HQ_ACOUSTIC_WEIGHT_BYTES], vw[HQ_FARGAN_WEIGHT_BYTES];
static _Alignas(16) float ap[HQ_ACOUSTIC_PARAM_BYTES / 4], vp[HQ_FARGAN_PARAM_BYTES / 4], lut[8193];
static float features[FRAME_LIMIT * HQ_ACOUSTIC_CHANNELS];
static float audio[FRAME_LIMIT * HQ_FARGAN_FRAME_SAMPLES];
static int16_t pcm[FRAME_LIMIT * HQ_FARGAN_FRAME_SAMPLES];
static char line[SNT_TEXT_MAX_BYTES + 1];
static int ids[ID_LIMIT], durations[ID_LIMIT];
static void *work;
static size_t capacity;

static int read_all(const char *path, void *dest, size_t size) {
    FILE *in = fopen(path, "rb");
    if (!in) return 0;
    int ok = fread(dest, 1, size, in) == size && fgetc(in) == EOF;
    fclose(in);
    return ok;
}

int start_voice(void) {
    if (!read_all("/aw", aw, sizeof aw) || !read_all("/ap", ap, sizeof ap) ||
        !read_all("/vw", vw, sizeof vw) || !read_all("/vp", vp, sizeof vp) ||
        !read_all("/lut", lut, sizeof lut)) return -1;
    capacity = hq_acoustic_workspace_bytes(ID_LIMIT, FRAME_LIMIT);
    if (capacity < hq_fargan_workspace_bytes()) capacity = hq_fargan_workspace_bytes();
    work = malloc(capacity);
    if (!work || hq_acoustic_init(&acoustic, aw, sizeof aw, ap, sizeof ap) ||
        hq_fargan_init(&vocoder, vw, sizeof vw, vp, sizeof vp) ||
        hq_fargan_set_tanh_lut(&vocoder, lut, sizeof lut) ||
        hq_fargan_cache_float_weights(&vocoder, cache, sizeof cache)) return -2;
    return esp_g2p_init();
}
char *input_line(void) { return line; }
const int16_t *samples(void) { return pcm; }
const int *phonemes(void) { return ids; }

int speak_line(void) {
    line[SNT_TEXT_MAX_BYTES] = 0;
    if (!work || !snt_printable_ascii(line, strlen(line))) return -1;
    int count = esp_g2p_text_to_kokoro_ids(line, ids, ID_LIMIT);
    if (count < 1) return -2;
    int frames = 0;
    int rc = hq_acoustic_predict(&acoustic, ids, count, 80, FRAME_LIMIT,
                                 durations, features, &frames, work, capacity);
    if (rc || frames < 1 || frames > FRAME_LIMIT) return -3;
    int n = frames * HQ_FARGAN_FRAME_SAMPLES;
    if (hq_fargan_synthesize(&vocoder, features, frames, audio, n, work, capacity)) return -4;
    for (int i = 0; i < n; i++) {
        if (!isfinite(audio[i])) return -5;
        pcm[i] = (int16_t)lrintf(fmaxf(-32768.f, fminf(32767.f, audio[i] * 32767.f)));
    }
    return n;
}
