/* Text log in the NOINIT ring buffer, read over USB with tools/mhp50.py log. Linked into the application only. */

#ifndef LOG_H
#define LOG_H

/* Keep the old contents when the ring is valid (they survive every reset but power-on), else empty it. */
void log_init(void);

/*
 * Append the formatted text; the caller writes the '\n'. Supports %s %c %d %u %x %X %%, a width and
 * the '0' flag; 'l' is accepted and ignored (everything is 32-bit).
 */
void log_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif
