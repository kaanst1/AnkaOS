#pragma once
#include <stdint.h>
#include <stdbool.h>

struct pci_device {
    uint8_t bus, dev, func;
    uint16_t vendor, device;
    uint8_t class_code, subclass, prog_if;
};

#define PCI_MAX_DEVICES 64

// Tüm veri yollarını tarar, bulunan cihaz sayısını döner
int pci_scan(void);
int pci_count(void);
const struct pci_device *pci_get(int i);
const struct pci_device *pci_find_class(uint8_t class_code, uint8_t subclass, uint8_t prog_if);

uint32_t pci_read32(const struct pci_device *d, uint8_t offset);
void pci_write32(const struct pci_device *d, uint8_t offset, uint32_t value);
void pci_enable_bus_master(const struct pci_device *d);   // DMA + MMIO erişimini aç
const char *pci_class_name(uint8_t class_code, uint8_t subclass);
