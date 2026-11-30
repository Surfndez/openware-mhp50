/* The application sits at APP_BASE = 0x08012000 and ends below the calibration block at 0x08053000. */

FLASH_ORIGIN = 0x08012000;
FLASH_LENGTH = 0x41000;

INCLUDE image.ld
