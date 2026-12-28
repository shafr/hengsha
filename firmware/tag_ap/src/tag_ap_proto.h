/*
 * tag_ap_proto.h -- Shared TagAP BLE GATT Binary Protocol v1
 *
 * Matches docs/tag_ap_design.md §4 byte-for-byte. All multi-byte fields are
 * little-endian (LE). Shared contract between firmware/tag_ap and android/.
 */
#pragma once

#include <stdint.h>

#define TAGAP_PROTO_VER     0x01u
#define TAGAP_MFG_COMPANY   0xFFFFu

/* Custom 128-bit UUIDs (stored little-endian for Telink ATT table):
 *   Service: 48530001-3530-524e-4150-68616e677368
 *   Control: 48530002-3530-524e-4150-68616e677368
 *   Bulk:    48530003-3530-524e-4150-68616e677368
 *   Status:  48530004-3530-524e-4150-68616e677368
 */
#define TAGAP_UUID_BASE_12  0x68, 0x73, 0x67, 0x6e, 0x61, 0x68, 0x50, 0x41, 0x4e, 0x52, 0x30, 0x35
#define TAGAP_SVC_UUID_16   TAGAP_UUID_BASE_12, 0x01, 0x00, 0x53, 0x48
#define TAGAP_CTRL_UUID_16  TAGAP_UUID_BASE_12, 0x02, 0x00, 0x53, 0x48
#define TAGAP_BULK_UUID_16  TAGAP_UUID_BASE_12, 0x03, 0x00, 0x53, 0x48
#define TAGAP_STAT_UUID_16  TAGAP_UUID_BASE_12, 0x04, 0x00, 0x53, 0x48

/* Advertising state enum */
typedef enum {
    TAGAP_ST_IDLE      = 0,
    TAGAP_ST_SNIFFING  = 1,
    TAGAP_ST_RF_TX     = 2,
    TAGAP_ST_DONE_OK   = 3,
    TAGAP_ST_DONE_ERR  = 4,
    TAGAP_ST_OTA_READY = 5,
} tagap_state_t;

/* Control commands (Phone -> Control char ...0002) */
typedef enum {
    CMD_GET_INFO        = 0x01,
    CMD_START_SNIFF     = 0x02,
    CMD_GET_TAGS        = 0x03,
    CMD_JOB_BEGIN       = 0x04,
    CMD_JOB_START       = 0x05,
    CMD_GET_JOB_STATUS  = 0x06,
    CMD_EPD_REFRESH     = 0x07,
    CMD_ENTER_SLEEP     = 0x08,
    CMD_SET_CONFIG      = 0x09,
    CMD_UNLOCK          = 0x0A,
    CMD_SET_PIN         = 0x0B,
    CMD_REVEAL_PIN      = 0x0C,
    CMD_SELF_OTA_BEGIN  = 0x10,
    CMD_SELF_OTA_COMMIT = 0x11,
} tagap_cmd_t;

/* RF job types (in CMD_JOB_BEGIN) */
typedef enum {
    JOB_TYPE_NONE        = 0,
    JOB_TYPE_OSD_IMAGE   = 1,
    JOB_TYPE_LED_BLINK   = 2,
    JOB_TYPE_PAGE_SWITCH = 3,
    JOB_TYPE_RF_OTA      = 4,
} tagap_job_type_t;

/* Status / Event notification IDs (TagAP -> Status char ...0004) */
typedef enum {
    EVT_ACK           = 0x80,
    EVT_INFO          = 0x81,
    EVT_READY         = 0x82,
    EVT_BULK_ACK      = 0x83,
    EVT_JOB_ACCEPTED  = 0x84,
    EVT_JOB_STATUS    = 0x85,
    EVT_TAG_PAGE      = 0x86,
} tagap_evt_t;

/* Error codes */
typedef enum {
    ERR_OK            = 0,
    ERR_BAD_CMD       = 1,
    ERR_BAD_STATE     = 2,
    ERR_BAD_PARAM     = 3,
    ERR_CRC_MISMATCH  = 4,
    ERR_FLASH_ERR     = 5,
    ERR_LOW_BATT      = 6,
    ERR_RF_NO_ACK     = 7,
    ERR_RF_INCOMPLETE = 8,
    ERR_BAD_IMAGE_HDR = 9,
    ERR_BUSY          = 10,
    ERR_AUTH_REQUIRED = 11,
    ERR_AUTH_FAILED   = 12,
    ERR_AUTH_LOCKOUT  = 13,
} tagap_err_t;

/* Capabilities bitmask in EVT_INFO */
#define TAGAP_CAP_EPD_PARTIAL   (1u << 0)
#define TAGAP_CAP_SELF_OTA      (1u << 1)
#define TAGAP_CAP_RF_RETRY      (1u << 2)
#define TAGAP_CAP_NFC_WAKE      (1u << 3)
#define TAGAP_CAP_PIN_LOCK      (1u << 4)

/* auth_flags bits in EVT_INFO[24] */
#define TAGAP_AUTH_PIN_ENABLED  (1u << 0)
#define TAGAP_AUTH_UNLOCKED     (1u << 1)
#define TAGAP_AUTH_NFC_PRESENT  (1u << 2)

/* 14-byte Manufacturer Data payload (after 2-byte Company ID 0xFFFF) */
typedef struct __attribute__((packed)) {
    uint8_t  proto_ver;
    uint8_t  state;
    uint8_t  job_seq;
    uint8_t  last_err;
    uint8_t  last_ack[2];
    int8_t   last_rssi;
    uint16_t batt_mv;
    uint8_t  tag_count;
    uint8_t  own_eslid[4];
} tagap_adv_mfg_t;

/* 16-byte discovered tag record (matches EVT_TAG_PAGE payload) */
typedef struct __attribute__((packed)) {
    uint8_t  eslid[4];
    uint8_t  wkup[4];
    uint8_t  set_ch;
    uint8_t  grp_ch;
    uint8_t  data_ch;
    uint8_t  netmask;
    int8_t   rssi;
    uint8_t  flags;   /* bit0=seen_0x81, bit1=seen_0x84, bits4..7=enc_info */
    uint16_t age_s;
} tagap_tag_rec_t;

/* Staged job parameters (from CMD_JOB_BEGIN) */
typedef struct __attribute__((packed)) {
    uint8_t  job_type;
    uint8_t  wkup[4];
    uint8_t  eslid[4];
    uint8_t  set_ch;
    uint8_t  grp_ch;
    uint8_t  data_ch;
    uint8_t  netmask;
    uint8_t  sid;
    uint8_t  page_id;
    uint16_t aux;           /* LED duration/pattern or page timeout */
    uint32_t payload_len;
    uint16_t payload_crc16;
} tagap_job_params_t;

/* Detailed job status (EVT_JOB_STATUS payload) */
typedef struct __attribute__((packed)) {
    uint8_t  job_seq;
    uint8_t  job_type;
    uint8_t  stage_reached; /* 0=none, 1=wake, 2=grp, 3=data, 4=ack, 5=end */
    uint8_t  err_code;
    uint8_t  ack[2];
    int8_t   rssi;
    uint8_t  query_rounds_used;
    uint16_t chunks_total;
    uint16_t chunks_retried;
    uint32_t elapsed_ms;
} tagap_job_status_t;

/* 23-byte stock bootloader OTA descriptor at flash 0x7C000 (docs/ota_descriptor.md) */
typedef struct __attribute__((packed)) {
    uint16_t crc16_xmodem;
    uint32_t state;         /* 0x66886688 = PENDING */
    uint32_t src;           /* 0x00040000 */
    uint32_t dst;           /* 0x0000D000 */
    uint32_t size;
    uint8_t  reserved;
    uint32_t marker;        /* 0xFFFFFFFF = internal MSPI */
} ota_boot_desc_t;

#define OTA_STATE_PENDING  0x66886688u
#define OTA_MARKER_MSPI    0xFFFFFFFFu

#define TAGAP_MAX_TAGS     64u
#define TAGAP_BULK_WIN     4u
#define TAGAP_BATT_MIN_MV  2450u

/* Live SWS diagnostic block at top of SRAM (0x84F700, safe below 0x850000 stack) */
#define TAGAP_DIAG_ADDR    0x0084F700u
typedef struct __attribute__((packed)) {
    uint32_t magic;        /* "TGAP" 0x50414754 */
    uint32_t uptime_ms;
    uint32_t state;
    uint32_t ble_rx_cnt;
    uint32_t rf_job_cnt;
    uint32_t epd_ref_cnt;
    uint16_t batt_mv;
    uint8_t  last_err;
    uint8_t  nfc_pin_seen;
} tagap_diag_t;
