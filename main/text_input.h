#ifndef SNT_TEXT_INPUT_H
#define SNT_TEXT_INPUT_H

#include <stdbool.h>
#include <stddef.h>

#define SNT_TEXT_MAX_BYTES 96U

static inline bool snt_printable_ascii(const char *text, size_t length)
{
    if (!text || !length || length > SNT_TEXT_MAX_BYTES) return false;
    for (size_t i = 0; i < length; ++i)
        if ((unsigned char)text[i] < 0x20 || (unsigned char)text[i] > 0x7e)
            return false;
    return true;
}

static inline bool snt_json_escape_ascii(const char *text, char *out, size_t cap)
{
    size_t used = 0;
    for (; *text; ++text) {
        if ((unsigned char)*text < 0x20 || (unsigned char)*text > 0x7e)
            return false;
        const bool escape = *text == '"' || *text == '\\';
        if (used + 1U + escape >= cap) return false;
        if (escape) out[used++] = '\\';
        out[used++] = *text;
    }
    if (used >= cap) return false;
    out[used] = '\0';
    return true;
}

typedef struct {
    /* H + space + 16-hex nonce + space + text + optional CR + NUL. */
    char data[19U + SNT_TEXT_MAX_BYTES + 2U];
    size_t length;
    bool overflow;
} snt_command_buffer;

/* 1: complete line, 0: incomplete/empty, -1: rejected line fully drained. */
static inline int snt_command_feed(snt_command_buffer *buffer, unsigned char c)
{
    if (c == '\n') {
        size_t length = buffer->length;
        if (length && buffer->data[length - 1] == '\r') --length;
        buffer->data[length] = '\0';
        const bool rejected = buffer->overflow || length > 19U + SNT_TEXT_MAX_BYTES;
        buffer->length = 0;
        buffer->overflow = false;
        return rejected ? -1 : length ? 1 : 0;
    }
    if (c == 0 || buffer->length >= sizeof(buffer->data) - 1U)
        buffer->overflow = true;
    else if (!buffer->overflow)
        buffer->data[buffer->length++] = (char)c;
    return 0;
}

#endif
