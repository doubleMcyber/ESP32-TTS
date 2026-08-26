#ifndef ESP32_TTS_WEB_H
#define ESP32_TTS_WEB_H

#include "esp_err.h"

#define SNT_AP_SSID "ESP32-Neural-TTS"
#define SNT_AP_PASSWORD "neuraltts"
#define SNT_AP_URL "http://192.168.4.1/"

esp_err_t snt_web_start(void);

#endif
