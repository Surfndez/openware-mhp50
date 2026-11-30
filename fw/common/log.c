#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "log.h"
#include "mhp50.h"

/*
 * No locking: no interrupt handler logs; the fault handler does, but it never returns to the code it
 * interrupted. Bytes go in before head moves past them, so a reader never sees a byte that is not
 * there yet.
 */

void log_init(void)
{
    volatile struct log_ring *ring = &noinit.log;

    if (ring->magic != LOG_MAGIC) {
        ring->head = 0;
        ring->magic = LOG_MAGIC;
    }
}

static void log_putc(char c)
{
    volatile struct log_ring *ring = &noinit.log;
    uint32_t head = ring->head;

    ring->buf[head & (LOG_SIZE - 1u)] = c;
    ring->head = head + 1u;
}

static void log_write(const char *s, size_t n)
{
    while (n-- != 0) {
        log_putc(*s++);
    }
}

static void put_padded(const char *s, size_t n, unsigned width, char pad)
{
    for (; width > n; width--) {
        log_putc(pad);
    }
    log_write(s, n);
}

static void put_number(uint32_t value, unsigned base, const char *digits, bool negative,
                       unsigned width, bool zero)
{
    char text[11];                          /* 10 digits of 2^32 - 1, or 10 digits of 2^31 and the sign */
    size_t n = 0;

    do {
        text[n++] = digits[value % base];
        value /= base;
    } while (value != 0);

    if (negative && zero) {
        log_putc('-');
        width = width > 0 ? width - 1u : 0;
    }
    if (negative && !zero) {
        text[n++] = '-';
    }
    /* text is reversed */
    for (size_t i = 0; i < n / 2u; i++) {
        char t = text[i];

        text[i] = text[n - 1u - i];
        text[n - 1u - i] = t;
    }
    put_padded(text, n, width, zero ? '0' : ' ');
}

void log_printf(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    for (; *fmt != '\0'; fmt++) {
        if (*fmt != '%') {
            log_putc(*fmt);
            continue;
        }
        fmt++;

        bool zero = *fmt == '0';
        unsigned width = 0;

        while (*fmt == '0') {
            fmt++;
        }
        while (*fmt >= '0' && *fmt <= '9') {
            width = width * 10u + (unsigned)(*fmt++ - '0');
        }
        while (*fmt == 'l') {
            fmt++;
        }

        switch (*fmt) {
        case 's': {
            const char *s = va_arg(ap, const char *);
            size_t n = 0;

            while (s[n] != '\0') {
                n++;
            }
            put_padded(s, n, width, ' ');
            break;
        }
        case 'c': {
            char c = (char)va_arg(ap, int);

            put_padded(&c, 1, width, ' ');
            break;
        }
        case 'd': {
            int32_t v = va_arg(ap, int32_t);

            put_number(v < 0 ? 0u - (uint32_t)v : (uint32_t)v, 10, "0123456789", v < 0, width, zero);
            break;
        }
        case 'u':
            put_number(va_arg(ap, uint32_t), 10, "0123456789", false, width, zero);
            break;
        case 'x':
            put_number(va_arg(ap, uint32_t), 16, "0123456789abcdef", false, width, zero);
            break;
        case 'X':
            put_number(va_arg(ap, uint32_t), 16, "0123456789ABCDEF", false, width, zero);
            break;
        case '%':
            log_putc('%');
            break;
        case '\0':                          /* a lone '%' at the end of the format */
            fmt--;
            break;
        default:                            /* unknown conversion: print it as written */
            log_putc('%');
            log_putc(*fmt);
            break;
        }
    }
    va_end(ap);
}
