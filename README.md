# AnkaOS

Sıfırdan yazılan, x86_64 hobi işletim sistemi. Hedef: QEMU'da pencereli, kullanılabilir bir masaüstü.

## Gereksinimler (macOS)

```sh
brew install qemu x86_64-elf-gcc x86_64-elf-binutils xorriso
```

## Derleme ve çalıştırma

```sh
make        # anka.iso üretir (ilk seferde Limine'yi indirir)
make run    # QEMU'da açar, kernel logları terminale düşer
make clean run TEST=pf   # kasıtlı page fault (gp, de de var) — exception handler testi
make clean run TEST=console   # kprintf biçimleri + kaydırma testi
```

## Yapı

| Yol | Ne |
|---|---|
| `kernel/src/main.c` | Giriş noktası (`kmain`), masaüstü + terminal penceresi |
| `kernel/src/gfx.c` | Piksel/dikdörtgen/glif/metin çizimi, UTF-8 çözücü |
| `kernel/src/console.c` | Pencere içi metin konsolu (hücre tamponu, kaydırma) |
| `kernel/src/kprintf.c` | `kprintf`, `ksnprintf`, renkli `klog_ok/warn/err` |
| `kernel/src/font.c`, `font_data.c` | Spleen 8x16 font (ASCII + Türkçe), `tools/bdf2c.py` ile üretilir |
| `kernel/src/serial.c` | COM1 seri port logu |
| `kernel/src/gdt.c` | GDT + TSS (double fault için ayrı IST stack) |
| `kernel/src/idt.c`, `isr.S` | IDT, kesme stub'ları, exception raporlama |
| `kernel/src/lib.c` | `memcpy`/`memset` vb. (libc yok) |
| `kernel/linker.ld` | Higher-half kernel bellek düzeni |
| `limine.conf` | Bootloader ayarı |

## Yol haritası

- [x] Limine ile boot, framebuffer, seri log
- [x] GDT + TSS + IDT, exception handler'lar (seri porta register dökümü)
- [x] Gerçek bitmap font (Türkçe destekli) + metin konsolu + `kprintf`
- [ ] PS/2 klavye ve fare
- [ ] Fiziksel/sanal bellek yönetimi, heap
- [ ] Pencere yöneticisi (sürüklenebilir pencereler)
- [ ] Zamanlayıcı + multitasking
- [ ] Dosya sistemi, user space, shell

## Lisanslar

Font: [Spleen](https://github.com/fcambus/spleen) © Frederic Cambus, BSD-2 (`third_party/spleen/LICENSE`).
