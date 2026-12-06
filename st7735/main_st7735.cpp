/*
 * InfoNES on the Pico-GB handheld with a 1.8" ST7735 display (160x128).
 *
 * Copyright (c) 2026 Praneel7015. GPL-3.0-or-later, like the rest of this
 * repository (see LICENSE). Written with the help of an AI assistant
 * (Anthropic's Claude).
 *
 * Replaces main.cpp/menu.cpp (PicoSystem) for the ST7735 build:
 *
 *  - Picture: InfoNES renders one 256-pixel line at a time on core 0 into a
 *    small ring; core 1 scales 256x240 to the panel's 160x128 (area average:
 *    8:5 across, 15:8 down) and streams the rows to the panel by DMA. Nothing
 *    is cropped, and 160x128 is close to the NES picture's shape on a TV
 *    (NES pixels are 8:7 wide), so no bars are needed. NES_ST7735_SQUARE=1
 *    gives square pixels instead (136x128 with bars).
 *  - Sound: the five APU channels are mixed to 16-bit stereo and played by
 *    I2S (GP26-28) at 44.1 kHz; waiting for the previous frame's sound paces
 *    the emulation at the NES rate.
 *  - Buttons on GP2-9. SELECT+START held for 2 s: save and back to the boot
 *    loader's game list (or restart, without the loader).
 *  - The ROM is in flash at NES_ROM_ADDR, put there by the boot loader (or
 *    picotool). Battery-backed save RAM is written to the SD card as
 *    "<rom file name>.sav" next to the ROM, a second after the game stops
 *    writing it, and read back at start-up.
 */
#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/vreg.h"
#include "hardware/sync.h"

#include "InfoNES.h"
#include "InfoNES_System.h"
#include "InfoNES_pAPU.h"

extern "C" {
#include "st7735.h"
#include "i2s.h"
#include "ff.h"
#include "handheld_boot.h"
}

#include "nes_palette.h"

#ifndef NES_ROM_ADDR
#define NES_ROM_ADDR 0x10080000u
#endif
#ifndef NES_ROM_MAX
#define NES_ROM_MAX (PICO_FLASH_SIZE_BYTES - (NES_ROM_ADDR - XIP_BASE))
#endif
#ifndef NES_SYS_KHZ
#define NES_SYS_KHZ 250000
#endif
#ifndef NES_ST7735_SQUARE
#define NES_ST7735_SQUARE 0
#endif
#ifndef NES_SPI_HZ
#define NES_SPI_HZ 24000000 /* clk_peri is 48 MHz after set_sys_clock_khz() in SDK 2.x */
#endif

enum { PIN_UP = 2, PIN_DOWN, PIN_LEFT, PIN_RIGHT, PIN_A, PIN_B, PIN_SELECT, PIN_START };

/* globals the InfoNES core expects from the front end */
bool micromenu = false;

/* ------------------------------------------------------------ picture ---- */

/* NES lines handed from core 0 (emulator) to core 1 (scaler). */
#define NLINES 8
static WORD nes_line[NLINES][NES_DISP_WIDTH];
static uint8_t nes_line_y[NLINES];
static volatile uint32_t nl_head, nl_tail;

void __not_in_flash_func(InfoNES_PreDrawLine)(int line)
{
    (void)line;
    while (nl_head - nl_tail >= NLINES)
        tight_loop_contents();
    InfoNES_SetLineBuffer(nes_line[nl_head % NLINES], NES_DISP_WIDTH);
}

void __not_in_flash_func(InfoNES_PostDrawLine)(int line, bool frommenu)
{
    (void)frommenu;
    nes_line_y[nl_head % NLINES] = (uint8_t)line;
    __dmb();
    nl_head = nl_head + 1;
    __sev();
}

#if NES_ST7735_SQUARE
#define OUT_W 136u /* 256 * 17/32 */
#else
#define OUT_W 160u /* 256 * 5/8 */
#endif
#define OUT_H 128u /* 240 * 8/15 */
#define OUT_X ((ST7735_WIDTH - OUT_W) / 2)

/*
 * Colours travel as "spread" words: 5-bit R, G, B in 10-bit fields (bits
 * 20, 10, 0), so one add or multiply works on all three. InfoNES writes
 * palette indices (nes_palette.h), turned into spread words by nes_spread[].
 *
 * Across: output pixel j covers input pixels [j*8/5, (j+1)*8/5) (square
 * pixels: 32/17); weights in fifths (seventeenths) of a pixel, sum 8 (32),
 * so a field is at most 31*8 = 248 (31*32 = 992), then >> HSHIFT to <= 62.
 * Down: input line i covers [8i, 8i+8), output row r [15r, 15r+15) in
 * eighths; a row's fields add up to at most 62*15 = 930.
 */
#define FIELD_MASK62 0x03F0FC3Fu
static uint32_t acc[2][OUT_W];

#if NES_ST7735_SQUARE
#define IN_UNIT 17u
#define OUT_UNIT 32u
#define HSHIFT 4
struct hspan { uint16_t first; uint8_t n; uint8_t w[3]; };
static hspan hx[OUT_W];

static void build_hspans()
{
    for (unsigned j = 0; j < OUT_W; j++) {
        unsigned a = j * OUT_UNIT, b = a + OUT_UNIT, k = a / IN_UNIT;
        hx[j].first = k;
        hx[j].n = 0;
        while (k * IN_UNIT < b && k < NES_DISP_WIDTH) {
            unsigned lo = k * IN_UNIT > a ? k * IN_UNIT : a;
            unsigned hi = (k + 1) * IN_UNIT < b ? (k + 1) * IN_UNIT : b;
            hx[j].w[hx[j].n++] = hi - lo;
            k++;
        }
    }
}

static void __not_in_flash_func(add_line)(const WORD *src, uint32_t *a, unsigned wa, uint32_t *b, unsigned wb)
{
    for (unsigned j = 0; j < OUT_W; j++) {
        const hspan &s = hx[j];
        uint32_t o = 0;
        for (unsigned t = 0; t < s.n; t++)
            o += nes_spread[src[s.first + t] & 127] * s.w[t];
        o = (o >> HSHIFT) & FIELD_MASK62;
        a[j] += o * wa;
        if (wb)
            b[j] += o * wb;
    }
}
#else
#define HSHIFT 2
static void build_hspans() {}

/* 8 input pixels -> 5 output pixels; weights in fifths:
 * o0 = 5p0+3p1, o1 = 2p1+5p2+p3, o2 = 4p3+4p4, o3 = p4+5p5+2p6, o4 = 3p6+5p7 */
#define H8(src, out)                                                       \
    do {                                                                   \
        const uint32_t *L = nes_spread;                                    \
        uint32_t p0 = L[(src)[0] & 127], p1 = L[(src)[1] & 127];           \
        uint32_t p2 = L[(src)[2] & 127], p3 = L[(src)[3] & 127];           \
        uint32_t p4 = L[(src)[4] & 127], p5 = L[(src)[5] & 127];           \
        uint32_t p6 = L[(src)[6] & 127], p7 = L[(src)[7] & 127];           \
        (out)[0] = ((p0 * 5 + p1 * 3) >> HSHIFT) & FIELD_MASK62;          \
        (out)[1] = ((p1 * 2 + p2 * 5 + p3) >> HSHIFT) & FIELD_MASK62;     \
        (out)[2] = (((p3 + p4) * 4) >> HSHIFT) & FIELD_MASK62;            \
        (out)[3] = ((p4 + p5 * 5 + p6 * 2) >> HSHIFT) & FIELD_MASK62;     \
        (out)[4] = ((p6 * 3 + p7 * 5) >> HSHIFT) & FIELD_MASK62;          \
    } while (0)

static void __not_in_flash_func(add_line)(const WORD *src, uint32_t *a, unsigned wa, uint32_t *b, unsigned wb)
{
    uint32_t o[5];
    if (!wb) {
        for (unsigned g = 0; g < NES_DISP_WIDTH / 8; g++, src += 8, a += 5) {
            H8(src, o);
            a[0] += o[0] * wa; a[1] += o[1] * wa; a[2] += o[2] * wa;
            a[3] += o[3] * wa; a[4] += o[4] * wa;
        }
    } else {
        for (unsigned g = 0; g < NES_DISP_WIDTH / 8; g++, src += 8, a += 5, b += 5) {
            H8(src, o);
            for (unsigned t = 0; t < 5; t++) {
                a[t] += o[t] * wa;
                b[t] += o[t] * wb;
            }
        }
    }
}
#endif

static void __not_in_flash_func(emit_row)(unsigned row, uint32_t *a)
{
    uint16_t *out;
    while (!(out = st7735_line_try()))
        tight_loop_contents();
    /* fields are ~30x the 5-bit value: r,b = f/30, g = f*63/31/30 */
    for (unsigned j = 0; j < OUT_W; j++) {
        uint32_t v = a[j];
        uint32_t r = (((v >> 20) & 1023) * 2185) >> 16;
        uint32_t g = (((v >> 10) & 1023) * 4440) >> 16;
        uint32_t b = ((v & 1023) * 2185) >> 16;
        if (r > 31) r = 31;
        if (g > 63) g = 63;
        if (b > 31) b = 31;
        out[j] = (uint16_t)((r << 11) | (g << 5) | b);
        a[j] = 0;
    }
    st7735_line_commit(row);
}

static void __not_in_flash_func(core1_main)()
{
    st7735_stream_begin(); /* the panel's DMA interrupt runs here */
    unsigned cur = 0;      /* acc[cur] = row being built */
    for (;;) {
        while (nl_tail == nl_head)
            __wfe();
        __dmb();
        unsigned i = nes_line_y[nl_tail % NLINES];
        const WORD *src = nes_line[nl_tail % NLINES];
        if (i < NES_DISP_HEIGHT) {
            unsigned start = 8 * i, end = start + 8, r0 = start / 15;
            if (i == 0)
                memset(acc, 0, sizeof(acc)), cur = 0;
            unsigned w0 = end <= 15 * (r0 + 1) ? 8 : 15 * (r0 + 1) - start;
            add_line(src, acc[cur], w0, acc[cur ^ 1], 8 - w0);
            if (end >= 15 * (r0 + 1) && r0 < OUT_H) {
                emit_row(r0, acc[cur]);
                cur ^= 1;
            }
        }
        __dmb();
        nl_tail = nl_tail + 1;
    }
}

/* -------------------------------------------------------------- sound ---- */

#define SND_MAX 1024 /* samples per frame: ~737 at 44.1 kHz */
static int16_t snd_frame[SND_MAX * 2];
static int snd_n;
static i2s_config_t i2s;
static int32_t hp_x, hp_y; /* DC blocker */

void InfoNES_SoundInit() {}
int InfoNES_SoundOpen(int samples_per_sync, int sample_rate)
{
    (void)samples_per_sync;
    (void)sample_rate;
    return 0;
}
void InfoNES_SoundClose() {}

int __not_in_flash_func(InfoNES_GetSoundBufferSize)()
{
    return SND_MAX - snd_n;
}

void __not_in_flash_func(InfoNES_SoundOutput)(int samples, BYTE *w1, BYTE *w2, BYTE *w3, BYTE *w4, BYTE *w5)
{
    for (int i = 0; i < samples && snd_n < SND_MAX; i++) {
        int32_t x = ((int32_t)w1[i] + w2[i] + w3[i] + w4[i] + w5[i]) << 4;
        /* y = x - x_prev + 0.996 y_prev: removes the DC offset */
        int32_t y = x - hp_x + ((hp_y * 255) >> 8);
        hp_x = x;
        hp_y = y;
        if (y > 32767) y = 32767;
        if (y < -32768) y = -32768;
        snd_frame[2 * snd_n] = snd_frame[2 * snd_n + 1] = (int16_t)y;
        snd_n++;
    }
}

static void sound_init()
{
    i2s = i2s_get_default_config();
    i2s.sample_freq = 44100;
    i2s.dma_trans_count = SND_MAX;
    i2s_volume(&i2s, 0);
    i2s_init(&i2s);
}

/* Once per frame: hand the frame's sound to the DMA, after the previous
 * frame's has played. This wait paces the emulation. */
static void __not_in_flash_func(sound_flush)()
{
    dma_channel_wait_for_finish_blocking(i2s.dma_channel);
    if (snd_n) {
        memcpy(i2s.dma_buf, snd_frame, snd_n * 4);
        dma_channel_transfer_from_buffer_now(i2s.dma_channel, i2s.dma_buf, snd_n);
    }
    snd_n = 0;
}

/* ------------------------------------------------------------ buttons ---- */

static DWORD buttons()
{
    static const uint8_t pin[8] = {PIN_A, PIN_B, PIN_SELECT, PIN_START, PIN_UP, PIN_DOWN, PIN_LEFT, PIN_RIGHT};
    DWORD v = 0;
    for (int i = 0; i < 8; i++)
        if (!gpio_get(pin[i]))
            v |= 1u << i; /* InfoNES pad bits: A B Select Start Up Down Left Right */
    return v;
}

int getbuttons() { return (int)buttons(); }

static uint32_t frame;
static uint32_t quit_held;

void InfoNES_PadState(DWORD *pad1, DWORD *pad2, DWORD *sys)
{
    DWORD v = buttons();
    *pad2 = 0;
    *sys = 0;
    if ((v & 0x0c) == 0x0c) { /* SELECT + START */
        if (++quit_held >= 120) {
            *sys = PAD_SYS_QUIT;
        }
    } else {
        quit_held = 0;
    }
    /* left+right or up+down at once confuses some games */
    if ((v & 0xc0) == 0xc0) v &= ~0xc0u;
    if ((v & 0x30) == 0x30) v &= ~0x30u;
    *pad1 = v;
}

/* ---------------------------------------------------- ROM and saves ---- */

static const uint8_t *rom_image = (const uint8_t *)NES_ROM_ADDR;
static uint32_t rom_bytes;
static bool sd_mounted;
static FATFS fs;
static char save_path[FF_MAX_LFN + 1], tmp_path[FF_MAX_LFN + 5];
static bool has_battery;
static bool save_ok;       /* saving is allowed: card there, save read or absent */
static uint32_t saved_hash; /* of the save RAM as it is on the card */
static uint32_t sram_dirty_since, sram_last_write, sram_last_save_frame;
static bool sram_dirty;
static bool bad_mapper;

static bool rom_valid()
{
    const uint8_t *p = rom_image;
    if (memcmp(p, "NES\x1a", 4) != 0 || p[4] == 0)
        return false;
    rom_bytes = 16 + ((p[6] & 4) ? 512 : 0) + p[4] * 16384u + p[5] * 8192u;
    return rom_bytes <= NES_ROM_MAX;
}

static bool parse_rom()
{
    const uint8_t *p = rom_image;
    memcpy(&NesHeader, p, sizeof(NesHeader));
    p += sizeof(NesHeader);
    memset(SRAM, 0, SRAM_SIZE);
    if (NesHeader.byInfo1 & 4) {
        memcpy(&SRAM[0x1000], p, 512);
        p += 512;
    }
    ROM = (BYTE *)p;
    p += NesHeader.byRomSize * 0x4000;
    VROM = NesHeader.byVRomSize ? (BYTE *)p : nullptr;
    has_battery = NesHeader.byInfo1 & 2;
    return true;
}

int InfoNES_ReadRom(const char *) { return parse_rom() ? 0 : -1; }
void InfoNES_ReleaseRom()
{
    ROM = nullptr;
    VROM = nullptr;
}

static uint32_t fnv(const uint8_t *p, uint32_t n)
{
    uint32_t h = 2166136261u;
    while (n--)
        h = (h ^ *p++) * 16777619u;
    return h;
}

/* Find the ROM's file on the card (same size, same first and last 4 KiB)
 * and make "<name>.sav" next to it. If it isn't there, use NES<hash>.SAV. */
static void find_save_name()
{
    static FILINFO fi;
    static uint8_t buf[4096];
    DIR dir;
    save_path[0] = 0;
    if (f_opendir(&dir, "/") == FR_OK) {
        while (f_readdir(&dir, &fi) == FR_OK && fi.fname[0]) {
            const char *dot = strrchr(fi.fname, '.');
            if ((fi.fattrib & AM_DIR) || !dot || strcasecmp(dot, ".nes") || fi.fsize != rom_bytes)
                continue;
            FIL f;
            UINT n = 0;
            bool same = false;
            if (f_open(&f, fi.fname, FA_READ) == FR_OK) {
                uint32_t len = rom_bytes < sizeof(buf) ? rom_bytes : sizeof(buf);
                same = f_read(&f, buf, len, &n) == FR_OK && n == len && !memcmp(buf, rom_image, len);
                if (same && rom_bytes > len) {
                    same = f_lseek(&f, rom_bytes - len) == FR_OK &&
                           f_read(&f, buf, len, &n) == FR_OK && n == len &&
                           !memcmp(buf, rom_image + rom_bytes - len, len);
                }
                f_close(&f);
            }
            if (same) {
                size_t base = dot - fi.fname;
                memcpy(save_path, fi.fname, base);
                strcpy(save_path + base, ".sav");
                break;
            }
        }
        f_closedir(&dir);
    }
    if (!save_path[0])
        snprintf(save_path, sizeof(save_path), "NES%08lX.SAV", (unsigned long)fnv(rom_image, rom_bytes));
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", save_path);
    printf("save file: %s\n", save_path);
}

/* Read the save RAM. A save interrupted between writing "<name>.sav.tmp"
 * and renaming it is picked up from the .tmp file. If a save exists but
 * can't be read, saving stays off, so the good file is never overwritten. */
static void load_sram()
{
    FIL f;
    UINT n = 0;
    if (!sd_mounted || !has_battery)
        return;
    const char *path = save_path;
    FRESULT fr = f_stat(save_path, nullptr);
    if (fr == FR_NO_FILE && f_stat(tmp_path, nullptr) == FR_OK)
        path = tmp_path;
    else if (fr == FR_NO_FILE) {
        save_ok = true; /* no save yet */
        saved_hash = fnv(SRAM, SRAM_SIZE);
        return;
    }
    if (f_open(&f, path, FA_READ) == FR_OK) {
        save_ok = f_read(&f, SRAM, SRAM_SIZE, &n) == FR_OK;
        f_close(&f);
    }
    if (save_ok && path == tmp_path)
        save_ok = f_rename(tmp_path, save_path) == FR_OK;
    saved_hash = fnv(SRAM, SRAM_SIZE);
    printf("save RAM <- %s: %s (%u bytes)\n", path, save_ok ? "ok" : "FAILED, saving off", n);
}

/* Write the save RAM if it changed since the last write: to "<name>.sav.tmp",
 * then replace "<name>.sav" with it, so a power cut keeps one good copy. */
static void write_sram()
{
    FIL f;
    UINT n = 0;
    if (!sd_mounted || !has_battery || !save_ok)
        return;
    uint32_t h = fnv(SRAM, SRAM_SIZE);
    if (h == saved_hash)
        return;
    bool ok = false;
    if (f_open(&f, tmp_path, FA_CREATE_ALWAYS | FA_WRITE) == FR_OK) {
        ok = f_write(&f, SRAM, SRAM_SIZE, &n) == FR_OK && n == SRAM_SIZE;
        ok = f_close(&f) == FR_OK && ok;
    }
    if (ok) {
        FRESULT fr = f_unlink(save_path);
        ok = (fr == FR_OK || fr == FR_NO_FILE) && f_rename(tmp_path, save_path) == FR_OK;
    }
    if (ok)
        saved_hash = h;
    printf("save RAM -> %s: %s\n", save_path, ok ? "ok" : "failed");
}

/* ------------------------------------------------------------- frames ---- */

int __not_in_flash_func(InfoNES_LoadFrame)()
{
    sound_flush();
    frame++;
    /* Auto-save: a second after the game last wrote its save RAM, or after
     * 10 s if it keeps writing (some games use it as work RAM); at most every
     * 5 s, and only if it changed. Takes a few tens of ms (a short pause in
     * the sound). */
    if (SRAMwritten) {
        SRAMwritten = false;
        if (!sram_dirty)
            sram_dirty_since = frame;
        sram_dirty = true;
        sram_last_write = frame;
    }
    if (sram_dirty && frame - sram_last_save_frame >= 300 &&
        (frame - sram_last_write >= 60 || frame - sram_dirty_since >= 600)) {
        sram_dirty = false;
        sram_last_save_frame = frame;
        write_sram();
    }
    return frame;
}

int InfoNES_Menu()
{
    /* InfoNES_Main() calls this once, before the emulation */
    if (InfoNES_Reset() < 0) {
        printf("unsupported mapper %d\n", MapperNo);
        bad_mapper = true;
        return -1;
    }
    return 0;
}

void InfoNES_MessageBox(const char *, ...) {}
void InfoNES_Error(const char *, ...) {}
void InfoNES_DebugPrint(const char *) {}
void RomSelect_PreDrawLine(int) {}

/* A red screen (and the reason on the serial port) when there is nothing to
 * run: no ROM in flash, or a mapper InfoNES doesn't support. SELECT or
 * START goes back to the loader. */
static void show_error(const char *msg)
{
    printf("%s\n", msg);
    st7735_fill_rect(0, 0, ST7735_WIDTH, ST7735_HEIGHT, ST7735_RGB(128, 0, 0));
    for (;;) {
        if (!gpio_get(PIN_SELECT) || !gpio_get(PIN_START)) {
#ifdef HANDHELD_APP
            handheld_return_to_menu();
#else
            watchdog_reboot(0, 0, 0);
#endif
        }
        sleep_ms(20);
    }
}

int main()
{
    vreg_set_voltage(VREG_VOLTAGE_1_20);
    sleep_ms(10);
    set_sys_clock_khz(NES_SYS_KHZ, true);
    stdio_init_all();
    printf("InfoNES ST7735\n");

    for (unsigned p = PIN_UP; p <= PIN_START; p++) {
        gpio_init(p);
        gpio_set_dir(p, GPIO_IN);
        gpio_pull_up(p);
    }
#ifdef HANDHELD_APP
    handheld_take_play_request(); /* the ROM is always in the same place */
#endif

    st7735_init(NES_SPI_HZ);
    st7735_set_viewport(OUT_X, 0, OUT_W, OUT_H, 0);
    build_hspans();

    if (!rom_valid())
        show_error("no NES ROM in flash");
    parse_rom();

    sd_mounted = f_mount(&fs, "", 1) == FR_OK;
    if (sd_mounted) {
        find_save_name();
        load_sram();
    } else {
        printf("no SD card: saves are not kept\n");
    }

    sound_init();
    multicore_launch_core1(core1_main);

    InfoNES_Main(); /* returns after SELECT+START (PAD_SYS_QUIT) */

    if (bad_mapper)
        show_error("this game's mapper is not supported");
    write_sram(); /* only if the save RAM changed */
#ifdef HANDHELD_APP
    handheld_return_to_menu();
#else
    watchdog_reboot(0, 0, 0);
    for (;;)
        ;
#endif
}
