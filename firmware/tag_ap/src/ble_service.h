/*
 * ble_service.h -- TagAP BLE GATT Peripheral, Advertising & Built-in Self-OTA
 */
#pragma once

#include <stdint.h>
#include "tag_ap_proto.h"

/* Pending deferred actions scheduled by BLE GATT writes and executed in main_loop() */
typedef enum {
    PEND_NONE        = 0,
    PEND_SNIFF       = 1,
    PEND_RF_JOB      = 2,
    PEND_EPD_REFRESH = 3,
    PEND_OTA_REBOOT  = 4,
    PEND_SLEEP       = 5,
    PEND_SET_CONFIG  = 6,
    PEND_SET_PIN     = 7,
    PEND_REVEAL_PIN  = 8,
} pending_action_t;

typedef struct {
    pending_action_t   action;
    uint16_t           sniff_duration_s;
    uint8_t            sniff_ch;
    uint8_t            sniff_clear;
    tagap_job_params_t job;
    uint8_t            job_seq;
    uint16_t           burst_slots;
    uint8_t            data_repeats;
    uint8_t            query_rounds;
    uint8_t            epd_full;
    uint16_t           sleep_wake_s;
    uint16_t           auto_sleep_min;
    uint8_t            pin_enable;
    uint32_t           pin_code;
} ble_pending_t;

void ble_service_init(const uint8_t own_eslid[4], uint16_t batt_mv);
void ble_service_reenter_after_rf(void);
void ble_service_set_fast_adv(uint8_t fast);
void ble_service_update_adv(uint8_t state, uint8_t job_seq, uint8_t err,
                            const uint8_t ack[2], int8_t rssi,
                            uint16_t batt_mv, uint8_t tag_cnt);
void ble_service_set_last_job(const tagap_job_status_t *st);
void ble_service_disconnect_and_pause(void);

void    ble_service_set_nfc_window(uint8_t rem_s);
void    ble_service_set_pin_enabled_mirror(uint8_t en);
void    ble_service_set_adv_enable(uint8_t en);
void    ble_service_tick_1s(void);
uint8_t ble_service_is_connected(void);
uint8_t ble_service_is_unlocked(void);
uint8_t ble_service_take_pending(ble_pending_t *out);
void    ble_service_poll_tx(void);
