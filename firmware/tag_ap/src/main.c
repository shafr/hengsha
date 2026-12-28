/*
 * main.c -- TagAP Orchestrator Firmware Entry Point (Hanshow Nebular 350R-N)
 *
 * Architecture (docs/tag_ap_design.md):
 *   - Boots into BOOT_SAFE (30 s fast 100 ms BLE adv, Self-OTA ready, watchdog active)
 *   - Transitions to low-power 1000 ms BLE adv in TLSR825x suspend
 *   - Cleanly hands off radio: BLE_1M -> PRIVATE_500K RF job/sniff -> BLE_1M
 *   - Smart-segmented 200x200 BWR EPD UI serialized around RF TX (zero power overlap)
 *   - Monitors PC5 (candidate FM11NC08 NFC field-detect) into SWS diag block 0x84F700
 */
#include <stdint.h>
#include "tl_common.h"
#include "drivers.h"
#include "stack/ble/ble.h"
#include "vendor/common/blt_common.h"

#include "app_config.h"
#include "tag_ap_proto.h"
#include "ble_service.h"
#include "rf_engine.h"
#include "epd_ui.h"

static uint8_t        g_own_eslid[4] = { 0x45, 0x55, 0x9C, 0x2D };
static epd_ui_state_t g_ui;
static uint32_t       g_uptime_s = 0;
static uint32_t       g_idle_s   = 0;
static uint32_t       g_sec_tick = 0;
static uint32_t       g_fast_adv_until_s = 30u;
static uint8_t        g_fast_adv_active = 1u;
static uint16_t       g_batt_mv = 3050u;
static uint8_t        g_last_nfc_pin = 0;
static uint32_t       g_nfc_high_since = 0;
static uint8_t        g_nfc_hold_armed = 0; /* only after a rising edge seen post-boot */
static uint8_t        g_nfc_window_s = 0;
static uint8_t        g_pin_shown_on_epd = 0;
static uint8_t        g_pin_just_created = 0;
static uint8_t        g_just_ota_updated = 0;

static uint8_t check_just_ota_installed(void)
{
    /* Bootloader writes state = 0x99779977 into 0x7C000 after a successful OTA copy. */
    ota_boot_desc_t desc;
    flash_read_page(FLASH_OTA_DESC_ADDR, sizeof(desc), (uint8_t *)&desc);
    return (desc.state == 0x99779977u) ? 1u : 0u;
}

static void fmt_pin_line(char dst[26], uint32_t pin)
{
    static const uint32_t DIVS[6] = { 100000u, 10000u, 1000u, 100u, 10u, 1u };
    dst[0] = 'P'; dst[1] = 'I'; dst[2] = 'N'; dst[3] = ':'; dst[4] = ' ';
    uint32_t v = pin % 1000000u;
    for (int i = 0; i < 6; i++) {
        uint8_t d = 0;
        while (v >= DIVS[i]) { v -= DIVS[i]; d++; }
        dst[5 + i] = (char)('0' + d);
    }
    dst[11] = '\0';
}

_attribute_ram_code_ void irq_handler(void)
{
    irq_blt_sdk_handler();
}

static void str_copy(char *dst, const char *src, int max_len)
{
    int i = 0;
    while (src[i] && i + 1 < max_len) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static void fmt_eslid_str(char out[12], const uint8_t id[4])
{
    static const char H[16] = "0123456789ABCDEF";
    out[0] = H[id[0] >> 4]; out[1] = H[id[0] & 0xF]; out[2] = '-';
    out[3] = H[id[1] >> 4]; out[4] = H[id[1] & 0xF]; out[5] = '-';
    out[6] = H[id[2] >> 4]; out[7] = H[id[2] & 0xF]; out[8] = '-';
    out[9] = H[id[3] >> 4]; out[10] = H[id[3] & 0xF]; out[11] = '\0';
}

static void fmt_hex2(char *dst, uint8_t v)
{
    static const char H[16] = "0123456789ABCDEF";
    dst[0] = H[v >> 4];
    dst[1] = H[v & 0xF];
}

static void fmt_i8_dbm(char *dst, int8_t rssi)
{
    int i = 0;
    int v = rssi;
    if (v < 0) { dst[i++] = '-'; v = -v; }
    if (v >= 100) { dst[i++] = (char)('0' + (v / 100)); v %= 100; dst[i++] = (char)('0' + (v / 10)); dst[i++] = (char)('0' + (v % 10)); }
    else if (v >= 10) { dst[i++] = (char)('0' + (v / 10)); dst[i++] = (char)('0' + (v % 10)); }
    else { dst[i++] = (char)('0' + v); }
    dst[i++] = 'D'; dst[i++] = 'B'; dst[i++] = 'M'; dst[i] = '\0';
}

/* Read battery voltage using unused GPIO_PB0 (never touch PB7 = EPD power!) */
static uint16_t read_battery_mv(void)
{
    adc_init();
    adc_vbat_init(GPIO_PB0);
    adc_power_on_sar_adc(1);
    uint32_t mv = adc_sample_and_get_result();
    adc_power_on_sar_adc(0);
    /* Restore PB0 to low-power floating input */
    gpio_set_output_en(GPIO_PB0, 0);
    gpio_set_input_en(GPIO_PB0, 0);
    if (mv < 1500u || mv > 4500u) return 3000u; /* sanity fallback on USB bench rail */
    return (uint16_t)mv;
}

static void read_own_eslid_from_flash(void)
{
    /* Stock 0x7D000 record:
     *   [0..1] hdr, [2..5] sync 52567853, [6..9] wkup, [10..13] extEsl, [14..17] ESL-ID */
    uint8_t rec[24];
    flash_read_page(FLASH_PROV_ADDR, sizeof(rec), rec);
    if (rec[2] == 0x52u && rec[3] == 0x56u && rec[4] == 0x78u && rec[5] == 0x53u) {
        g_own_eslid[0] = rec[14];
        g_own_eslid[1] = rec[15];
        g_own_eslid[2] = rec[16];
        g_own_eslid[3] = rec[17];
    }
}

static void init_leds_and_nfc_sense(void)
{
    gpio_set_func(PIN_LED_RED, AS_GPIO);
    gpio_set_output_en(PIN_LED_RED, 1);
    gpio_write(PIN_LED_RED, 1); /* active-low OFF */

    gpio_set_func(PIN_LED_GREEN, AS_GPIO);
    gpio_set_output_en(PIN_LED_GREEN, 1);
    gpio_write(PIN_LED_GREEN, 1); /* active-low OFF */

    /* Configure PC4 (FM11NC08 FD/VOUT wakeup pin, floating as in stock 0xd5e0).
     * Auto-detect idle level so we never fight the PCB's NFC chip polarity. */
    gpio_set_func(PIN_NFC_IRQ, AS_GPIO);
    gpio_set_output_en(PIN_NFC_IRQ, 0);
    gpio_set_input_en(PIN_NFC_IRQ, 1);
    gpio_setup_up_down_resistor(PIN_NFC_IRQ, PM_PIN_UP_DOWN_FLOAT);
    g_last_nfc_pin = gpio_read(PIN_NFC_IRQ) ? 1u : 0u;
}

static void blink_led(GPIO_PinTypeDef pin, uint8_t times, uint32_t on_ms)
{
    for (uint8_t i = 0; i < times; i++) {
        gpio_write(pin, 0);
        sleep_us(on_ms * 1000u);
        gpio_write(pin, 1);
        if (i + 1u < times) sleep_us(100000u);
        wd_clear();
    }
}

static void ui_init_defaults(void)
{
    static const char H[16] = "0123456789ABCDEF";
    str_copy(g_ui.header_id, "TAGAP-0000", sizeof(g_ui.header_id));
    g_ui.header_id[6] = H[g_own_eslid[2] >> 4];
    g_ui.header_id[7] = H[g_own_eslid[2] & 0xF];
    g_ui.header_id[8] = H[g_own_eslid[3] >> 4];
    g_ui.header_id[9] = H[g_own_eslid[3] & 0xF];
    g_ui.batt_mv      = g_batt_mv;
    if (g_pin_just_created && rf_is_pin_enabled()) {
        str_copy(g_ui.headline, "NEW PIN", sizeof(g_ui.headline));
        fmt_pin_line(g_ui.line1, rf_get_pin_code());
        str_copy(g_ui.line2, "TAP NFC TO REVEAL", sizeof(g_ui.line2));
        g_pin_shown_on_epd = 1u;
    } else if (g_just_ota_updated) {
        str_copy(g_ui.headline, "OTA OK", sizeof(g_ui.headline));
        str_copy(g_ui.line1, "FW UPDATED READY", sizeof(g_ui.line1));
        str_copy(g_ui.line2, rf_is_pin_enabled() ? "PIN LOCKED - NFC" : "BLE OPEN ACCESS", sizeof(g_ui.line2));
        g_pin_shown_on_epd = 0u;
    } else if (rf_is_pin_enabled()) {
        str_copy(g_ui.headline, "READY", sizeof(g_ui.headline));
        str_copy(g_ui.line1, "PIN LOCKED", sizeof(g_ui.line1));
        str_copy(g_ui.line2, "TAP NFC FOR PIN", sizeof(g_ui.line2));
        g_pin_shown_on_epd = 0u;
    } else {
        str_copy(g_ui.headline, "READY", sizeof(g_ui.headline));
        str_copy(g_ui.line1, "BLE ADV ACTIVE", sizeof(g_ui.line1));
        str_copy(g_ui.line2, "CONNECT PHONE", sizeof(g_ui.line2));
        g_pin_shown_on_epd = 0u;
    }
    g_ui.progress_pct = 0xFFu;
    g_ui.is_error     = 0u;
    g_ui.tag_count    = rf_get_tag_count();
    str_copy(g_ui.ble_mode, "BLE: FAST 100MS", sizeof(g_ui.ble_mode));
    int vi = 0;
    g_ui.fw_ver[vi++] = 'V';
    g_ui.fw_ver[vi++] = (char)('0' + TAGAP_FW_MAJOR);
    g_ui.fw_ver[vi++] = '.';
    g_ui.fw_ver[vi++] = (char)('0' + TAGAP_FW_MINOR);
    g_ui.fw_ver[vi++] = '.';
    if (TAGAP_FW_PATCH >= 10) {
        g_ui.fw_ver[vi++] = (char)('0' + (TAGAP_FW_PATCH / 10));
        g_ui.fw_ver[vi++] = (char)('0' + (TAGAP_FW_PATCH % 10));
    } else {
        g_ui.fw_ver[vi++] = (char)('0' + TAGAP_FW_PATCH);
    }
    g_ui.fw_ver[vi] = '\0';
}

static void run_pending_action(const ble_pending_t *p)
{
    volatile tagap_diag_t *diag = (volatile tagap_diag_t *)TAGAP_DIAG_ADDR;

    if (p->action == PEND_OTA_REBOOT) {
        str_copy(g_ui.headline, "OTA REBOOT", sizeof(g_ui.headline));
        str_copy(g_ui.line1, "INSTALLING NEW FW", sizeof(g_ui.line1));
        str_copy(g_ui.line2, "WAIT ~10S FOR BOOT", sizeof(g_ui.line2));
        g_ui.progress_pct = 100u;
        g_ui.is_error = 0u;
        ble_service_disconnect_and_pause();
        epd_ui_render(&g_ui, 0u);
        blink_led(PIN_LED_GREEN, 3, 60);
        /* Trigger clean MCU software reset -> stock bootloader applies 0x7C000 */
        write_reg8(0x006f, 0x20);
        while (1) {}
    }

    if (p->action == PEND_SET_CONFIG) {
        irq_disable();
        rf_set_auto_sleep_min(p->auto_sleep_min);
        irq_enable();
        g_idle_s = 0u;
        return;
    }

    if (p->action == PEND_SET_PIN) {
        irq_disable();
        rf_set_pin_config(p->pin_enable, p->pin_code);
        irq_enable();
        ble_service_set_pin_enabled_mirror(rf_is_pin_enabled());
        g_idle_s = 0u;
        g_pin_shown_on_epd = 0u;
        str_copy(g_ui.headline, "READY", sizeof(g_ui.headline));
        if (rf_is_pin_enabled()) {
            str_copy(g_ui.line1, "PIN UPDATED", sizeof(g_ui.line1));
            str_copy(g_ui.line2, "TAP NFC FOR PIN", sizeof(g_ui.line2));
        } else {
            str_copy(g_ui.line1, "PIN DISABLED", sizeof(g_ui.line1));
            str_copy(g_ui.line2, "BLE OPEN ACCESS", sizeof(g_ui.line2));
        }
        g_ui.progress_pct = 0xFFu;
        g_ui.is_error = 0u;
        if (g_batt_mv >= TAGAP_BATT_MIN_MV) {
            epd_ui_render(&g_ui, 0u);
            diag->epd_ref_cnt = diag->epd_ref_cnt + 1u;
        }
        return;
    }

    if (p->action == PEND_REVEAL_PIN) {
        if (rf_is_pin_enabled() && g_batt_mv >= TAGAP_BATT_MIN_MV) {
            str_copy(g_ui.headline, "PIN CODE", sizeof(g_ui.headline));
            fmt_pin_line(g_ui.line1, rf_get_pin_code());
            str_copy(g_ui.line2, "HIDES IN 60 SEC", sizeof(g_ui.line2));
            g_ui.progress_pct = 0xFFu;
            g_ui.is_error = 0u;
            if (g_nfc_window_s < 60u) {
                g_nfc_window_s = 60u;
                ble_service_set_nfc_window(60u);
            }
            g_pin_shown_on_epd = 1u;
            epd_ui_render(&g_ui, 0u);
            diag->epd_ref_cnt = diag->epd_ref_cnt + 1u;
        }
        return;
    }

    if (p->action == PEND_SLEEP) {
        ble_service_disconnect_and_pause();
        g_batt_mv = read_battery_mv();
        g_ui.batt_mv = g_batt_mv;
        gpio_write(PIN_LED_RED, 1);
        gpio_write(PIN_LED_GREEN, 1);

        /* Configure PC4 (FM11NC08 FD pin) as floating input and auto-detect
         * its true idle polarity so DEEPSLEEP_MODE never wakes immediately! */
        gpio_set_func(PIN_NFC_IRQ, AS_GPIO);
        gpio_set_output_en(PIN_NFC_IRQ, 0);
        gpio_set_input_en(PIN_NFC_IRQ, 1);
        gpio_setup_up_down_resistor(PIN_NFC_IRQ, PM_PIN_UP_DOWN_FLOAT);
        sleep_us(50000);
        uint8_t pc4_idle = gpio_read(PIN_NFC_IRQ) ? 1u : 0u;
        GPIO_LevelTypeDef wake_pol = pc4_idle ? Level_Low : Level_High;
        cpu_set_gpio_wakeup(PIN_NFC_IRQ, wake_pol, 1);

        if (g_batt_mv >= TAGAP_BATT_MIN_MV) {
            str_copy(g_ui.headline, "SLEEPING", sizeof(g_ui.headline));
            str_copy(g_ui.line1, "TAP NFC TO WAKE", sizeof(g_ui.line1));
            str_copy(g_ui.line2, pc4_idle ? "PC4=1 WAKE:LOW" : "PC4=0 WAKE:HIGH", sizeof(g_ui.line2));
            g_ui.progress_pct = 0xFFu;
            g_ui.is_error = 0u;
            str_copy(g_ui.ble_mode, "BLE: SLEEPING", sizeof(g_ui.ble_mode));
            epd_ui_render(&g_ui, 0u);
        }

        /* Re-read after EPD power-off to match exact settled idle polarity */
        sleep_us(50000);
        pc4_idle = gpio_read(PIN_NFC_IRQ) ? 1u : 0u;
        wake_pol = pc4_idle ? Level_Low : Level_High;
        cpu_set_gpio_wakeup(PIN_NFC_IRQ, wake_pol, 1);

        /* Mark intentional deep sleep in documented DEEP_ANA_REG0 (0x3a) */
        analog_write(DEEP_ANA_REG0, 0x5Au);
        wd_stop();
        int slp_rc = 0;
        if (p->sleep_wake_s > 0u) {
            uint32_t wake_tick = clock_time() + (uint32_t)p->sleep_wake_s * 16000000u;
            slp_rc = cpu_sleep_wakeup(DEEPSLEEP_MODE, PM_WAKEUP_PAD | PM_WAKEUP_TIMER, wake_tick);
        } else {
            slp_rc = cpu_sleep_wakeup(DEEPSLEEP_MODE, PM_WAKEUP_PAD, 0);
        }
        /* If cpu_sleep_wakeup returned instead of cold-resetting, report exact rc & pin! */
        analog_write(DEEP_ANA_REG0, 0x00u);
        wd_start();
        str_copy(g_ui.headline, "SLEEP ERR", sizeof(g_ui.headline));
        str_copy(g_ui.line1, "RC=00 PC4=0 WS=00", sizeof(g_ui.line1));
        fmt_hex2(&g_ui.line1[3], (uint8_t)slp_rc);
        g_ui.line1[10] = gpio_read(PIN_NFC_IRQ) ? '1' : '0';
        fmt_hex2(&g_ui.line1[15], (uint8_t)pm_get_wakeup_src());
        str_copy(g_ui.line2, "DID NOT ENTER DEEP", sizeof(g_ui.line2));
        epd_ui_render(&g_ui, 0u);
        ble_service_reenter_after_rf();
        return;
    }

    if (p->action == PEND_EPD_REFRESH) {
        g_batt_mv = read_battery_mv();
        g_ui.batt_mv = g_batt_mv;
        if (g_batt_mv >= TAGAP_BATT_MIN_MV) {
            epd_ui_render(&g_ui, p->epd_full);
            diag->epd_ref_cnt = diag->epd_ref_cnt + 1u;
        }
        return;
    }

    /* Check battery before starting RF/EPD session */
    g_batt_mv = read_battery_mv();
    g_ui.batt_mv = g_batt_mv;
    diag->batt_mv = g_batt_mv;
    if (g_batt_mv < TAGAP_BATT_MIN_MV) {
        uint8_t zack[2] = {0, 0};
        ble_service_update_adv(TAGAP_ST_DONE_ERR, p->job_seq, ERR_LOW_BATT, zack, -120,
                               g_batt_mv, rf_get_tag_count());
        diag->last_err = ERR_LOW_BATT;
        blink_led(PIN_LED_RED, 3, 100);
        return;
    }

    if (p->action == PEND_SNIFF) {
        diag->state = TAGAP_ST_SNIFFING;
        ble_service_disconnect_and_pause();

        str_copy(g_ui.headline, "SNIFFING", sizeof(g_ui.headline));
        str_copy(g_ui.line1, "CH 2  2401.0 MHZ", sizeof(g_ui.line1));
        str_copy(g_ui.line2, "LISTENING FOR TAGS", sizeof(g_ui.line2));
        g_ui.progress_pct = 50u;
        g_ui.is_error = 0u;
        epd_ui_render(&g_ui, 0u);
        diag->epd_ref_cnt = diag->epd_ref_cnt + 1u;

        uint8_t cnt = rf_sniff_heartbeats(p->sniff_duration_s, p->sniff_ch, p->sniff_clear, g_uptime_s);
        g_uptime_s += p->sniff_duration_s;

        g_ui.tag_count = cnt;
        str_copy(g_ui.headline, "SNIFF OK", sizeof(g_ui.headline));
        str_copy(g_ui.line1, "DISCOVERY COMPLETE", sizeof(g_ui.line1));
        str_copy(g_ui.line2, "RECONNECT PHONE", sizeof(g_ui.line2));
        g_ui.progress_pct = 100u;
        str_copy(g_ui.ble_mode, "BLE: FAST 100MS", sizeof(g_ui.ble_mode));
        epd_ui_render(&g_ui, 0u);
        diag->epd_ref_cnt = diag->epd_ref_cnt + 1u;

        uint8_t zack[2] = {0, 0};
        ble_service_update_adv(TAGAP_ST_DONE_OK, 0, ERR_OK, zack, -120, g_batt_mv, cnt);
        ble_service_reenter_after_rf();
        g_fast_adv_until_s = g_uptime_s + 60u;
        g_fast_adv_active  = 1u;
        diag->state = TAGAP_ST_DONE_OK;
        blink_led(PIN_LED_GREEN, 2, 80);
        return;
    }

    if (p->action == PEND_RF_JOB) {
        diag->state = TAGAP_ST_RF_TX;
        diag->rf_job_cnt = diag->rf_job_cnt + 1u;
        ble_service_disconnect_and_pause();

        char idstr[12];
        fmt_eslid_str(idstr, p->job.eslid);

        str_copy(g_ui.headline, "SENDING", sizeof(g_ui.headline));
        str_copy(g_ui.line1, "ID: ", sizeof(g_ui.line1));
        for (int i = 0; i < 11; i++) g_ui.line1[4 + i] = idstr[i];
        g_ui.line1[15] = '\0';
        str_copy(g_ui.line2, "RF WAKEUP...", sizeof(g_ui.line2));
        g_ui.progress_pct = 25u;
        g_ui.is_error = 0u;
        epd_ui_render(&g_ui, 0u); /* Fast BW partial BEFORE RF TX (no overlap!) */
        diag->epd_ref_cnt = diag->epd_ref_cnt + 1u;

        tagap_job_status_t st;
        rf_execute_job(&p->job, p->job_seq, p->burst_slots, p->data_repeats, p->query_rounds, &st);
        ble_service_set_last_job(&st);
        g_uptime_s += (st.elapsed_ms / 1000u);

        uint8_t ok = (st.err_code == ERR_OK);
        str_copy(g_ui.headline, ok ? "OK" : "RF ERR", sizeof(g_ui.headline));
        str_copy(g_ui.line1, "ID: ", sizeof(g_ui.line1));
        for (int i = 0; i < 11; i++) g_ui.line1[4 + i] = idstr[i];
        g_ui.line1[15] = '\0';

        if (ok) {
            /* Persist successfully reached tag in 0x7A000 cache so other phones see it too */
            rf_remember_tag_from_job(&p->job, st.rssi);
            g_ui.tag_count = rf_get_tag_count();
            /* "ACK 40 04 -39DBM" (16 chars -> fits crisp 2x2!) */
            str_copy(g_ui.line2, "ACK 00 00 ", sizeof(g_ui.line2));
            fmt_hex2(&g_ui.line2[4], st.ack[0]);
            fmt_hex2(&g_ui.line2[7], st.ack[1]);
            fmt_i8_dbm(&g_ui.line2[10], st.rssi);
            g_ui.progress_pct = 100u;
            g_ui.is_error = 0u;
        } else {
            str_copy(g_ui.line2, (st.err_code == ERR_RF_NO_ACK) ? "NO ACK FROM TAG" : "INCOMPLETE ACK",
                     sizeof(g_ui.line2));
            g_ui.progress_pct = 0xFFu;
            g_ui.is_error = 1u; /* triggers red error full-BWR refresh */
        }

        str_copy(g_ui.ble_mode, "BLE: FAST 100MS", sizeof(g_ui.ble_mode));
        epd_ui_render(&g_ui, 0u);
        diag->epd_ref_cnt = diag->epd_ref_cnt + 1u;

        uint8_t adv_st = ok ? TAGAP_ST_DONE_OK : TAGAP_ST_DONE_ERR;
        ble_service_update_adv(adv_st, p->job_seq, st.err_code, st.ack, st.rssi,
                               g_batt_mv, rf_get_tag_count());
        ble_service_reenter_after_rf();
        g_fast_adv_until_s = g_uptime_s + 60u;
        g_fast_adv_active  = 1u;
        diag->state    = adv_st;
        diag->last_err = st.err_code;

        blink_led(ok ? PIN_LED_GREEN : PIN_LED_RED, ok ? 2u : 3u, 80u);
    }
}

_attribute_ram_code_ int main(void)
{
    blc_pm_select_internal_32k_crystal();
    cpu_wakeup_init();
    rf_drv_init(RF_MODE_BLE_1M);
    gpio_init(1);
    clock_init(SYS_CLK_24M_Crystal);
    blc_app_loadCustomizedParameters();
    random_generator_init();

    /* Enable 15 s hardware watchdog (fed throughout main loop, RF, and EPD) */
    wd_set_interval_ms(15000, CLOCK_SYS_CLOCK_1MS);
    wd_start();

    init_leds_and_nfc_sense();
    read_own_eslid_from_flash();
    g_just_ota_updated = check_just_ota_installed();
    rf_load_tags_from_flash(g_own_eslid, &g_pin_just_created);
    g_batt_mv = read_battery_mv();

    volatile tagap_diag_t *diag = (volatile tagap_diag_t *)TAGAP_DIAG_ADDR;
    diag->magic        = 0x50414754u; /* "TGAP" */
    diag->uptime_ms    = 0;
    diag->state        = TAGAP_ST_IDLE;
    diag->ble_rx_cnt   = 0;
    diag->rf_job_cnt   = 0;
    diag->epd_ref_cnt  = 0;
    diag->batt_mv      = g_batt_mv;
    diag->last_err     = ERR_OK;
    diag->nfc_pin_seen = 0;

    /* Boot safe visual indicator */
    blink_led(PIN_LED_GREEN, 2, 70);

    /* Start BLE FIRST (mandatory 30 s BOOT_SAFE window before any long EPD refresh) */
    ble_service_set_pin_enabled_mirror(rf_is_pin_enabled());
    ble_service_init(g_own_eslid, g_batt_mv);
    rf_save_ble_regs();
    irq_enable();

    epd_ui_init();
    ui_init_defaults();

    uint8_t woke_from_sleep = (analog_read(DEEP_ANA_REG0) == 0x5Au) ? 1u : 0u;
    if (woke_from_sleep) {
        analog_write(DEEP_ANA_REG0, 0x00u);
    }
    uint8_t boot_epd_painted = woke_from_sleep; /* never repaint OTA OK on deep-sleep wake! */
    g_sec_tick = clock_time();

    while (1) {
        blt_sdk_main_loop();
        ble_service_poll_tx();

        /* 1-second housekeeping */
        if ((uint32_t)(clock_time() - g_sec_tick) >= 16000000u) {
            g_sec_tick += 16000000u;
            g_uptime_s++;
            diag->uptime_ms = g_uptime_s * 1000u;
            ble_service_tick_1s();

            if (g_nfc_window_s > 0u) {
                g_nfc_window_s--;
                ble_service_set_nfc_window(g_nfc_window_s);
                if (g_nfc_window_s == 0u && g_pin_shown_on_epd && !ble_service_is_connected()) {
                    g_pin_shown_on_epd = 0u;
                    str_copy(g_ui.headline, "READY", sizeof(g_ui.headline));
                    str_copy(g_ui.line1, rf_is_pin_enabled() ? "PIN LOCKED" : "BLE ADV ACTIVE", sizeof(g_ui.line1));
                    str_copy(g_ui.line2, rf_is_pin_enabled() ? "TAP NFC FOR PIN" : "CONNECT PHONE", sizeof(g_ui.line2));
                    if (g_batt_mv >= TAGAP_BATT_MIN_MV) {
                        epd_ui_render(&g_ui, 0u);
                        diag->epd_ref_cnt = diag->epd_ref_cnt + 1u;
                    }
                    g_sec_tick = clock_time();
                }
            }

            if (ble_service_is_connected()) {
                g_idle_s = 0u;
            } else {
                g_idle_s++;
            }

            /* Gradual boot: wait 2 s post-OTA / 10 s normal & verify battery floor
             * before painting the full-BWR badge once (skipped on deep-sleep wake). */
            uint32_t boot_epd_delay_s = g_just_ota_updated ? 2u : 10u;
            if (!boot_epd_painted && g_uptime_s >= boot_epd_delay_s && !ble_service_is_connected()) {
                boot_epd_painted = 1u;
                if (g_batt_mv >= TAGAP_BATT_MIN_MV) {
                    ble_service_set_adv_enable(0u);
                    epd_ui_render(&g_ui, 1u); /* full BWR boot badge */
                    diag->epd_ref_cnt = diag->epd_ref_cnt + 1u;
                    ble_service_set_adv_enable(1u);
                }
                g_just_ota_updated = 0u;
                g_sec_tick = clock_time();
            }

            /* Switch from 100 ms fast adv to 300 ms low-power adv after window */
            if (g_fast_adv_active && g_uptime_s >= g_fast_adv_until_s && !ble_service_is_connected()) {
                g_fast_adv_active = 0u;
                ble_service_set_fast_adv(0u);
                str_copy(g_ui.ble_mode, "BLE: LP 300MS", sizeof(g_ui.ble_mode));
            }

            /* Auto-sleep on inactivity if configured (auto_sleep_min > 0) */
            uint16_t asm_min = rf_get_auto_sleep_min();
            if (asm_min > 0u && !ble_service_is_connected() &&
                g_idle_s >= (uint32_t)asm_min * 60u) {
                ble_pending_t slp;
                slp.action = PEND_SLEEP;
                slp.sleep_wake_s = 0u;
                run_pending_action(&slp);
            }
        }

        /* Observe FM11NC08 active-HIGH FD pin (PC4):
         *  - Short tap: green flash + boost to 100 ms BLE adv for 60 s
         *  - Hold >= 3 s: 3x yellow blink + clean MCU hardware reboot into BOOT_SAFE */
        uint8_t nfc_now = gpio_read(PIN_NFC_IRQ) ? 1u : 0u;
        if (nfc_now != g_last_nfc_pin) {
            g_last_nfc_pin = nfc_now;
            if (nfc_now == 0u) {
                g_nfc_hold_armed = 0u;
            }
            if (nfc_now == 1u) {
                g_nfc_hold_armed = 1u;
                g_nfc_high_since = clock_time();
                g_idle_s = 0u;
                g_nfc_window_s = 60u;
                ble_service_set_nfc_window(60u);
                diag->nfc_pin_seen = (uint8_t)(diag->nfc_pin_seen + 1u);
                blink_led(PIN_LED_GREEN, 1, 60);
                if (!g_fast_adv_active && !ble_service_is_connected()) {
                    g_fast_adv_active  = 1u;
                    g_fast_adv_until_s = g_uptime_s + 60u;
                    ble_service_set_fast_adv(1u);
                }
                /* Physical NFC presence tap: reveal current 6-digit PIN on EPD for 60 s */
                if (rf_is_pin_enabled() && !g_pin_shown_on_epd && g_batt_mv >= TAGAP_BATT_MIN_MV) {
                    str_copy(g_ui.headline, "NFC PIN", sizeof(g_ui.headline));
                    fmt_pin_line(g_ui.line1, rf_get_pin_code());
                    str_copy(g_ui.line2, "NFC WINDOW 60S", sizeof(g_ui.line2));
                    g_ui.progress_pct = 0xFFu;
                    g_ui.is_error = 0u;
                    g_pin_shown_on_epd = 1u;
                    epd_ui_render(&g_ui, 0u);
                    diag->epd_ref_cnt = diag->epd_ref_cnt + 1u;
                    g_sec_tick = clock_time();
                }
            }
        } else if (nfc_now == 1u && g_nfc_hold_armed &&
                   (uint32_t)(clock_time() - g_nfc_high_since) >= (3u * 16000000u)) {
            /* 3-second continuous NFC hold -> clean software recovery reboot */
            for (int k = 0; k < 3; k++) {
                gpio_write(PIN_LED_RED, 0);
                gpio_write(PIN_LED_GREEN, 0);
                sleep_us(90000);
                gpio_write(PIN_LED_RED, 1);
                gpio_write(PIN_LED_GREEN, 1);
                sleep_us(90000);
                wd_clear();
            }
            write_reg8(0x006f, 0x20);
            while (1) {}
        }

        /* Execute deferred BLE command outside IRQ context */
        ble_pending_t pend;
        if (ble_service_take_pending(&pend)) {
            g_idle_s = 0u;
            run_pending_action(&pend);
            g_sec_tick = clock_time();
        }

        wd_clear();
    }
    return 0;
}
