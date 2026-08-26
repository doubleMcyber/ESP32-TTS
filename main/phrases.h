#ifndef ESP32_TTS_PHRASES_H
#define ESP32_TTS_PHRASES_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    const char *text;
    const int32_t *ids;
    int id_count;
    int expected_frames;
    const char *ids_sha256;
} snt_phrase_t;

size_t snt_phrase_count(void);
const snt_phrase_t *snt_phrase_at(size_t index);

#endif
