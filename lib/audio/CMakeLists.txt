add_library(audio STATIC wav.c decoder.c i2s_out.c tlv320dac3100.c audio_output.c)
target_compile_options(audio PRIVATE -fstack-usage)
target_include_directories(audio PUBLIC ${CMAKE_CURRENT_LIST_DIR}
    ${CMAKE_CURRENT_LIST_DIR}/../media
    ${CMAKE_CURRENT_LIST_DIR}/../../third_party/minimp3)
target_link_libraries(audio PUBLIC pico_stdlib hardware_i2c hardware_pio hardware_dma hardware_clocks)
pipod_apply_pin_header(audio)
pico_generate_pio_header(audio ${CMAKE_CURRENT_LIST_DIR}/i2s_out.pio)
