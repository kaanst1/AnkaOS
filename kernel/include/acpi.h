#pragma once
#include <stdint.h>
#include <stdbool.h>

#define ACPI_MAX_IOAPICS 4
#define ACPI_MAX_CPUS    32

struct acpi_ioapic {
    uint8_t id;
    uint64_t phys;
    uint32_t gsi_base;
};

// ISA IRQ -> GSI eşlemesi (MADT "Interrupt Source Override")
struct acpi_irq_route {
    uint32_t gsi;
    bool active_low;
    bool level;
};

struct acpi_info {
    uint64_t lapic_phys;
    int cpu_count;
    struct acpi_ioapic ioapics[ACPI_MAX_IOAPICS];
    int ioapic_count;
    struct acpi_irq_route isa[16];
};

// rsdp: Limine'nin verdiği (HHDM'de sanal) RSDP adresi
bool acpi_init(void *rsdp, struct acpi_info *out);
