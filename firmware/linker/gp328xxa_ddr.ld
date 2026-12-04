/* GP328xxA (ARM926EJ-S) 8 MiB DDR Linker Script
 * Stage-1 Bootloader loads AppPart1 (0x0B2000) to DDR 0x00000000 and jumps to 0x00000000.
 */

ENTRY(_start)

MEMORY
{
    DDR_CODE (rwx) : ORIGIN = 0x00000000, LENGTH = 512K
    DDR_MMU  (rw)  : ORIGIN = 0x00080000, LENGTH = 64K
    DDR_USB  (rw)  : ORIGIN = 0x001FF000, LENGTH = 4K
}

SECTIONS
{
    .vectors 0x00000000 : {
        KEEP(*(.vectors))
    } > DDR_CODE

    .text : {
        *(.text.startup*)
        *(.text*)
        *(.rodata*)
        . = ALIGN(4);
    } > DDR_CODE

    .data : {
        _data_start = .;
        *(.data*)
        . = ALIGN(4);
        _data_end = .;
    } > DDR_CODE

    .bss (NOLOAD) : {
        . = ALIGN(4);
        _bss_start = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        _bss_end = .;
    } > DDR_CODE

    /* USB DMA must remain in uncached DDR; this page follows JPEG's U scratch. */
    .usb_dma (NOLOAD) : {
        *(.usb_dma)
    } > DDR_USB

    .mmu_table (NOLOAD) : {
        KEEP(*(.mmu_table))
    } > DDR_MMU

    /* Stacks placed at top of DDR_CODE (0x00080000 downward) */
    _stack_svc_top = ORIGIN(DDR_CODE) + LENGTH(DDR_CODE);
    _stack_irq_top = _stack_svc_top - 0x4000;
    _stack_fiq_top = _stack_irq_top - 0x1000;

    /DISCARD/ : {
        *(.ARM.exidx*)
        *(.ARM.extab*)
        *(.comment)
        *(.note*)
    }
}
