#ifndef ESP32_TTS_HQ_ACOUSTIC_H
#define ESP32_TTS_HQ_ACOUSTIC_H

#include <stddef.h>
#include <stdint.h>

#define HQ_ACOUSTIC_WEIGHT_BYTES 773216U
#define HQ_ACOUSTIC_PARAM_BYTES 20920U
#define HQ_ACOUSTIC_CHANNELS 20
#define HQ_ACOUSTIC_WIDTH 64
#define HQ_ACOUSTIC_VOCAB 178

typedef struct {
    const int8_t *weights;
    const float *params;
} hq_acoustic_model;

enum {
    HQ_ACOUSTIC_OK = 0,
    HQ_ACOUSTIC_INVALID = -1,
    HQ_ACOUSTIC_WORKSPACE = -2,
    HQ_ACOUSTIC_FRAME_LIMIT = -3,
};

int hq_acoustic_init(hq_acoustic_model *model,
                     const void *weights, size_t weight_bytes,
                     const void *params, size_t param_bytes);
size_t hq_acoustic_workspace_bytes(int max_ids, int max_frames);
int hq_acoustic_predict(const hq_acoustic_model *model,
                        const int32_t *ids, int id_count,
                        int max_duration, int max_frames,
                        int32_t *durations, float *features,
                        int *frames_out,
                        void *workspace, size_t workspace_bytes);

#endif
