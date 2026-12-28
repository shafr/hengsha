/*
 * xip_smoke.c -- Minimal XIP-from-0xD000 boot verification image.
 *
 * Purpose: prove that our link_xip_d000.ld + cstartup_tag_ap.S + stock bootloader
 * boots properly on yellow (45-55-9C-2D):
 *   - main() lives in .ram_code (SRAM 0x840000+)
 *   - xip_flash_fn() lives in .text (XIP flash 0x0D000 + _icload_size_)
 *   - xip_banner[] lives in .rodata (XIP flash)
 *   - initialized_var lives in .data (copied from XIP flash to SRAM 0x848900+)
 *
 * Writes "XIPO" + counter + XIP function address + .data value to SRAM 0x84F700
 * and blinks the green LED (PD3) at 2 Hz.
 */
#include <stdint.h>

#define REG_ADDR8(a)    (*(volatile uint8_t  *)(0x800000u + (a)))
#define REG_ADDR16(a)   (*(volatile uint16_t *)(0x800000u + (a)))
#define REG_ADDR32(a)   (*(volatile uint32_t *)(0x800000u + (a)))

#define DIAG_MAGIC      (*(volatile uint32_t *)0x84F700u)
#define DIAG_CNT        (*(volatile uint32_t *)0x84F704u)
#define DIAG_XIP_ADDR   (*(volatile uint32_t *)0x84F708u)
#define DIAG_DATA_VAL   (*(volatile uint32_t *)0x84F70Cu)
#define DIAG_RODATA_VAL (*(volatile uint32_t *)0x84F710u)

/* Lives in .data (copied from XIP flash by cstartup_tag_ap.S) */
static uint32_t g_data_check = 0xCAFEBABEu;

/* Lives in .rodata (fetched via XIP icache from flash 0x0D000+) */
static const uint32_t g_rodata_magic = 0x4F504958u; /* "XIPO" */

/* Lives in .text (executes XIP from flash 0x0D000+) */
__attribute__((noinline))
static uint32_t xip_flash_fn(uint32_t x)
{
    return (x ^ g_data_check) + 0x12345678u;
}

__attribute__((section(".ram_code")))
void irq_handler(void) {}

__attribute__((section(".ram_code")))
static void busy_delay_ms(uint32_t ms)
{
    for (uint32_t i = 0; i < ms; ++i) {
        for (volatile uint32_t j = 0; j < 3000; ++j) {
            __asm__ volatile("tnop");
        }
    }
}

__attribute__((section(".ram_code")))
int main(void)
{
    /* Disable IRQ, watchdog, enable clocks */
    REG_ADDR8(0x643) = 0;
    REG_ADDR32(0x60) = 0xff000000u;
    REG_ADDR16(0x64) = 0xffffu;
    REG_ADDR8(0x622) &= (uint8_t)~0x80u;
    REG_ADDR8(0x66) = 0x86;

    /* PD3 (green LED) as output: Port D base = 0x598 (in=0, ie=1, oen=2, out=3, func=6) */
    REG_ADDR8(0x59e) |= 0x08u;
    REG_ADDR8(0x59a) &= (uint8_t)~0x08u;

    /* Exercise XIP .text, XIP .rodata, and initialized .data */
    uint32_t res = xip_flash_fn(0x11223344u);
    DIAG_XIP_ADDR   = (uint32_t)(uintptr_t)&xip_flash_fn;
    DIAG_DATA_VAL   = g_data_check;
    DIAG_RODATA_VAL = res;
    DIAG_CNT        = 0;
    DIAG_MAGIC      = g_rodata_magic; /* "XIPO" confirms XIP .rodata works! */

    for (;;) {
        DIAG_CNT = DIAG_CNT + 1u;
        REG_ADDR8(0x59b) &= (uint8_t)~0x08u; /* active-low green ON */
        busy_delay_ms(120);
        REG_ADDR8(0x59b) |= 0x08u;           /* green OFF */
        busy_delay_ms(380);
    }
}
