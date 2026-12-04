#pragma once
#include <stdbool.h>

// PCI'da NVMe denetleyicileri arar, ad alanlarını disk katmanına kaydeder. Bulunan disk sayısını döner.
int nvme_init(void);
void nvme_debug(void (*out)(const char *line));
