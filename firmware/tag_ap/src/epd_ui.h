/*
 * epd_ui.h -- Smart-segmented 200x200 BWR SSD16xx EPD UI for TagAP Orchestrator
 *
 * Uses < 512 B SRAM (row-streamed directly to SSD16xx 0x24/0x26).
 * Pins: 350R-N stock 0x3d000 (PB7 PWR active-LOW, PB2 BS1, PD4 RST, PD7 DC,
 *       PB4 CS, PB5 CLK, PB6 MOSI, PA1 BUSY active-HIGH).
 */
#pragma once

#include <stdint.h>

typedef struct {
    char     header_id[16];    /* e.g. "TagAP-9C2D" */
    uint16_t batt_mv;          /* e.g. 3120 */
    char     headline[16];     /* Zone B big text: "READY", "SENDING", "OK", "ERROR" */
    char     line1[26];        /* Zone B detail 1: e.g. "Target: 45-5E-92-2D" */
    char     line2[26];        /* Zone B detail 2: e.g. "ACK 40 04  -39 dBm" */
    uint8_t  progress_pct;     /* 0..100 (0xFF = hide bar) */
    uint8_t  is_error;         /* 1 = emphasize in red (forces full BWR) */
    uint8_t  tag_count;        /* Zone C: discovered tags count */
    char     ble_mode[16];     /* Zone C: e.g. "BLE: LP 1s" / "BLE: LINK" */
    char     fw_ver[12];       /* Zone C: e.g. "v0.1.0" */
} epd_ui_state_t;

void epd_ui_init(void);

/* Render status screen.
 *   force_full == 1 -> full 3-color BWR refresh (~15s, clears ghosting + renders Red Zone A)
 *   force_full == 0 -> fast BW partial refresh (~0.6s via LUT_bwr_154_part);
 *                      auto-promotes to full BWR on first paint, error, or every 10 partials.
 * Returns 1 on success, 0 on BUSY timeout.
 */
uint8_t epd_ui_render(const epd_ui_state_t *st, uint8_t force_full);

uint8_t epd_ui_get_partial_count(void);
uint8_t epd_ui_get_last_temp(void);
