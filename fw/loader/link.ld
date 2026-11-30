/* The loader sits at 0x08010000, where the Miniware bootloader starts the application, up to APP_BASE = 0x08012000. */

FLASH_ORIGIN = 0x08010000;
FLASH_LENGTH = 0x2000;

INCLUDE image.ld
