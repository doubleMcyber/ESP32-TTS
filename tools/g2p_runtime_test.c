#include "esp_g2p.h"
#include "esp_spiffs.h"
#include "espeak-ng/espeak_ng.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CAP 128
#define REPEATS 32

typedef int (*converter_t)(const char *, int *, int);
typedef struct {
    converter_t convert;
    const char *text;
    int expected[CAP];
    int count;
    int failed;
} worker_t;

static const char *s_data_path;

void host_espeak_ng_InitializePath(const char *path)
{
    if (!s_data_path || strcmp(path, "/espeak") != 0) abort();
    espeak_ng_InitializePath(s_data_path);
}

esp_err_t esp_vfs_spiffs_register(const esp_vfs_spiffs_conf_t *config)
{
    return config && !strcmp(config->base_path, "/espeak") &&
                   !strcmp(config->partition_label, "espeak")
               ? ESP_OK : -1;
}

esp_err_t esp_spiffs_info(const char *label, size_t *total, size_t *used)
{
    if (!label || strcmp(label, "espeak")) return -1;
    *total = *used = 0;
    return ESP_OK;
}

static int valid_kristin(const int *ids, int count)
{
    if (count < 5 || !(count & 1) || ids[0] != 1 || ids[1] != 0 ||
        ids[count - 1] != 2) return 0;
    for (int i = 1; i < count - 1; i += 2) if (ids[i] != 0) return 0;
    return 1;
}

static int valid_kokoro(const int *ids, int count)
{
    if (count < 3 || ids[0] != 0 || ids[count - 1] != 0) return 0;
    for (int i = 1; i < count - 1; ++i)
        if (ids[i] < 0 || ids[i] >= 178) return 0;
    return 1;
}

static void *run_worker(void *argument)
{
    worker_t *worker = argument;
    int actual[CAP];
    for (int i = 0; i < REPEATS && !worker->failed; ++i) {
        int count = worker->convert(worker->text, actual, CAP);
        worker->failed = count != worker->count ||
            memcmp(actual, worker->expected, (size_t)worker->count * sizeof(int));
    }
    return NULL;
}

int main(int argc, char **argv)
{
    static const int hello_ids[] = {0, 50, 83, 54, 156, 31, 4, 0};
    int ids[CAP];
    if (argc != 2) return 2;
    if (esp_g2p_text_to_ids("Hello.", ids, CAP) != ESP_G2P_ERR_NOT_READY ||
        esp_g2p_text_to_kokoro_ids("Hello.", ids, CAP) != ESP_G2P_ERR_NOT_READY)
        return 3;
    s_data_path = argv[1];
    if (esp_g2p_init() != 0) return 4;

    int hello_count = esp_g2p_text_to_kokoro_ids("Hello.", ids, CAP);
    if (hello_count != (int)(sizeof(hello_ids) / sizeof(hello_ids[0])) ||
        memcmp(ids, hello_ids, sizeof(hello_ids))) return 5;
    if (esp_g2p_text_to_kokoro_ids("Hello.", ids, hello_count - 1) !=
            ESP_G2P_ERR_CAPACITY ||
        esp_g2p_text_to_kokoro_ids("Hello.", ids, 2) != ESP_G2P_ERR_INVALID)
        return 6;
    int kristin_count = esp_g2p_text_to_ids("Hello.", ids, CAP);
    if (!valid_kristin(ids, kristin_count) ||
        esp_g2p_text_to_ids("Hello.", ids, kristin_count - 1) !=
            ESP_G2P_ERR_CAPACITY ||
        esp_g2p_text_to_ids("Hello.", ids, 4) != ESP_G2P_ERR_INVALID)
        return 7;
    const char *ascii = "ASCII 42: Hello, world!";
    if (!valid_kristin(ids, esp_g2p_text_to_ids(ascii, ids, CAP)) ||
        !valid_kokoro(ids, esp_g2p_text_to_kokoro_ids(ascii, ids, CAP)))
        return 8;

    worker_t workers[] = {
        {.convert = esp_g2p_text_to_ids, .text = "Hello."},
        {.convert = esp_g2p_text_to_ids, .text = "No cloud."},
        {.convert = esp_g2p_text_to_kokoro_ids, .text = "Hello."},
        {.convert = esp_g2p_text_to_kokoro_ids, .text = "No cloud."},
    };
    pthread_t threads[sizeof(workers) / sizeof(workers[0])];
    for (size_t i = 0; i < sizeof(workers) / sizeof(workers[0]); ++i) {
        workers[i].count = workers[i].convert(
            workers[i].text, workers[i].expected, CAP);
        if (workers[i].count <= 0 || pthread_create(
                &threads[i], NULL, run_worker, &workers[i])) return 9;
    }
    for (size_t i = 0; i < sizeof(workers) / sizeof(workers[0]); ++i)
        if (pthread_join(threads[i], NULL) || workers[i].failed) return 10;
    printf("hello_kokoro_ids=0,50,83,54,156,31,4,0 kristin_count=%d "
           "ascii=accepted concurrent=%zux%d\n", kristin_count,
           sizeof(workers) / sizeof(workers[0]), REPEATS);
    return 0;
}
