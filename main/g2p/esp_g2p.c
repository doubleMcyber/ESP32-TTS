/* On-device espeak-ng G2P wrapper. The phonemize logic is identical to the
 * host-validated espk_ids_host.c; only init (SPIFFS-mounted data) differs. */
#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_spiffs.h"
#include "esp_err.h"
#include "espeak-ng/speak_lib.h"
#include "espeak-ng/espeak_ng.h"
#include "esp_g2p.h"
#include "cp_id_table.h"

#define ID_BOS 1
#define ID_PAD 0
#define ID_EOS 2
#define TEXT_MAX 96

static const char *PUNCTUATION_MARKS = "!'(),-.:;?\"";

static int emit_pair(int *out, int cap, int *n, int id) {
    /* Keep one slot free for EOS before every ID/PAD pair. */
    if (*n > cap - 3) return ESP_G2P_ERR_CAPACITY;
    out[(*n)++] = id;
    out[(*n)++] = ID_PAD;
    return 0;
}

static int lookup(unsigned cp) {
    int lo = 0, hi = 157;
    while (lo < hi) { int m = (lo + hi) / 2; if (CP_ID[m].cp < cp) lo = m + 1; else hi = m; }
    return (lo < 157 && CP_ID[lo].cp == cp) ? CP_ID[lo].id : -1;
}
static const char *nextcp(const char *s, unsigned *cp) {
    unsigned char c = (unsigned char)*s;
    if (c < 0x80) { *cp = c; return s + 1; }
    if ((c >> 5) == 6) { *cp = ((c & 0x1F) << 6) | (s[1] & 0x3F); return s + 2; }
    if ((c >> 4) == 14) { *cp = ((c & 0xF) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F); return s + 3; }
    if ((c >> 3) == 30) { *cp = ((c & 7) << 18) | ((s[1] & 0x3F) << 12) | ((s[2] & 0x3F) << 6) | (s[3] & 0x3F); return s + 4; }
    *cp = c; return s + 1;
}

static int g_ready = 0;
static SemaphoreHandle_t g_conversion_mutex;

static int phonemize_span(const char *begin, size_t len, int *out, int cap,
                          int *n, int *mapped_phonemes) {
    char chunk[TEXT_MAX + 1];
    if (len > TEXT_MAX) return ESP_G2P_ERR_INVALID;
    memcpy(chunk, begin, len);
    chunk[len] = 0;
    const void *tp = chunk;
    int guard = 0;
    while (tp && *(const char *)tp) {
        if (guard++ >= 256) return ESP_G2P_ERR_CONVERSION;
        const char *ph = espeak_TextToPhonemes(&tp, espeakCHARS_UTF8, espeakPHONEMES_IPA);
        const char *p = ph;
        unsigned cp;
        int paren = 0;
        while (p && *p) {
            p = nextcp(p, &cp);
            if (cp == '(') { paren = 1; continue; }
            if (cp == ')') { paren = 0; continue; }
            if (paren) continue;
            int id = lookup(cp);
            if (id >= 0) {
                int rc = emit_pair(out, cap, n, id);
                if (rc < 0) return rc;
                (*mapped_phonemes)++;
            }
        }
    }
    if (*n >= 2 && out[*n - 2] == lookup(' ')) *n -= 2;
    return 0;
}

int esp_g2p_init(void) {
    esp_vfs_spiffs_conf_t conf = {
        .base_path = "/espeak", .partition_label = "espeak",
        .max_files = 6, .format_if_mount_failed = false,
    };
    esp_err_t e = esp_vfs_spiffs_register(&conf);
    if (e != ESP_OK) { printf("g2p: spiffs mount failed (%d)\n", e); return -1; }
    size_t total = 0, used = 0;
    esp_spiffs_info("espeak", &total, &used);
    printf("g2p: spiffs mounted, %u/%u bytes used\n", (unsigned)used, (unsigned)total);

    espeak_ng_InitializePath("/espeak");
    espeak_ng_ERROR_CONTEXT ctx = NULL;
    espeak_ng_STATUS s = espeak_ng_Initialize(&ctx);
    if (s != ENS_OK) { printf("g2p: espeak init failed (0x%x)\n", (unsigned)s); return -2; }
    s = espeak_ng_SetVoiceByName("en-us");
    if (s != ENS_OK) { printf("g2p: set voice failed (0x%x)\n", (unsigned)s); return -3; }
    if (!g_conversion_mutex) g_conversion_mutex = xSemaphoreCreateMutex();
    if (!g_conversion_mutex) { printf("g2p: mutex allocation failed\n"); return -4; }
    g_ready = 1;
    printf("g2p: espeak ready (voice en-us)\n");
    return 0;
}

static int text_to_ids_unlocked(const char *text, int *out, int cap) {
    if (!text || !out || cap < 5) return ESP_G2P_ERR_INVALID;
    if (!g_ready) return ESP_G2P_ERR_NOT_READY;
    int n = 0;
    int mapped_phonemes = 0;
    if (emit_pair(out, cap, &n, ID_BOS) < 0) return ESP_G2P_ERR_CAPACITY;
    const char *plain = text;
    for (const char *p = text;; ++p) {
        if (*p && !strchr(PUNCTUATION_MARKS, *p)) continue;
        const char *mark = p;
        while (mark > plain && strchr(" \t\r\n", mark[-1])) --mark;
        int rc = phonemize_span(plain, (size_t)(mark - plain), out, cap, &n,
                                &mapped_phonemes);
        if (rc < 0) return rc;
        if (!*p) break;
        const char *end = p;
        do { ++end; } while (*end &&
            (strchr(PUNCTUATION_MARKS, *end) || strchr(" \t\r\n", *end)));
        for (const char *q = mark; q < end; ++q) {
            int id = lookup((unsigned char)*q);
            if (id >= 0 && (rc = emit_pair(out, cap, &n, id)) < 0) return rc;
        }
        plain = end;
        p = end - 1;
    }
    if (mapped_phonemes == 0) return ESP_G2P_ERR_CONVERSION;
    if (n >= cap) return ESP_G2P_ERR_CAPACITY;
    out[n++] = ID_EOS;
    return n;
}

int esp_g2p_text_to_ids(const char *text, int *out, int cap) {
    if (!text || !out || cap < 5) return ESP_G2P_ERR_INVALID;
    if (!g_ready || !g_conversion_mutex) return ESP_G2P_ERR_NOT_READY;
    if (xSemaphoreTake(g_conversion_mutex, portMAX_DELAY) != pdTRUE)
        return ESP_G2P_ERR_CONVERSION;
    int result = text_to_ids_unlocked(text, out, cap);
    xSemaphoreGive(g_conversion_mutex);
    return result;
}

typedef struct { unsigned cp; unsigned char id; } kokoro_cp_id_t;
static const kokoro_cp_id_t KOKORO_ID[] = {
    {' ',16},{'!',5},{'"',11},{'(',12},{')',13},{',',3},{'.',4},{':',2},{';',1},{'?',6},
    {'A',24},{'I',25},{'O',31},{'W',39},{'Y',41},{'a',43},{'b',44},{'c',45},
    {'d',46},{'e',47},{'f',48},{'h',50},{'i',51},{'j',52},{'k',53},{'l',54},
    {'m',55},{'n',56},{'o',57},{'p',58},{'q',59},{'r',60},{'s',61},{'t',62},
    {'u',63},{'v',64},{'w',65},{'x',66},{'y',67},{'z',68},{0xe6,72},{0xf0,81},
    {0x14b,112},{0x251,69},{0x254,76},{0x259,83},{0x25a,85},{0x25b,86},
    {0x25c,87},{0x261,92},{0x26a,102},{0x279,123},{0x27e,125},{0x283,131},
    {0x28a,135},{0x28c,138},{0x292,147},{0x294,148},{0x2a4,82},{0x2a7,133},
    {0x2c8,156},{0x2cc,157},{0x2d0,158},{0x3b8,119},{0x1d4a,42},
    {0x1d7b,177},{0x2014,9},{0x201c,14},{0x201d,15},{0x2026,10},
};

static int kokoro_lookup(unsigned cp) {
    for (size_t i = 0; i < sizeof(KOKORO_ID) / sizeof(KOKORO_ID[0]); ++i)
        if (KOKORO_ID[i].cp == cp) return KOKORO_ID[i].id;
    return -1;
}

static int kokoro_emit(int *out, int cap, int *n, unsigned cp, int *mapped) {
    int id = kokoro_lookup(cp);
    if (id < 0) return 0;
    if (*n >= cap - 1) return ESP_G2P_ERR_CAPACITY;
    out[(*n)++] = id;
    if (cp != ' ' && !strchr(PUNCTUATION_MARKS, (int)cp)) ++*mapped;
    return 0;
}

static int kokoro_phonemize_span(const char *begin, size_t len, int *out,
                                 int cap, int *n, int *mapped) {
    char chunk[TEXT_MAX + 1];
    if (len > TEXT_MAX) return ESP_G2P_ERR_INVALID;
    memcpy(chunk, begin, len); chunk[len] = 0;
    const void *tp = chunk;
    int guard = 0;
    while (tp && *(const char *)tp) {
        if (guard++ >= 256) return ESP_G2P_ERR_CONVERSION;
        const char *ph = espeak_TextToPhonemes(&tp, espeakCHARS_UTF8,
                                               espeakPHONEMES_IPA);
        unsigned raw[256]; int count = 0;
        for (const char *p = ph; p && *p && count < 256;)
            p = nextcp(p, &raw[count++]);
        for (int i = 0; i < count; ++i) {
            unsigned cp = raw[i], next = i + 1 < count ? raw[i + 1] : 0;
            unsigned third = i + 2 < count ? raw[i + 2] : 0;
            bool tied = next == '^' || next == 0x361;
            if (tied) { next = third; }
            if (cp == 'a' && next == 0x26a) { cp = 'I'; i += tied ? 2 : 1; }
            else if (cp == 'a' && next == 0x28a) { cp = 'W'; i += tied ? 2 : 1; }
            else if (cp == 'e' && next == 0x26a) { cp = 'A'; i += tied ? 2 : 1; }
            else if (cp == 0x254 && next == 0x26a) { cp = 'Y'; i += tied ? 2 : 1; }
            else if (cp == 'o' && next == 0x28a) { cp = 'O'; i += tied ? 2 : 1; }
            else if (cp == 'd' && next == 0x292) { cp = 0x2a4; i += tied ? 2 : 1; }
            else if (cp == 't' && next == 0x283) { cp = 0x2a7; i += tied ? 2 : 1; }
            else if (next == 0x329) {
                int rc = kokoro_emit(out, cap, n, 0x1d4a, mapped);
                if (rc < 0) return rc;
                ++i;
            } else if (cp == 0x25a) {
                int rc = kokoro_emit(out, cap, n, 0x259, mapped);
                if (rc < 0) return rc;
                cp = 0x279;
            } else if (cp == 0x25c && next == 0x2d0) {
                cp = 0x25c; i += 1;
                if (i + 1 >= count || raw[i + 1] != 0x279) {
                    int rc = kokoro_emit(out, cap, n, cp, mapped);
                    if (rc < 0) return rc;
                    cp = 0x279;
                }
            } else if (cp == 0x26a && next == 0x259) {
                cp = 'i';
            } else if (cp == 0x2b2 && (next == 'o' || next == 0x259)) {
                cp = next == 'o' ? 'j' : 'j';
                int rc = kokoro_emit(out, cap, n, cp, mapped);
                if (rc < 0) return rc;
                cp = next == 'o' ? 0x254 : 0x259; i += 1;
            } else if (cp == 0x2b2 || cp == '^' || cp == 0x361 ||
                       cp == 0x303 || cp == 0x359 || cp == 0x2d0) {
                continue;
            } else if (cp == 'r') cp = 0x279;
            else if (cp == 'x' || cp == 0xe7) cp = 'k';
            else if (cp == 0x250) cp = 0x259;
            else if (cp == 0x26c) cp = 'l';
            else if (cp == 'e') cp = 'A';
            else if (cp == 'o') cp = 0x254;
            int rc = kokoro_emit(out, cap, n, cp, mapped);
            if (rc < 0) return rc;
        }
    }
    if (*n > 1 && out[*n - 1] == kokoro_lookup(' ')) --*n;
    return 0;
}

static int text_to_kokoro_ids_unlocked(const char *text, int *out, int cap) {
    if (!text || !out || cap < 3) return ESP_G2P_ERR_INVALID;
    if (!g_ready) return ESP_G2P_ERR_NOT_READY;
    int n = 0, mapped = 0;
    out[n++] = 0;
    const char *plain = text;
    for (const char *p = text;; ++p) {
        if (*p && !strchr(PUNCTUATION_MARKS, *p)) continue;
        const char *mark = p;
        while (mark > plain && strchr(" \t\r\n", mark[-1])) --mark;
        int rc = kokoro_phonemize_span(plain, (size_t)(mark - plain), out,
                                       cap, &n, &mapped);
        if (rc < 0) return rc;
        if (!*p) break;
        const char *end = p;
        do { ++end; } while (*end &&
            (strchr(PUNCTUATION_MARKS, *end) || strchr(" \t\r\n", *end)));
        for (const char *q = mark; q < end; ++q) {
            rc = kokoro_emit(out, cap, &n, (unsigned char)*q, &mapped);
            if (rc < 0) return rc;
        }
        plain = end; p = end - 1;
    }
    if (!mapped) return ESP_G2P_ERR_CONVERSION;
    if (n >= cap) return ESP_G2P_ERR_CAPACITY;
    out[n++] = 0;
    return n;
}

int esp_g2p_text_to_kokoro_ids(const char *text, int *out, int cap) {
    if (!text || !out || cap < 3) return ESP_G2P_ERR_INVALID;
    if (!g_ready || !g_conversion_mutex) return ESP_G2P_ERR_NOT_READY;
    if (xSemaphoreTake(g_conversion_mutex, portMAX_DELAY) != pdTRUE)
        return ESP_G2P_ERR_CONVERSION;
    int result = text_to_kokoro_ids_unlocked(text, out, cap);
    xSemaphoreGive(g_conversion_mutex);
    return result;
}
