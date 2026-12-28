#pragma once

#if defined(__cplusplus)
extern "C" {
#endif

#define CLOCK_SYS_CLOCK_HZ  24000000

enum {
    CLOCK_SYS_CLOCK_1S  = CLOCK_SYS_CLOCK_HZ,
    CLOCK_SYS_CLOCK_1MS = (CLOCK_SYS_CLOCK_1S / 1000),
    CLOCK_SYS_CLOCK_1US = (CLOCK_SYS_CLOCK_1S / 1000000),
};

#define RAM _attribute_data_retention_

/* Firmware semantic version */
#define TAGAP_FW_MAJOR 0
#define TAGAP_FW_MINOR 1
#define TAGAP_FW_PATCH 24

/* Advertising intervals (units of 0.625 ms) */
#define TAGAP_ADV_FAST_MIN  160   /* 100 ms (boot / post-job) */
#define TAGAP_ADV_FAST_MAX  200   /* 125 ms */
#define TAGAP_ADV_LP_MIN    480   /* 300 ms (low-power idle, fast BLE reconnect) */
#define TAGAP_ADV_LP_MAX    560   /* 350 ms */

/* Flash layout (512 KiB internal MSPI flash, stock bootloader preserved) */
#define FLASH_APP_DST_ADDR      0x0000D000u
#define FLASH_APP_MAX_SIZE      0x00030000u /* 192 KiB: 0x0D000..0x3CFFF */
#define FLASH_STAGE_ADDR        0x00040000u
#define FLASH_STAGE_MAX_SIZE    0x0003A000u /* 232 KiB: 0x40000..0x79FFF */
#define FLASH_TAG_CACHE_ADDR    0x0007A000u /* 4 KiB persistent discovered-tag cache */
#define FLASH_OTA_DESC_ADDR     0x0007C000u /* 23-B bootloader OTA record */
#define FLASH_PROV_ADDR         0x0007D000u /* stock identity / ESL-ID */

/* 350R-N hardware pins (verified from stock 0x3d000 + firmware/nfc_epd) */
#define PIN_LED_RED     GPIO_PD2
#define PIN_LED_GREEN   GPIO_PD3

#define PIN_EPD_POWER   GPIO_PB7 /* active-LOW */
#define PIN_EPD_BS1     GPIO_PB2 /* active-LOW */
#define PIN_EPD_RESET   GPIO_PD4
#define PIN_EPD_DC      GPIO_PD7
#define PIN_EPD_CS      GPIO_PB4
#define PIN_EPD_CLK     GPIO_PB5
#define PIN_EPD_MOSI    GPIO_PB6
#define PIN_EPD_BUSY    GPIO_PA1 /* active-HIGH */

#define PIN_NFC_SDA     GPIO_PC0
#define PIN_NFC_SCL     GPIO_PC1
#define PIN_NFC_IRQ     GPIO_PC4 /* FM11NC08 active-HIGH FD wakeup pin (stock 0x1a5e0/0x1a680) */
#define PIN_NFC_PWR     GPIO_PC6

/* ATT Handle Table */
typedef enum {
    ATT_H_START = 0,

    /* GAP Service (0x1800) */
    GenericAccess_PS_H,
    GenericAccess_DeviceName_CD_H,
    GenericAccess_DeviceName_DP_H,
    GenericAccess_Appearance_CD_H,
    GenericAccess_Appearance_DP_H,
    CONN_PARAM_CD_H,
    CONN_PARAM_DP_H,

    /* GATT Service (0x1801) */
    GenericAttribute_PS_H,
    GenericAttribute_ServiceChanged_CD_H,
    GenericAttribute_ServiceChanged_DP_H,
    GenericAttribute_ServiceChanged_CCB_H,

    /* Battery Service (0x180F) */
    BATT_PS_H,
    BATT_LEVEL_INPUT_CD_H,
    BATT_LEVEL_INPUT_DP_H,
    BATT_LEVEL_INPUT_CCB_H,

    /* TagAP Custom Service (48530001-3530-524e-4150-68616e677368) */
    TAGAP_PS_H,
    TAGAP_CTRL_CD_H,
    TAGAP_CTRL_DP_H,
    TAGAP_BULK_CD_H,
    TAGAP_BULK_DP_H,
    TAGAP_STAT_CD_H,
    TAGAP_STAT_DP_H,
    TAGAP_STAT_CCB_H,

    ATT_END_H,
} ATT_HANDLE;

#include "vendor/common/default_config.h"

#if defined(__cplusplus)
}
#endif
