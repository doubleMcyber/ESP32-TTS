#include "phrases.h"

#include "demo_phrase.h"

/* Generated offline by sanoTTS's pinned espeak-ng Piper frontend using the
 * en-US voice and Kristin ID table. Every entry includes BOS, padding between
 * tokens, sentence punctuation, and EOS. */
static const int32_t VOICE_OFFLINE_IDS[] = {
    1, 0, 41, 0, 59, 0, 3, 0, 34, 0, 120, 0, 54, 0, 74, 0, 31, 0,
    3, 0, 74, 0, 38, 0, 3, 0, 120, 0, 52, 0, 19, 0, 24, 0, 14, 0,
    74, 0, 26, 0, 10, 0, 2,
};

static const int32_t SPEECH_ON_CHIP_IDS[] = {
    1, 0, 31, 0, 28, 0, 120, 0, 21, 0, 122, 0, 32, 0, 96, 0, 3, 0,
    88, 0, 120, 0, 102, 0, 26, 0, 38, 0, 3, 0, 121, 0, 52, 0, 26, 0,
    3, 0, 41, 0, 74, 0, 31, 0, 3, 0, 32, 0, 96, 0, 120, 0, 74, 0,
    28, 0, 10, 0, 2,
};

static const int32_t NO_CLOUD_IDS[] = {
    1, 0, 26, 0, 120, 0, 59, 0, 100, 0, 3, 0, 23, 0, 24, 0, 120, 0,
    14, 0, 100, 0, 17, 0, 3, 0, 74, 0, 38, 0, 3, 0, 26, 0, 120, 0,
    21, 0, 122, 0, 17, 0, 74, 0, 17, 0, 10, 0, 2,
};

static const int32_t MODEL_SOUND_IDS[] = {
    1, 0, 41, 0, 59, 0, 3, 0, 25, 0, 120, 0, 52, 0, 17, 0, 59, 0,
    24, 0, 3, 0, 25, 0, 121, 0, 18, 0, 74, 0, 23, 0, 31, 0, 3, 0,
    41, 0, 74, 0, 31, 0, 3, 0, 31, 0, 120, 0, 14, 0, 100, 0, 26, 0,
    17, 0, 10, 0, 2,
};

static const int32_t NEWLY_SYNTHESIZED_IDS[] = {
    1, 0, 41, 0, 74, 0, 31, 0, 3, 0, 120, 0, 54, 0, 122, 0, 17, 0,
    74, 0, 121, 0, 59, 0, 100, 0, 3, 0, 74, 0, 38, 0, 3, 0, 26, 0,
    22, 0, 120, 0, 33, 0, 122, 0, 24, 0, 21, 0, 3, 0, 31, 0, 120, 0,
    74, 0, 26, 0, 126, 0, 59, 0, 31, 0, 121, 0, 14, 0, 74, 0, 38, 0,
    17, 0, 10, 0, 2,
};

static const int32_t WIFI_LOCAL_IDS[] = {
    1, 0, 35, 0, 120, 0, 14, 0, 74, 0, 19, 0, 121, 0, 14, 0, 74, 0,
    3, 0, 23, 0, 59, 0, 26, 0, 120, 0, 61, 0, 23, 0, 32, 0, 31, 0,
    3, 0, 24, 0, 120, 0, 59, 0, 100, 0, 23, 0, 59, 0, 24, 0, 21, 0,
    10, 0, 2,
};

static const int32_t ANOTHER_PHRASE_IDS[] = {
    1, 0, 31, 0, 74, 0, 24, 0, 120, 0, 61, 0, 23, 0, 32, 0, 3, 0,
    50, 0, 26, 0, 120, 0, 102, 0, 41, 0, 59, 0, 3, 0, 19, 0, 88, 0,
    120, 0, 18, 0, 74, 0, 38, 0, 10, 0, 2,
};

#define ARRAY_COUNT(array) ((int)(sizeof(array) / sizeof((array)[0])))

static const snt_phrase_t s_phrases[] = {
    {
        .text = DEMO_PHRASE_TEXT,
        .ids = DEMO_PHRASE_IDS,
        .id_count = DEMO_PHRASE_ID_COUNT,
        .expected_frames = DEMO_EXPECTED_FRAMES,
        .ids_sha256 = DEMO_PHRASE_IDS_SHA256,
    },
    {
        .text = "The voice is offline.",
        .ids = VOICE_OFFLINE_IDS,
        .id_count = ARRAY_COUNT(VOICE_OFFLINE_IDS),
        .expected_frames = 120,
        .ids_sha256 = "6346438d2828c40c2e6b65ff4bf4f72266360004841e214d3d5084b7e1383f74",
    },
    {
        .text = "Speech runs on this chip.",
        .ids = SPEECH_ON_CHIP_IDS,
        .id_count = ARRAY_COUNT(SPEECH_ON_CHIP_IDS),
        .expected_frames = 131,
        .ids_sha256 = "a8fe5d6532529db8101c87883d7a0f066cf9a9e59336519645020ee5d0f5c9d0",
    },
    {
        .text = "No cloud is needed.",
        .ids = NO_CLOUD_IDS,
        .id_count = ARRAY_COUNT(NO_CLOUD_IDS),
        .expected_frames = 121,
        .ids_sha256 = "7f4e739dc9d0dd07ae5755720188b2a15e97fe4e03d96f4b292582a1c064cb41",
    },
    {
        .text = "The model makes this sound.",
        .ids = MODEL_SOUND_IDS,
        .id_count = ARRAY_COUNT(MODEL_SOUND_IDS),
        .expected_frames = 130,
        .ids_sha256 = "29de75715503cf5c4e01f52f2fe4f8db9850c285bfb3f1bd07feb65f7384bb18",
    },
    {
        .text = "This audio is newly synthesized.",
        .ids = NEWLY_SYNTHESIZED_IDS,
        .id_count = ARRAY_COUNT(NEWLY_SYNTHESIZED_IDS),
        .expected_frames = 184,
        .ids_sha256 = "187d7e0de51f83d0470ee58bf9b179de6cc01e580bab01e7357df31c0a69ba06",
    },
    {
        .text = "Wi-Fi connects locally.",
        .ids = WIFI_LOCAL_IDS,
        .id_count = ARRAY_COUNT(WIFI_LOCAL_IDS),
        .expected_frames = 155,
        .ids_sha256 = "23a71bc36c8c4250715dede26737eeffc377a9f924efd67a4dd672ad5c513074",
    },
    {
        .text = "Select another phrase.",
        .ids = ANOTHER_PHRASE_IDS,
        .id_count = ARRAY_COUNT(ANOTHER_PHRASE_IDS),
        .expected_frames = 131,
        .ids_sha256 = "e1b1f34ecb5462765d1e99464eebcea6646831ed6cdeec7359576daa2a18a5c8",
    },
};

size_t snt_phrase_count(void)
{
    return sizeof(s_phrases) / sizeof(s_phrases[0]);
}

const snt_phrase_t *snt_phrase_at(size_t index)
{
    return index < snt_phrase_count() ? &s_phrases[index] : NULL;
}
