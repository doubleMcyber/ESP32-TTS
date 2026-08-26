set(SANOTTS_ROOT "${CMAKE_CURRENT_LIST_DIR}/../third_party/sanotts/mcu")
set(SANOTTS_FIXTURE "${SANOTTS_ROOT}/test/fixtures/en_us_r7")

idf_component_register(
    SRCS
        "main.c"
        "phrases.c"
        "web.c"
        "${SANOTTS_ROOT}/src/snt_tts.c"
        "${SANOTTS_ROOT}/ports/esp32s3/snt_port_esp32s3.c"
        "${SANOTTS_ROOT}/ports/esp32s3/sn_matvec_s8_esp32s3.S"
    INCLUDE_DIRS
        "."
        "${CMAKE_SOURCE_DIR}/demo"
        "${SANOTTS_ROOT}/include"
        "${SANOTTS_ROOT}/src"
    EMBED_FILES
        "${SANOTTS_FIXTURE}/front_q8.bin"
        "${SANOTTS_FIXTURE}/model_q8.bin"
    EMBED_TXTFILES
        "index.html"
    PRIV_REQUIRES
        esp_event
        esp_http_server
        esp_netif
        esp_psram
        esp_timer
        esp_wifi
        espressif__esp-nn
)

execute_process(
    COMMAND git -C "${CMAKE_SOURCE_DIR}" describe --always --dirty
    OUTPUT_VARIABLE FIRMWARE_COMMIT
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
)
if(NOT FIRMWARE_COMMIT)
    set(FIRMWARE_COMMIT "unknown")
endif()

target_compile_definitions(${COMPONENT_LIB} PRIVATE
    FSD_FAST_MATH
    FIRMWARE_COMMIT="${FIRMWARE_COMMIT}"
)
