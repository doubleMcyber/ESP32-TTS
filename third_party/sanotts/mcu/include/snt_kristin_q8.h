/* snt_kristin_q8.h -- bounded full-Kristin frontend + chunked q8 decoder. */
#ifndef SNT_KRISTIN_Q8_H
#define SNT_KRISTIN_Q8_H

#include <stddef.h>
#include <stdint.h>

#include "snt_front_f32.h"
#include "snt_piperlite_q8.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SNT_KRISTIN_Q8_CORE_FRAMES 5
#define SNT_KRISTIN_Q8_CONTEXT_FRAMES 11

enum {
    SNT_KRISTIN_Q8_OK = 0,
    SNT_KRISTIN_Q8_INVALID = -1,
    SNT_KRISTIN_Q8_WORKSPACE = -2,
    SNT_KRISTIN_Q8_FRAME_LIMIT = -3,
    SNT_KRISTIN_Q8_CALLBACK = -4,
    SNT_KRISTIN_Q8_MODEL = -5,
};

typedef struct {
    snt_front_model front;
    snt_piperlite_q8_model decoder;
} snt_kristin_q8_model;

typedef struct {
    int frames;
    int samples;
    size_t workspace_peak;
} snt_kristin_q8_stats;

typedef int (*snt_kristin_q8_audio_cb)(const float *samples, int count,
                                       void *user);

/* front_blob contains front meta followed by fp32 weights. */
int snt_kristin_q8_init(snt_kristin_q8_model *model,
                        const void *front_blob, size_t front_bytes,
                        const void *decoder_meta, size_t decoder_meta_bytes,
                        const int8_t *decoder_weights,
                        size_t decoder_weight_bytes);

/* Worst-case caller workspace for the supplied input limits. */
size_t snt_kristin_q8_workspace_bytes(const snt_kristin_q8_model *model,
                                      int max_ids, int max_frames);

/* Runs duration prediction, latent generation, and exact-context chunked
 * decoding. The callback receives at most CORE_FRAMES*256 samples per call. */
int snt_kristin_q8_synthesize(const snt_kristin_q8_model *model,
                              const int32_t *ids, int id_count,
                              float length_scale, int max_frames,
                              snt_kristin_q8_audio_cb callback, void *user,
                              void *workspace, size_t workspace_bytes,
                              snt_kristin_q8_stats *stats);

#ifdef __cplusplus
}
#endif
#endif
