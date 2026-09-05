#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/types.h>

typedef uint32_t TickType_t;
#include "app.h"
#include "hq_acoustic.h"
#include "hq_fargan.h"
#include "model/hq_manifest.h"
#include "text_input.h"

#define ESP_OK 0
#define ESP_FAIL (-1)
#define HTTPD_SOCK_ERR_TIMEOUT (-2)
#define HTTPD_400 "400 Bad Request"
#define HTTPD_500 "500 Internal Server Error"
#define pdTRUE 1
#define portMAX_DELAY UINT32_MAX
#define SNT_DYNAMIC_PHRASE_ID (-1)
#define SNT_TEXT_ID_CAP 80
#define SNT_MAX_RECV_TIMEOUTS 2U
#define FIRMWARE_COMMIT "request-contract-test"

typedef int esp_err_t;
typedef void *httpd_handle_t;
typedef struct {
    size_t content_len;
    const char *body;
    size_t received;
    size_t recv_chunk;
    unsigned timeouts;
    bool recv_failure;
    const char *content_type;
    int socket;
} httpd_req_t;
typedef struct { int count; } fake_semaphore_t;
typedef fake_semaphore_t *SemaphoreHandle_t;

typedef enum { WEB_JOB_FIXED, WEB_JOB_TEXT } web_job_kind_t;
typedef enum {
    WEB_RESULT_OK, WEB_RESULT_BUSY, WEB_RESULT_G2P,
    WEB_RESULT_ID_CAPACITY, WEB_RESULT_ID_STRUCTURE, WEB_RESULT_FRAME_LIMIT,
    WEB_RESULT_INVALID_INPUT, WEB_RESULT_CONTRACT, WEB_RESULT_SYNTHESIS,
} web_result_t;
typedef struct {
    web_job_kind_t kind;
    httpd_req_t *request;
    int phrase_id;
    const snt_phrase_t *phrase;
    char text[SNT_TEXT_MAX_BYTES + 1U];
    web_result_t result;
} web_job_t;

enum { EVENT_SEND = 1, EVENT_COMPLETE, EVENT_CLOSE, EVENT_RELEASE };
static fake_semaphore_t available, ready;
static SemaphoreHandle_t s_job_available, s_job_ready;
static httpd_handle_t s_server;
static web_job_t s_job;
static httpd_req_t async_copy;
static int responses, submitted, async_begins, closes;
static int begin_result, wav_result, complete_result;
static int events[16], event_count;
static char catalog_json[8192];
static size_t catalog_bytes;

static esp_err_t send_job_error(httpd_req_t *, web_result_t);
static esp_err_t send_wav_response(httpd_req_t *, int, const char *);

static void record(int event) { events[event_count++] = event; }
static int xSemaphoreTake(SemaphoreHandle_t semaphore, uint32_t ticks)
{
    (void)ticks;
    if (semaphore->count == 0) return 0;
    --semaphore->count;
    return pdTRUE;
}
static int xSemaphoreGive(SemaphoreHandle_t semaphore)
{
    ++semaphore->count;
    if (semaphore == s_job_ready) ++submitted;
    else if (semaphore == s_job_available) record(EVENT_RELEASE);
    return pdTRUE;
}
static esp_err_t httpd_resp_set_status(httpd_req_t *r, const char *value)
{ (void)r; (void)value; return ESP_OK; }
static esp_err_t httpd_resp_set_type(httpd_req_t *r, const char *value)
{ (void)r; (void)value; return ESP_OK; }
static esp_err_t httpd_resp_set_hdr(httpd_req_t *r, const char *key,
                                    const char *value)
{ (void)r; (void)key; (void)value; return ESP_OK; }
static esp_err_t httpd_resp_send(httpd_req_t *r, const char *body, ssize_t length)
{
    (void)r; (void)body; (void)length;
    ++responses;
    record(EVENT_SEND);
    return ESP_OK;
}
static esp_err_t httpd_resp_send_chunk(httpd_req_t *r, const char *body,
                                       ssize_t length)
{
    (void)r;
    if (!body) return ESP_OK;
    if (length < 0 || (size_t)length > sizeof(catalog_json) - catalog_bytes)
        return ESP_FAIL;
    memcpy(catalog_json + catalog_bytes, body, (size_t)length);
    catalog_bytes += (size_t)length;
    return ESP_OK;
}
static size_t httpd_req_get_hdr_value_len(httpd_req_t *r, const char *key)
{ (void)key; return r->content_type ? strlen(r->content_type) : 0; }
static esp_err_t httpd_req_get_hdr_value_str(httpd_req_t *r, const char *key,
                                             char *out, size_t capacity)
{
    (void)key;
    if (!r->content_type || strlen(r->content_type) >= capacity) return ESP_FAIL;
    strcpy(out, r->content_type);
    return ESP_OK;
}
static int httpd_req_recv(httpd_req_t *r, char *out, size_t capacity)
{
    if (r->timeouts) { --r->timeouts; return HTTPD_SOCK_ERR_TIMEOUT; }
    if (r->recv_failure) return ESP_FAIL;
    size_t count = r->content_len - r->received;
    if (r->recv_chunk && count > r->recv_chunk) count = r->recv_chunk;
    if (count > capacity) count = capacity;
    memcpy(out, r->body + r->received, count);
    r->received += count;
    return (int)count;
}
static esp_err_t httpd_req_async_handler_begin(httpd_req_t *r, httpd_req_t **copy)
{
    ++async_begins;
    if (begin_result != ESP_OK) return begin_result;
    async_copy = *r;
    *copy = &async_copy;
    return ESP_OK;
}
static int httpd_req_to_sockfd(httpd_req_t *r) { return r->socket; }
static esp_err_t httpd_req_async_handler_complete(httpd_req_t *r)
{ (void)r; record(EVENT_COMPLETE); return complete_result; }
static esp_err_t httpd_sess_trigger_close(httpd_handle_t server, int socket)
{ (void)server; (void)socket; ++closes; record(EVENT_CLOSE); return ESP_OK; }

#include "web_under_test.inc"

static esp_err_t send_job_error(httpd_req_t *request, web_result_t result)
{ (void)result; return send_json_error(request, "409 Conflict", "busy"); }
static esp_err_t send_wav_response(httpd_req_t *request, int phrase_id,
                                   const char *text)
{
    (void)request; (void)phrase_id; (void)text;
    record(EVENT_SEND);
    return wav_result;
}

static const int32_t catalog_ids[] = {1, 2};
static const snt_phrase_t catalog_phrase = {
    .text = "Hello.", .ids = catalog_ids, .id_count = 2,
    .expected_frames = 1, .ids_sha256 = "fixture",
};
size_t snt_phrase_count(void) { return 1; }
const snt_phrase_t *snt_phrase_at(size_t index)
{ return index == 0 ? &catalog_phrase : NULL; }

#define CHECK(value) do { if (!(value)) { \
    fprintf(stderr, "check failed at line %d: %s\n", __LINE__, #value); \
    return 1; } } while (0)

static void reset_state(void)
{
    memset(&s_job, 0, sizeof(s_job));
    available = (fake_semaphore_t){.count = 1};
    ready = (fake_semaphore_t){0};
    s_job_available = &available;
    s_job_ready = &ready;
    responses = submitted = async_begins = closes = event_count = 0;
    catalog_bytes = 0;
    begin_result = wav_result = complete_result = ESP_OK;
}

static httpd_req_t request(const char *body, size_t length, const char *type)
{
    return (httpd_req_t){.content_len = length, .body = body,
        .recv_chunk = length, .content_type = type, .socket = 7};
}

static int expect_invalid(httpd_req_t *r, int expected_responses)
{
    CHECK(speak_text_handler(r) == ESP_FAIL);
    CHECK(responses == expected_responses && submitted == 0 && async_begins == 0);
    return 0;
}

static int test_http_and_ownership(void)
{
    char oversized[97], boundary[97];
    memset(oversized, 'x', sizeof(oversized));
    memset(boundary, 'A', 96); boundary[96] = '\0';
    const char control[] = {'a', '\0', 'b'};
    httpd_req_t r;

    reset_state(); r = request("", 0, "text/plain"); CHECK(!expect_invalid(&r, 1));
    reset_state(); r = request(oversized, sizeof(oversized), "text/plain");
    CHECK(!expect_invalid(&r, 1) && r.received == 0);
    reset_state(); r = request("hi", 2, "application/json"); CHECK(!expect_invalid(&r, 1));
    reset_state(); r = request("   ", 3, "text/plain"); CHECK(!expect_invalid(&r, 1));
    reset_state(); r = request(control, sizeof(control), "text/plain"); CHECK(!expect_invalid(&r, 1));
    reset_state(); r = request("ok", 2, "text/plain"); r.timeouts = 2;
    CHECK(!expect_invalid(&r, 1));
    reset_state(); r = request("ok", 2, "text/plain"); r.recv_failure = true;
    CHECK(!expect_invalid(&r, 0));

    reset_state(); r = request(boundary, 96, "text/plain; charset=utf-8");
    r.recv_chunk = 7;
    CHECK(speak_text_handler(&r) == ESP_OK);
    CHECK(submitted == 1 && async_begins == 1 && responses == 0);
    CHECK(available.count == 0 && ready.count == 1 && !strcmp(s_job.text, boundary));
    httpd_req_t concurrent = request("x", 1, "text/plain");
    CHECK(submit_job(&concurrent, NULL, SNT_DYNAMIC_PHRASE_ID, "x") == ESP_OK);
    CHECK(responses == 1 && submitted == 1 && async_begins == 1 && available.count == 0);

    event_count = 0; s_job.result = WEB_RESULT_OK;
    finish_job();
    CHECK(event_count == 3 && events[0] == EVENT_SEND &&
          events[1] == EVENT_COMPLETE && events[2] == EVENT_RELEASE);
    CHECK(s_job.request == NULL && available.count == 1 && closes == 0);

    reset_state(); begin_result = ESP_FAIL;
    CHECK(submit_job(&r, NULL, SNT_DYNAMIC_PHRASE_ID, "retry") == ESP_OK);
    CHECK(responses == 1 && submitted == 0 && available.count == 1);
    begin_result = ESP_OK;
    CHECK(submit_job(&r, NULL, SNT_DYNAMIC_PHRASE_ID, "retry") == ESP_OK);
    CHECK(submitted == 1 && available.count == 0);
    wav_result = ESP_FAIL; event_count = 0; s_job.result = WEB_RESULT_OK;
    finish_job();
    CHECK(event_count == 4 && events[0] == EVENT_SEND &&
          events[1] == EVENT_COMPLETE && events[2] == EVENT_CLOSE &&
          events[3] == EVENT_RELEASE);
    CHECK(closes == 1 && available.count == 1);
    return 0;
}

static int test_catalog(const char *path)
{
    reset_state();
    httpd_req_t r = request("", 0, NULL);
    CHECK(catalog_handler(&r) == ESP_OK && catalog_bytes > 0);
    FILE *file = fopen(path, "wb");
    CHECK(file != NULL);
    CHECK(fwrite(catalog_json, 1, catalog_bytes, file) == catalog_bytes);
    CHECK(fclose(file) == 0);
    return 0;
}

static int test_text_input(void)
{
    const char *prefix = "H 0123456789abcdef ";
    snt_command_buffer buffer = {0};
    for (const char *p = prefix; *p; ++p) CHECK(snt_command_feed(&buffer, *p) == 0);
    CHECK(snt_command_feed(&buffer, 'x') == 0 && buffer.length == 20);
    CHECK(snt_command_feed(&buffer, '\n') == 1);

    memset(&buffer, 0, sizeof(buffer));
    for (const char *p = prefix; *p; ++p) snt_command_feed(&buffer, *p);
    for (size_t i = 0; i < 96; ++i) snt_command_feed(&buffer, 'a');
    CHECK(snt_command_feed(&buffer, '\n') == 1 && strlen(buffer.data) == 115);
    for (const char *p = prefix; *p; ++p) snt_command_feed(&buffer, *p);
    for (size_t i = 0; i < 97; ++i) snt_command_feed(&buffer, 'a');
    CHECK(snt_command_feed(&buffer, '\n') == -1);

    const char *interior_cr = "H 0123456789abcdef before\rafter";
    for (const char *p = interior_cr; *p; ++p) snt_command_feed(&buffer, *p);
    CHECK(snt_command_feed(&buffer, '\n') == 1);
    CHECK(!strcmp(buffer.data, interior_cr));
    CHECK(!snt_printable_ascii(buffer.data + 19, strlen(buffer.data + 19)));

    snt_command_feed(&buffer, 'H'); snt_command_feed(&buffer, 0);
    snt_command_feed(&buffer, 'x');
    CHECK(snt_command_feed(&buffer, '\n') == -1 && buffer.length == 0);
    CHECK(snt_command_feed(&buffer, 'O') == 0);
    CHECK(snt_command_feed(&buffer, 'K') == 0);
    CHECK(snt_command_feed(&buffer, '\n') == 1 && !strcmp(buffer.data, "OK"));

    char escaped[16];
    CHECK(snt_json_escape_ascii("a\"b\\c", escaped, sizeof(escaped)));
    CHECK(!strcmp(escaped, "a\\\"b\\\\c"));
    CHECK(!snt_json_escape_ascii("\"", escaped, 2));
    return 0;
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    CHECK(test_http_and_ownership() == 0);
    CHECK(test_text_input() == 0);
    CHECK(test_catalog(argv[1]) == 0);
    puts("request_contract: invalid=7 boundary=96 ownership=pass text_input=pass catalog=pass");
    return 0;
}
