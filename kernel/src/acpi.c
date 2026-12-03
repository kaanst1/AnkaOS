// ACPI: anakartın donanımı tarif ettiği tablolar. Şimdilik sadece MADT'yi okuyoruz:
// Local APIC adresi, işlemci sayısı, I/O APIC'ler ve ISA IRQ yönlendirme istisnaları.
#include <stddef.h>
#include "acpi.h"
#include "mm.h"
#include "kprintf.h"

struct rsdp {
    char sig[8];
    uint8_t checksum;
    char oem[6];
    uint8_t revision;
    uint32_t rsdt;
    uint32_t length;        // revision >= 2
    uint64_t xsdt;
    uint8_t ext_checksum;
    uint8_t reserved[3];
} __attribute__((packed));

struct sdt_header {
    char sig[4];
    uint32_t length;
    uint8_t revision;
    uint8_t checksum;
    char oem[6];
    char oem_table[8];
    uint32_t oem_revision;
    uint32_t creator;
    uint32_t creator_revision;
} __attribute__((packed));

struct madt {
    struct sdt_header h;
    uint32_t lapic_addr;
    uint32_t flags;
    uint8_t entries[];
} __attribute__((packed));

static bool checksum_ok(const void *p, uint32_t len) {
    uint8_t sum = 0;
    for (uint32_t i = 0; i < len; i++) sum += ((const uint8_t *)p)[i];
    return sum == 0;
}

static bool sig_eq(const char *a, const char *b, int n) {
    for (int i = 0; i < n; i++) if (a[i] != b[i]) return false;
    return true;
}

static struct sdt_header *find_table(struct rsdp *rsdp, const char *sig) {
    bool use_xsdt = rsdp->revision >= 2 && rsdp->xsdt;
    struct sdt_header *root = phys_to_virt(use_xsdt ? rsdp->xsdt : rsdp->rsdt);
    if (!checksum_ok(root, root->length)) return NULL;
    uint32_t n = (root->length - sizeof *root) / (use_xsdt ? 8 : 4);
    uint8_t *ptrs = (uint8_t *)(root + 1);
    for (uint32_t i = 0; i < n; i++) {
        uint64_t phys = use_xsdt ? ((uint64_t *)ptrs)[i] : ((uint32_t *)ptrs)[i];
        struct sdt_header *t = phys_to_virt(phys);
        if (sig_eq(t->sig, sig, 4) && checksum_ok(t, t->length)) return t;
    }
    return NULL;
}

bool acpi_init(void *rsdp_ptr, struct acpi_info *out) {
    struct rsdp *rsdp = rsdp_ptr;
    if (!rsdp || !sig_eq(rsdp->sig, "RSD PTR ", 8) || !checksum_ok(rsdp, 20)) return false;

    struct madt *madt = (struct madt *)find_table(rsdp, "APIC");
    if (!madt) return false;

    *out = (struct acpi_info){ .lapic_phys = madt->lapic_addr };
    // Varsayılan: ISA IRQ n -> GSI n, yüksek seviye aktif, kenar tetiklemeli
    for (int i = 0; i < 16; i++) out->isa[i] = (struct acpi_irq_route){ (uint32_t)i, false, false };

    uint8_t *p = madt->entries, *end = (uint8_t *)madt + madt->h.length;
    while (p + 2 <= end && p[1] >= 2) {
        uint8_t type = p[0], len = p[1];
        switch (type) {
        case 0: // Local APIC (bir işlemci)
            if ((*(uint32_t *)(p + 4) & 1) && out->cpu_count < ACPI_MAX_CPUS) out->cpu_count++;
            break;
        case 1: // I/O APIC
            if (out->ioapic_count < ACPI_MAX_IOAPICS) {
                struct acpi_ioapic *io = &out->ioapics[out->ioapic_count++];
                io->id = p[2];
                io->phys = *(uint32_t *)(p + 4);
                io->gsi_base = *(uint32_t *)(p + 8);
            }
            break;
        case 2: { // Interrupt Source Override: ISA IRQ başka bir GSI'ya bağlı
            uint8_t irq = p[3];
            uint32_t gsi = *(uint32_t *)(p + 4);
            uint16_t flags = *(uint16_t *)(p + 8);
            if (irq < 16)
                out->isa[irq] = (struct acpi_irq_route){
                    gsi, (flags & 3) == 3, ((flags >> 2) & 3) == 3,
                };
            break;
        }
        case 5: // 64-bit Local APIC adresi
            out->lapic_phys = *(uint64_t *)(p + 4);
            break;
        }
        p += len;
    }
    return out->ioapic_count > 0;
}
