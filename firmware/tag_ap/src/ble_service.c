/*
 * ble_service.c -- TagAP BLE GATT Service + Flash 0x40000 Staging + Self-OTA
 *
 * Implements the exact TagAP BLE GATT Binary Protocol v1 (docs/tag_ap_design.md §4).
 * Built-in Self-OTA writes verified images to 0x40000 and arms the stock bootloader's
 * 23-byte OTA descriptor at 0x7C000 (docs/ota_descriptor.md) before rebooting.
 */
#include "ble_service.h"
#include "rf_engine.h"
#include "epd_ui.h"
#include "app_config.h"
#include "tl_common.h"
#include "drivers.h"
#include "stack/ble/ble.h"
#include "vendor/common/blt_common.h"

/* BLE LL TX/RX FIFOs in retention SRAM (256-B RX slots support full 247-B ATT MTU!) */
RAM uint8_t blt_rxfifo_b[256 * 8];
RAM my_fifo_t blt_rxfifo = { 256, 8, 0, 0, blt_rxfifo_b };

RAM uint8_t blt_txfifo_b[128 * 16];
RAM my_fifo_t blt_txfifo = { 128, 16, 0, 0, blt_txfifo_b };

static uint8_t g_mac_public[6];
static uint8_t g_own_eslid[4];
static uint8_t g_ble_connected = 0;
static uint8_t g_stat_ccc[2] = {0, 0};
static uint8_t g_batt_val[1] = {100};
static uint8_t g_batt_ccc[2] = {0, 0};
static uint16_t g_batt_mv = 3000;

/* Connection PIN auth + deferred L2CAP conn-param update state */
static uint8_t  g_pin_en_mirror   = 1;
static uint8_t  g_conn_unlocked   = 0;
static uint32_t g_conn_nonce      = 0x5A3C19E7u;
static uint32_t g_nonce_seq       = 1u;
static uint32_t g_conn_tick       = 0;
static uint8_t  g_conn_param_sent = 0;
static uint8_t  g_conn_unauth_s   = 0;
static uint8_t  g_auth_fail_cnt   = 0;
static uint8_t  g_auth_lockout_s  = 0;
static uint8_t  g_nfc_window_rem  = 0;
static uint8_t  g_force_disc_req  = 0;
static uint32_t g_force_disc_tick = 0;

static void format_pin6(uint32_t pin, uint8_t out[6])
{
    static const uint32_t DIVS[6] = { 100000u, 10000u, 1000u, 100u, 10u, 1u };
    uint32_t v = pin % 1000000u;
    for (int i = 0; i < 6; i++) {
        uint8_t d = 0;
        while (v >= DIVS[i]) { v -= DIVS[i]; d++; }
        out[i] = (uint8_t)('0' + d);
    }
}

static uint32_t compute_unlock_token(uint32_t nonce, uint32_t pin)
{
    uint8_t n4[4] = {
        (uint8_t)(nonce & 0xFFu),
        (uint8_t)((nonce >> 8) & 0xFFu),
        (uint8_t)((nonce >> 16) & 0xFFu),
        (uint8_t)((nonce >> 24) & 0xFFu),
    };
    uint8_t p6[6];
    format_pin6(pin, p6);

    uint8_t lo_buf[12];
    for (int i = 0; i < 4; i++) lo_buf[i] = n4[i];
    for (int i = 0; i < 6; i++) lo_buf[4 + i] = p6[i];
    lo_buf[10] = 'T'; lo_buf[11] = '1';

    uint8_t hi_buf[12];
    for (int i = 0; i < 6; i++) hi_buf[i] = p6[i];
    for (int i = 0; i < 4; i++) hi_buf[6 + i] = n4[i];
    hi_buf[10] = 'A'; hi_buf[11] = '2';

    uint16_t lo = crc16_xmodem(lo_buf, 12u);
    uint16_t hi = crc16_xmodem(hi_buf, 12u);
    return ((uint32_t)hi << 16) | (uint32_t)lo;
}

/* Advertising payload:
 *   [0..2]   Flags (0x02 0x01 0x06)
 *   [3..20]  Complete 128-bit Service UUID (17 B: len=17, type=0x07, 16-B UUID)
 * Total adv = 21 B.
 * Scan response payload:
 *   [0..11]  Complete Local Name: "TagAP-XXXX" (12 B: len=11, type=0x09, 10 chars)
 *   [12..29] Manufacturer Data: len=17, type=0xFF, 0xFFFF, 14-B tagap_adv_mfg_t
 * Total scan rsp = 30 B (<= 31 B BLE legacy adv cap!).
 */
static uint8_t g_adv_data[21] = {
    2, 0x01, 0x06,
    17, 0x07, TAGAP_SVC_UUID_16
};

static uint8_t g_scan_rsp[30] = {
    11, 0x09, 'T', 'a', 'g', 'A', 'P', '-', '0', '0', '0', '0',
    17, 0xFF, 0xFF, 0xFF,
    /* 14 bytes of tagap_adv_mfg_t at offset 16..29 */
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

static uint8_t g_dev_name[10] = { 'T', 'a', 'g', 'A', 'P', '-', '0', '0', '0', '0' };

/* Staging session state (shared between RF JOB_BEGIN and SELF_OTA_BEGIN) */
typedef enum {
    STAGE_NONE = 0,
    STAGE_RF   = 1,
    STAGE_OTA  = 2,
} stage_mode_t;

static stage_mode_t       g_stage_mode = STAGE_NONE;
static uint32_t           g_stage_expected_len = 0;
static uint16_t           g_stage_expected_crc = 0;
static uint32_t           g_stage_written = 0;
static uint16_t           g_stage_next_block = 0;
static uint8_t            g_stage_resync_sent = 0;
static uint16_t           g_stage_chunk_sz = 128u;
static uint32_t           g_stage_ota_dst = FLASH_APP_DST_ADDR;
static tagap_job_params_t g_staged_job;
static tagap_job_status_t g_last_job_status;

static ble_pending_t      g_pending;

/* Tag page streaming state (sent lazily from ble_service_poll_tx) */
static uint8_t g_tag_tx_active = 0;
static uint8_t g_tag_tx_req_seq = 0;
static uint8_t g_tag_tx_idx = 0;
static uint8_t g_tag_tx_rem = 0;

/* Non-blocking sector erase state (1 sector per poll_tx tick keeps BLE link 100% alive) */
static uint8_t  g_erase_active    = 0;
static uint8_t  g_erase_req_seq   = 0;
static uint32_t g_erase_cur_sec   = 0;
static uint32_t g_erase_end_sec   = 0;
static uint32_t g_erase_last_tick = 0;

/* Flash page staging accumulator (256 B) */
static uint8_t  g_page_buf[256];
static uint32_t g_page_base = 0xFFFFFFFFu;
static uint16_t g_page_fill = 0;

static void send_notify(const uint8_t *buf, uint16_t len)
{
    if (!g_ble_connected) return;
    bls_att_pushNotifyData(TAGAP_STAT_DP_H, (u8 *)buf, len);
}

static void send_ack(uint8_t evt_id, uint8_t req_seq, uint8_t err)
{
    uint8_t pkt[3] = { evt_id, req_seq, err };
    send_notify(pkt, sizeof(pkt));
}

static void stage_page_flush(void)
{
    if (g_page_fill > 0u && g_page_base != 0xFFFFFFFFu) {
        flash_write_page(g_page_base, g_page_fill, g_page_buf);
        g_page_fill = 0;
        g_page_base = 0xFFFFFFFFu;
    }
}

static void stage_write_bytes(uint32_t offset, const uint8_t *data, uint16_t len)
{
    while (len > 0u) {
        uint32_t addr = FLASH_STAGE_ADDR + offset;
        uint32_t pbase = addr & ~0xFFu;
        uint16_t poff  = (uint16_t)(addr & 0xFFu);

        if (g_page_base != pbase) {
            stage_page_flush();
            for (int i = 0; i < 256; i++) g_page_buf[i] = 0xFFu;
            g_page_base = pbase;
            g_page_fill = 0;
        }
        uint16_t room = (uint16_t)(256u - poff);
        uint16_t n = (len < room) ? len : room;
        for (uint16_t i = 0; i < n; i++) {
            g_page_buf[poff + i] = data[i];
        }
        if (poff + n > g_page_fill) g_page_fill = (uint16_t)(poff + n);
        offset += n;
        data += n;
        len = (uint16_t)(len - n);

        if (g_page_fill == 256u) {
            stage_page_flush();
        }
    }
}

static void stage_erase_for_len(uint32_t len)
{
    uint32_t sectors = (len + 4095u) >> 12;
    for (uint32_t s = 0; s < sectors; s++) {
        flash_erase_sector(FLASH_STAGE_ADDR + (s << 12));
        wd_clear();
    }
}

static uint16_t calc_chunk_size(void)
{
    /* Conservative chunk size: 128 B fits cleanly in MTU >= 133 and divides 256 B pages evenly */
    uint16_t mtu = bltAtt.effective_MTU;
    if (mtu >= 133u) return 128u;
    if (mtu >= 69u)  return 64u;
    return 16u;
}

static int handle_ctrl_write(void *p)
{
    rf_packet_att_data_t *pw = (rf_packet_att_data_t *)p;
    uint16_t len = pw->l2cap - 3u;
    const uint8_t *d = pw->dat;

    volatile tagap_diag_t *diag = (volatile tagap_diag_t *)TAGAP_DIAG_ADDR;
    diag->ble_rx_cnt = diag->ble_rx_cnt + 1u;

    if (len < 2u) {
        send_ack(EVT_ACK, 0, ERR_BAD_PARAM);
        return 0;
    }
    uint8_t cmd     = d[0];
    uint8_t req_seq = d[1];
    const uint8_t *pl = &d[2];
    uint16_t pl_len = (uint16_t)(len - 2u);

    /* Enforce connection PIN lock on all privileged commands (60s NFC tap grants unlock!) */
    if (rf_is_pin_enabled() && !g_conn_unlocked && g_nfc_window_rem == 0u &&
        cmd != CMD_GET_INFO && cmd != CMD_UNLOCK &&
        cmd != CMD_SET_PIN && cmd != CMD_REVEAL_PIN) {
        uint8_t evt = EVT_ACK;
        if (cmd == CMD_JOB_BEGIN || cmd == CMD_SELF_OTA_BEGIN) evt = EVT_READY;
        else if (cmd == CMD_JOB_START) evt = EVT_JOB_ACCEPTED;
        else if (cmd == CMD_GET_JOB_STATUS) evt = EVT_JOB_STATUS;
        else if (cmd == CMD_GET_TAGS) evt = EVT_TAG_PAGE;
        send_ack(evt, req_seq, ERR_AUTH_REQUIRED);
        return 0;
    }

    switch (cmd) {
    case CMD_GET_INFO: {
        uint8_t rsp[30];
        rsp[0] = EVT_INFO;
        rsp[1] = req_seq;
        rsp[2] = ERR_OK;
        rsp[3] = TAGAP_FW_MAJOR;
        rsp[4] = TAGAP_FW_MINOR;
        rsp[5] = TAGAP_FW_PATCH;
        for (int i = 0; i < 4; i++) rsp[6 + i] = g_own_eslid[i];
        rsp[10] = (uint8_t)(g_batt_mv & 0xFFu);
        rsp[11] = (uint8_t)(g_batt_mv >> 8);
        uint32_t smax = FLASH_STAGE_MAX_SIZE;
        rsp[12] = (uint8_t)(smax & 0xFFu);
        rsp[13] = (uint8_t)((smax >> 8) & 0xFFu);
        rsp[14] = (uint8_t)((smax >> 16) & 0xFFu);
        rsp[15] = (uint8_t)((smax >> 24) & 0xFFu);
        rsp[16] = rf_get_tag_count();
        rsp[17] = epd_ui_get_partial_count();
        uint16_t caps = TAGAP_CAP_EPD_PARTIAL | TAGAP_CAP_SELF_OTA |
                        TAGAP_CAP_RF_RETRY | TAGAP_CAP_NFC_WAKE | TAGAP_CAP_PIN_LOCK;
        rsp[18] = (uint8_t)(caps & 0xFFu);
        rsp[19] = (uint8_t)(caps >> 8);
        rsp[20] = epd_ui_get_last_temp();
        rsp[21] = TAGAP_PROTO_VER;
        uint16_t asm_min = rf_get_auto_sleep_min();
        rsp[22] = (uint8_t)(asm_min & 0xFFu);
        rsp[23] = (uint8_t)(asm_min >> 8);
        uint8_t aflags = 0u;
        if (rf_is_pin_enabled()) aflags |= TAGAP_AUTH_PIN_ENABLED;
        if (g_conn_unlocked || !rf_is_pin_enabled() || g_nfc_window_rem > 0u) aflags |= TAGAP_AUTH_UNLOCKED;
        if (g_nfc_window_rem > 0u) aflags |= TAGAP_AUTH_NFC_PRESENT;
        rsp[24] = aflags;
        rsp[25] = g_nfc_window_rem;
        rsp[26] = (uint8_t)(g_conn_nonce & 0xFFu);
        rsp[27] = (uint8_t)((g_conn_nonce >> 8) & 0xFFu);
        rsp[28] = (uint8_t)((g_conn_nonce >> 16) & 0xFFu);
        rsp[29] = (uint8_t)((g_conn_nonce >> 24) & 0xFFu);
        send_notify(rsp, sizeof(rsp));
        break;
    }

    case CMD_UNLOCK: {
        if (!rf_is_pin_enabled()) {
            g_conn_unlocked = 1u;
            send_ack(EVT_ACK, req_seq, ERR_OK);
            break;
        }
        if (g_auth_lockout_s > 0u) {
            send_ack(EVT_ACK, req_seq, ERR_AUTH_LOCKOUT);
            break;
        }
        if (pl_len < 4u) {
            send_ack(EVT_ACK, req_seq, ERR_BAD_PARAM);
            break;
        }
        uint32_t got = (uint32_t)pl[0] | ((uint32_t)pl[1] << 8) |
                       ((uint32_t)pl[2] << 16) | ((uint32_t)pl[3] << 24);
        uint32_t want = compute_unlock_token(g_conn_nonce, rf_get_pin_code());
        if (got == want) {
            g_conn_unlocked = 1u;
            g_conn_unauth_s = 0u;
            g_auth_fail_cnt = 0u;
            send_ack(EVT_ACK, req_seq, ERR_OK);
        } else {
            g_auth_fail_cnt++;
            if (g_auth_fail_cnt >= 3u) {
                g_auth_fail_cnt = 0u;
                g_auth_lockout_s = 30u;
                g_force_disc_req = 1u;
                g_force_disc_tick = clock_time();
                send_ack(EVT_ACK, req_seq, ERR_AUTH_LOCKOUT);
            } else {
                send_ack(EVT_ACK, req_seq, ERR_AUTH_FAILED);
            }
        }
        break;
    }

    case CMD_SET_PIN: {
        if (rf_is_pin_enabled() && !g_conn_unlocked && g_nfc_window_rem == 0u) {
            send_ack(EVT_ACK, req_seq, ERR_AUTH_REQUIRED);
            break;
        }
        if (pl_len < 1u) { send_ack(EVT_ACK, req_seq, ERR_BAD_PARAM); break; }
        uint8_t en = pl[0] & 1u;
        uint32_t pv = 0u;
        if (en) {
            if (pl_len < 7u) { send_ack(EVT_ACK, req_seq, ERR_BAD_PARAM); break; }
            for (int i = 0; i < 6; i++) {
                if (pl[1 + i] < '0' || pl[1 + i] > '9') {
                    send_ack(EVT_ACK, req_seq, ERR_BAD_PARAM);
                    return 0;
                }
                pv = pv * 10u + (uint32_t)(pl[1 + i] - '0');
            }
        }
        g_pending.action     = PEND_SET_PIN;
        g_pending.pin_enable = en;
        g_pending.pin_code   = pv;
        g_conn_unlocked      = 1u;
        g_conn_unauth_s      = 0u;
        g_auth_fail_cnt      = 0u;
        g_auth_lockout_s     = 0u;
        send_ack(EVT_ACK, req_seq, ERR_OK);
        break;
    }

    case CMD_REVEAL_PIN: {
        if (rf_is_pin_enabled() && !g_conn_unlocked && g_nfc_window_rem == 0u) {
            send_ack(EVT_ACK, req_seq, ERR_AUTH_REQUIRED);
            break;
        }
        g_pending.action = PEND_REVEAL_PIN;
        send_ack(EVT_ACK, req_seq, ERR_OK);
        break;
    }

    case CMD_START_SNIFF: {
        if (pl_len < 4u) { send_ack(EVT_ACK, req_seq, ERR_BAD_PARAM); break; }
        g_pending.action           = PEND_SNIFF;
        g_pending.sniff_duration_s = (uint16_t)pl[0] | ((uint16_t)pl[1] << 8);
        g_pending.sniff_ch         = pl[2];
        g_pending.sniff_clear      = pl[3] & 1u;
        send_ack(EVT_ACK, req_seq, ERR_OK);
        break;
    }

    case CMD_GET_TAGS: {
        if (pl_len < 2u) { send_ack(EVT_ACK, req_seq, ERR_BAD_PARAM); break; }
        uint8_t start = pl[0];
        uint8_t maxc  = pl[1];
        uint8_t total = rf_get_tag_count();
        if (start >= total || maxc == 0u) {
            uint8_t rsp[6] = { EVT_TAG_PAGE, req_seq, ERR_OK, total, start, 0 };
            send_notify(rsp, sizeof(rsp));
        } else {
            uint8_t avail = (uint8_t)(total - start);
            g_tag_tx_req_seq = req_seq;
            g_tag_tx_idx     = start;
            g_tag_tx_rem     = (maxc < avail) ? maxc : avail;
            g_tag_tx_active  = 1u;
        }
        break;
    }

    case CMD_JOB_BEGIN: {
        if (pl_len < sizeof(tagap_job_params_t)) {
            send_ack(EVT_READY, req_seq, ERR_BAD_PARAM);
            break;
        }
        tagap_job_params_t jp;
        for (uint32_t i = 0; i < sizeof(jp); i++) ((uint8_t *)&jp)[i] = pl[i];
        if (jp.payload_len > FLASH_STAGE_MAX_SIZE) {
            send_ack(EVT_READY, req_seq, ERR_BAD_PARAM);
            break;
        }
        g_staged_job         = jp;
        g_stage_mode         = STAGE_RF;
        g_stage_expected_len = jp.payload_len;
        g_stage_expected_crc = jp.payload_crc16;
        g_stage_written      = 0;
        g_stage_next_block   = 0;
        g_stage_resync_sent  = 0;
        g_page_base          = 0xFFFFFFFFu;
        g_page_fill          = 0;
        g_stage_chunk_sz     = calc_chunk_size();

        if (jp.payload_len > 0u) {
            g_erase_active    = 1u;
            g_erase_req_seq   = req_seq;
            g_erase_cur_sec   = 0u;
            g_erase_end_sec   = (jp.payload_len + 4095u) >> 12;
            g_erase_last_tick = clock_time();
        } else {
            uint8_t rsp[6];
            rsp[0] = EVT_READY;
            rsp[1] = req_seq;
            rsp[2] = ERR_OK;
            rsp[3] = (uint8_t)(g_stage_chunk_sz & 0xFFu);
            rsp[4] = (uint8_t)(g_stage_chunk_sz >> 8);
            rsp[5] = TAGAP_BULK_WIN;
            send_notify(rsp, sizeof(rsp));
        }
        break;
    }

    case CMD_JOB_START: {
        if (pl_len < 5u || g_stage_mode != STAGE_RF) {
            send_ack(EVT_JOB_ACCEPTED, req_seq, ERR_BAD_STATE);
            break;
        }
        stage_page_flush();
        if (g_stage_expected_len > 0u) {
            if (g_stage_written != g_stage_expected_len) {
                send_ack(EVT_JOB_ACCEPTED, req_seq, ERR_BAD_PARAM);
                break;
            }
            uint16_t got_crc = crc16_xmodem_flash(FLASH_STAGE_ADDR, g_stage_expected_len);
            if (got_crc != g_stage_expected_crc) {
                send_ack(EVT_JOB_ACCEPTED, req_seq, ERR_CRC_MISMATCH);
                break;
            }
        }
        g_pending.action       = PEND_RF_JOB;
        g_pending.job          = g_staged_job;
        g_pending.job_seq      = pl[0];
        g_pending.burst_slots  = (uint16_t)pl[1] | ((uint16_t)pl[2] << 8);
        g_pending.data_repeats = pl[3];
        g_pending.query_rounds = pl[4];
        g_stage_mode           = STAGE_NONE;

        uint16_t est_s = (uint16_t)((g_pending.burst_slots ? g_pending.burst_slots : 1800u) / 100u + 4u);
        uint8_t rsp[6] = {
            EVT_JOB_ACCEPTED, req_seq, ERR_OK,
            g_pending.job_seq, (uint8_t)(est_s & 0xFFu), (uint8_t)(est_s >> 8)
        };
        send_notify(rsp, sizeof(rsp));
        break;
    }

    case CMD_GET_JOB_STATUS: {
        uint8_t rsp[3 + sizeof(tagap_job_status_t)];
        rsp[0] = EVT_JOB_STATUS;
        rsp[1] = req_seq;
        rsp[2] = ERR_OK;
        for (uint32_t i = 0; i < sizeof(tagap_job_status_t); i++) {
            rsp[3 + i] = ((const uint8_t *)&g_last_job_status)[i];
        }
        send_notify(rsp, sizeof(rsp));
        break;
    }

    case CMD_EPD_REFRESH: {
        g_pending.action   = PEND_EPD_REFRESH;
        g_pending.epd_full = (pl_len >= 1u) ? (pl[0] & 1u) : 1u;
        send_ack(EVT_ACK, req_seq, ERR_OK);
        break;
    }

    case CMD_ENTER_SLEEP: {
        g_pending.action       = PEND_SLEEP;
        g_pending.sleep_wake_s = (pl_len >= 2u) ? (uint16_t)((uint16_t)pl[0] | ((uint16_t)pl[1] << 8)) : 0u;
        send_ack(EVT_ACK, req_seq, ERR_OK);
        break;
    }

    case CMD_SET_CONFIG: {
        if (pl_len < 2u) { send_ack(EVT_ACK, req_seq, ERR_BAD_PARAM); break; }
        g_pending.action         = PEND_SET_CONFIG;
        g_pending.auto_sleep_min = (uint16_t)((uint16_t)pl[0] | ((uint16_t)pl[1] << 8));
        send_ack(EVT_ACK, req_seq, ERR_OK);
        break;
    }

    case CMD_SELF_OTA_BEGIN: {
        if (pl_len < 10u) { send_ack(EVT_READY, req_seq, ERR_BAD_PARAM); break; }
        uint32_t sz  = (uint32_t)pl[0] | ((uint32_t)pl[1] << 8) | ((uint32_t)pl[2] << 16) | ((uint32_t)pl[3] << 24);
        uint16_t crc = (uint16_t)pl[4] | ((uint16_t)pl[5] << 8);
        uint32_t dst = (uint32_t)pl[6] | ((uint32_t)pl[7] << 8) | ((uint32_t)pl[8] << 16) | ((uint32_t)pl[9] << 24);
        if (sz < 256u || sz > FLASH_APP_MAX_SIZE || dst != FLASH_APP_DST_ADDR) {
            send_ack(EVT_READY, req_seq, ERR_BAD_PARAM);
            break;
        }
        g_stage_mode         = STAGE_OTA;
        g_stage_expected_len = sz;
        g_stage_expected_crc = crc;
        g_stage_ota_dst      = dst;
        g_stage_written      = 0;
        g_stage_next_block   = 0;
        g_stage_resync_sent  = 0;
        g_page_base          = 0xFFFFFFFFu;
        g_page_fill          = 0;
        g_stage_chunk_sz     = calc_chunk_size();

        /* Erase staging sectors asynchronously in ble_service_poll_tx() so ATT Write Response
         * goes out immediately and BLE LL connection events never stall during flash erase! */
        g_erase_active    = 1u;
        g_erase_req_seq   = req_seq;
        g_erase_cur_sec   = 0u;
        g_erase_end_sec   = (sz + 4095u) >> 12;
        g_erase_last_tick = clock_time();
        break;
    }

    case CMD_SELF_OTA_COMMIT: {
        if (pl_len < 2u || g_stage_mode != STAGE_OTA) {
            send_ack(EVT_ACK, req_seq, ERR_BAD_STATE);
            break;
        }
        stage_page_flush();
        uint16_t want_crc = (uint16_t)pl[0] | ((uint16_t)pl[1] << 8);
        if (g_stage_written != g_stage_expected_len || want_crc != g_stage_expected_crc) {
            send_ack(EVT_ACK, req_seq, ERR_BAD_PARAM);
            break;
        }
        /* Validate KNLT magic at +0x08 and non-zero +0x1A copy size */
        uint8_t hdr[0x20];
        flash_read_page(FLASH_STAGE_ADDR, sizeof(hdr), hdr);
        if (hdr[8] != 'K' || hdr[9] != 'N' || hdr[10] != 'L' || hdr[11] != 'T') {
            send_ack(EVT_ACK, req_seq, ERR_BAD_IMAGE_HDR);
            break;
        }
        uint32_t copy_sz = (uint32_t)hdr[0x1A] | ((uint32_t)hdr[0x1B] << 8) |
                           ((uint32_t)hdr[0x1C] << 16) | ((uint32_t)hdr[0x1D] << 24);
        if (copy_sz == 0u || copy_sz > 0x8000u) {
            send_ack(EVT_ACK, req_seq, ERR_BAD_IMAGE_HDR);
            break;
        }
        /* Verify CRC-16/XMODEM over staged image in flash */
        uint16_t got_crc = crc16_xmodem_flash(FLASH_STAGE_ADDR, g_stage_expected_len);
        if (got_crc != want_crc) {
            send_ack(EVT_ACK, req_seq, ERR_CRC_MISMATCH);
            break;
        }

        /* Write 23-byte stock bootloader OTA descriptor at flash 0x7C000 */
        ota_boot_desc_t desc;
        desc.crc16_xmodem = want_crc;
        desc.state        = OTA_STATE_PENDING;
        desc.src          = FLASH_STAGE_ADDR;
        desc.dst          = g_stage_ota_dst;
        desc.size         = g_stage_expected_len;
        desc.reserved     = 0;
        desc.marker       = OTA_MARKER_MSPI;

        flash_erase_sector(FLASH_OTA_DESC_ADDR);
        flash_write_page(FLASH_OTA_DESC_ADDR, sizeof(desc), (uint8_t *)&desc);

        /* Verify readback */
        uint8_t rb[sizeof(desc)];
        flash_read_page(FLASH_OTA_DESC_ADDR, sizeof(rb), rb);
        uint8_t match = 1u;
        for (uint32_t i = 0; i < sizeof(desc); i++) {
            if (rb[i] != ((const uint8_t *)&desc)[i]) { match = 0u; break; }
        }
        if (!match) {
            send_ack(EVT_ACK, req_seq, ERR_FLASH_ERR);
            break;
        }

        g_stage_mode = STAGE_NONE;
        g_pending.action = PEND_OTA_REBOOT;
        send_ack(EVT_ACK, req_seq, ERR_OK);
        break;
    }

    default:
        send_ack(EVT_ACK, req_seq, ERR_BAD_CMD);
        break;
    }
    return 0;
}

static int handle_bulk_write(void *p)
{
    rf_packet_att_data_t *pw = (rf_packet_att_data_t *)p;
    uint16_t len = pw->l2cap - 3u;
    const uint8_t *d = pw->dat;

    if (rf_is_pin_enabled() && !g_conn_unlocked && g_nfc_window_rem == 0u) return 0;
    if (g_stage_mode == STAGE_NONE || len < 3u) return 0;

    uint16_t blk = (uint16_t)d[0] | ((uint16_t)d[1] << 8);
    uint16_t dlen = (uint16_t)(len - 2u);

    if (blk != g_stage_next_block) {
        /* Emit at most one resync notification until next_block arrives */
        if (!g_stage_resync_sent) {
            g_stage_resync_sent = 1u;
            uint8_t rsp[9];
            rsp[0] = EVT_BULK_ACK;
            rsp[1] = 0;
            rsp[2] = ERR_BAD_PARAM;
            rsp[3] = (uint8_t)(g_stage_next_block & 0xFFu);
            rsp[4] = (uint8_t)(g_stage_next_block >> 8);
            rsp[5] = (uint8_t)(g_stage_written & 0xFFu);
            rsp[6] = (uint8_t)((g_stage_written >> 8) & 0xFFu);
            rsp[7] = (uint8_t)((g_stage_written >> 16) & 0xFFu);
            rsp[8] = (uint8_t)((g_stage_written >> 24) & 0xFFu);
            send_notify(rsp, sizeof(rsp));
        }
        return 0;
    }
    g_stage_resync_sent = 0u;

    uint32_t offset = (uint32_t)blk * (uint32_t)g_stage_chunk_sz;
    if (offset + dlen > g_stage_expected_len) {
        dlen = (offset < g_stage_expected_len) ? (uint16_t)(g_stage_expected_len - offset) : 0u;
    }
    if (dlen > 0u) {
        stage_write_bytes(offset, &d[2], dlen);
        g_stage_written = offset + dlen;
    }
    g_stage_next_block++;

    /* Send windowed ACK every TAGAP_BULK_WIN blocks OR on final byte */
    if ((g_stage_next_block % TAGAP_BULK_WIN) == 0u || g_stage_written >= g_stage_expected_len) {
        if (g_stage_written >= g_stage_expected_len) {
            stage_page_flush();
        }
        uint8_t rsp[9];
        rsp[0] = EVT_BULK_ACK;
        rsp[1] = 0;
        rsp[2] = ERR_OK;
        rsp[3] = (uint8_t)(g_stage_next_block & 0xFFu);
        rsp[4] = (uint8_t)(g_stage_next_block >> 8);
        rsp[5] = (uint8_t)(g_stage_written & 0xFFu);
        rsp[6] = (uint8_t)((g_stage_written >> 8) & 0xFFu);
        rsp[7] = (uint8_t)((g_stage_written >> 16) & 0xFFu);
        rsp[8] = (uint8_t)((g_stage_written >> 24) & 0xFFu);
        send_notify(rsp, sizeof(rsp));
    }
    return 0;
}

/* ---------- GATT Attribute Table ---------- */

static const u16 uuid_primary_svc  = GATT_UUID_PRIMARY_SERVICE;
static const u16 uuid_char         = GATT_UUID_CHARACTER;
static const u16 uuid_cccd         = GATT_UUID_CLIENT_CHAR_CFG;
static const u16 uuid_gap_svc      = SERVICE_UUID_GENERIC_ACCESS;
static const u16 uuid_dev_name     = GATT_UUID_DEVICE_NAME;
static const u16 uuid_appearance   = GATT_UUID_APPEARANCE;
static const u16 uuid_conn_param   = GATT_UUID_PERI_CONN_PARAM;
static const u16 uuid_gatt_svc     = SERVICE_UUID_GENERIC_ATTRIBUTE;
static const u16 uuid_svc_changed  = GATT_UUID_SERVICE_CHANGE;
static const u16 uuid_batt_svc     = SERVICE_UUID_BATTERY;
static const u16 uuid_batt_level   = CHARACTERISTIC_UUID_BATTERY_LEVEL;

static const u16 gap_appearance = GAP_APPEARE_UNKNOWN;
typedef struct { u16 min; u16 max; u16 lat; u16 tmo; } gap_conn_param_t;
static const gap_conn_param_t gap_conn_params = { 12, 24, 0, 500 }; /* 15-30ms fast GATT */

static u16 g_svc_changed_val[2] = {0, 0};
static u8  g_svc_changed_ccc[2] = {0, 0};

static const u8 tagap_svc_uuid[16]  = { TAGAP_SVC_UUID_16 };
static const u8 tagap_ctrl_uuid[16] = { TAGAP_CTRL_UUID_16 };
static const u8 tagap_bulk_uuid[16] = { TAGAP_BULK_UUID_16 };
static const u8 tagap_stat_uuid[16] = { TAGAP_STAT_UUID_16 };
static u8 g_ctrl_dummy = 0;
static u8 g_bulk_dummy = 0;
static u8 g_stat_dummy = 0;

static const u8 char_dev_name[5] = {
    CHAR_PROP_READ, U16_LO(GenericAccess_DeviceName_DP_H), U16_HI(GenericAccess_DeviceName_DP_H),
    U16_LO(GATT_UUID_DEVICE_NAME), U16_HI(GATT_UUID_DEVICE_NAME)
};
static const u8 char_appearance[5] = {
    CHAR_PROP_READ, U16_LO(GenericAccess_Appearance_DP_H), U16_HI(GenericAccess_Appearance_DP_H),
    U16_LO(GATT_UUID_APPEARANCE), U16_HI(GATT_UUID_APPEARANCE)
};
static const u8 char_conn_param[5] = {
    CHAR_PROP_READ, U16_LO(CONN_PARAM_DP_H), U16_HI(CONN_PARAM_DP_H),
    U16_LO(GATT_UUID_PERI_CONN_PARAM), U16_HI(GATT_UUID_PERI_CONN_PARAM)
};
static const u8 char_svc_changed[5] = {
    CHAR_PROP_INDICATE, U16_LO(GenericAttribute_ServiceChanged_DP_H), U16_HI(GenericAttribute_ServiceChanged_DP_H),
    U16_LO(GATT_UUID_SERVICE_CHANGE), U16_HI(GATT_UUID_SERVICE_CHANGE)
};
static const u8 char_batt[5] = {
    CHAR_PROP_READ | CHAR_PROP_NOTIFY, U16_LO(BATT_LEVEL_INPUT_DP_H), U16_HI(BATT_LEVEL_INPUT_DP_H),
    U16_LO(CHARACTERISTIC_UUID_BATTERY_LEVEL), U16_HI(CHARACTERISTIC_UUID_BATTERY_LEVEL)
};
static const u8 char_tagap_ctrl[19] = {
    CHAR_PROP_WRITE, U16_LO(TAGAP_CTRL_DP_H), U16_HI(TAGAP_CTRL_DP_H), TAGAP_CTRL_UUID_16
};
static const u8 char_tagap_bulk[19] = {
    CHAR_PROP_WRITE_WITHOUT_RSP, U16_LO(TAGAP_BULK_DP_H), U16_HI(TAGAP_BULK_DP_H), TAGAP_BULK_UUID_16
};
static const u8 char_tagap_stat[19] = {
    CHAR_PROP_READ | CHAR_PROP_NOTIFY, U16_LO(TAGAP_STAT_DP_H), U16_HI(TAGAP_STAT_DP_H), TAGAP_STAT_UUID_16
};

static const attribute_t g_att_table[] = {
    { ATT_END_H - 1, 0, 0, 0, 0, 0 },
    /* GAP (7 entries) */
    { 7, ATT_PERMISSIONS_READ, 2, 2, (u8 *)&uuid_primary_svc, (u8 *)&uuid_gap_svc, 0 },
    { 0, ATT_PERMISSIONS_READ, 2, sizeof(char_dev_name), (u8 *)&uuid_char, (u8 *)char_dev_name, 0 },
    { 0, ATT_PERMISSIONS_READ, 2, sizeof(g_dev_name), (u8 *)&uuid_dev_name, (u8 *)g_dev_name, 0 },
    { 0, ATT_PERMISSIONS_READ, 2, sizeof(char_appearance), (u8 *)&uuid_char, (u8 *)char_appearance, 0 },
    { 0, ATT_PERMISSIONS_READ, 2, sizeof(gap_appearance), (u8 *)&uuid_appearance, (u8 *)&gap_appearance, 0 },
    { 0, ATT_PERMISSIONS_READ, 2, sizeof(char_conn_param), (u8 *)&uuid_char, (u8 *)char_conn_param, 0 },
    { 0, ATT_PERMISSIONS_READ, 2, sizeof(gap_conn_params), (u8 *)&uuid_conn_param, (u8 *)&gap_conn_params, 0 },
    /* GATT (4 entries) */
    { 4, ATT_PERMISSIONS_READ, 2, 2, (u8 *)&uuid_primary_svc, (u8 *)&uuid_gatt_svc, 0 },
    { 0, ATT_PERMISSIONS_READ, 2, sizeof(char_svc_changed), (u8 *)&uuid_char, (u8 *)char_svc_changed, 0 },
    { 0, ATT_PERMISSIONS_READ, 2, sizeof(g_svc_changed_val), (u8 *)&uuid_svc_changed, (u8 *)g_svc_changed_val, 0 },
    { 0, ATT_PERMISSIONS_RDWR, 2, sizeof(g_svc_changed_ccc), (u8 *)&uuid_cccd, (u8 *)g_svc_changed_ccc, 0 },
    /* Battery (4 entries) */
    { 4, ATT_PERMISSIONS_READ, 2, 2, (u8 *)&uuid_primary_svc, (u8 *)&uuid_batt_svc, 0 },
    { 0, ATT_PERMISSIONS_READ, 2, sizeof(char_batt), (u8 *)&uuid_char, (u8 *)char_batt, 0 },
    { 0, ATT_PERMISSIONS_READ, 2, sizeof(g_batt_val), (u8 *)&uuid_batt_level, (u8 *)g_batt_val, 0 },
    { 0, ATT_PERMISSIONS_RDWR, 2, sizeof(g_batt_ccc), (u8 *)&uuid_cccd, (u8 *)g_batt_ccc, 0 },
    /* TagAP Custom Service (8 entries) */
    { 8, ATT_PERMISSIONS_READ,  2, 16, (u8 *)&uuid_primary_svc, (u8 *)tagap_svc_uuid, 0 },
    { 0, ATT_PERMISSIONS_READ,  2, sizeof(char_tagap_ctrl), (u8 *)&uuid_char, (u8 *)char_tagap_ctrl, 0 },
    { 0, ATT_PERMISSIONS_WRITE, 16, sizeof(g_ctrl_dummy), (u8 *)tagap_ctrl_uuid, &g_ctrl_dummy, &handle_ctrl_write },
    { 0, ATT_PERMISSIONS_READ,  2, sizeof(char_tagap_bulk), (u8 *)&uuid_char, (u8 *)char_tagap_bulk, 0 },
    { 0, ATT_PERMISSIONS_WRITE, 16, sizeof(g_bulk_dummy), (u8 *)tagap_bulk_uuid, &g_bulk_dummy, &handle_bulk_write },
    { 0, ATT_PERMISSIONS_READ,  2, sizeof(char_tagap_stat), (u8 *)&uuid_char, (u8 *)char_tagap_stat, 0 },
    { 0, ATT_PERMISSIONS_READ,  16, sizeof(g_stat_dummy), (u8 *)tagap_stat_uuid, &g_stat_dummy, 0 },
    { 0, ATT_PERMISSIONS_RDWR,  2, sizeof(g_stat_ccc), (u8 *)&uuid_cccd, (u8 *)g_stat_ccc, 0 },
};

_attribute_ram_code_ static void on_ble_connect(u8 e, u8 *p, int n)
{
    (void)e; (void)p; (void)n;
    g_ble_connected   = 1u;
    g_conn_tick       = clock_time();
    g_conn_param_sent = 0u;
    g_conn_unauth_s   = 0u;
    g_force_disc_req  = 0u;
    g_conn_unlocked   = g_pin_en_mirror ? 0u : 1u;
    /* Pure SRAM/register mixing only (never call XIP flash functions inside BLE callback!) */
    g_nonce_seq++;
    uint32_t x = g_conn_tick ^ (g_nonce_seq * 0x9E3779B9u) ^ g_conn_nonce;
    x ^= (x >> 16);
    x *= 0x45D9F3Bu;
    x ^= (x >> 16);
    g_conn_nonce = (x == 0u) ? 0x5A3C19E7u : x;
}

_attribute_ram_code_ static void on_ble_disconnect(u8 e, u8 *p, int n)
{
    (void)e; (void)p; (void)n;
    g_ble_connected  = 0u;
    g_conn_unlocked  = 0u;
    g_conn_unauth_s  = 0u;
    g_force_disc_req = 0u;
    g_tag_tx_active  = 0u;
    g_erase_active   = 0u;
    g_stage_mode     = STAGE_NONE;
}

_attribute_ram_code_ static void on_suspend_exit(u8 e, u8 *p, int n)
{
    (void)e; (void)p; (void)n;
    rf_set_power_level_index(RF_POWER_P3p01dBm);
}

static void ble_stack_bringup(uint8_t fast_adv)
{
    blt_rxfifo.wptr = 0; blt_rxfifo.rptr = 0;
    blt_txfifo.wptr = 0; blt_txfifo.rptr = 0;

    rf_drv_init(RF_MODE_BLE_1M);
    blc_ll_initBasicMCU();
    blc_ll_initStandby_module(g_mac_public);
    blc_ll_initAdvertising_module(g_mac_public);
    blc_ll_initConnection_module();
    blc_ll_initSlaveRole_module();
    blc_ll_initPowerManagement_module();

    blc_gap_peripheral_init();
    bls_att_setAttributeTable((u8 *)g_att_table);
    blc_l2cap_register_handler(blc_l2cap_packet_receive);
    blc_smp_setSecurityLevel(No_Security);
    blc_att_setRxMtuSize(247);

    bls_ll_setAdvData(g_adv_data, sizeof(g_adv_data));
    bls_ll_setScanRspData(g_scan_rsp, sizeof(g_scan_rsp));

    uint16_t mn = fast_adv ? TAGAP_ADV_FAST_MIN : TAGAP_ADV_LP_MIN;
    uint16_t mx = fast_adv ? TAGAP_ADV_FAST_MAX : TAGAP_ADV_LP_MAX;
    bls_ll_setAdvParam(mn, mx, ADV_TYPE_CONNECTABLE_UNDIRECTED, OWN_ADDRESS_PUBLIC,
                       0, NULL, BLT_ENABLE_ADV_ALL, ADV_FP_NONE);
    bls_ll_setAdvEnable(1);
    rf_set_power_level_index(RF_POWER_P3p01dBm);

    bls_app_registerEventCallback(BLT_EV_FLAG_SUSPEND_EXIT, &on_suspend_exit);
    bls_app_registerEventCallback(BLT_EV_FLAG_CONNECT, &on_ble_connect);
    bls_app_registerEventCallback(BLT_EV_FLAG_TERMINATE, &on_ble_disconnect);

    bls_pm_setSuspendMask(SUSPEND_ADV | SUSPEND_CONN);
}

void ble_service_init(const uint8_t own_eslid[4], uint16_t batt_mv)
{
    static const char HEX[16] = "0123456789ABCDEF";
    for (int i = 0; i < 4; i++) g_own_eslid[i] = own_eslid[i];
    g_batt_mv = batt_mv;

    /* Derive public BLE MAC deterministically from ESL-ID (locally administered) */
    g_mac_public[0] = own_eslid[3];
    g_mac_public[1] = own_eslid[2];
    g_mac_public[2] = own_eslid[1];
    g_mac_public[3] = own_eslid[0];
    g_mac_public[4] = 0x50u;
    g_mac_public[5] = 0xC2u;

    /* Name: TagAP-XXXX using last 2 bytes of ESL-ID */
    g_dev_name[6] = (uint8_t)HEX[own_eslid[2] >> 4];
    g_dev_name[7] = (uint8_t)HEX[own_eslid[2] & 0x0Fu];
    g_dev_name[8] = (uint8_t)HEX[own_eslid[3] >> 4];
    g_dev_name[9] = (uint8_t)HEX[own_eslid[3] & 0x0Fu];
    for (int i = 0; i < 10; i++) g_scan_rsp[2 + i] = g_dev_name[i];

    uint8_t zack[2] = {0, 0};
    ble_service_update_adv(TAGAP_ST_IDLE, 0, ERR_OK, zack, -120, batt_mv, rf_get_tag_count());
    ble_stack_bringup(1u);
}

void ble_service_reenter_after_rf(void)
{
    g_ble_connected = 0u;
    ble_stack_bringup(1u); /* 100 ms fast adv so Android reconnects immediately */
    irq_enable();
}

void ble_service_set_fast_adv(uint8_t fast)
{
    uint16_t mn = fast ? TAGAP_ADV_FAST_MIN : TAGAP_ADV_LP_MIN;
    uint16_t mx = fast ? TAGAP_ADV_FAST_MAX : TAGAP_ADV_LP_MAX;
    bls_ll_setAdvEnable(0);
    bls_ll_setAdvParam(mn, mx, ADV_TYPE_CONNECTABLE_UNDIRECTED, OWN_ADDRESS_PUBLIC,
                       0, NULL, BLT_ENABLE_ADV_ALL, ADV_FP_NONE);
    bls_ll_setAdvEnable(1);
}

void ble_service_update_adv(uint8_t state, uint8_t job_seq, uint8_t err,
                            const uint8_t ack[2], int8_t rssi,
                            uint16_t batt_mv, uint8_t tag_cnt)
{
    g_batt_mv = batt_mv;
    if (batt_mv <= 2200u) g_batt_val[0] = 0u;
    else if (batt_mv >= 3100u) g_batt_val[0] = 100u;
    else g_batt_val[0] = (uint8_t)((batt_mv - 2200u) / 9u);

    tagap_adv_mfg_t m;
    m.proto_ver   = TAGAP_PROTO_VER;
    m.state       = state;
    m.job_seq     = job_seq;
    m.last_err    = err;
    m.last_ack[0] = ack[0];
    m.last_ack[1] = ack[1];
    m.last_rssi   = rssi;
    m.batt_mv     = batt_mv;
    m.tag_count   = tag_cnt;
    for (int i = 0; i < 4; i++) m.own_eslid[i] = g_own_eslid[i];

    for (uint32_t i = 0; i < sizeof(m); i++) {
        g_scan_rsp[16 + i] = ((const uint8_t *)&m)[i];
    }
    bls_ll_setScanRspData(g_scan_rsp, sizeof(g_scan_rsp));
}

void ble_service_set_last_job(const tagap_job_status_t *st)
{
    g_last_job_status = *st;
}

void ble_service_disconnect_and_pause(void)
{
    if (g_ble_connected) {
        /* Flush queued ATT Write Response + EVT_ACK / EVT_JOB_ACCEPTED notifications
         * across at least 2-3 BLE connection events (~150 ms) before terminating! */
        uint32_t tf = clock_time();
        while (g_ble_connected && (uint32_t)(clock_time() - tf) < (220u * 16000u)) {
            blt_sdk_main_loop();
            wd_clear();
            if (blc_ll_getTxFifoNumber() == 0u &&
                (uint32_t)(clock_time() - tf) > (150u * 16000u)) {
                break;
            }
        }
        bls_ll_terminateConnection(HCI_ERR_REMOTE_USER_TERM_CONN);
        uint32_t t0 = clock_time();
        while (g_ble_connected && (uint32_t)(clock_time() - t0) < (200u * 16000u)) {
            blt_sdk_main_loop();
            wd_clear();
        }
    }
    bls_ll_setAdvEnable(0);
    bls_pm_setSuspendMask(SUSPEND_DISABLE);
    irq_disable();
    rf_set_tx_rx_off();
}

void ble_service_set_nfc_window(uint8_t rem_s)
{
    g_nfc_window_rem = rem_s;
}

void ble_service_set_pin_enabled_mirror(uint8_t en)
{
    g_pin_en_mirror = en ? 1u : 0u;
}

void ble_service_set_adv_enable(uint8_t en)
{
    bls_ll_setAdvEnable(en ? 1 : 0);
}

void ble_service_tick_1s(void)
{
    if (g_auth_lockout_s > 0u) {
        g_auth_lockout_s--;
    }
    if (g_ble_connected && rf_is_pin_enabled() && !g_conn_unlocked && g_nfc_window_rem == 0u) {
        if (g_conn_unauth_s < 250u) g_conn_unauth_s++;
        if (g_conn_unauth_s >= 25u && !g_force_disc_req) {
            g_force_disc_req  = 1u;
            g_force_disc_tick = clock_time();
        }
    }
}

uint8_t ble_service_is_connected(void)
{
    return g_ble_connected;
}

uint8_t ble_service_is_unlocked(void)
{
    return g_conn_unlocked || !rf_is_pin_enabled();
}

uint8_t ble_service_take_pending(ble_pending_t *out)
{
    if (g_pending.action == PEND_NONE) return 0u;
    *out = g_pending;
    g_pending.action = PEND_NONE;
    return 1u;
}

void ble_service_poll_tx(void)
{
    if (g_ble_connected) {
        if (!g_conn_param_sent && (uint32_t)(clock_time() - g_conn_tick) >= (1500u * 16000u)) {
            g_conn_param_sent = 1u;
            bls_l2cap_requestConnParamUpdate(12, 24, 0, 500);
        }
        if (g_force_disc_req && (uint32_t)(clock_time() - g_force_disc_tick) >= (150u * 16000u)) {
            g_force_disc_req = 0u;
            bls_ll_terminateConnection(HCI_ERR_REMOTE_USER_TERM_CONN);
            return;
        }
        if (g_erase_active && (uint32_t)(clock_time() - g_erase_last_tick) >= (60u * 16000u)) {
            g_erase_last_tick = clock_time();
            if (g_erase_cur_sec < g_erase_end_sec) {
                flash_erase_sector(FLASH_STAGE_ADDR + (g_erase_cur_sec << 12));
                g_erase_cur_sec++;
                wd_clear();
            }
            if (g_erase_cur_sec >= g_erase_end_sec) {
                g_erase_active = 0u;
                uint8_t rsp[6] = {
                    EVT_READY, g_erase_req_seq, ERR_OK,
                    (uint8_t)(g_stage_chunk_sz & 0xFFu),
                    (uint8_t)(g_stage_chunk_sz >> 8),
                    TAGAP_BULK_WIN
                };
                send_notify(rsp, sizeof(rsp));
            }
            return;
        }
    }
    if (!g_tag_tx_active || !g_ble_connected) return;
    if (blc_ll_getTxFifoNumber() > 8u) return;

    uint16_t mtu = bltAtt.effective_MTU;
    /* 3 tags = 6 + 48 = 54 B: fits comfortably inside 128-B blt_txfifo slot & MTU >= 60 */
    uint8_t max_per_pkt = (mtu >= 60u) ? 3u : 1u;
    uint8_t cnt = (g_tag_tx_rem < max_per_pkt) ? g_tag_tx_rem : max_per_pkt;

    uint8_t pkt[6 + 3 * sizeof(tagap_tag_rec_t)];
    pkt[0] = EVT_TAG_PAGE;
    pkt[1] = g_tag_tx_req_seq;
    pkt[2] = ERR_OK;
    pkt[3] = rf_get_tag_count();
    pkt[4] = g_tag_tx_idx;
    pkt[5] = cnt;

    uint16_t off = 6u;
    for (uint8_t i = 0; i < cnt; i++) {
        const tagap_tag_rec_t *r = rf_get_tag((uint8_t)(g_tag_tx_idx + i));
        if (r) {
            for (uint32_t k = 0; k < sizeof(tagap_tag_rec_t); k++) {
                pkt[off + k] = ((const uint8_t *)r)[k];
            }
        }
        off = (uint16_t)(off + sizeof(tagap_tag_rec_t));
    }
    if (bls_att_pushNotifyData(TAGAP_STAT_DP_H, pkt, off) != BLE_SUCCESS) {
        return; /* retry on next main-loop tick */
    }

    g_tag_tx_idx = (uint8_t)(g_tag_tx_idx + cnt);
    g_tag_tx_rem = (uint8_t)(g_tag_tx_rem - cnt);
    if (g_tag_tx_rem == 0u) {
        g_tag_tx_active = 0u;
    }
}
