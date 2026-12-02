/*
 * Sections shared by the loader and the application. The image's link script sets FLASH_ORIGIN and
 * FLASH_LENGTH, then includes this file.
 *
 * RAM for both images: data and bss from 0x20000000, a NOINIT area at 0x2000F800 that no startup code
 * clears, the stack below it. The Miniware bootloader's own RAM ends at 0x20004B98 (re/boot/rwinit.py);
 * the initial SP, NOINIT_BASE, satisfies its check (SP & 0x2FFF0000) == 0x20000000.
 */

ENTRY(Reset_Handler)

MEMORY
{
    FLASH   (rx)  : ORIGIN = FLASH_ORIGIN, LENGTH = FLASH_LENGTH
    RAM     (rwx) : ORIGIN = 0x20000000, LENGTH = 0xF800
    NOINIT  (rw)  : ORIGIN = 0x2000F800, LENGTH = 0x800
}

_estack = 0x2000F800;

SECTIONS
{
    /* The vector table first: VTOR needs it aligned to 512 bytes, which both origins are. */
    .text : ALIGN(512)
    {
        KEEP(*(.isr_vector))
        *(.text .text.*)
        *(.rodata .rodata.*)
        /* The code and the constants of the WCH BLE library (vendor/wch/ble/, the application), built by Keil:
         * one i.<function> section each, and one .constdata per object. */
        *(i.*)
        *(.constdata)
        . = ALIGN(4);
    } > FLASH

    .data : ALIGN(4)
    {
        _sdata = .;
        *(.data .data.*)
        . = ALIGN(4);
        /* The radio handlers of the BLE library and the application's wrappers around them (fw/app/ble_lib.c):
         * only the first 128 KB of this chip's flash read without wait states, and the application sits above
         * them, so this code runs from RAM, copied there with .data by fw/common/startup.c. */
        *(highcode)
        . = ALIGN(4);
        _edata = .;
    } > RAM AT> FLASH

    _sidata = LOADADDR(.data);

    .bss (NOLOAD) : ALIGN(4)
    {
        _sbss = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(4);
        _ebss = .;
    } > RAM

    /* struct noinit first, at NOINIT_BASE, where the loader and the application both find it; what a module keeps
     * of its own beside it (fw/app/ble_log.c) comes after. */
    .noinit (NOLOAD) :
    {
        KEEP(*(.noinit))
        KEEP(*(.noinit.*))
    } > NOINIT

    /DISCARD/ :
    {
        *(.ARM.exidx*)
        *(.ARM.extab*)
        *(.comment)
    }
}

/* The SysTick, USB, TIM4 and radio vectors of an image that has no handler of its own; startup.c names them, an
 * image may define them (the radio ones: fw/app/ble_lib.c of the application). */
PROVIDE(SysTick_Handler = Default_Handler);
PROVIDE(USB_LP_CAN1_RX0_IRQHandler = Default_Handler);
PROVIDE(TIM4_IRQHandler = Default_Handler);
PROVIDE(BB_IRQHandler = Default_Handler);
PROVIDE(LLE_IRQHandler = Default_Handler);

ASSERT(ADDR(.text) == FLASH_ORIGIN, "vector table must be at the start of the image")
