#pragma once
#include <stdbool.h>

// Kernel içi basit komut satırı. Geri dönmez.
void shell_run(void) __attribute__((noreturn));

// Kullanıcı kabuğunun (ring 3) çekirdek komutlarını çalıştırması için (SYS_KCMD)
bool shell_kernel_command(int argc, char **argv);
int shell_kernel_command_list(char *buf, int size);
