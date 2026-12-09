cmake_minimum_required(VERSION 3.13)
include(../../pico_sdk_import.cmake)
project(pico_hardware_test C CXX ASM)
set(CMAKE_C_STANDARD 11)
pico_sdk_init()
get_filename_component(PIPOD_ROOT ../.. ABSOLUTE)
set(PICO_TEST_DIR ${CMAKE_CURRENT_SOURCE_DIR})
function(pipod_apply_pin_header target)
    target_include_directories(${target} PRIVATE ${PICO_TEST_DIR})
    target_compile_definitions(${target} PRIVATE PIPOD_PINS_HEADER="test_pins.h")
endfunction()
add_subdirectory(${PIPOD_ROOT}/third_party/no-OS-FatFS fatfs)
add_subdirectory(${PIPOD_ROOT}/lib/storage storage)
add_executable(pico_hardware_test
    main.c test_display.c
    audio/i2s_out.c audio/tlv320dac3100.c audio/audio_output.c audio/wav.c
    ${PIPOD_ROOT}/lib/input/input_mpr121.c
    ${PIPOD_ROOT}/lib/gfx/gfx.c
    ${PIPOD_ROOT}/lib/gfx/fonts/font_inter_14.c
)
target_include_directories(pico_hardware_test PRIVATE
    . audio ${PIPOD_ROOT}/lib/input ${PIPOD_ROOT}/lib/gfx
    ${PIPOD_ROOT}/lib/gfx/fonts ${PIPOD_ROOT}/lib/media
)
pipod_apply_pin_header(pico_hardware_test)
target_compile_definitions(pico_hardware_test PRIVATE
    PICO_STDIO_USB_CONNECT_WAIT_TIMEOUT_MS=0
    PICO_STDIO_USB_STDOUT_TIMEOUT_US=1000
    PICO_STACK_SIZE=0x1000
)
target_compile_options(pico_hardware_test PRIVATE -Wall -Wextra)
target_link_libraries(pico_hardware_test PRIVATE
    storage pico_stdlib pico_stdio_usb hardware_i2c hardware_pio
    hardware_dma hardware_clocks hardware_spi m
)
pico_generate_pio_header(pico_hardware_test ${CMAKE_CURRENT_LIST_DIR}/audio/i2s_out.pio)
pico_enable_stdio_usb(pico_hardware_test 1)
pico_enable_stdio_uart(pico_hardware_test 0)
pico_add_extra_outputs(pico_hardware_test)
