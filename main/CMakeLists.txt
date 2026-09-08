set(SANOTTS_ROOT "${CMAKE_CURRENT_LIST_DIR}/../third_party/sanotts/mcu")
set(SANOTTS_FIXTURE "${SANOTTS_ROOT}/test/fixtures/en_us_r7")
set(HQ_VOCODER_MODEL "${CMAKE_CURRENT_LIST_DIR}/model/hq/vocoder")
set(HQ_VOCODER_WEIGHTS "${CMAKE_CURRENT_BINARY_DIR}/hq_vocoder_weights_q8.bin")
set(HQ_VOCODER_PARAMS "${CMAKE_CURRENT_BINARY_DIR}/hq_vocoder_params_f32.bin")
set(HQ_ACOUSTIC_MODEL "${CMAKE_CURRENT_LIST_DIR}/model/hq/acoustic")
set(HQ_ACOUSTIC_WEIGHTS "${CMAKE_CURRENT_BINARY_DIR}/hq_acoustic_weights_q8.bin")
set(HQ_ACOUSTIC_PARAMS "${CMAKE_CURRENT_BINARY_DIR}/hq_acoustic_params_f32.bin")
execute_process(
    COMMAND "${PYTHON}" "${CMAKE_CURRENT_LIST_DIR}/../scripts/check_artifacts.py"
    RESULT_VARIABLE ARTIFACT_CHECK_RESULT
)
if(NOT ARTIFACT_CHECK_RESULT EQUAL 0)
    message(FATAL_ERROR "Artifact manifest verification failed")
endif()
configure_file("${HQ_VOCODER_MODEL}/weights_q8.bin" "${HQ_VOCODER_WEIGHTS}" COPYONLY)
configure_file("${HQ_VOCODER_MODEL}/params_f32.bin" "${HQ_VOCODER_PARAMS}" COPYONLY)
configure_file("${HQ_ACOUSTIC_MODEL}/weights_q8.bin" "${HQ_ACOUSTIC_WEIGHTS}" COPYONLY)
configure_file("${HQ_ACOUSTIC_MODEL}/params_f32.bin" "${HQ_ACOUSTIC_PARAMS}" COPYONLY)

option(SNT_ENABLE_SPECTRAL_PROBE "Build the experimental spectral probe" OFF)
if(SNT_ENABLE_SPECTRAL_PROBE)
    set(SNT_SPECTRAL_PROBE_SRC "spectral_probe.c")
endif()

option(SNT_HQ_ACOUSTIC_SRAM "Use idle arena for acoustic workspace when it fits" ON)
option(SNT_HQ_FARGAN_PROFILE "Profile production HQ FARGAN layers" OFF)
option(SNT_HQ_FARGAN_FLOAT_ROWS4 "Experiment: four-row HQ float matrix loop" OFF)
option(SNT_HQ_FARGAN_Q8_TILE "Stage HQ FARGAN q8 layers in the internal arena" ON)
option(SNT_HQ_FARGAN_Q8_RESIDENT "Keep measured HQ FARGAN q8 layers resident" ON)
set(SNT_HQ_FARGAN_FLOAT_CACHE_LIMIT "" CACHE STRING
    "HQ float-weight cache prefix (empty selects 20560 resident, 154960 otherwise)")
if(SNT_HQ_FARGAN_FLOAT_CACHE_LIMIT STREQUAL "" AND SNT_HQ_FARGAN_Q8_RESIDENT)
    set(SNT_HQ_FARGAN_FLOAT_CACHE_LIMIT 20560)
endif()

idf_component_register(
    SRCS
        "main.c"
        "hq_acoustic.c"
        "hq_fargan.c"
        ${SNT_SPECTRAL_PROBE_SRC}
        "g2p/esp_g2p.c"
        "phrases.c"
        "web.c"
        "${SANOTTS_ROOT}/src/snt_front_f32.c"
        "${SANOTTS_ROOT}/src/snt_kristin_q8.c"
        "${SANOTTS_ROOT}/src/snt_piperlite_q8.c"
        "${SANOTTS_ROOT}/src/snt_tts.c"
        "${SANOTTS_ROOT}/ports/esp32s3/snt_port_esp32s3.c"
        "${SANOTTS_ROOT}/ports/esp32s3/sn_matvec_s8_esp32s3.S"
    INCLUDE_DIRS
        "."
        "g2p"
        "${CMAKE_SOURCE_DIR}/demo"
        "${SANOTTS_ROOT}/include"
        "${SANOTTS_ROOT}/src"
    EMBED_FILES
        "${SANOTTS_FIXTURE}/front_q8.bin"
        "${SANOTTS_FIXTURE}/model_q8.bin"
        "model/kristin_q8/front_f32.bin"
        "model/kristin_q8/meta_q8.bin"
        "model/kristin_q8/weights_q8.bin"
        "${HQ_VOCODER_WEIGHTS}"
        "${HQ_VOCODER_PARAMS}"
        "${HQ_ACOUSTIC_WEIGHTS}"
        "${HQ_ACOUSTIC_PARAMS}"
        "model/hq_tanh_lut_f32.bin"
    EMBED_TXTFILES
        "index.html"
    PRIV_REQUIRES
        esp_driver_usb_serial_jtag
        esp_event
        esp_http_server
        esp_netif
        esp_psram
        esp_timer
        esp_wifi
        espeak-ng
        espressif__esp-nn
        spiffs
)

spiffs_create_partition_image(espeak ../spiffs FLASH_IN_PROJECT)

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
    SNT_PIPERLITE_Q8_PARALLEL
    FIRMWARE_COMMIT="${FIRMWARE_COMMIT}"
)
if(SNT_ENABLE_SPECTRAL_PROBE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE SNT_SPECTRAL_PROBE)
endif()
if(SNT_HQ_ACOUSTIC_SRAM)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE SNT_HQ_ACOUSTIC_SRAM)
endif()
if(SNT_HQ_FARGAN_FLOAT_ROWS4)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE SNT_HQ_FARGAN_FLOAT_ROWS4)
endif()
if(SNT_HQ_FARGAN_PROFILE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE SNT_HQ_FARGAN_PROFILE)
endif()
if(SNT_HQ_FARGAN_Q8_TILE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE SNT_HQ_FARGAN_Q8_TILE)
endif()
if(SNT_HQ_FARGAN_Q8_RESIDENT)
    if(NOT SNT_HQ_FARGAN_Q8_TILE)
        message(FATAL_ERROR "SNT_HQ_FARGAN_Q8_RESIDENT requires Q8_TILE")
    endif()
    target_compile_definitions(${COMPONENT_LIB} PRIVATE SNT_HQ_FARGAN_Q8_RESIDENT)
endif()
if(NOT SNT_HQ_FARGAN_FLOAT_CACHE_LIMIT STREQUAL "")
    if(NOT SNT_HQ_FARGAN_FLOAT_CACHE_LIMIT MATCHES "^(0|[1-9][0-9]*)$" OR
       SNT_HQ_FARGAN_FLOAT_CACHE_LIMIT GREATER 154960)
        message(FATAL_ERROR "SNT_HQ_FARGAN_FLOAT_CACHE_LIMIT must be 0..154960")
    endif()
    file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/hq_fargan.h" RESIDENT_LIMIT_LINE
        REGEX "^#define HQ_FARGAN_RESIDENT_FLOAT_CACHE_MAX [0-9]+U$")
    if(NOT RESIDENT_LIMIT_LINE)
        message(FATAL_ERROR "Missing resident float-cache bound in hq_fargan.h")
    endif()
    string(REGEX REPLACE ".* ([0-9]+)U$" "\\1" RESIDENT_FLOAT_CACHE_MAX "${RESIDENT_LIMIT_LINE}")
    if(SNT_HQ_FARGAN_Q8_RESIDENT AND
       SNT_HQ_FARGAN_FLOAT_CACHE_LIMIT GREATER RESIDENT_FLOAT_CACHE_MAX)
        message(FATAL_ERROR "Resident q8 weights and staging leave at most ${RESIDENT_FLOAT_CACHE_MAX} float-cache bytes")
    endif()
    target_compile_definitions(${COMPONENT_LIB} PRIVATE
        SNT_HQ_FARGAN_FLOAT_CACHE_LIMIT=${SNT_HQ_FARGAN_FLOAT_CACHE_LIMIT})
endif()
