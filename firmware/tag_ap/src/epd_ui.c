/*
 * epd_ui.c -- 350R-N 200x200 BWR SSD16xx driver + low-RAM row-streamed UI.
 *
 * Pinout & init sequence verified from stock 0x3d000 / firmware/nfc_epd.
 * Fast BW partial-refresh LUT adapted from ATC_TLSR_Paper epd_bwr_154.c.
 *
 * Layout (docs/tag_ap_design.md §3):
 *   Zone A (y=0..39):   Red header bar with white "TagAP-XXXX" + battery V
 *   Zone B (y=40..143): Headline (16x24), detail lines (8x16), progress bar
 *   Zone C (y=144..199): Divider + tag count + BLE mode + FW version
 *
 * Orientation: SSD16xx Data Entry Mode 0x11 = 0x01 (X++, Y-- from 0xC7 to 0x00).
 * So streaming rows from y = 0..199 writes directly to visual top..bottom!
 */
#include "epd_ui.h"
#include "app_config.h"
#include "tl_common.h"
#include "drivers.h"

#define EPD_W           200u
#define EPD_H           200u
#define EPD_STRIDE      25u   /* 200 / 8 bytes per row */
#define MAX_PARTIALS    10u

static uint8_t g_has_full_paint = 0;
static uint8_t g_partial_cnt    = 0;
static uint8_t g_last_temp      = 25;

/* Compact 5x7 uppercase+digits+symbols bitmap font (ASCII 0x20..0x5F, 64 glyphs x 5 cols)
 * Stored in XIP flash .rodata (320 B total!). Lowercase letters map to uppercase. */
static const uint8_t FONT5X7[64][5] = {
    {0x00,0x00,0x00,0x00,0x00}, /* ' ' */
    {0x00,0x00,0x5F,0x00,0x00}, /* '!' */
    {0x00,0x07,0x00,0x07,0x00}, /* '"' */
    {0x14,0x7F,0x14,0x7F,0x14}, /* '#' */
    {0x24,0x2A,0x7F,0x2A,0x12}, /* '$' */
    {0x23,0x13,0x08,0x64,0x62}, /* '%' */
    {0x36,0x49,0x55,0x22,0x50}, /* '&' */
    {0x00,0x05,0x03,0x00,0x00}, /* ''' */
    {0x00,0x1C,0x22,0x41,0x00}, /* '(' */
    {0x00,0x41,0x22,0x1C,0x00}, /* ')' */
    {0x14,0x08,0x3E,0x08,0x14}, /* '*' */
    {0x08,0x08,0x3E,0x08,0x08}, /* '+' */
    {0x00,0x50,0x30,0x00,0x00}, /* ',' */
    {0x08,0x08,0x08,0x08,0x08}, /* '-' */
    {0x00,0x60,0x60,0x00,0x00}, /* '.' */
    {0x20,0x10,0x08,0x04,0x02}, /* '/' */
    {0x3E,0x51,0x49,0x45,0x3E}, /* '0' */
    {0x00,0x42,0x7F,0x40,0x00}, /* '1' */
    {0x42,0x61,0x51,0x49,0x46}, /* '2' */
    {0x21,0x41,0x45,0x4B,0x31}, /* '3' */
    {0x18,0x14,0x12,0x7F,0x10}, /* '4' */
    {0x27,0x45,0x45,0x45,0x39}, /* '5' */
    {0x3C,0x4A,0x49,0x49,0x30}, /* '6' */
    {0x01,0x71,0x09,0x05,0x03}, /* '7' */
    {0x36,0x49,0x49,0x49,0x36}, /* '8' */
    {0x06,0x49,0x49,0x29,0x1E}, /* '9' */
    {0x00,0x36,0x36,0x00,0x00}, /* ':' */
    {0x00,0x56,0x36,0x00,0x00}, /* ';' */
    {0x08,0x14,0x22,0x41,0x00}, /* '<' */
    {0x14,0x14,0x14,0x14,0x14}, /* '=' */
    {0x00,0x41,0x22,0x14,0x08}, /* '>' */
    {0x02,0x01,0x51,0x09,0x06}, /* '?' */
    {0x32,0x49,0x79,0x41,0x3E}, /* '@' */
    {0x7E,0x11,0x11,0x11,0x7E}, /* 'A' */
    {0x7F,0x49,0x49,0x49,0x36}, /* 'B' */
    {0x3E,0x41,0x41,0x41,0x22}, /* 'C' */
    {0x7F,0x41,0x41,0x22,0x1C}, /* 'D' */
    {0x7F,0x49,0x49,0x49,0x41}, /* 'E' */
    {0x7F,0x09,0x09,0x09,0x01}, /* 'F' */
    {0x3E,0x41,0x49,0x49,0x7A}, /* 'G' */
    {0x7F,0x08,0x08,0x08,0x7F}, /* 'H' */
    {0x00,0x41,0x7F,0x41,0x00}, /* 'I' */
    {0x20,0x40,0x41,0x3F,0x01}, /* 'J' */
    {0x7F,0x08,0x14,0x22,0x41}, /* 'K' */
    {0x7F,0x40,0x40,0x40,0x40}, /* 'L' */
    {0x7F,0x02,0x0C,0x02,0x7F}, /* 'M' */
    {0x7F,0x04,0x08,0x10,0x7F}, /* 'N' */
    {0x3E,0x41,0x41,0x41,0x3E}, /* 'O' */
    {0x7F,0x09,0x09,0x09,0x06}, /* 'P' */
    {0x3E,0x41,0x51,0x21,0x5E}, /* 'Q' */
    {0x7F,0x09,0x19,0x29,0x46}, /* 'R' */
    {0x46,0x49,0x49,0x49,0x31}, /* 'S' */
    {0x01,0x01,0x7F,0x01,0x01}, /* 'T' */
    {0x3F,0x40,0x40,0x40,0x3F}, /* 'U' */
    {0x1F,0x20,0x40,0x20,0x1F}, /* 'V' */
    {0x3F,0x40,0x38,0x40,0x3F}, /* 'W' */
    {0x63,0x14,0x08,0x14,0x63}, /* 'X' */
    {0x07,0x08,0x70,0x08,0x07}, /* 'Y' */
    {0x61,0x51,0x49,0x45,0x43}, /* 'Z' */
    {0x00,0x7F,0x41,0x41,0x00}, /* '[' */
    {0x02,0x04,0x08,0x10,0x20}, /* '\' */
    {0x00,0x41,0x41,0x7F,0x00}, /* ']' */
    {0x04,0x02,0x01,0x02,0x04}, /* '^' */
    {0x40,0x40,0x40,0x40,0x40}, /* '_' */
};

/* Fast BW partial-refresh LUT for 1.54" 200x200 SSD16xx (from ATC epd_bwr_154.c) */
static const uint8_t LUT_PARTIAL_BW[153] = {
    0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    50,   0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x22, 0x22, 0x22, 0x22, 0x22, 0x22,
    0x00, 0x00, 0x00,
};

static inline void epd_delay_short(void)
{
    __asm__ volatile("tnop\n\ttnop\n\ttnop\n\ttnop");
}

static void epd_spi_byte(uint8_t v)
{
    for (uint8_t i = 0; i < 8u; i++) {
        gpio_write(PIN_EPD_CLK, 0);
        gpio_write(PIN_EPD_MOSI, (v & 0x80u) ? 1 : 0);
        epd_delay_short();
        gpio_write(PIN_EPD_CLK, 1);
        epd_delay_short();
        v <<= 1;
    }
    gpio_write(PIN_EPD_CLK, 0);
}

static void epd_cmd(uint8_t c)
{
    gpio_write(PIN_EPD_CS, 0);
    gpio_write(PIN_EPD_DC, 0);
    epd_spi_byte(c);
    gpio_write(PIN_EPD_CS, 1);
}

static void epd_dat(uint8_t d)
{
    gpio_write(PIN_EPD_CS, 0);
    gpio_write(PIN_EPD_DC, 1);
    epd_spi_byte(d);
    gpio_write(PIN_EPD_CS, 1);
}

static uint8_t epd_read_temp_byte(void)
{
    uint8_t b0 = 0;
    gpio_set_output_en(PIN_EPD_MOSI, 0);
    gpio_set_input_en(PIN_EPD_MOSI, 1);

    gpio_write(PIN_EPD_CS, 0);
    gpio_write(PIN_EPD_CLK, 0);
    gpio_write(PIN_EPD_DC, 1);
    epd_delay_short();

    for (uint8_t i = 0; i < 8u; i++) {
        b0 = (uint8_t)((b0 << 1) | (gpio_read(PIN_EPD_MOSI) ? 1u : 0u));
        gpio_write(PIN_EPD_CLK, 1);
        epd_delay_short();
        gpio_write(PIN_EPD_CLK, 0);
        epd_delay_short();
    }
    for (uint8_t i = 0; i < 8u; i++) {
        gpio_write(PIN_EPD_CLK, 1);
        epd_delay_short();
        gpio_write(PIN_EPD_CLK, 0);
        epd_delay_short();
    }

    gpio_write(PIN_EPD_CS, 1);
    gpio_set_input_en(PIN_EPD_MOSI, 0);
    gpio_set_output_en(PIN_EPD_MOSI, 1);
    return b0;
}

static uint8_t epd_wait_idle(uint32_t timeout_ms)
{
    uint32_t t0 = clock_time();
    while ((uint32_t)(clock_time() - t0) < timeout_ms * 16000u) {
        if (!gpio_read(PIN_EPD_BUSY)) {
            return 1u;
        }
        sleep_us(1000);
        wd_clear();
    }
    return 0u;
}

static void epd_power_on(void)
{
    gpio_set_func(PIN_EPD_RESET, AS_GPIO); gpio_set_output_en(PIN_EPD_RESET, 1); gpio_write(PIN_EPD_RESET, 1);
    gpio_set_func(PIN_EPD_DC, AS_GPIO);    gpio_set_output_en(PIN_EPD_DC, 1);    gpio_write(PIN_EPD_DC, 1);
    gpio_set_func(PIN_EPD_CS, AS_GPIO);    gpio_set_output_en(PIN_EPD_CS, 1);    gpio_write(PIN_EPD_CS, 1);
    gpio_set_func(PIN_EPD_CLK, AS_GPIO);   gpio_set_output_en(PIN_EPD_CLK, 1);   gpio_write(PIN_EPD_CLK, 0);
    gpio_set_func(PIN_EPD_MOSI, AS_GPIO);  gpio_set_output_en(PIN_EPD_MOSI, 1);  gpio_write(PIN_EPD_MOSI, 0);

    gpio_set_func(PIN_EPD_BUSY, AS_GPIO);
    gpio_set_output_en(PIN_EPD_BUSY, 0);
    gpio_set_input_en(PIN_EPD_BUSY, 1);

    /* Power ON rail (PB7 active-LOW) + BS1 LOW (PB2), matching stock 0x3d87c/0x3da34 */
    gpio_setup_up_down_resistor(PIN_EPD_POWER, PM_PIN_UP_DOWN_FLOAT);
    gpio_setup_up_down_resistor(PIN_EPD_BS1, PM_PIN_UP_DOWN_FLOAT);
    gpio_set_func(PIN_EPD_POWER, AS_GPIO); gpio_set_output_en(PIN_EPD_POWER, 1); gpio_write(PIN_EPD_POWER, 0);
    gpio_set_func(PIN_EPD_BS1, AS_GPIO);   gpio_set_output_en(PIN_EPD_BS1, 1);   gpio_write(PIN_EPD_BS1, 0);
    sleep_us(10000);

    /* Hardware reset: 2 ms H -> 5 ms L -> 5 ms H */
    gpio_write(PIN_EPD_RESET, 1); sleep_us(2000);
    gpio_write(PIN_EPD_RESET, 0); sleep_us(5000);
    gpio_write(PIN_EPD_RESET, 1); sleep_us(5000);
    epd_wait_idle(2000);
}

static void epd_power_off(void)
{
    epd_cmd(0x10); epd_dat(0x01); /* Deep sleep */
    sleep_us(10000);
    gpio_set_output_en(PIN_EPD_POWER, 0);
    gpio_set_output_en(PIN_EPD_BS1, 0);
    gpio_setup_up_down_resistor(PIN_EPD_POWER, PM_PIN_PULLUP_1M);
    gpio_setup_up_down_resistor(PIN_EPD_BS1, PM_PIN_PULLUP_1M);
    gpio_write(PIN_EPD_RESET, 0);
    gpio_write(PIN_EPD_CS, 0);
    gpio_write(PIN_EPD_DC, 0);
    gpio_write(PIN_EPD_CLK, 0);
    gpio_write(PIN_EPD_MOSI, 0);
    gpio_set_input_en(PIN_EPD_BUSY, 0);
}

/* ---------- Row-streamed pixel helpers (< 512 B SRAM total) ---------- */

static inline void row_set_px(uint8_t row[EPD_STRIDE], uint16_t x, uint8_t bit_val)
{
    if (x >= EPD_W) return;
    uint8_t mask = (uint8_t)(0x80u >> (x & 7u));
    if (bit_val) row[x >> 3] |= mask;
    else         row[x >> 3] &= (uint8_t)~mask;
}

static void row_draw_text(uint8_t row[EPD_STRIDE], uint16_t y, uint16_t ty,
                          uint16_t tx, const char *str, uint8_t sx, uint8_t sy, uint8_t ink_bit)
{
    if (y < ty || y >= (uint16_t)(ty + 7u * sy)) return;
    uint8_t gy = (uint8_t)((y - ty) / sy);
    uint16_t cx = tx;
    while (*str && cx < EPD_W) {
        char c = *str++;
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        uint8_t idx = (c >= 0x20 && c <= 0x5F) ? (uint8_t)(c - 0x20) : 0u;
        const uint8_t *glyph = FONT5X7[idx];
        for (uint8_t col = 0; col < 5u; col++) {
            if ((glyph[col] >> gy) & 1u) {
                for (uint8_t dx = 0; dx < sx; dx++) {
                    row_set_px(row, (uint16_t)(cx + col * sx + dx), ink_bit);
                }
            }
        }
        cx = (uint16_t)(cx + 6u * sx);
    }
}

static void fmt_u16_dec(char *dst, uint16_t v)
{
    char tmp[6];
    int n = 0;
    if (v == 0) { dst[0] = '0'; dst[1] = '\0'; return; }
    while (v > 0 && n < 5) { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    for (int i = 0; i < n; i++) dst[i] = tmp[n - 1 - i];
    dst[n] = '\0';
}

static void fmt_batt(char out[8], uint16_t mv)
{
    uint16_t v_int = mv / 1000u;
    uint16_t v_frac = (mv % 1000u) / 10u;
    out[0] = (char)('0' + (v_int % 10u));
    out[1] = '.';
    out[2] = (char)('0' + (v_frac / 10u));
    out[3] = (char)('0' + (v_frac % 10u));
    out[4] = 'V';
    out[5] = '\0';
}

static void build_footer_tags(char out[26], uint8_t tags, const char *fw)
{
    const char *p = "TAGS:";
    int idx = 0;
    while (*p) out[idx++] = *p++;
    char num[6];
    fmt_u16_dec(num, tags);
    for (int i = 0; num[i] && idx < 9; i++) out[idx++] = num[i];
    out[idx++] = ' ';
    out[idx++] = ' ';
    for (int i = 0; fw[i] && idx < 25; i++) out[idx++] = fw[i];
    out[idx] = '\0';
}

/* Compute one horizontal row (25 bytes) for plane_is_red (0=BW, 1=Red) at visual y=0..199.
 * BW plane: 1 = white, 0 = black. Red plane: 0 = no red, 1 = red. */
static void render_row(const epd_ui_state_t *st, uint16_t y, uint8_t plane_is_red,
                       uint8_t row[EPD_STRIDE])
{
    uint8_t fill = plane_is_red ? 0x00u : 0xFFu;
    for (uint8_t i = 0; i < EPD_STRIDE; i++) row[i] = fill;

    /* ---- ZONE A (y=0..37): Solid Red Header Bar (square 2x2 white text) ---- */
    if (y < 38u) {
        char bstr[8];
        fmt_batt(bstr, st->batt_mv);
        if (plane_is_red) {
            for (uint8_t i = 0; i < EPD_STRIDE; i++) row[i] = 0xFFu;
            row_draw_text(row, y, 12u, 6u, st->header_id, 2u, 2u, 0u);
            row_draw_text(row, y, 12u, 136u, bstr, 2u, 2u, 0u);
        }
        return;
    }
    if (y == 38u || y == 39u) {
        if (!plane_is_red) {
            for (uint8_t i = 0; i < EPD_STRIDE; i++) row[i] = 0x00u; /* black rule */
        }
        return;
    }

    /* ---- ZONE B (y=40..143): Live Process & Progress (square 3x3 / 2x2 text) ---- */
    if (y < 144u) {
        if (st->is_error) {
            if (plane_is_red) {
                row_draw_text(row, y, 48u, 8u, st->headline, 3u, 3u, 1u);
            } else {
                row_draw_text(row, y, 78u, 8u, st->line1, 2u, 2u, 0u);
                row_draw_text(row, y, 100u, 8u, st->line2, 2u, 2u, 0u);
            }
        } else if (!plane_is_red) {
            row_draw_text(row, y, 48u, 8u, st->headline, 3u, 3u, 0u);
            row_draw_text(row, y, 78u, 8u, st->line1, 2u, 2u, 0u);
            row_draw_text(row, y, 100u, 8u, st->line2, 2u, 2u, 0u);

            /* 1-bit progress bar (y=124..136, x=8..191) */
            if (st->progress_pct <= 100u && y >= 124u && y <= 136u) {
                uint16_t bar_w = 184u;
                uint16_t fill_w = (uint16_t)((bar_w * (uint32_t)st->progress_pct) / 100u);
                for (uint16_t x = 8u; x < 192u; x++) {
                    uint8_t border = (y == 124u || y == 136u || x == 8u || x == 191u);
                    uint8_t inside = (y >= 126u && y <= 134u && (x - 8u) < fill_w);
                    if (border || inside) row_set_px(row, x, 0u);
                }
            }
        }
        return;
    }

    /* ---- ZONE C (y=144..199): Telemetry Footer (square 2x2 text) ---- */
    if (y == 144u || y == 145u) {
        if (!plane_is_red) {
            for (uint8_t i = 0; i < EPD_STRIDE; i++) row[i] = 0x00u;
        }
        return;
    }
    if (!plane_is_red) {
        char f1[26];
        build_footer_tags(f1, st->tag_count, st->fw_ver);
        row_draw_text(row, y, 154u, 8u, f1, 2u, 2u, 0u);
        row_draw_text(row, y, 176u, 8u, st->ble_mode, 2u, 2u, 0u);
    }
}

void epd_ui_init(void)
{
    g_has_full_paint = 0;
    g_partial_cnt = 0;
}

uint8_t epd_ui_render(const epd_ui_state_t *st, uint8_t force_full)
{
    uint8_t do_full = force_full || !g_has_full_paint || st->is_error || (g_partial_cnt >= MAX_PARTIALS);

    epd_power_on();

    /* Exact 350R-N SSD16xx init sequence (stock 0x3d1c4) */
    epd_cmd(0x12);
    sleep_us(5000);
    epd_wait_idle(2000);

    epd_cmd(0x0c); epd_dat(0x8b); epd_dat(0x9c); epd_dat(0x96); epd_dat(0x0f);
    epd_cmd(0x01); epd_dat(0xc7); epd_dat(0x00); epd_dat(0x00);
    epd_cmd(0x11); epd_dat(0x01); /* X++, Y-- */
    epd_cmd(0x44); epd_dat(0x00); epd_dat(0x18);
    epd_cmd(0x45); epd_dat(0xc7); epd_dat(0x00); epd_dat(0x00); epd_dat(0x00);
    epd_cmd(0x3c); epd_dat(0x05);
    epd_cmd(0x18); epd_dat(0x80);
    epd_cmd(0x22); epd_dat(0xb1);
    epd_cmd(0x20);
    sleep_us(5000);
    epd_wait_idle(2000);

    epd_cmd(0x1b);
    g_last_temp = epd_read_temp_byte();

    uint8_t row[EPD_STRIDE];

    /* Stream BW plane (0x24): SSD16xx 0x11=0x01 scans Y from 199 down to 0,
     * so stream visual row (199 - y) for upright, un-mirrored orientation! */
    epd_cmd(0x4e); epd_dat(0x00);
    epd_cmd(0x4f); epd_dat(0xc7); epd_dat(0x00);
    epd_cmd(0x24);
    for (uint16_t y = 0; y < EPD_H; y++) {
        render_row(st, (uint16_t)(EPD_H - 1u - y), 0u, row);
        for (uint8_t x = 0; x < EPD_STRIDE; x++) epd_dat(row[x]);
        wd_clear();
    }

    /* Stream Red plane (0x26): visual row (199 - y) */
    epd_cmd(0x4e); epd_dat(0x00);
    epd_cmd(0x4f); epd_dat(0xc7); epd_dat(0x00);
    epd_cmd(0x26);
    for (uint16_t y = 0; y < EPD_H; y++) {
        render_row(st, (uint16_t)(EPD_H - 1u - y), 1u, row);
        for (uint8_t x = 0; x < EPD_STRIDE; x++) epd_dat(row[x]);
        wd_clear();
    }

    if (!do_full) {
        /* Load fast BW partial-refresh LUT */
        epd_cmd(0x32);
        for (uint16_t i = 0; i < sizeof(LUT_PARTIAL_BW); i++) {
            epd_dat(LUT_PARTIAL_BW[i]);
        }
    }

    epd_cmd(0x22); epd_dat(0xc7);
    epd_cmd(0x20);
    sleep_us(50000);
    uint8_t ok = epd_wait_idle(do_full ? 35000u : 5000u);

    epd_power_off();

    if (ok) {
        if (do_full) {
            g_has_full_paint = 1u;
            g_partial_cnt = 0u;
        } else {
            g_partial_cnt++;
        }
    }
    return ok;
}

uint8_t epd_ui_get_partial_count(void) { return g_partial_cnt; }
uint8_t epd_ui_get_last_temp(void)     { return g_last_temp; }
