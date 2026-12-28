/*
 * sws_flasher.c -- Tiny RAM-boot SWS-mailbox SPI flash writer for TLSR825x.
 *
 * Loaded to SRAM 0x840000 over SWS; keeps a single open serial port with live
 * non-halting SWS mailbox at 0x84A000 (proven pattern from firmware/ap_emu).
 *
 * Host sends 256-byte pages into 0x84A100 with expected CRC-16/XMODEM;
 * on-tag firmware verifies CRC BEFORE writing flash (catches any SWS bit-flip!),
 * unlocks flash, erases 4 KiB sectors on demand, programs, and verifies flash readback!
 */
#include <stdint.h>
#include "tl_common.h"
#include "drivers.h"

#define MAILBOX_ADDR 0x0084A000u
#define PAGEBUF_ADDR 0x0084A100u

#define CMD_IDLE     0u
#define CMD_UNLOCK   1u
#define CMD_ERASE4K  2u
#define CMD_WRITE256 3u
#define CMD_CRC_RANGE 4u

#define RC_OK        0u
#define RC_BUSY      1u
#define RC_BAD_CRC   2u
#define RC_VERIFY_ER 3u

typedef struct __attribute__((packed)) {
    uint32_t magic;      /* +0x00: "FLSH" 0x48534C46 */
    uint32_t cmd;        /* +0x04: CMD_* */
    uint32_t rc;         /* +0x08: RC_* */
    uint32_t addr;       /* +0x0C: flash address */
    uint32_t len;        /* +0x10: byte length (<= 256 for WRITE256) */
    uint32_t crc_in;     /* +0x14: expected CRC-16/XMODEM */
    uint32_t crc_out;    /* +0x18: computed CRC-16/XMODEM */
    uint32_t seq;        /* +0x1C: incremented on every completed cmd */
} flash_mb_t;

static volatile flash_mb_t *const mb  = (volatile flash_mb_t *)MAILBOX_ADDR;
static volatile uint8_t    *const buf = (volatile uint8_t *)PAGEBUF_ADDR;

static uint8_t rb_buf[256];

_attribute_ram_code_ void irq_handler(void) {}

static uint16_t crc16_xmodem_u(uint16_t crc, const uint8_t *p, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        crc ^= (uint16_t)p[i] << 8;
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

/* Clear SPI flash BP protection bits (WREN 0x06 + WRSR 0x01 0x00) via MSPI */
static inline void mspi_wait(void)       { while (read_reg8(0x000d) & 0x10u) {} }
static inline void mspi_high(void)       { write_reg8(0x000d, 0x01u); }
static inline void mspi_low(void)        { write_reg8(0x000d, 0x00u); }
static inline void mspi_write(uint8_t c) { write_reg8(0x000c, c); }
static inline uint8_t mspi_get(void)     { return read_reg8(0x000c); }

static uint8_t mspi_rdsr(void)
{
    mspi_high();
    sleep_us(2);
    mspi_low();
    mspi_write(0x05);
    mspi_wait();
    mspi_write(0x00);
    mspi_wait();
    uint8_t sr = mspi_get();
    mspi_high();
    return sr;
}

static void mspi_unlock(void)
{
    mspi_high();
    sleep_us(2);
    mspi_low();
    mspi_write(0x06); /* WREN */
    mspi_wait();
    mspi_high();
    sleep_us(2);
    mspi_low();
    mspi_write(0x01); /* WRSR */
    mspi_wait();
    mspi_write(0x00); /* clear BP protection bits (stock RDSR=0x2c -> 0x00) */
    mspi_wait();
    mspi_high();
    sleep_us(100);
    for (uint32_t i = 0; i < 100000u; i++) {
        if ((mspi_rdsr() & 1u) == 0u) break;
    }
    mb->crc_out = mspi_rdsr();
}

int main(void)
{
    write_reg8(0x0643, 0);          /* IRQ off */
    write_reg32(0x0060, 0xff000000u);
    write_reg16(0x0064, 0xffffu);
    write_reg8(0x0622, 0);          /* watchdog off */
    write_reg8(0x0066, 0x86);       /* 24 MHz RC/xtal clock */
    /* Wake flash from deep power-down (cmd 0xAB) */
    mspi_low();
    mspi_write(0xAB);
    mspi_wait();
    mspi_high();

    /* Green LED ON to indicate flasher alive */
    gpio_set_func(GPIO_PD3, AS_GPIO);
    gpio_set_output_en(GPIO_PD3, 1);
    gpio_write(GPIO_PD3, 0);

    mb->cmd     = CMD_IDLE;
    mb->rc      = RC_OK;
    mb->seq     = 0;
    mb->crc_out = 0;
    mb->magic   = 0x48534C46u; /* "FLSH" */

    while (1) {
        uint32_t c = mb->cmd;
        if (c == CMD_IDLE) continue;

        mb->rc = RC_BUSY;
        uint32_t addr = mb->addr;
        uint32_t len  = mb->len;

        if (c == CMD_UNLOCK) {
            mspi_unlock();
            mb->rc = RC_OK;
        } else if (c == CMD_ERASE4K) {
            flash_erase_sector(addr);
            mb->rc = RC_OK;
        } else if (c == CMD_WRITE256) {
            if (len > 256u) len = 256u;
            uint8_t local[256];
            for (uint32_t i = 0; i < len; i++) local[i] = buf[i];
            uint16_t got = crc16_xmodem_u(0x0000u, local, len);
            mb->crc_out = got;
            if (got != (mb->crc_in & 0xFFFFu)) {
                mb->rc = RC_BAD_CRC;
            } else {
                flash_write_page(addr, len, local);
                flash_read_page(addr, len, rb_buf);
                uint16_t rbc = crc16_xmodem_u(0x0000u, rb_buf, len);
                mb->crc_out = rbc;
                mb->rc = (rbc == got) ? RC_OK : RC_VERIFY_ER;
            }
        } else if (c == CMD_CRC_RANGE) {
            uint16_t crc = 0x0000u;
            uint32_t off = 0;
            while (off < len) {
                uint32_t n = len - off;
                if (n > 256u) n = 256u;
                flash_read_page(addr + off, n, rb_buf);
                crc = crc16_xmodem_u(crc, rb_buf, n);
                off += n;
            }
            mb->crc_out = crc;
            mb->rc = (crc == (mb->crc_in & 0xFFFFu)) ? RC_OK : RC_VERIFY_ER;
        } else {
            mb->rc = RC_BAD_CRC;
        }

        mb->seq = mb->seq + 1u;
        mb->cmd = CMD_IDLE;
        gpio_toggle(GPIO_PD3);
    }
}
