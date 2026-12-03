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
```

## Yapı

| Yol | Ne |
|---|---|
| `kernel/src/main.c` | Giriş noktası (`kmain`), framebuffer + masaüstü çizimi |
| `kernel/src/serial.c` | COM1 seri port logu |
| `kernel/src/lib.c` | `memcpy`/`memset` vb. (libc yok) |
| `kernel/linker.ld` | Higher-half kernel bellek düzeni |
| `limine.conf` | Bootloader ayarı |

## Yol haritası

- [x] Limine ile boot, framebuffer, seri log
- [ ] GDT + IDT, exception handler'lar
- [ ] Gerçek bitmap font + metin konsolu
- [ ] PS/2 klavye ve fare
- [ ] Fiziksel/sanal bellek yönetimi, heap
- [ ] Pencere yöneticisi (sürüklenebilir pencereler)
- [ ] Zamanlayıcı + multitasking
- [ ] Dosya sistemi, user space, shell
