#include "snt_kristin_q8.h"

#include <stdint.h>
#include <string.h>

#define KR_HOP SNT_PIPERLITE_Q8_HOP

static int32_t kr_i32(const unsigned char *p) {
    return (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                     ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}

static size_t align16_size(size_t value) {
    return (value + 15U) & ~(size_t)15U;
}

static unsigned char *align16_ptr(unsigned char *p) {
    uintptr_t value = (uintptr_t)p;
    return (unsigned char *)((value + 15U) & ~(uintptr_t)15U);
}

static size_t checked_add(size_t a, size_t b) {
    return a > SIZE_MAX - b ? 0 : a + b;
}

int snt_kristin_q8_init(snt_kristin_q8_model *model,
                        const void *front_blob, size_t front_bytes,
                        const void *decoder_meta, size_t decoder_meta_bytes,
                        const int8_t *decoder_weights,
                        size_t decoder_weight_bytes) {
    const unsigned char *front = (const unsigned char *)front_blob;
    int tensors;
    size_t meta_bytes;
    if (!model || !front || front_bytes < 72U || !decoder_meta ||
        !decoder_weights)
        return SNT_KRISTIN_Q8_INVALID;
    tensors = kr_i32(front + 68);
    if (tensors <= 0 || tensors > SNT_FRONT_MAX_TENSORS)
        return SNT_KRISTIN_Q8_MODEL;
    meta_bytes = (size_t)(18 + 2 * tensors) * sizeof(int32_t);
    if (meta_bytes > front_bytes || (meta_bytes & 3U) != 0)
        return SNT_KRISTIN_Q8_MODEL;
    if (snt_front_init(&model->front, front, meta_bytes,
                       (const float *)(const void *)(front + meta_bytes),
                       (front_bytes - meta_bytes) / sizeof(float)) != 0)
        return SNT_KRISTIN_Q8_MODEL;
    if (snt_piperlite_q8_init(&model->decoder, decoder_meta,
                              decoder_meta_bytes, decoder_weights,
                              decoder_weight_bytes) != 0)
        return SNT_KRISTIN_Q8_MODEL;
    if (model->front.a_out != model->decoder.in_ch)
        return SNT_KRISTIN_Q8_MODEL;
    return SNT_KRISTIN_Q8_OK;
}

size_t snt_kristin_q8_workspace_bytes(const snt_kristin_q8_model *model,
                                      int max_ids, int max_frames) {
    size_t prefix, qlatent, flatent, front_arena, front_phase;
    size_t qchunk, audio, decoder_arena, decoder_phase;
    int chunk_frames;
    if (!model || max_ids <= 0 || max_ids > model->front.d_max_tokens ||
        max_frames < max_ids)
        return 0;
    prefix = align16_size((size_t)max_ids * sizeof(int32_t));
    qlatent = (size_t)model->decoder.in_ch * (size_t)max_frames *
              sizeof(int16_t);
    flatent = (size_t)model->decoder.in_ch * (size_t)max_frames *
              sizeof(float);
    front_arena = snt_front_latent_arena_floats(&model->front, max_ids,
                                                 max_frames) * sizeof(float);
    front_phase = checked_add(prefix, qlatent);
    front_phase = checked_add(front_phase, flatent);
    front_phase = checked_add(front_phase, front_arena);
    chunk_frames = SNT_KRISTIN_Q8_CORE_FRAMES +
                   2 * SNT_KRISTIN_Q8_CONTEXT_FRAMES;
    if (chunk_frames > max_frames) chunk_frames = max_frames;
    qchunk = (size_t)model->decoder.in_ch * (size_t)chunk_frames *
             sizeof(int16_t);
    audio = (size_t)chunk_frames * KR_HOP * sizeof(float);
    decoder_arena = snt_piperlite_q8_arena_bytes(&model->decoder,
                                                  chunk_frames);
    decoder_phase = checked_add(prefix, qlatent);
    decoder_phase = checked_add(decoder_phase, qchunk);
    decoder_phase = checked_add(decoder_phase, audio);
    decoder_phase = align16_size(decoder_phase);
    decoder_phase = checked_add(decoder_phase, decoder_arena);
    if (!front_phase || !decoder_phase) return 0;
    return (front_phase > decoder_phase ? front_phase : decoder_phase) + 15U;
}

int snt_kristin_q8_synthesize(const snt_kristin_q8_model *model,
                              const int32_t *ids, int id_count,
                              float length_scale, int max_frames,
                              snt_kristin_q8_audio_cb callback, void *user,
                              void *workspace, size_t workspace_bytes,
                              snt_kristin_q8_stats *stats) {
    unsigned char *base, *end, *p;
    int32_t *durations;
    int16_t *qlatent, *qchunk;
    float *flatent, *front_arena, *audio;
    size_t duration_arena_floats, latent_arena_floats, decoder_arena_bytes;
    long frames;
    int start, c;
    if (!model || !ids || id_count <= 0 || !callback || !workspace ||
        !stats || max_frames < id_count)
        return SNT_KRISTIN_Q8_INVALID;
    if (id_count > model->front.d_max_tokens)
        return SNT_KRISTIN_Q8_INVALID;
    if (workspace_bytes < snt_kristin_q8_workspace_bytes(model, id_count,
                                                          max_frames))
        return SNT_KRISTIN_Q8_WORKSPACE;
    memset(stats, 0, sizeof(*stats));
    base = align16_ptr((unsigned char *)workspace);
    end = (unsigned char *)workspace + workspace_bytes;
    durations = (int32_t *)(void *)base;
    p = base + align16_size((size_t)id_count * sizeof(durations[0]));
    qlatent = (int16_t *)(void *)p;

    duration_arena_floats = snt_front_duration_arena_floats(&model->front,
                                                             id_count);
    if (duration_arena_floats > (size_t)(end - p) / sizeof(float))
        return SNT_KRISTIN_Q8_WORKSPACE;
    frames = snt_front_durations(&model->front, ids, id_count, length_scale,
                                 durations, (float *)(void *)p,
                                 duration_arena_floats);
    if (frames <= 0) return SNT_KRISTIN_Q8_MODEL;
    if (frames > max_frames) return SNT_KRISTIN_Q8_FRAME_LIMIT;

    p += (size_t)model->decoder.in_ch * (size_t)frames * sizeof(int16_t);
    flatent = (float *)(void *)p;
    p += (size_t)model->decoder.in_ch * (size_t)frames * sizeof(float);
    front_arena = (float *)(void *)p;
    latent_arena_floats = snt_front_latent_arena_floats(&model->front,
                                                         id_count, frames);
    if (latent_arena_floats > (size_t)(end - p) / sizeof(float))
        return SNT_KRISTIN_Q8_WORKSPACE;
    if (snt_front_latent(&model->front, ids, durations, id_count, frames,
                         flatent, front_arena, latent_arena_floats) != 0)
        return SNT_KRISTIN_Q8_MODEL;
    if (snt_piperlite_q8_quantize_latent(&model->decoder, flatent,
                                         (int)frames, qlatent) != 0)
        return SNT_KRISTIN_Q8_MODEL;

    p = (unsigned char *)(void *)(qlatent +
        (long)model->decoder.in_ch * frames);
    qchunk = (int16_t *)(void *)p;
    p += (size_t)model->decoder.in_ch *
         (SNT_KRISTIN_Q8_CORE_FRAMES +
          2 * SNT_KRISTIN_Q8_CONTEXT_FRAMES) * sizeof(int16_t);
    audio = (float *)(void *)p;
    p += (size_t)(SNT_KRISTIN_Q8_CORE_FRAMES +
                  2 * SNT_KRISTIN_Q8_CONTEXT_FRAMES) * KR_HOP *
         sizeof(float);
    p = align16_ptr(p);

    for (start = 0; start < frames; start += SNT_KRISTIN_Q8_CORE_FRAMES) {
        int core_end = start + SNT_KRISTIN_Q8_CORE_FRAMES;
        int lo = start - SNT_KRISTIN_Q8_CONTEXT_FRAMES;
        int hi, chunk_frames, core_frames;
        if (core_end > frames) core_end = (int)frames;
        if (lo < 0) lo = 0;
        hi = core_end + SNT_KRISTIN_Q8_CONTEXT_FRAMES;
        if (hi > frames) hi = (int)frames;
        chunk_frames = hi - lo;
        core_frames = core_end - start;
        for (c = 0; c < model->decoder.in_ch; c++)
            memcpy(qchunk + (long)c * chunk_frames,
                   qlatent + (long)c * frames + lo,
                   (size_t)chunk_frames * sizeof(qchunk[0]));
        decoder_arena_bytes = snt_piperlite_q8_arena_bytes(&model->decoder,
                                                            chunk_frames);
        if (decoder_arena_bytes > (size_t)(end - p))
            return SNT_KRISTIN_Q8_WORKSPACE;
        if (snt_piperlite_q8_synthesize_q16(&model->decoder, qchunk,
                                            chunk_frames, audio, p,
                                            decoder_arena_bytes) != 0)
            return SNT_KRISTIN_Q8_MODEL;
        if (callback(audio + (long)(start - lo) * KR_HOP,
                     core_frames * KR_HOP, user) != 0)
            return SNT_KRISTIN_Q8_CALLBACK;
    }
    stats->frames = (int)frames;
    stats->samples = (int)frames * KR_HOP;
    stats->workspace_peak = workspace_bytes;
    return SNT_KRISTIN_Q8_OK;
}
