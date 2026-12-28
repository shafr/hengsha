/*
 * rf_engine.h -- Hanshow 2.4 GHz AP Transceiver (PRIVATE_500K TX + 100k-sim RX)
 *
 * Ported from live-proven firmware/ap_emu/ap_emu_main.c onto liblt_8258.a,
 * upgraded with flash-backed (0x40000) Stage 3 OSD chunk streaming, on-tag
 * wire framing, State 26 ACK selective missing-chunk retry, and ch 2 discovery.
 */
#pragma once

#include <stdint.h>
#include "tag_ap_proto.h"

/* Snapshot pristine BLE_1M baseband regs right after ble_service_init() */
void rf_save_ble_regs(void);

uint16_t crc16_xmodem_update(uint16_t crc, const uint8_t *buf, uint32_t len);
uint16_t crc16_xmodem(const uint8_t *buf, uint32_t len);
uint16_t crc16_aug_ccitt(const uint8_t *buf, uint32_t len);

/* Compute CRC-16/XMODEM over a flash region [addr, addr + len) */
uint16_t crc16_xmodem_flash(uint32_t flash_addr, uint32_t len);

/* Sniff ch 2 (or specified ch) 100k-sim heartbeats for duration_s seconds.
 * Deduplicates discovered tags into the internal registry (max TAGAP_MAX_TAGS).
 * Returns total cached tag count after sniffing. */
uint8_t rf_sniff_heartbeats(uint16_t duration_s, uint8_t ch, uint8_t clear_cache,
                            uint32_t uptime_s);

/* Execute a staged RF job (OSD_IMAGE / LED_BLINK / PAGE_SWITCH).
 * Reads OSD payload chunks directly from flash FLASH_STAGE_ADDR (0x40000).
 * Fills out_status with full telemetry (ACK bytes, RSSI, retries, elapsed_ms). */
void rf_execute_job(const tagap_job_params_t *job, uint8_t job_seq,
                    uint16_t burst_slots, uint8_t data_repeats, uint8_t query_rounds,
                    tagap_job_status_t *out_status);

/* Tag registry accessors & persistent flash cache/config (0x7A000) */
uint8_t  rf_load_tags_from_flash(const uint8_t own_eslid[4], uint8_t *out_pin_just_created);
void     rf_save_tags_to_flash(void);
void     rf_remember_tag_from_job(const tagap_job_params_t *job, int8_t rssi);
uint16_t rf_get_auto_sleep_min(void);
void     rf_set_auto_sleep_min(uint16_t minutes);
uint8_t  rf_is_pin_enabled(void);
uint32_t rf_get_pin_code(void);
void     rf_set_pin_config(uint8_t enabled, uint32_t pin_code);
uint8_t  rf_get_tag_count(void);
const tagap_tag_rec_t *rf_get_tag(uint8_t idx);
void rf_clear_tags(void);
