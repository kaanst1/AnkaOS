#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "disk.h"

// PCI'da AHCI denetleyicisi arar, bağlı SATA diskleri hazırlayıp disk katmanına kaydeder.
// Bulunan disk sayısını döner.
int ahci_init(void);
void ahci_debug(void (*out)(const char *line));   // ham denetleyici/port durumu
