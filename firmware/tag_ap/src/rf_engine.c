/*
 * rf_engine.c -- Hanshow Nebular 350R-N 2.4 GHz AP Transceiver for TagAP
 *
 * Exact register configuration & 3-stage wakeup/data FSM verified live on
 * unmodified stock tags 45-5E-92-2D & 45-55-3D-2D (docs/display_over_rf.md).
 */
#include "rf_engine.h"
#include "app_config.h"
#include "tl_common.h"
#include "drivers.h"

/* RF DMA buffers in normal SRAM (.bss, 4-byte aligned) */
static unsigned char g_rf_rx_buf[256] __attribute__((aligned(4)));
static unsigned char g_rf_tx_buf[64]  __attribute__((aligned(4)));

/* Discovered nearby stock tags registry (64 x 16 B = 1024 B) */
static tagap_tag_rec_t g_tags[TAGAP_MAX_TAGS];
static uint32_t        g_tag_seen_s[TAGAP_MAX_TAGS];
static uint8_t         g_tag_cnt = 0;

/* Pristine BLE_1M baseband + modem + DMA register snapshot (restored after PRIVATE_500K!) */
static const uint16_t BLE_SAVE_REGS[] = {
    0x0400, 0x0401, 0x0402, 0x0403, 0x0404, 0x0405, 0x0406, 0x0407,
    0x0408, 0x0409, 0x040a, 0x040b, 0x040c, 0x040d, 0x0420, 0x0421,
    0x0428, 0x0430, 0x0460, 0x0461, 0x0462, 0x0463, 0x0464, 0x0465,
    0x0c08, 0x0c09, 0x0c0a, 0x0c0b, 0x0c20,
    0x0f00, 0x0f02, 0x0f04, 0x0f06, 0x0f0c, 0x0f0e, 0x0f10, 0x0f15,
    0x0f16, 0x0f1c, 0x0f1d,
    0x1220, 0x1221, 0x1222, 0x1223, 0x1227, 0x122b, 0x123f,
    0x124a, 0x124b, 0x124e, 0x124f, 0x1276, 0x1277, 0x1279, 0x127b, 0x12d2, 0x12d3
};
static uint8_t g_ble_saved_vals[sizeof(BLE_SAVE_REGS) / sizeof(BLE_SAVE_REGS[0])];
static uint8_t g_ble_regs_saved = 0;

/* Exact stock 0x27bf4 prelude + 0x27a38 PRIVATE_500K + rf_pn_disable() table.
 * Required because atc_sdk liblt_8258.a rf_drv_init() hardcodes BLE_1M (ignores mode arg!),
 * and BLE_1M leaves 0x0401=0x01 (PN whitening enabled), which corrupts PRIVATE_500K RX! */
typedef struct { uint16_t addr; uint8_t val; } rf_reg_pair_t;
static const rf_reg_pair_t STOCK_PRIV_500K_TBL[] = {
    /* 0x27bf4 common prelude */
    {0x12d2, 0x9b}, {0x12d3, 0x19}, {0x127b, 0x0e}, {0x1276, 0x50},
    {0x1277, 0x73}, {0x0f0c, 0x54}, {0x0f04, 0x70},
    /* 0x27a38 PRIVATE_500K + rf_pn_disable (0x0401=0x00) */
    {0x1220, 0x16}, {0x1221, 0x0a}, {0x1222, 0x20}, {0x1223, 0x23},
    {0x123f, 0x06}, {0x122b, 0x06},
    {0x124a, 0x0e}, {0x124b, 0x09}, {0x124e, 0x09}, {0x124f, 0x0f},
    {0x0403, 0x07}, {0x0400, 0x1f}, {0x0401, 0x00}, {0x0402, 0x44},
    {0x0404, 0xdb}, {0x0421, 0xa1}, {0x0430, 0x3e},
    {0x0460, 0x34}, {0x0461, 0x44}, {0x0462, 0x4f}, {0x0463, 0x5f},
    {0x0464, 0x6b}, {0x0465, 0x76},
};

void rf_save_ble_regs(void)
{
    for (uint32_t i = 0; i < (sizeof(BLE_SAVE_REGS) / sizeof(BLE_SAVE_REGS[0])); i++) {
        g_ble_saved_vals[i] = read_reg8(BLE_SAVE_REGS[i]);
    }
    g_ble_regs_saved = 1u;
}

/* Missing-chunk bitmap for selective retransmission (supports up to 1024 chunks = 20 KiB OSD) */
#define MAX_RETRY_CHUNKS 1024u
static uint8_t g_chunk_missing[MAX_RETRY_CHUNKS / 8u];

static inline uint8_t reverse_bits8(uint8_t b)
{
    b = (uint8_t)(((b & 0xF0u) >> 4) | ((b & 0x0Fu) << 4));
    b = (uint8_t)(((b & 0xCCu) >> 2) | ((b & 0x33u) << 2));
    b = (uint8_t)(((b & 0xAAu) >> 1) | ((b & 0x55u) << 1));
    return b;
}

uint16_t crc16_xmodem_update(uint16_t crc, const uint8_t *buf, uint32_t len)
{
    for (uint32_t i = 0; i < len; i++) {
        crc ^= (uint16_t)buf[i] << 8;
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

uint16_t crc16_xmodem(const uint8_t *buf, uint32_t len)
{
    return crc16_xmodem_update(0x0000u, buf, len);
}

uint16_t crc16_aug_ccitt(const uint8_t *buf, uint32_t len)
{
    uint16_t crc = 0x1D0Fu;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= (uint16_t)buf[i] << 8;
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

uint16_t crc16_xmodem_flash(uint32_t flash_addr, uint32_t len)
{
    uint8_t buf[128];
    uint16_t crc = 0x0000u;
    uint32_t off = 0;
    while (off < len) {
        uint32_t n = len - off;
        if (n > sizeof(buf)) n = sizeof(buf);
        flash_read_page(flash_addr + off, n, buf);
        crc = crc16_xmodem_update(crc, buf, n);
        off += n;
        wd_clear();
    }
    return crc;
}

/* Append inner LE16 CRC-16/XMODEM(frame[0..23] || id4) + outer BE16 AUG-CCITT */
static void finalize_wire28(uint8_t f[28], const uint8_t id4[4])
{
    uint16_t ic = crc16_xmodem_update(0x0000u, f, 24u);
    ic = crc16_xmodem_update(ic, id4, 4u);
    f[24] = (uint8_t)(ic & 0xFFu);
    f[25] = (uint8_t)(ic >> 8);
    uint16_t oc = crc16_aug_ccitt(f, 26u);
    f[26] = (uint8_t)(oc >> 8);
    f[27] = (uint8_t)(oc & 0xFFu);
}

static inline uint8_t get_bit_msb(const uint8_t *buf, uint32_t bit_idx)
{
    return (buf[bit_idx >> 3] >> (7u - (bit_idx & 7u))) & 1u;
}

/* Decode 100k-simulated uplink packet from 180 raw PRIVATE_500K bytes */
static uint8_t decode_100k_packet(const uint8_t *raw180, uint8_t out28[28])
{
    uint8_t b100[292]; /* 180 * 8 / 5 = 288 bits */
    for (uint8_t ph = 0; ph < 5u; ph++) {
        uint32_t n100 = 0;
        for (uint32_t pos = ph; pos + 5u <= 180u * 8u && n100 < 288u; pos += 5u) {
            uint32_t ones = 0;
            for (uint32_t k = 0; k < 5u; k++) {
                ones += get_bit_msb(raw180, pos + k);
            }
            b100[n100++] = (ones >= 3u) ? 1u : 0u;
        }
        uint32_t win = 0;
        for (uint32_t i = 0; i < n100; i++) {
            win = (win << 1) | b100[i];
            if (i >= 31u && win == 0x52567853u) {
                uint32_t start = i + 1u;
                if (start + 28u * 8u <= n100) {
                    for (uint32_t bi = 0; bi < 28u; bi++) {
                        uint8_t v = 0;
                        for (uint32_t k = 0; k < 8u; k++) {
                            v = (uint8_t)((v << 1) | b100[start + bi * 8u + k]);
                        }
                        out28[bi] = v;
                    }
                    uint16_t calc = crc16_aug_ccitt(out28, 26u);
                    uint16_t wire = ((uint16_t)out28[26] << 8) | (uint16_t)out28[27];
                    if (calc == wire) {
                        return 1u;
                    }
                }
            }
        }
    }
    return 0u;
}

static void radio_base_500k(void)
{
    write_reg16(0x0f1c, 0x0000); /* mask all RF IRQs */
    rf_set_tx_rx_off_auto_mode();
    rf_set_tx_rx_off();
    write_reg8(0x0f02, 0x45);
    reset_baseband();

    /* Apply exact stock 0x27bf4 + 0x27a38 PRIVATE_500K table (0x123f=0x06, 0x0401=0x00 PN off) */
    for (uint32_t i = 0; i < (sizeof(STOCK_PRIV_500K_TBL) / sizeof(STOCK_PRIV_500K_TBL[0])); i++) {
        write_reg8(STOCK_PRIV_500K_TBL[i].addr, STOCK_PRIV_500K_TBL[i].val);
    }
    write_reg8(0x0c20, (uint8_t)(read_reg8(0x0c20) | 0x0cu)); /* enable RF RX/TX DMA channels */
}

static void radio_setup_rx_100k(uint8_t ch)
{
    radio_base_500k();
    write_reg8(0x0406, 180); /* 0xb4 = 36 logical bytes x 5 */

    /* Exact stock 5-byte stretched preamble sync 1f 7c f0 c1 07 -> {f8,3e,0f,83,e0} */
    write_reg8(0x0405, (uint8_t)((read_reg8(0x0405) & ~0x07u) | 5u));
    write_reg8(0x0420, 38);
    write_reg8(0x0408, 0xf8);
    write_reg8(0x0409, 0x3e);
    write_reg8(0x040a, 0x0f);
    write_reg8(0x040b, 0x83);
    write_reg8(0x040c, 0xe0);

    write_reg8(0x0407, (uint8_t)((read_reg8(0x0407) & ~0x3fu) | 0x01u));
    write_reg8(0x0f15, (uint8_t)(read_reg8(0x0f15) & ~0x07u));

    g_rf_rx_buf[0] = 0;
    g_rf_rx_buf[1] = 0;
    rf_rx_buffer_set(g_rf_rx_buf, sizeof(g_rf_rx_buf), 0);
    rf_rx_buffer_reconfig((unsigned short)(unsigned int)g_rf_rx_buf);

    write_reg8(0x0f02, 0x45);
    rf_set_channel_500k((signed short)(unsigned char)ch, 0);
    write_reg8(0x0f02, 0x65);
    write_reg8(0x0428, (uint8_t)(read_reg8(0x0428) | 0x01u));
    rf_rx_finish_clear_flag();
}

static void radio_setup_tx_500k(uint8_t ch, const uint8_t acc4[4], uint8_t wire_len)
{
    radio_base_500k();

    /* Stock 0x23ee4(1) TX modulation tweak */
    write_reg8(0x122b, (uint8_t)((read_reg8(0x122b) & ~0x0cu) | 0x08u));
    write_reg8(0x1227, (uint8_t)(read_reg8(0x1227) & ~0x20u));

    write_reg8(0x0402, (uint8_t)((read_reg8(0x0402) & 0xE0u) | 4u));
    rf_set_power_level_index(RF_POWER_P10p46dBm);

    /* 4-byte MSB-first access code (byte-swapped & bit-reversed) */
    write_reg8(0x0405, (uint8_t)((read_reg8(0x0405) & ~0x07u) | 4u));
    write_reg8(0x0420, 32);
    for (uint8_t i = 0; i < 4u; i++) {
        write_reg8((uint16_t)(0x0408u + i), reverse_bits8(acc4[3u - i]));
    }

    write_reg8(0x0407, (uint8_t)((read_reg8(0x0407) & ~0x3fu) | 0x01u));
    write_reg8(0x0f15, (uint8_t)(read_reg8(0x0f15) & ~0x07u));
    write_reg8(0x0404, (uint8_t)(read_reg8(0x0404) | 0x03u));
    write_reg8(0x0406, wire_len);

    write_reg8(0x0f02, 0x45);
    rf_set_channel_500k((signed short)(unsigned char)ch, 0);
    write_reg8(0x0f02, 0x55);
    write_reg8(0x0428, (uint8_t)(read_reg8(0x0428) & ~0x01u));
    sleep_us(150);
}

static void radio_teardown(void)
{
    rf_set_tx_rx_off();
    write_reg8(0x0f02, 0x45);
    reset_baseband();
    /* Restore every BLE_1M baseband register mutated by PRIVATE_500K (incl. 0x405/406/420/428/122b) */
    if (g_ble_regs_saved) {
        for (uint32_t i = 0; i < (sizeof(BLE_SAVE_REGS) / sizeof(BLE_SAVE_REGS[0])); i++) {
            write_reg8(BLE_SAVE_REGS[i], g_ble_saved_vals[i]);
        }
    }
}

static void tx_send_raw(const uint8_t *wire, uint8_t wire_len)
{
    g_rf_tx_buf[0] = wire_len;
    g_rf_tx_buf[1] = 0;
    g_rf_tx_buf[2] = 0;
    g_rf_tx_buf[3] = 0;
    for (uint8_t i = 0; i < wire_len; i++) {
        g_rf_tx_buf[4u + i] = wire[i];
    }
    rf_tx_finish_clear_flag();
    rf_tx_pkt(g_rf_tx_buf);
    uint32_t t0 = clock_time();
    while (!rf_tx_finish()) {
        if ((uint32_t)(clock_time() - t0) > 160000u) break; /* 10ms guard */
    }
    rf_tx_finish_clear_flag();
}

static uint8_t poll_rx_100k(uint8_t out28[28], int8_t *out_rssi)
{
    if (!rf_is_rx_finish()) return 0u;

    uint32_t dmalen = (uint32_t)g_rf_rx_buf[0] | ((uint32_t)g_rf_rx_buf[1] << 8);
    int32_t rssi = -120;
    if (dmalen >= 4u && (dmalen + 3u) < sizeof(g_rf_rx_buf)) {
        rssi = (int32_t)g_rf_rx_buf[dmalen + 2u] - 110;
        if (rssi < -127) rssi = -127;
        if (rssi > 20)   rssi = 20;
    }

    uint8_t ok = decode_100k_packet(&g_rf_rx_buf[4], out28);
    if (ok && out_rssi) {
        *out_rssi = (int8_t)rssi;
    }

    g_rf_rx_buf[0] = 0;
    g_rf_rx_buf[1] = 0;
    rf_rx_finish_clear_flag();
    write_reg8(0x0f02, 0x45);
    write_reg8(0x0f02, 0x65);
    return ok;
}

static void upsert_tag(const uint8_t pkt[28], int8_t rssi, uint32_t now_s)
{
    uint8_t ctrl = pkt[0];
    if (ctrl != 0x81u && ctrl != 0x82u && ctrl != 0x83u) return;

    const uint8_t *eslid = &pkt[4];
    int slot = -1;
    for (uint8_t i = 0; i < g_tag_cnt; i++) {
        if (g_tags[i].eslid[0] == eslid[0] && g_tags[i].eslid[1] == eslid[1] &&
            g_tags[i].eslid[2] == eslid[2] && g_tags[i].eslid[3] == eslid[3]) {
            slot = (int)i;
            break;
        }
    }
    if (slot < 0) {
        if (g_tag_cnt < TAGAP_MAX_TAGS) {
            slot = (int)g_tag_cnt++;
        } else {
            /* Evict oldest entry */
            uint32_t oldest = g_tag_seen_s[0];
            slot = 0;
            for (uint8_t i = 1; i < TAGAP_MAX_TAGS; i++) {
                if (g_tag_seen_s[i] < oldest) {
                    oldest = g_tag_seen_s[i];
                    slot = (int)i;
                }
            }
        }
    }

    tagap_tag_rec_t *r = &g_tags[slot];
    for (int i = 0; i < 4; i++) r->eslid[i] = eslid[i];
    r->wkup[0] = pkt[1];
    r->wkup[1] = pkt[2];
    r->wkup[2] = pkt[3];
    r->wkup[3] = 0x66u; /* standard 4th wakeUpId byte across Hanshow Nebular fleet */
    r->set_ch  = pkt[8];
    r->grp_ch  = pkt[9];
    r->data_ch = pkt[10];
    r->netmask = pkt[11];
    r->rssi    = rssi;
    r->flags   = (uint8_t)(0x01u | ((pkt[12] & 0x0Fu) << 4));
    r->age_s   = 0;
    g_tag_seen_s[slot] = now_s;
}

uint8_t rf_sniff_heartbeats(uint16_t duration_s, uint8_t ch, uint8_t clear_cache,
                            uint32_t uptime_s)
{
    if (clear_cache) {
        g_tag_cnt = 0;
    }
    if (duration_s == 0u) duration_s = 30u;
    if (duration_s > 300u) duration_s = 300u;

    radio_setup_rx_100k(ch);

    uint32_t t_start = clock_time();
    uint32_t t_led   = t_start;
    uint32_t t_nfc   = 0;
    uint8_t  nfc_was = 0;
    uint8_t  led_on  = 0;
    uint8_t  dirty   = clear_cache ? 1u : 0u;
    uint32_t sec_done = 0;
    uint8_t pkt[28];
    int8_t rssi = -120;

    while (sec_done < duration_s) {
        uint32_t now_t = clock_time();
        if ((uint32_t)(now_t - t_start) >= 16000000u) {
            t_start += 16000000u;
            sec_done++;
        }
        /* Allow 3-second continuous NFC hold on PC4 to abort long sniff early */
        if (gpio_read(PIN_NFC_IRQ)) {
            if (!nfc_was) { nfc_was = 1u; t_nfc = now_t; }
            else if ((uint32_t)(now_t - t_nfc) >= (3u * 16000000u)) {
                break;
            }
        } else {
            nfc_was = 0u;
        }
        /* Yellow LED blink (Red + Green together, active-low) while discovering tags */
        if ((uint32_t)(now_t - t_led) >= (led_on ? (120u * 16000u) : (680u * 16000u))) {
            t_led = now_t;
            led_on = !led_on;
            gpio_write(PIN_LED_RED,   led_on ? 0 : 1);
            gpio_write(PIN_LED_GREEN, led_on ? 0 : 1);
        }
        if (poll_rx_100k(pkt, &rssi)) {
            upsert_tag(pkt, rssi, uptime_s + sec_done);
            dirty = 1u;
            /* Crisp Green flash on received tag heartbeat */
            gpio_write(PIN_LED_RED, 1);
            gpio_write(PIN_LED_GREEN, 0);
            sleep_us(25000);
            gpio_write(PIN_LED_GREEN, 1);
            led_on = 0;
            t_led = clock_time();
        }
        wd_clear();
    }
    gpio_write(PIN_LED_RED, 1);
    gpio_write(PIN_LED_GREEN, 1);

    /* Update relative ages */
    uint32_t end_s = uptime_s + sec_done;
    for (uint8_t i = 0; i < g_tag_cnt; i++) {
        uint32_t dt = (end_s >= g_tag_seen_s[i]) ? (end_s - g_tag_seen_s[i]) : 0u;
        g_tags[i].age_s = (dt > 65535u) ? 65535u : (uint16_t)dt;
    }

    if (dirty) {
        rf_save_tags_to_flash();
    }

    radio_teardown();
    gpio_write(PIN_LED_RED, 1);
    gpio_write(PIN_LED_GREEN, 1);
    return g_tag_cnt;
}

static void build_osd_chunk_frame(uint8_t out28[28], const tagap_job_params_t *job,
                                  uint16_t idx, uint16_t total_chunks)
{
    for (int i = 0; i < 28; i++) out28[i] = 0;
    uint8_t sid = (job->sid >= 1u && job->sid <= 31u) ? job->sid : 1u;
    uint16_t kind = (idx == total_chunks) ? 3u : 0u;
    uint16_t x = (uint16_t)((kind << 14) | (idx & 0x3FFFu));

    out28[0] = (uint8_t)(0x40u | sid);
    out28[1] = (uint8_t)(x & 0xFFu);
    out28[2] = (uint8_t)(x >> 8);
    out28[3] = 0x00u;

    uint32_t off = (uint32_t)(idx - 1u) * 20u;
    uint32_t rem = (off < job->payload_len) ? (job->payload_len - off) : 0u;
    if (rem > 20u) rem = 20u;
    if (rem > 0u) {
        flash_read_page(FLASH_STAGE_ADDR + off, rem, &out28[4]);
    }
    finalize_wire28(out28, job->eslid);
}

static void build_ctrl80_frame(uint8_t out28[28], const tagap_job_params_t *job, uint8_t seq)
{
    static const uint8_t LED_HDR[6] = {0x48, 0xec, 0x03, 0x02, 0x03, 0x03};
    for (int i = 0; i < 28; i++) out28[i] = 0;
    uint8_t sid = (job->sid >= 1u && job->sid <= 31u) ? job->sid : 1u;

    out28[0] = (uint8_t)(0x80u | sid);
    out28[3] = seq;
    for (int i = 0; i < 6; i++) out28[4 + i] = LED_HDR[i];

    if (job->job_type == JOB_TYPE_LED_BLINK) {
        uint16_t dur = job->aux ? job->aux : 30u;
        uint16_t bri = 10u;
        out28[10] = (uint8_t)(dur >> 8);
        out28[11] = (uint8_t)(dur & 0xFFu);
        out28[12] = (uint8_t)(bri >> 8);
        out28[13] = (uint8_t)(bri & 0xFFu);
    } else if (job->job_type == JOB_TYPE_PAGE_SWITCH) {
        uint16_t timeout = job->aux ? job->aux : 30u;
        out28[14] = (uint8_t)(timeout & 0xFFu);
        out28[15] = (uint8_t)(timeout >> 8);
        out28[16] = job->page_id & 0x07u;
    }
    finalize_wire28(out28, job->eslid);
}

static void build_ota20_chunk_frame(uint8_t out28[28], const tagap_job_params_t *job,
                                    uint16_t idx, uint16_t total_chunks)
{
    for (int i = 0; i < 28; i++) out28[i] = 0;
    uint8_t sid = (job->sid >= 1u && job->sid <= 31u) ? job->sid : 1u;
    uint16_t hdr = (idx == total_chunks) ? (uint16_t)(0xC000u | idx) : idx;

    out28[0] = (uint8_t)(0x20u | sid);
    out28[1] = (uint8_t)(hdr & 0xFFu);
    out28[2] = (uint8_t)(hdr >> 8);
    out28[3] = 0x00u;

    /* Fill unused trailing bytes with 0xFF (erased flash state) */
    for (int i = 4; i < 24; i++) out28[i] = 0xFFu;

    uint32_t off = (uint32_t)(idx - 1u) * 20u;
    uint32_t rem = (off < job->payload_len) ? (job->payload_len - off) : 0u;
    if (rem > 20u) rem = 20u;
    if (rem > 0u) {
        flash_read_page(FLASH_STAGE_ADDR + off, rem, &out28[4]);
    }
    /* Stock class 0x20 inner CRC uses {wkup[0], wkup[1], 0x00, wkup[3]} (app 0x561c) */
    uint8_t wkup_ota[4] = { job->wkup[0], job->wkup[1], 0x00u, job->wkup[3] };
    finalize_wire28(out28, wkup_ota);
}

static void send_stage1_and_stage2(const tagap_job_params_t *job, uint16_t burst_slots)
{
    uint8_t wkup_s1[4] = { job->wkup[0], job->wkup[1], 0x00u, job->wkup[3] };
    radio_setup_tx_500k(job->set_ch, wkup_s1, 8u);

    uint8_t bit = (uint8_t)(job->wkup[2] % 24u);
    uint8_t bm[3] = {0, 0, 0};
    bm[bit >> 3] = (uint8_t)(1u << (bit & 7u));

    uint32_t t_s1 = clock_time();
    uint32_t total_ticks = (uint32_t)burst_slots * 160000u;
    uint8_t s1[8];
    uint16_t blink_div = 0;

    while (1) {
        uint32_t elapsed = (uint32_t)(clock_time() - t_s1);
        if (elapsed >= total_ticks) break;
        uint32_t rem = (total_ticks - elapsed) / 160000u;
        if (rem > 0x1FFFu) rem = 0x1FFFu;
        if (rem == 0u) rem = 1u;

        s1[0] = (uint8_t)(0x40u | ((rem >> 8) & 0x1Fu));
        s1[1] = (uint8_t)(rem & 0xFFu);
        s1[2] = bm[0];
        s1[3] = bm[1];
        s1[4] = bm[2];
        s1[5] = 0x0Au; /* 8.1 s State 19 data window */
        uint16_t crc = crc16_aug_ccitt(s1, 6u);
        s1[6] = (uint8_t)(crc >> 8);
        s1[7] = (uint8_t)(crc & 0xFFu);

        tx_send_raw(s1, 8u);
        if ((++blink_div & 0x7Fu) == 0u) {
            gpio_toggle(PIN_LED_RED);
        }
        sleep_us(700);
        wd_clear();
    }
    gpio_write(PIN_LED_RED, 1);

    gpio_write(PIN_LED_RED, 0); /* solid RED during Stage 2/3 */
    uint8_t s2[28];
    for (int i = 0; i < 28; i++) s2[i] = 0;
    s2[0] = 0xC0u;
    s2[1] = job->data_ch;
    if (job->netmask >= 160u) {
        for (uint8_t i = 2u; i < 22u; i++) s2[i] = 0xFFu;
    } else {
        uint8_t nm_bit = job->netmask;
        s2[2u + (nm_bit >> 3)] |= (uint8_t)(1u << (nm_bit & 7u));
    }
    finalize_wire28(s2, job->wkup);

    radio_setup_tx_500k(job->grp_ch, job->wkup, 28u);
    uint32_t t_s2 = clock_time();
    while ((uint32_t)(clock_time() - t_s2) < (250u * 16000u)) {
        tx_send_raw(s2, 28u);
        sleep_us(3000);
        wd_clear();
    }
}

static void send_end_session(const tagap_job_params_t *job, uint8_t sid)
{
    uint8_t ebuf[28];
    for (int i = 0; i < 28; i++) ebuf[i] = 0;
    ebuf[0] = (uint8_t)(0xE0u | sid);
    finalize_wire28(ebuf, job->eslid);

    radio_setup_tx_500k(job->data_ch, job->eslid, 28u);
    for (int i = 0; i < 6; i++) {
        tx_send_raw(ebuf, 28u);
        sleep_us(4000);
        wd_clear();
    }
}

/* Multi-window stock class 0x20 RF-OTA sender.
 * Sends an ota_manifest.py-wrapped image staged at FLASH_STAGE_ADDR (0x40000) in
 * batches of 400 chunks (~1.8 s/batch inside the 8.1 s Stage 3 window).
 * On batch 0, waits 4.5 s after chunk #1 so the target stock app finishes
 * erasing flash 0x40000..0x7A000 (0x11584) before streaming the payload.
 * After the final batch, loops class 0x60/0x20 Query ACK and selectively
 * retransmits any missing LE16 chunk indices reported in ack28[4..23] (0x69ac). */
static void rf_execute_ota_job(const tagap_job_params_t *job, uint8_t job_seq,
                               uint16_t burst_slots, uint8_t query_rounds,
                               tagap_job_status_t *st)
{
    uint32_t t_job0 = clock_time();
    uint8_t sid = (job->sid >= 1u && job->sid <= 31u) ? job->sid : 1u;
    uint16_t n_chunks = (uint16_t)((job->payload_len + 19u) / 20u);
    if (n_chunks == 0u || n_chunks > 10800u) {
        st->err_code = ERR_BAD_PARAM;
        return;
    }
    st->chunks_total = n_chunks;
    st->stage_reached = 3u;

    const uint16_t BATCH = 350u;
    uint8_t fbuf[28];
    uint8_t ack28[28];
    int8_t  ack_rssi = -120;
    uint8_t got_ack = 0;
    uint8_t complete = 0;

    for (uint16_t start = 1u; start <= n_chunks; start = (uint16_t)(start + BATCH)) {
        uint16_t end = (uint16_t)(start + BATCH - 1u);
        if (end > n_chunks) end = n_chunks;

        send_stage1_and_stage2(job, burst_slots);
        radio_setup_tx_500k(job->data_ch, job->eslid, 28u);

        if (start == 1u) {
            /* Trigger new-sid erase (0x11584: 0x40000..0x7A000) and wait ~4.5 s */
            build_ota20_chunk_frame(fbuf, job, 1u, n_chunks);
            for (int r = 0; r < 3; r++) {
                tx_send_raw(fbuf, 28u);
                sleep_us(4500);
            }
            for (int w = 0; w < 45; w++) {
                sleep_us(100000);
                wd_clear();
            }
            /* Single pass on batch 0 so 4.5s erase + TX stays comfortably inside 8.1s */
            for (uint16_t idx = start; idx <= end; idx++) {
                build_ota20_chunk_frame(fbuf, job, idx, n_chunks);
                tx_send_raw(fbuf, 28u);
                sleep_us(3500);
                if ((idx & 0x3Fu) == 0u) {
                    gpio_toggle(PIN_LED_GREEN);
                    wd_clear();
                }
            }
        } else {
            /* 2 passes per batch (~2.8s total inside 8.1s) cuts random RF drops drastically */
            for (uint8_t pass = 0; pass < 2u; pass++) {
                for (uint16_t idx = start; idx <= end; idx++) {
                    build_ota20_chunk_frame(fbuf, job, idx, n_chunks);
                    tx_send_raw(fbuf, 28u);
                    sleep_us(3000);
                    if ((idx & 0x3Fu) == 0u) {
                        gpio_toggle(PIN_LED_GREEN);
                        wd_clear();
                    }
                }
            }
        }
        gpio_write(PIN_LED_GREEN, 1);

        if (end < n_chunks) {
            send_end_session(job, sid);
            for (int w = 0; w < 6; w++) {
                sleep_us(100000);
                wd_clear();
            }
        }
    }

    /* Final Query ACK + selective missing-chunk retransmission (0x69ac returns
     * up to 10 LE16 missing indices in ack28[4..23], or 0x40 0x04 when complete).
     * Up to 40 rounds (400 missing chunks recoverable!) stopping immediately on 40 04. */
    st->stage_reached = 4u;
    uint8_t max_rounds = (query_rounds < 40u) ? 40u : query_rounds;
    for (uint8_t qr = 0; qr < max_rounds && !complete; qr++) {
        st->query_rounds_used = (uint8_t)(qr + 1u);

        /* Re-wake every 6 rounds in case the 8.1 s Stage 3 window expired */
        if (qr > 0u && (qr % 6u) == 0u) {
            send_end_session(job, sid);
            for (int w = 0; w < 6; w++) {
                sleep_us(100000);
                wd_clear();
            }
            send_stage1_and_stage2(job, burst_slots);
        }

        uint8_t qbuf[28];
        for (int i = 0; i < 28; i++) qbuf[i] = 0;
        qbuf[0] = (uint8_t)(0x60u | sid);
        qbuf[1] = (uint8_t)(qr + 1u);
        qbuf[2] = (uint8_t)(n_chunks & 0xFFu);
        qbuf[3] = (uint8_t)(n_chunks >> 8);
        qbuf[4] = 0x20u; /* queried_class = OTA 0x20 (0x136e0) */
        finalize_wire28(qbuf, job->eslid);

        radio_setup_tx_500k(job->data_ch, job->eslid, 28u);
        tx_send_raw(qbuf, 28u);

        radio_setup_rx_100k(job->data_ch);
        uint32_t t_ack = clock_time();
        uint8_t round_ack = 0;
        while ((uint32_t)(clock_time() - t_ack) < (250u * 16000u)) {
            if (poll_rx_100k(ack28, &ack_rssi)) {
                round_ack = 1u;
                got_ack = 1u;
                st->ack[0] = ack28[4];
                st->ack[1] = ack28[5];
                st->rssi   = ack_rssi;
                if (ack28[4] == 0x40u && ack28[5] == 0x04u) {
                    complete = 1u;
                }
                break;
            }
            wd_clear();
        }

        if (round_ack && !complete) {
            /* Retransmit every non-zero LE16 missing index in ack28[4..23] (2x each!) */
            radio_setup_tx_500k(job->data_ch, job->eslid, 28u);
            for (uint8_t off = 4u; off + 1u < 24u; off += 2u) {
                uint16_t midx = (uint16_t)ack28[off] | ((uint16_t)ack28[off + 1u] << 8);
                if (midx >= 1u && midx <= n_chunks) {
                    build_ota20_chunk_frame(fbuf, job, midx, n_chunks);
                    tx_send_raw(fbuf, 28u);
                    sleep_us(3500);
                    tx_send_raw(fbuf, 28u);
                    sleep_us(3500);
                    st->chunks_retried++;
                    wd_clear();
                }
            }
        }
    }

    st->stage_reached = 5u;
    send_end_session(job, sid);
    radio_teardown();
    gpio_write(PIN_LED_RED, 1);
    gpio_write(PIN_LED_GREEN, 1);
    st->elapsed_ms = (uint32_t)(clock_time() - t_job0) / 16000u;
    if (complete) st->err_code = ERR_OK;
    else if (got_ack) st->err_code = ERR_RF_INCOMPLETE;
    else st->err_code = ERR_RF_NO_ACK;
}

void rf_execute_job(const tagap_job_params_t *job, uint8_t job_seq,
                    uint16_t burst_slots, uint8_t data_repeats, uint8_t query_rounds,
                    tagap_job_status_t *st)
{
    uint32_t t_job0 = clock_time();

    for (uint32_t i = 0; i < sizeof(*st); i++) ((uint8_t *)st)[i] = 0;
    st->job_seq  = job_seq;
    st->job_type = job->job_type;
    st->rssi     = -120;

    if (burst_slots == 0u) burst_slots = 1800u; /* 18.0 s */
    if (data_repeats == 0u) data_repeats = 1u;
    if (query_rounds == 0u) query_rounds = 4u;

    if (job->job_type == JOB_TYPE_RF_OTA) {
        rf_execute_ota_job(job, job_seq, burst_slots, query_rounds, st);
        return;
    }

    uint8_t sid = (job->sid >= 1u && job->sid <= 31u) ? job->sid : 1u;
    uint16_t n_chunks = 1u;
    uint8_t queried_class = 0x80u;
    if (job->job_type == JOB_TYPE_OSD_IMAGE) {
        n_chunks = (uint16_t)((job->payload_len + 19u) / 20u);
        if (n_chunks == 0u) {
            st->err_code = ERR_BAD_PARAM;
            return;
        }
        queried_class = 0x40u;
    }
    st->chunks_total = n_chunks;

    /* ---- STAGE 1: Periodic Wakeup Burst (10.000 ms slots) ---- */
    st->stage_reached = 1u;
    uint8_t wkup_s1[4] = { job->wkup[0], job->wkup[1], 0x00u, job->wkup[3] };
    radio_setup_tx_500k(job->set_ch, wkup_s1, 8u);

    uint8_t bit = (uint8_t)(job->wkup[2] % 24u);
    uint8_t bm[3] = {0, 0, 0};
    bm[bit >> 3] = (uint8_t)(1u << (bit & 7u));

    uint32_t t_s1 = clock_time();
    uint32_t total_ticks = (uint32_t)burst_slots * 160000u;
    uint8_t s1[8];
    uint16_t blink_div = 0;

    while (1) {
        uint32_t elapsed = (uint32_t)(clock_time() - t_s1);
        if (elapsed >= total_ticks) break;
        uint32_t rem = (total_ticks - elapsed) / 160000u;
        if (rem > 0x1FFFu) rem = 0x1FFFu;
        if (rem == 0u) rem = 1u;

        s1[0] = (uint8_t)(0x40u | ((rem >> 8) & 0x1Fu));
        s1[1] = (uint8_t)(rem & 0xFFu);
        s1[2] = bm[0];
        s1[3] = bm[1];
        s1[4] = bm[2];
        s1[5] = 0x0Au; /* 8.1 s State 19 data window */
        uint16_t crc = crc16_aug_ccitt(s1, 6u);
        s1[6] = (uint8_t)(crc >> 8);
        s1[7] = (uint8_t)(crc & 0xFFu);

        tx_send_raw(s1, 8u);
        if ((++blink_div & 0x7Fu) == 0u) {
            gpio_toggle(PIN_LED_RED); /* Fast RED blink during Stage 1 RF wakeup */
        }
        sleep_us(700);
        wd_clear();
    }
    gpio_write(PIN_LED_RED, 1); /* red OFF */

    /* ---- STAGE 2: Group-Select Burst (250 ms) ---- */
    st->stage_reached = 2u;
    gpio_write(PIN_LED_RED, 0); /* solid RED during Stage 2/3 data TX */
    uint8_t s2[28];
    for (int i = 0; i < 28; i++) s2[i] = 0;
    s2[0] = 0xC0u;
    s2[1] = job->data_ch;
    if (job->netmask >= 160u) {
        /* Wildcard/unknown netmask (0xFF): set all 160 bits so any tag in this
         * wakeUpId group enters Stage 3 (where only exact eslid access code matches). */
        for (uint8_t i = 2u; i < 22u; i++) s2[i] = 0xFFu;
    } else {
        uint8_t nm_bit = job->netmask;
        s2[2u + (nm_bit >> 3)] |= (uint8_t)(1u << (nm_bit & 7u));
    }
    finalize_wire28(s2, job->wkup);

    radio_setup_tx_500k(job->grp_ch, job->wkup, 28u);
    uint32_t t_s2 = clock_time();
    while ((uint32_t)(clock_time() - t_s2) < (250u * 16000u)) {
        tx_send_raw(s2, 28u);
        sleep_us(3000);
        wd_clear();
    }

    /* ---- STAGE 3: Data / Control Frames on data_ch (sync = eslid) ---- */
    st->stage_reached = 3u;
    radio_setup_tx_500k(job->data_ch, job->eslid, 28u);

    uint8_t fbuf[28];
    for (uint8_t pass = 0; pass < data_repeats; pass++) {
        if (job->job_type == JOB_TYPE_OSD_IMAGE) {
            for (uint16_t idx = 1u; idx <= n_chunks; idx++) {
                build_osd_chunk_frame(fbuf, job, idx, n_chunks);
                tx_send_raw(fbuf, 28u);
                sleep_us(8000);
                wd_clear();
            }
        } else {
            build_ctrl80_frame(fbuf, job, (uint8_t)(pass + 1u));
            for (int r = 0; r < 3; r++) {
                tx_send_raw(fbuf, 28u);
                sleep_us(8000);
            }
            wd_clear();
        }
    }

    /* ---- STAGE 3B: Query ACK (class 0x60) + Selective Retry ---- */
    st->stage_reached = 4u;
    uint8_t got_ack = 0;
    uint8_t complete = 0;
    uint8_t ack28[28];
    int8_t  ack_rssi = -120;

    for (uint8_t qr = 0; qr < query_rounds && !complete; qr++) {
        st->query_rounds_used = (uint8_t)(qr + 1u);

        uint8_t qbuf[28];
        for (int i = 0; i < 28; i++) qbuf[i] = 0;
        qbuf[0] = (uint8_t)(0x60u | sid);
        qbuf[1] = (uint8_t)(qr + 1u);
        qbuf[2] = (uint8_t)(n_chunks & 0xFFu);
        qbuf[3] = (uint8_t)(n_chunks >> 8);
        qbuf[4] = queried_class;
        finalize_wire28(qbuf, job->eslid);

        radio_setup_tx_500k(job->data_ch, job->eslid, 28u);
        tx_send_raw(qbuf, 28u);

        radio_setup_rx_100k(job->data_ch);
        uint32_t t_ack = clock_time();
        uint8_t round_ack = 0;
        while ((uint32_t)(clock_time() - t_ack) < (250u * 16000u)) {
            if (poll_rx_100k(ack28, &ack_rssi)) {
                round_ack = 1u;
                got_ack = 1u;
                st->ack[0] = ack28[4];
                st->ack[1] = ack28[5];
                st->rssi   = ack_rssi;
                break;
            }
            wd_clear();
        }

        if (round_ack) {
            /* 0x40 0x04 = OSD complete; 0x40 0x06 = LED/ctrl80 complete */
            if (ack28[4] == 0x40u && (ack28[5] == 0x04u || ack28[5] == 0x06u)) {
                complete = 1u;
                break;
            }
            /* Selective retry: if tag reports missing chunk indices in ack28[6..23]
             * (LE16 indices, non-zero & <= n_chunks), resend those specific chunks;
             * otherwise resend full pass for small OSD streams. */
            if (job->job_type == JOB_TYPE_OSD_IMAGE && (qr + 1u) < query_rounds) {
                for (uint32_t i = 0; i < sizeof(g_chunk_missing); i++) g_chunk_missing[i] = 0;
                uint16_t listed = 0;
                for (uint8_t off = 6u; off + 1u < 24u; off += 2u) {
                    uint16_t midx = (uint16_t)ack28[off] | ((uint16_t)ack28[off + 1u] << 8);
                    if (midx >= 1u && midx <= n_chunks && midx <= MAX_RETRY_CHUNKS) {
                        g_chunk_missing[(midx - 1u) >> 3] |= (uint8_t)(1u << ((midx - 1u) & 7u));
                        listed++;
                    }
                }
                radio_setup_tx_500k(job->data_ch, job->eslid, 28u);
                if (listed > 0u) {
                    for (uint16_t idx = 1u; idx <= n_chunks && idx <= MAX_RETRY_CHUNKS; idx++) {
                        if (g_chunk_missing[(idx - 1u) >> 3] & (1u << ((idx - 1u) & 7u))) {
                            build_osd_chunk_frame(fbuf, job, idx, n_chunks);
                            tx_send_raw(fbuf, 28u);
                            st->chunks_retried++;
                            sleep_us(8000);
                            wd_clear();
                        }
                    }
                } else {
                    for (uint16_t idx = 1u; idx <= n_chunks; idx++) {
                        build_osd_chunk_frame(fbuf, job, idx, n_chunks);
                        tx_send_raw(fbuf, 28u);
                        st->chunks_retried++;
                        sleep_us(8000);
                        wd_clear();
                    }
                }
            }
        }
    }

    /* ---- STAGE 3C: End Session (class 0xE0) ---- */
    st->stage_reached = 5u;
    uint8_t ebuf[28];
    for (int i = 0; i < 28; i++) ebuf[i] = 0;
    ebuf[0] = (uint8_t)(0xE0u | sid);
    finalize_wire28(ebuf, job->eslid);

    radio_setup_tx_500k(job->data_ch, job->eslid, 28u);
    for (int i = 0; i < 6; i++) {
        tx_send_raw(ebuf, 28u);
        sleep_us(4000);
        wd_clear();
    }

    radio_teardown();
    gpio_write(PIN_LED_RED, 1);
    gpio_write(PIN_LED_GREEN, 1);

    uint32_t dt_ticks = (uint32_t)(clock_time() - t_job0);
    st->elapsed_ms = dt_ticks / 16000u;

    if (complete) {
        st->err_code = ERR_OK;
    } else if (got_ack) {
        st->err_code = ERR_RF_INCOMPLETE;
    } else {
        st->err_code = ERR_RF_NO_ACK;
    }
}

/* Persistent discovered-tag cache & config in flash sector 0x7A000 (4 KiB) */
#define TAG_CACHE_MAGIC  0x43474154u /* "TAGC" */
#define TAG_CACHE_VER_1  1u
#define TAG_CACHE_VER    2u

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint8_t  version;
    uint8_t  count;
    uint16_t crc16;
    uint16_t auto_sleep_min;
    uint16_t reserved;
} tag_cache_hdr_v1_t;

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint8_t  version;
    uint8_t  count;
    uint16_t crc16;
    uint16_t auto_sleep_min;  /* 0 = disabled, >0 = inactivity minutes -> deep sleep */
    uint8_t  pin_enabled;     /* 0 = open, 1 = 6-digit PIN required */
    uint8_t  pin_initialized; /* 0 = auto-gen on first boot, 1 = initialized */
    uint32_t pin_code;        /* 0..999999 */
    uint32_t reserved;
} tag_cache_hdr_t;

static uint16_t g_auto_sleep_min = 0u;
static uint8_t  g_pin_enabled    = 0u;
static uint32_t g_pin_code       = 123456u;

static uint32_t gen_initial_pin(const uint8_t own_eslid[4])
{
    uint32_t v = ((uint32_t)rand() << 16) ^ (uint32_t)rand() ^ clock_time();
    v ^= ((uint32_t)own_eslid[0] << 24) | ((uint32_t)own_eslid[1] << 16) |
         ((uint32_t)own_eslid[2] << 8)  | (uint32_t)own_eslid[3];
    /* Mix bits for uniform 6-digit range 100000..999999 */
    v ^= (v >> 16);
    v *= 0x45d9f3bu;
    v ^= (v >> 16);
    return 100000u + (v % 900000u);
}

uint16_t rf_get_auto_sleep_min(void) { return g_auto_sleep_min; }

void rf_set_auto_sleep_min(uint16_t minutes)
{
    if (minutes > 1440u) minutes = 1440u;
    g_auto_sleep_min = minutes;
    rf_save_tags_to_flash();
}

uint8_t rf_is_pin_enabled(void) { return g_pin_enabled; }

uint32_t rf_get_pin_code(void) { return g_pin_code; }

void rf_set_pin_config(uint8_t enabled, uint32_t pin_code)
{
    g_pin_enabled = enabled ? 1u : 0u;
    if (g_pin_enabled) {
        g_pin_code = pin_code % 1000000u;
    }
    rf_save_tags_to_flash();
}

uint8_t rf_load_tags_from_flash(const uint8_t own_eslid[4], uint8_t *out_pin_just_created)
{
    if (out_pin_just_created) *out_pin_just_created = 0u;
    tag_cache_hdr_t hdr;
    flash_read_page(FLASH_TAG_CACHE_ADDR, sizeof(hdr), (uint8_t *)&hdr);

    if (hdr.magic == TAG_CACHE_MAGIC && hdr.version == TAG_CACHE_VER_1 && hdr.count <= TAGAP_MAX_TAGS) {
        /* Migrate v1 cache (tags + auto_sleep_min) seamlessly and auto-generate initial PIN */
        tag_cache_hdr_v1_t h1;
        for (uint32_t i = 0; i < sizeof(h1); i++) ((uint8_t *)&h1)[i] = ((const uint8_t *)&hdr)[i];
        g_auto_sleep_min = (h1.auto_sleep_min <= 1440u) ? h1.auto_sleep_min : 0u;
        uint32_t data_len = (uint32_t)h1.count * sizeof(tagap_tag_rec_t);
        uint8_t *dst = (uint8_t *)g_tags;
        uint32_t off = 0;
        while (off < data_len) {
            uint32_t n = data_len - off;
            if (n > 128u) n = 128u;
            flash_read_page(FLASH_TAG_CACHE_ADDR + sizeof(h1) + off, n, dst + off);
            off += n;
            wd_clear();
        }
        g_tag_cnt = (data_len == 0u || crc16_xmodem(dst, data_len) == h1.crc16) ? h1.count : 0u;
        for (uint8_t i = 0; i < g_tag_cnt; i++) g_tag_seen_s[i] = 0;

        g_pin_enabled = 0u;
        g_pin_code = gen_initial_pin(own_eslid);
        if (out_pin_just_created) *out_pin_just_created = 0u;
        rf_save_tags_to_flash();
        return g_tag_cnt;
    }

    if (hdr.magic != TAG_CACHE_MAGIC || hdr.version != TAG_CACHE_VER || hdr.count > TAGAP_MAX_TAGS) {
        g_tag_cnt = 0;
        g_auto_sleep_min = 0u;
        g_pin_enabled = 0u;
        g_pin_code = gen_initial_pin(own_eslid);
        if (out_pin_just_created) *out_pin_just_created = 0u;
        rf_save_tags_to_flash();
        return 0u;
    }

    g_auto_sleep_min = (hdr.auto_sleep_min <= 1440u) ? hdr.auto_sleep_min : 0u;
    uint8_t need_save = 0u;
    if (!hdr.pin_initialized) {
        g_pin_enabled = 0u;
        g_pin_code = gen_initial_pin(own_eslid);
        if (out_pin_just_created) *out_pin_just_created = 0u;
        need_save = 1u;
    } else {
        g_pin_enabled = hdr.pin_enabled ? 1u : 0u;
        g_pin_code = hdr.pin_code % 1000000u;
    }

    uint32_t data_len = (uint32_t)hdr.count * sizeof(tagap_tag_rec_t);
    uint8_t *dst = (uint8_t *)g_tags;
    uint32_t off = 0;
    while (off < data_len) {
        uint32_t n = data_len - off;
        if (n > 128u) n = 128u;
        flash_read_page(FLASH_TAG_CACHE_ADDR + sizeof(hdr) + off, n, dst + off);
        off += n;
        wd_clear();
    }
    if (data_len > 0u && crc16_xmodem(dst, data_len) != hdr.crc16) {
        g_tag_cnt = 0;
    } else {
        g_tag_cnt = hdr.count;
    }
    for (uint8_t i = 0; i < g_tag_cnt; i++) {
        g_tag_seen_s[i] = 0;
    }
    if (need_save) rf_save_tags_to_flash();
    return g_tag_cnt;
}

void rf_save_tags_to_flash(void)
{
    uint32_t data_len = (uint32_t)g_tag_cnt * sizeof(tagap_tag_rec_t);
    tag_cache_hdr_t hdr;
    hdr.magic           = TAG_CACHE_MAGIC;
    hdr.version         = TAG_CACHE_VER;
    hdr.count           = g_tag_cnt;
    hdr.crc16           = (data_len > 0u) ? crc16_xmodem((const uint8_t *)g_tags, data_len) : 0u;
    hdr.auto_sleep_min  = g_auto_sleep_min;
    hdr.pin_enabled     = g_pin_enabled;
    hdr.pin_initialized = 1u;
    hdr.pin_code        = g_pin_code;
    hdr.reserved        = 0u;

    flash_erase_sector(FLASH_TAG_CACHE_ADDR);
    wd_clear();

    /* Stream header + g_tags in 256-B aligned flash pages (max 1036 B = 5 pages) */
    uint8_t page[256];
    uint32_t total = sizeof(hdr) + data_len;
    const uint8_t *hbytes = (const uint8_t *)&hdr;
    const uint8_t *tbytes = (const uint8_t *)g_tags;

    for (uint32_t off = 0; off < total; off += 256u) {
        uint32_t n = total - off;
        if (n > 256u) n = 256u;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t pos = off + i;
            page[i] = (pos < sizeof(hdr)) ? hbytes[pos] : tbytes[pos - sizeof(hdr)];
        }
        flash_write_page(FLASH_TAG_CACHE_ADDR + off, n, page);
        wd_clear();
    }
}

void rf_remember_tag_from_job(const tagap_job_params_t *job, int8_t rssi)
{
    int slot = -1;
    for (uint8_t i = 0; i < g_tag_cnt; i++) {
        if (g_tags[i].eslid[0] == job->eslid[0] && g_tags[i].eslid[1] == job->eslid[1] &&
            g_tags[i].eslid[2] == job->eslid[2] && g_tags[i].eslid[3] == job->eslid[3]) {
            slot = (int)i;
            break;
        }
    }
    if (slot < 0) {
        if (g_tag_cnt < TAGAP_MAX_TAGS) {
            slot = (int)g_tag_cnt++;
        } else {
            slot = 0;
        }
        tagap_tag_rec_t *r = &g_tags[slot];
        for (int i = 0; i < 4; i++) {
            r->eslid[i] = job->eslid[i];
            r->wkup[i]  = job->wkup[i];
        }
        r->set_ch  = job->set_ch;
        r->grp_ch  = job->grp_ch;
        r->data_ch = job->data_ch;
        r->netmask = job->netmask;
        r->rssi    = rssi;
        r->flags   = 0x04u; /* bit2 = learned via manual RF job */
        r->age_s   = 0;
        rf_save_tags_to_flash();
    } else {
        tagap_tag_rec_t *r = &g_tags[slot];
        uint8_t changed = 0;
        if (r->rssi != rssi) { r->rssi = rssi; changed = 1u; }
        if (job->netmask < 160u && r->netmask >= 160u) { r->netmask = job->netmask; changed = 1u; }
        if (changed) rf_save_tags_to_flash();
    }
}

uint8_t rf_get_tag_count(void) { return g_tag_cnt; }
const tagap_tag_rec_t *rf_get_tag(uint8_t idx)
{
    return (idx < g_tag_cnt) ? &g_tags[idx] : 0;
}
void rf_clear_tags(void) { g_tag_cnt = 0; }
