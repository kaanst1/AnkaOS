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

Açılınca terminalde `help` yazarak komutları görebilirsin (`echo`, `uptime`, `sleep`, `layout tr|us`, `history`, `clear`, `crash`, `reboot`...). Yukarı/aşağı ok: komut geçmişi, Ctrl+C: satırı iptal, Ctrl+L: ekranı temizle.

**Fare:** QEMU penceresine tıklayınca fare AnkaOS'a geçer (macOS'ta geri almak için Ctrl+Option+G).
Terminal penceresini başlık çubuğundan tutup sürükleyebilirsin. Üst çubukta saat Mac'in yerel saatini gösterir.

## Mark ile konuşmak (AI)

AnkaOS'un terminalinden [Mark (ANKA)](https://github.com/kaanst1) yapay zeka asistanıyla konuşulabilir:

```
anka> mark AnkaOS için bir slogan öner
anka> mark              # sohbet modu (çık / Ctrl+C ile çıkılır, /yeni geçmişi sıfırlar)
```

Nasıl çalışıyor: AnkaOS'ta henüz ağ yığını yok. Soru, QEMU'nun ikinci seri portundan (COM2) Mac'teki
`tools/anka_bridge.py` köprüsüne gider. Köprü soruyu Mark'ın `/chat/stream` API'sine iletir ve cevabı
akış halinde geri yollar. API anahtarı yalnızca Mac'te kalır (`ANKA_API_KEY` veya `~/.anka/config.json`),
AnkaOS imajına ya da bu repoya hiç girmez.

```sh
make run-ai                                  # köprü + QEMU birlikte (Mark: http://127.0.0.1:8000)
make run-ai ANKA_URL=http://sunucu:8000      # farklı Mark adresi
```

## Yapı

| Yol | Ne |
|---|---|
| `kernel/src/main.c` | Giriş noktası (`kmain`), açılış sırası |
| `kernel/src/gfx.c` | Piksel/dikdörtgen/glif/metin çizimi, fare imleci (sprite), UTF-8 çözücü |
| `kernel/src/console.c` | Pencere içi metin konsolu (hücre tamponu, kaydırma) |
| `kernel/src/kprintf.c` | `kprintf`, `ksnprintf`, renkli `klog_ok/warn/err` |
| `kernel/src/font.c`, `font_data.c` | Spleen 8x16 font (ASCII + Türkçe), `tools/bdf2c.py` ile üretilir |
| `kernel/src/serial.c` | COM1 seri port logu |
| `kernel/src/gdt.c` | GDT + TSS (double fault için ayrı IST stack) |
| `kernel/src/idt.c`, `isr.S` | IDT, kesme stub'ları, exception raporlama |
| `kernel/src/irq.c` | 8259 PIC (IRQ 0-15 -> vektör 32-47), IRQ yönlendirme |
| `kernel/src/timer.c` | PIT timer, 1000 Hz, `timer_sleep_ms` |
| `kernel/src/keyboard.c` | PS/2 klavye, Türkçe Q + US düzen, AltGr, Caps Lock, ok tuşları |
| `kernel/src/shell.c` | Kernel içi shell: satır düzenleme, geçmiş, yerleşik komutlar |
| `kernel/src/ai.c`, `tools/anka_bridge.py` | Mark AI istemcisi (COM2) ve Mac tarafı köprü |
| `kernel/src/ui.c` | Masaüstü, üst çubuk + saat, pencere çizimi ve sürükleme |
| `kernel/src/mouse.c` | PS/2 fare (IRQ12) |
| `kernel/src/rtc.c` | CMOS gerçek zamanlı saat |
| `kernel/src/pmm.c` | Fiziksel bellek: Limine bellek haritası + bitmap, 4 KiB sayfalar |
| `kernel/src/vmm.c` | Sanal bellek: 4 seviyeli sayfa tabloları, map/unmap/translate |
| `kernel/src/heap.c` | Kernel heap: `kmalloc`/`kfree`/`krealloc`, blok birleştirme, bozulma kontrolü |
| `kernel/src/lib.c` | `memcpy`/`memset` vb. (libc yok) |
| `kernel/linker.ld` | Higher-half kernel bellek düzeni |
| `limine.conf` | Bootloader ayarı |

## Yol haritası

- [x] Limine ile boot, framebuffer, seri log
- [x] GDT + TSS + IDT, exception handler'lar (seri porta register dökümü)
- [x] Gerçek bitmap font (Türkçe destekli) + metin konsolu + `kprintf`
- [x] PIC + PIT timer + PS/2 klavye (Türkçe Q) + basit shell
- [x] Terminalden Mark (ANKA) yapay zekasıyla konuşma (seri port köprüsü)
- [x] PS/2 fare + imleç, sürüklenebilir terminal penceresi, üst çubukta saat (RTC)
- [x] Mark cevaplarında kelime kaydırma
- [x] Fiziksel/sanal bellek yönetimi, kernel heap (`mem`, `memtest` komutları)
- [ ] Gerçek pencere yöneticisi (birden fazla pencere, odak, kapatma)
- [ ] Zamanlayıcı + multitasking
- [ ] Dosya sistemi, user space, shell

## Lisanslar

Font: [Spleen](https://github.com/fcambus/spleen) © Frederic Cambus, BSD-2 (`third_party/spleen/LICENSE`).
