/*
 * Linker script for Hanshow Nebular 350R-N (TLSR825x) app-region XIP images
 * booted by the stock Hanshow bootloader from flash 0x0000D000.
 *
 * Bootloader contract (verified in dumps/imgA.asm 0x8596/0x8458):
 *   - Reads LE32 copy size at flash 0x0D000 + 0x1A (= _icload_size_)
 *   - Rounds up to 256 B and copies [0x0D000 .. 0x0D000 + _icload_size_)
 *     to SRAM [0x840000 .. 0x840000 + _icload_size_)
 *   - Starts CPU at VMA 0 (SRAM 0x840000)
 *
 * XIP contract (verified in dumps/imgB.asm 0x20..0x180 & 0x52c..0x55c):
 *   - Startup programs icache boundary reg 0x80060c = 0x80 (32 KiB = 0x8000).
 *   - Fetches at VMA < 0x8000 execute from SRAM 0x840000 + VMA.
 *   - Fetches at VMA >= 0x8000 execute in-place (XIP) from SPI flash addr == VMA.
 *   - Because .text/.rodata are placed at file offset (LMA) = _icload_size_ and
 *     linked at VMA = 0x0D000 + _icload_size_, flashing the flat .bin at 0x0D000
 *     makes every XIP symbol sit at its exact runtime flash address with zero gap.
 */

ENTRY(__start)

__FLASH_APP_BASE = 0x0000D000;
__RAM_START_ADDR = 0x00840000;
__RAM_SIZE_MAX   = 64 * 1024;
__ICACHE_OFFSET  = 0x8000;

SECTIONS
{
    /* 1. Vectors + ram_code: VMA 0x0, LMA 0x0 (copied to SRAM 0x840000 by bootloader) */
    . = 0x0;
    .vectors : AT(0x0) {
        KEEP(*(.vectors))
        KEEP(*(.vectors.*))
    }
    .ram_code : {
        *(.ram_code)
        *(.ram_code.*)
    }
    . = ALIGN(4);
    _rstored_ = .;

    /* 2. Retention data: VMA in SRAM right after ram_code, LMA right after ram_code */
    .retention_data (__RAM_START_ADDR + _rstored_) : AT(_rstored_) {
        _retention_data_start_ = .;
        *(.retention_data)
        *(.retention_data.*)
        . = ALIGN(4);
        _retention_data_end_ = .;
    }

    _icload_size_ = ALIGN(LOADADDR(.retention_data) + SIZEOF(.retention_data), 256);
    _icload_size_div_16_ = _icload_size_ / 16;

    ASSERT(_icload_size_ <= __ICACHE_OFFSET, "ram_code + retention_data exceed 32 KiB!")

    /* 3. XIP code & rodata: LMA = _icload_size_, VMA = 0x0D000 + _icload_size_ */
    .text (__FLASH_APP_BASE + _icload_size_) : AT(_icload_size_) {
        _start_text_ = .;
        *(.text)
        *(.text.*)
        . = ALIGN(4);
        _end_text_ = .;
    }
    .rodata : AT(LOADADDR(.text) + SIZEOF(.text)) {
        _start_rodata_ = .;
        *(.rodata)
        *(.rodata.*)
        *(.srodata)
        *(.srodata.*)
        . = ALIGN(4);
        _end_rodata_ = .;
    }

    _dstored_lma_ = ALIGN(LOADADDR(.rodata) + SIZEOF(.rodata), 4);
    _dstored_vma_ = __FLASH_APP_BASE + _dstored_lma_;

    /* 4. icache tag (0x848000..0x8480FF) + icache data (0x848100..0x8488FF) */
    _ictag_addr_div_256_ = __ICACHE_OFFSET / 256;
    _ictag_start_ = __RAM_START_ADDR + __ICACHE_OFFSET;
    _ictag_end_   = _ictag_start_ + 0x100;

    /* 5. Normal SRAM .data and .bss above icache (0x848900 .. 0x84FFFF) */
    .data (__RAM_START_ADDR + __ICACHE_OFFSET + 0x900) : AT(_dstored_lma_) {
        _start_data_ = .;
        *(.data)
        *(.data.*)
        *(.sdata)
        *(.sdata.*)
        . = ALIGN(4);
        _end_data_ = .;
    }

    .bss (NOLOAD) : {
        _start_bss_ = .;
        *(.sbss)
        *(.sbss.*)
        *(.bss)
        *(.bss.*)
        *(COMMON)
        . = ALIGN(4);
        _end_bss_ = .;
    }

    _bin_size_ = _dstored_lma_ + (_end_data_ - _start_data_);

    ASSERT(_bin_size_ <= 0x30000, "firmware exceeds 192 KiB app slot (0xD000..0x3CFFF)!")
    ASSERT(_end_bss_ <= (__RAM_START_ADDR + __RAM_SIZE_MAX - 0x800), "SRAM .bss leaves < 2 KiB stack!")
}
