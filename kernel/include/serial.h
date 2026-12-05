#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

void serial_init(void);
void serial_write(const char *s);
void serial_write_dec(uint64_t n);
void serial_write_hex(uint64_t n);
void serial_input_init(void);   // COM1'den gelen baytlar klavye girdisi olur (kesme 4)
void serial_tick(void);         // zamanlayıcıdan: bekleyen tek başına Esc tuşunu ilet

// COM2: AI köprüsü
void serial2_init(void);
bool serial2_present(void);
void serial2_write(const char *s, size_t n);
int serial2_read(void); // bayt yoksa -1
