#pragma once
#include <stdint.h>

void serial_init(void);
void serial_write(const char *s);
void serial_write_dec(uint64_t n);
void serial_write_hex(uint64_t n);
