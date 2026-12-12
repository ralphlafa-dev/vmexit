#ifndef CONSOLE_H
#define CONSOLE_H

#include <stddef.h>
#include <stdint.h>

/* Put the host terminal into unbuffered, no-echo mode until exit */
void console_init(void);

void console_write(const uint8_t *buf, size_t len);

/* Blocking read from stdin. Returns the byte count, or -1 once the input has ended. */
int console_read(uint8_t *buf, size_t len);

#endif
