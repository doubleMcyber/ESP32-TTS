/* Host probe for the exact on-device eSpeak -> Kristin ID mapping. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "espeak-ng/espeak_ng.h"
#include "espeak-ng/speak_lib.h"
#include "cp_id_table.h"
#include "snt_tts.h"

#define ID_BOS 1
#define ID_PAD 0
#define ID_EOS 2
#define ID_CAP 1024
#define TEXT_MAX 96

static const char *PUNCTUATION_MARKS = "!'(),-.:;?\"";

static int32_t ids[ID_CAP];
static int count;

static void *load_blob(const char *dir, const char *name)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    fseek(file, 0, SEEK_END); const long size = ftell(file); rewind(file);
    void *data = malloc((size_t)size);
    if (!data || fread(data, 1, (size_t)size, file) != (size_t)size) return NULL;
    fclose(file); return data;
}

static int discard_pcm(const float *pcm, int samples, void *user)
{
    (void)pcm; (void)samples; (void)user; return 0;
}

static uint32_t ids_fnv1a32(void)
{
    uint32_t hash = 2166136261U;
    for (int i = 0; i < count; ++i)
        for (unsigned shift = 0; shift < 32; shift += 8) {
            hash ^= ((uint32_t)ids[i] >> shift) & 0xffU;
            hash *= 16777619U;
        }
    return hash;
}

static int lookup(unsigned cp)
{
    int lo = 0, hi = 157;
    while (lo < hi) {
        const int mid = (lo + hi) / 2;
        if (CP_ID[mid].cp < cp) lo = mid + 1;
        else hi = mid;
    }
    return lo < 157 && CP_ID[lo].cp == cp ? CP_ID[lo].id : -1;
}

static const char *next_codepoint(const char *text, unsigned *cp)
{
    const unsigned char c = (unsigned char)*text;
    if (c < 0x80) { *cp = c; return text + 1; }
    if ((c >> 5) == 6) {
        *cp = ((c & 0x1f) << 6) | (text[1] & 0x3f); return text + 2;
    }
    if ((c >> 4) == 14) {
        *cp = ((c & 0x0f) << 12) | ((text[1] & 0x3f) << 6) |
              (text[2] & 0x3f); return text + 3;
    }
    *cp = ((c & 7) << 18) | ((text[1] & 0x3f) << 12) |
          ((text[2] & 0x3f) << 6) | (text[3] & 0x3f);
    return text + 4;
}

static int emit(int id)
{
    if (id < 0) return 0;
    if (count > ID_CAP - 3) return -1;
    ids[count++] = id;
    ids[count++] = ID_PAD;
    return 0;
}

static int phonemize_span(const char *begin, size_t len)
{
    char chunk[TEXT_MAX + 1];
    if (len > TEXT_MAX) return -1;
    memcpy(chunk, begin, len); chunk[len] = 0;
    const void *cursor = chunk;
    while (cursor && *(const char *)cursor) {
        const char *phonemes = espeak_TextToPhonemes(
            &cursor, espeakCHARS_UTF8, espeakPHONEMES_IPA);
        int parenthesized = 0;
        while (phonemes && *phonemes) {
            unsigned cp;
            phonemes = next_codepoint(phonemes, &cp);
            if (cp == '(') { parenthesized = 1; continue; }
            if (cp == ')') { parenthesized = 0; continue; }
            if (!parenthesized && emit(lookup(cp)) != 0) return -1;
        }
    }
    if (count >= 2 && ids[count - 2] == lookup(' ')) count -= 2;
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 5) {
        fprintf(stderr, "usage: %s MODEL_DIR ESPEAK_DATA VOICE TEXT\n", argv[0]);
        return 2;
    }
    espeak_ng_InitializePath(argv[2]);
    espeak_ng_ERROR_CONTEXT context = NULL;
    if (espeak_ng_Initialize(&context) != ENS_OK ||
        espeak_ng_SetVoiceByName(argv[3]) != ENS_OK) {
        fprintf(stderr, "eSpeak initialization failed\n");
        return 1;
    }

    ids[count++] = ID_BOS;
    ids[count++] = ID_PAD;
    const char *plain = argv[4];
    for (const char *p = plain;; ++p) {
        if (*p && !strchr(PUNCTUATION_MARKS, *p)) continue;
        const char *mark = p;
        while (mark > plain && strchr(" \t\r\n", mark[-1])) --mark;
        if (phonemize_span(plain, (size_t)(mark - plain)) != 0) return 1;
        if (!*p) break;
        const char *end = p;
        do { ++end; } while (*end &&
            (strchr(PUNCTUATION_MARKS, *end) || strchr(" \t\r\n", *end)));
        for (const char *q = mark; q < end; ++q)
            if (emit(lookup((unsigned char)*q)) != 0) return 1;
        plain = end;
        p = end - 1;
    }
    ids[count++] = ID_EOS;
    void *front = load_blob(argv[1], "front_q8.bin");
    void *decoder = load_blob(argv[1], "model_q8.bin");
    static unsigned char arena[163840] __attribute__((aligned(16)));
    snt_config config = {front, decoder, arena, sizeof(arena), NULL, 184};
    snt_stats stats = {0};
    const int rc = front && decoder ? snt_synthesize(
        &config, ids, count, discard_pcm, NULL, &stats) : SNT_ERR_FAILED;
    printf("{\"count\":%d,\"ids_fnv1a32\":\"%08x\",\"over_device_id_cap\":%s,"
           "\"synth_rc\":%d,\"frames\":%d,\"arena_peak\":%zu,\"ids\":[",
           count, ids_fnv1a32(), count > 80 ? "true" : "false", rc, stats.frames,
           stats.arena_peak);
    for (int i = 0; i < count; ++i) printf("%s%d", i ? "," : "", ids[i]);
    puts("]}");
    return 0;
}
