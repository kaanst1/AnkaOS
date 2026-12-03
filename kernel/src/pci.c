// PCI veri yolu taraması (eski usul 0xCF8/0xCFC yapılandırma portları; q35'te de çalışır).
#include <stddef.h>
#include "pci.h"
#include "io.h"
#include "irq.h"

#define PCI_ADDR 0xCF8
#define PCI_DATA 0xCFC

static struct pci_device devices[PCI_MAX_DEVICES];
static int count;

// Adres-yaz/veri-oku iki adımlı protokol: araya başka görev girmesin diye kesmeler kapalı
static uint32_t cfg_read(uint8_t bus, uint8_t dev, uint8_t func, uint8_t off) {
    uint64_t f = irq_save();
    outl(PCI_ADDR, 0x80000000u | (uint32_t)bus << 16 | (uint32_t)dev << 11 | (uint32_t)func << 8 | (off & 0xFC));
    uint32_t v = inl(PCI_DATA);
    irq_restore(f);
    return v;
}

static void cfg_write(uint8_t bus, uint8_t dev, uint8_t func, uint8_t off, uint32_t v) {
    uint64_t f = irq_save();
    outl(PCI_ADDR, 0x80000000u | (uint32_t)bus << 16 | (uint32_t)dev << 11 | (uint32_t)func << 8 | (off & 0xFC));
    outl(PCI_DATA, v);
    irq_restore(f);
}

uint32_t pci_read32(const struct pci_device *d, uint8_t off) { return cfg_read(d->bus, d->dev, d->func, off); }
void pci_write32(const struct pci_device *d, uint8_t off, uint32_t v) { cfg_write(d->bus, d->dev, d->func, off, v); }

static void add(uint8_t bus, uint8_t dev, uint8_t func) {
    if (count == PCI_MAX_DEVICES) return;
    uint32_t id = cfg_read(bus, dev, func, 0x00);
    uint32_t cls = cfg_read(bus, dev, func, 0x08);
    devices[count++] = (struct pci_device){
        .bus = bus, .dev = dev, .func = func,
        .vendor = (uint16_t)id, .device = (uint16_t)(id >> 16),
        .class_code = (uint8_t)(cls >> 24), .subclass = (uint8_t)(cls >> 16), .prog_if = (uint8_t)(cls >> 8),
    };
}

int pci_scan(void) {
    count = 0;
    for (int bus = 0; bus < 256; bus++) {
        for (int dev = 0; dev < 32; dev++) {
            if ((uint16_t)cfg_read((uint8_t)bus, (uint8_t)dev, 0, 0) == 0xFFFF) continue; // cihaz yok
            add((uint8_t)bus, (uint8_t)dev, 0);
            uint8_t header = (uint8_t)(cfg_read((uint8_t)bus, (uint8_t)dev, 0, 0x0C) >> 16);
            if (header & 0x80) // çok fonksiyonlu cihaz
                for (int f = 1; f < 8; f++)
                    if ((uint16_t)cfg_read((uint8_t)bus, (uint8_t)dev, (uint8_t)f, 0) != 0xFFFF)
                        add((uint8_t)bus, (uint8_t)dev, (uint8_t)f);
        }
    }
    return count;
}

int pci_count(void) { return count; }
const struct pci_device *pci_get(int i) { return i >= 0 && i < count ? &devices[i] : NULL; }

const struct pci_device *pci_find_class(uint8_t c, uint8_t s, uint8_t p) {
    for (int i = 0; i < count; i++)
        if (devices[i].class_code == c && devices[i].subclass == s && devices[i].prog_if == p)
            return &devices[i];
    return NULL;
}

void pci_enable_bus_master(const struct pci_device *d) {
    uint32_t cmd = pci_read32(d, 0x04);
    cmd |= (1u << 1) | (1u << 2);   // bellek alanı + bus master (DMA)
    pci_write32(d, 0x04, cmd);
}

const char *pci_class_name(uint8_t c, uint8_t s) {
    switch (c) {
    case 0x01:
        switch (s) {
        case 0x01: return "IDE denetleyici";
        case 0x06: return "SATA (AHCI) denetleyici";
        case 0x08: return "NVMe denetleyici";
        default:   return "Depolama denetleyici";
        }
    case 0x02: return s == 0x00 ? "Ethernet kartı" : "Ağ denetleyici";
    case 0x03: return "Ekran kartı";
    case 0x04: return "Ses/çoklu ortam";
    case 0x06:
        switch (s) {
        case 0x00: return "Host köprüsü";
        case 0x01: return "ISA köprüsü";
        case 0x04: return "PCI-PCI köprüsü";
        default:   return "Köprü";
        }
    case 0x0C:
        switch (s) {
        case 0x03: return "USB denetleyici";
        case 0x05: return "SMBus";
        default:   return "Seri veri yolu";
        }
    default: return "Diğer";
    }
}
