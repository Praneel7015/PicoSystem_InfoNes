# InfoNES for the Pico-GB handheld with a 1.8" ST7735 display.
# Copyright (c) 2026 Praneel7015. GPL-3.0-or-later. Written with the help of
# an AI assistant (Anthropic's Claude).
#
#   cmake -S . -B build-st -DST7735=ON -DPICO_BOARD=pico
#
# Targets:
#   nes_st7735         flashed on its own; the ROM goes to NES_ROM_ADDR
#   nes_st7735_loader  for the SD boot loader (put it on the card as NES.uf2)

set(ST ${CMAKE_CURRENT_LIST_DIR})
set(NES_ROM_ADDR 0x10080000 CACHE STRING "Flash address of the .nes ROM")
set(ST7735_DEFS "" CACHE STRING "Display tuning, e.g. ST7735_MADCTL=0x68")
option(NES_ST7735_SQUARE "Square pixels (136x128 with bars) instead of 160x128" OFF)

include(${ST}/handheld_app.cmake)

function(nes_st7735 TARGET)
    add_executable(${TARGET}
        ${ST}/main_st7735.cpp
        ${ST}/st7735.c
        ${ST}/sdcard.c
        ${ST}/fatfs/ff.c
        ${ST}/fatfs/ffunicode.c
        ${ST}/i2s/i2s.c
        ${ST}/../infones/InfoNES_Mapper.cpp
        ${ST}/../infones/InfoNES_pAPU.cpp
        ${ST}/../infones/InfoNES.cpp
        ${ST}/../infones/K6502.cpp
    )
    pico_generate_pio_header(${TARGET} ${ST}/i2s/audio_i2s.pio)
    target_include_directories(${TARGET} PRIVATE
        ${ST} ${ST}/fatfs ${ST}/i2s ${ST}/../infones)
    target_compile_definitions(${TARGET} PRIVATE
        NDEBUG
        NES_BG_FLAG_BIT15
        NES_ROM_ADDR=${NES_ROM_ADDR}
        NES_ST7735_SQUARE=$<BOOL:${NES_ST7735_SQUARE}>
        ST7735_DMA_IRQ=1
        PICO_DEFAULT_UART_TX_PIN=0
        PICO_DEFAULT_UART_RX_PIN=1
        ${ST7735_DEFS})
    target_compile_options(${TARGET} PRIVATE -O2)
    target_link_libraries(${TARGET} PRIVATE
        pico_stdlib pico_multicore
        hardware_dma hardware_pio hardware_spi hardware_clocks hardware_vreg
        hardware_flash hardware_watchdog)
    pico_enable_stdio_uart(${TARGET} 1)
    pico_enable_stdio_usb(${TARGET} 0)
    pico_add_extra_outputs(${TARGET})
endfunction()

nes_st7735(nes_st7735)

nes_st7735(nes_st7735_loader)
target_compile_definitions(nes_st7735_loader PRIVATE HANDHELD_APP)
handheld_app(nes_st7735_loader DATA_START ${NES_ROM_ADDR})
