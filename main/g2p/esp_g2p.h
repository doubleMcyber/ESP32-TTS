#pragma once
/* On-device espeak-ng G2P: text -> Kristin phoneme ids. Mirrors the host-validated
 * espk_ids_host.c (voice "en", IPA -> codepoint->id -> BOS/pad/EOS). */
/* Negative results returned by esp_g2p_text_to_ids. */
#define ESP_G2P_ERR_NOT_READY  (-1) /* esp_g2p_init has not completed */
#define ESP_G2P_ERR_INVALID    (-2) /* null argument or cap < 5 */
#define ESP_G2P_ERR_CAPACITY   (-3) /* no room for an ID/PAD pair plus EOS */
#define ESP_G2P_ERR_CONVERSION (-4) /* no mapped phonemes or clause guard hit */

int esp_g2p_init(void);                              /* mount spiffs + init espeak; 0 ok */
/* Returns a positive ID count, or one of the ESP_G2P_ERR_* values. */
int esp_g2p_text_to_ids(const char *text, int *out, int cap);
/* Kokoro/Misaki-compatible IDs: BOS/EOS 0, no interleaved padding. */
int esp_g2p_text_to_kokoro_ids(const char *text, int *out, int cap);
