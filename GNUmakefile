# AnkaOS build sistemi
#   make        -> ISO üretir (anka.iso)
#   make run    -> QEMU'da çalıştırır (seri çıktı terminale düşer)
#   make test   -> otomatik testler (tools/anka_test.py)
#   make clean  -> derleme çıktılarını siler

CC      := x86_64-elf-gcc
LD      := x86_64-elf-ld
QEMU    := qemu-system-x86_64
ISO     := anka.iso
KERNEL  := build/kernel.elf

LIMINE_BRANCH := v11.x-binary

# Kalıcı disk imajı (make clean silmez; sıfırlamak için: make disk-reset)
DISK := anka-disk.img
DISK_MB := 64
# İkinci disk: FAT32 (Mac'te mtools ile okunur/yazılır: mdir -i anka-fat.img ::)
FAT_DISK := anka-fat.img

# -rtc base=localtime: üst çubuktaki saat Mac'in yerel saatini göstersin
# Disk, q35'in dahili AHCI denetleyicisinin ilk portuna (ide.0) bağlanır
# -cpu qemu64,+rdrand: TLS anahtarları için donanım rastgele sayı üreteci
# qemu-xhci + usb-kbd/usb-mouse: klavye ve fare USB üzerinden gelir (PS/2 yedekte kalır)
QEMU_FLAGS := -M q35 -m 512M -cdrom $(ISO) -boot d -rtc base=localtime -cpu qemu64,+rdrand -smp 4 -accel tcg,thread=multi \
              -drive file=$(DISK),format=raw,if=none,id=disk0 -device ide-hd,drive=disk0,bus=ide.0 \
              -drive file=$(FAT_DISK),format=raw,if=none,id=disk1 -device ide-hd,drive=disk1,bus=ide.1 \
              -device qemu-xhci,id=xhci -device usb-kbd,bus=xhci.0 -device usb-mouse,bus=xhci.0 \
              -audiodev coreaudio,id=snd0 -device intel-hda -device hda-output,audiodev=snd0

CFLAGS := -std=gnu11 -O2 -g -Wall -Wextra -pipe \
          -ffreestanding -fno-stack-protector -fno-stack-check \
          -fno-PIC -fno-lto -m64 -march=x86-64 -mabi=sysv \
          -mno-80387 -mno-mmx -mno-sse -mno-sse2 -mno-red-zone \
          -mcmodel=kernel -Ivendor/include -Ikernel/include \
          -MMD -MP   # başlık (.h) bağımlılıklarını takip et: .h değişince ilgili .c'ler yeniden derlensin

LDFLAGS := -nostdlib -static -z max-page-size=0x1000 -z noexecstack -T kernel/linker.ld

# Test için kasıtlı exception: make clean run TEST=pf  (pf = page fault, gp = general protection, de = sıfıra bölme)
ifneq ($(TEST),)
CFLAGS += -DANKA_TEST_$(TEST)
endif

SRCS := $(shell find kernel/src -name '*.c' -o -name '*.S')
OBJS := $(patsubst kernel/src/%,build/%.o,$(SRCS))
-include $(OBJS:.o=.d)
.DEFAULT_GOAL := all   # .d dosyalarındaki hedefler varsayılanı ezmesin

.PHONY: all run run-ai run-uefi run-usb run-headless test clean distclean disk-reset

all: $(ISO)

# --- Bağımlılıklar (ilk derlemede otomatik indirilir) ---
vendor/limine/limine:
	rm -rf vendor/limine
	git clone --depth=1 -b $(LIMINE_BRANCH) https://github.com/limine-bootloader/limine.git vendor/limine
	$(MAKE) -C vendor/limine

vendor/include/limine.h:
	mkdir -p vendor/include
	rm -rf vendor/limine-protocol
	git clone --depth=1 https://github.com/limine-bootloader/limine-protocol.git vendor/limine-protocol
	cp vendor/limine-protocol/include/limine.h vendor/include/limine.h

# --- Kernel ---
build/%.c.o: kernel/src/%.c vendor/include/limine.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

build/%.S.o: kernel/src/%.S
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(KERNEL): $(OBJS) kernel/linker.ld
	$(LD) $(LDFLAGS) $(OBJS) -o $@

# --- Kullanıcı programları (ring 3): user/programs/*.c -> build/bin/<ad> ---
# SSE/FPU yok: zamanlayıcı görev değişiminde FPU durumunu kaydetmiyor
USER_CFLAGS := -std=gnu11 -O2 -g -Wall -Wextra -pipe -ffreestanding -fno-stack-protector \
               -fno-pic -fno-pie -fno-lto -m64 -march=x86-64 -mno-80387 -mno-mmx -mno-sse -mno-sse2 \
               -Iuser/include -Ikernel/include -MMD -MP
USER_LIB   := build/user/crt0.o build/user/libanka.a build/user/libbearssl.a
USER_TLS_CFLAGS := $(USER_CFLAGS) -Iuser/compat -Ivendor/bearssl/inc -Ibuild/user

# --- BearSSL (TLS): ilk derlemede indirilir; SSE/AES-NI kapalı (FPU durumu kaydedilmiyor) ---
BEARSSL_CFLAGS := -std=gnu99 -O2 -pipe -ffreestanding -fno-stack-protector -fno-pic -fno-pie -fno-lto \
                  -m64 -march=x86-64 -mno-80387 -mno-mmx -mno-sse -mno-sse2 \
                  -Iuser/compat -Ivendor/bearssl/inc -Ivendor/bearssl/src \
                  -DBR_RDRAND=0 -DBR_USE_GETENTROPY=0 -DBR_USE_URANDOM=0 -DBR_USE_WIN32_RAND=0 \
                  -DBR_USE_UNIX_TIME=0 -DBR_USE_WIN32_TIME=0 -DBR_AES_X86NI=0 -DBR_SSE2=0 -DBR_POWER8=0 \
                  -DBR_64=1 -DBR_LE_UNALIGNED=1
AR := x86_64-elf-ar

vendor/bearssl/inc/bearssl.h:
	test -d vendor/bearssl || git clone --depth=1 https://www.bearssl.org/git/BearSSL vendor/bearssl

# Kaynak listesi indirmeden sonra belli olduğu için arşiv alt make ile (paralel) üretilir
BEARSSL_SRCS = $(shell find vendor/bearssl/src -name '*.c' 2>/dev/null)
BEARSSL_OBJS = $(patsubst %.c,build/bearssl/%.o,$(notdir $(BEARSSL_SRCS)))

build/user/libbearssl.a: vendor/bearssl/inc/bearssl.h
	@echo "BearSSL derleniyor..."
	$(MAKE) -j8 bearssl-lib

.PHONY: bearssl-lib
bearssl-lib: $(BEARSSL_OBJS)
	@mkdir -p build/user
	$(AR) rcs build/user/libbearssl.a $^

build/bearssl/%.o:
	@mkdir -p build/bearssl
	$(CC) $(BEARSSL_CFLAGS) -c $(filter %/$*.c,$(BEARSSL_SRCS)) -o $@

# Kök sertifikalar: Mac'in /etc/ssl/cert.pem dosyasından, BearSSL'in brssl aracıyla C koduna
vendor/bearssl/build/brssl: vendor/bearssl/inc/bearssl.h
	$(MAKE) -C vendor/bearssl build/brssl
build/user/ta.h: vendor/bearssl/build/brssl
	@mkdir -p build/user
	vendor/bearssl/build/brssl ta /etc/ssl/cert.pem > $@ 2>/dev/null

build/user/tls.o: user/lib/tls.c build/user/ta.h vendor/bearssl/inc/bearssl.h
	$(CC) $(USER_TLS_CFLAGS) -c $< -o $@
build/user/http.o: user/lib/http.c vendor/bearssl/inc/bearssl.h
	$(CC) $(USER_TLS_CFLAGS) -c $< -o $@
build/user/gfx.o: user/lib/gfx.c
	@mkdir -p build/user
	$(CC) $(USER_CFLAGS) -c $< -o $@
build/user/font.o: kernel/src/font.c          # kernel ile ortak font
	@mkdir -p build/user
	$(CC) $(USER_CFLAGS) -c $< -o $@
build/user/font_data.o: kernel/src/font_data.c
	@mkdir -p build/user
	$(CC) $(USER_CFLAGS) -c $< -o $@
build/user/resimcoz.o: user/lib/resimcoz.c
	@mkdir -p build/user
	$(CC) $(USER_CFLAGS) -c $< -o $@
build/user/zamanlama.o: user/lib/zamanlama.c user/include/zamanlama.h
	@mkdir -p build/user
	$(CC) $(USER_CFLAGS) -c $< -o $@
build/user/libanka.a: build/user/anka.o build/user/format.o build/user/tls.o build/user/http.o build/user/gfx.o build/user/font.o build/user/font_data.o build/user/zamanlama.o build/user/resimcoz.o
	$(AR) rcs $@ $^

USER_PROGS := $(patsubst user/programs/%.c,build/bin/%,$(wildcard user/programs/*.c))
# Çok dosyalı programlar: user/programs/<ad>/*.c -> build/bin/<ad> (ör. kabuk)
PROG_DIRS := $(patsubst user/programs/%/,%,$(sort $(dir $(wildcard user/programs/*/*.c))))
USER_PROGS += $(addprefix build/bin/,$(PROG_DIRS))
-include $(wildcard build/user/pd/*/*.d)
-include $(wildcard build/user/*.d)

build/user/crt0.o: user/lib/crt0.S
	@mkdir -p build/user
	$(CC) $(USER_CFLAGS) -c $< -o $@
build/user/anka.o: user/lib/anka.c
	@mkdir -p build/user
	$(CC) $(USER_CFLAGS) -c $< -o $@
build/user/format.o: kernel/src/format.c     # kernel ile ortak printf biçimlendiricisi
	@mkdir -p build/user
	$(CC) $(USER_CFLAGS) -c $< -o $@
build/user/prog_%.o: user/programs/%.c
	@mkdir -p build/user
	$(CC) $(USER_CFLAGS) -c $< -o $@
build/bin/%: build/user/prog_%.o $(USER_LIB) user/linker.ld
	@mkdir -p build/bin
	$(LD) -nostdlib -static -z max-page-size=0x1000 -z noexecstack -T user/linker.ld \
		build/user/crt0.o $< --start-group build/user/libanka.a build/user/libbearssl.a --end-group -o $@
build/user/pd/%.o: user/programs/%.c
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@
define MULTI_PROG
build/bin/$(1): $(patsubst user/programs/%.c,build/user/pd/%.o,$(wildcard user/programs/$(1)/*.c)) $$(USER_LIB) user/linker.ld
	@mkdir -p build/bin
	$$(LD) -nostdlib -static -z max-page-size=0x1000 -z noexecstack -T user/linker.ld \
		build/user/crt0.o $$(filter build/user/pd/%,$$^) --start-group build/user/libanka.a build/user/libbearssl.a --end-group -o $$@
endef
$(foreach d,$(PROG_DIRS),$(eval $(call MULTI_PROG,$(d))))

# --- Paketler (kur ile ağdan kurulan programlar): paketler/kaynak/*.c -> paketler/<ad> + dizin.txt ---
# İkili dosyalar repoya eklenir: kur onları GitHub'dan (raw.githubusercontent.com) HTTPS ile indirir.
# Debug bilgisi atılır (strip): indirme küçük olsun, aynı kaynaktan aynı dosya çıksın.
PAKETLER := $(patsubst paketler/kaynak/%.c,paketler/%,$(wildcard paketler/kaynak/*.c))
build/user/pkg_%.o: paketler/kaynak/%.c
	@mkdir -p build/user
	$(CC) $(USER_CFLAGS) -c $< -o $@
paketler/%: build/user/pkg_%.o $(USER_LIB) user/linker.ld
	$(LD) -nostdlib -static -s -z max-page-size=0x1000 -z noexecstack -T user/linker.ld \
		build/user/crt0.o $< --start-group build/user/libanka.a build/user/libbearssl.a --end-group -o $@
paketler/dizin.txt: $(PAKETLER) paketler/kaynak/paketler.txt tools/paket_dizin.py
	@python3 tools/paket_dizin.py paketler
.PHONY: paketler
paketler: paketler/dizin.txt

# --- initrd: rootfs/ klasörü ustar arşivi olarak (Limine modülü) ---
# COPYFILE_DISABLE: macOS'un ._ dosyalarını ekleme; ustar: pax başlıkları olmasın
INITRD := build/initrd.tar
$(INITRD): $(shell find rootfs -type f) $(USER_PROGS)
	@rm -rf build/initrd_root && mkdir -p build/initrd_root/bin
	cp -R rootfs/. build/initrd_root/
	cp $(USER_PROGS) build/initrd_root/bin/
	COPYFILE_DISABLE=1 tar --format=ustar --exclude .DS_Store --exclude .keep -cf $@ -C build/initrd_root .

# --- Bootable ISO (BIOS + UEFI) ---
$(ISO): $(KERNEL) $(INITRD) limine.conf vendor/limine/limine
	rm -rf build/iso_root
	mkdir -p build/iso_root/boot/limine build/iso_root/EFI/BOOT
	cp $(KERNEL) build/iso_root/boot/kernel
	cp $(INITRD) build/iso_root/boot/initrd.tar
	cp limine.conf vendor/limine/limine-bios.sys vendor/limine/limine-bios-cd.bin \
	   vendor/limine/limine-uefi-cd.bin build/iso_root/boot/limine/
	cp vendor/limine/BOOTX64.EFI vendor/limine/BOOTIA32.EFI build/iso_root/EFI/BOOT/
	xorriso -as mkisofs -R -r -J -b boot/limine/limine-bios-cd.bin \
		-no-emul-boot -boot-load-size 4 -boot-info-table -hfsplus \
		-apm-block-size 2048 --efi-boot boot/limine/limine-uefi-cd.bin \
		-efi-boot-part --efi-boot-image --protective-msdos-label \
		build/iso_root -o $(ISO) 2>/dev/null
	./vendor/limine/limine bios-install $(ISO)

run: $(ISO) $(DISK) $(FAT_DISK)
	$(QEMU) $(QEMU_FLAGS) -serial stdio

# Mark (ANKA) AI köprüsüyle çalıştırır: COM2 bir unix socket'e bağlanır,
# tools/anka_bridge.py bu socket'i Mark'ın API'sine (varsayılan http://127.0.0.1:8000) köprüler.
# Farklı adres için: make run-ai ANKA_URL=http://...
AI_SOCK := build/anka-ai.sock
AI_QEMU_FLAGS := -chardev socket,id=ai,path=$(AI_SOCK),server=on,wait=off -device isa-serial,chardev=ai
ANKA_URL ?= http://127.0.0.1:8000

run-ai: $(ISO) $(DISK) $(FAT_DISK)
	@rm -f $(AI_SOCK)
	@python3 tools/anka_bridge.py --socket $(AI_SOCK) --url $(ANKA_URL) & BRIDGE=$$!; \
	$(QEMU) $(QEMU_FLAGS) -serial stdio $(AI_QEMU_FLAGS); \
	kill $$BRIDGE 2>/dev/null; rm -f $(AI_SOCK)

# Pencere açmadan çalıştırır; ekran görüntüsü için QEMU monitor kullanılabilir.
run-headless: $(ISO) $(DISK) $(FAT_DISK)
	$(QEMU) $(QEMU_FLAGS) -serial stdio -display none

# UEFI firmware (OVMF, Homebrew QEMU ile gelir). run-usb: ISO'yu USB bellek olarak takıp UEFI ile açar
# (gerçek bir bilgisayarda USB'den açılışa en yakın test).
OVMF_CODE := $(shell brew --prefix qemu 2>/dev/null)/share/qemu/edk2-x86_64-code.fd
OVMF_VARS_SRC := $(shell brew --prefix qemu 2>/dev/null)/share/qemu/edk2-i386-vars.fd
build/ovmf-vars.fd:
	@mkdir -p build
	cp $(OVMF_VARS_SRC) $@
UEFI_FLAGS = -drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) -drive if=pflash,format=raw,file=build/ovmf-vars.fd

run-uefi: $(ISO) $(DISK) $(FAT_DISK) build/ovmf-vars.fd
	$(QEMU) $(QEMU_FLAGS) $(UEFI_FLAGS) -serial stdio

run-usb: $(ISO) $(DISK) $(FAT_DISK) build/ovmf-vars.fd
	$(QEMU) $(subst -cdrom $(ISO) -boot d,,$(QEMU_FLAGS)) $(UEFI_FLAGS) -serial stdio \
		-drive if=none,id=stick,format=raw,file=$(ISO) -device qemu-xhci -device usb-storage,drive=stick,bootindex=0

# Otomatik testler: her test AnkaOS'u ekransız bir QEMU'da açar, kabuğa seri porttan komut yazar.
#   make test                  -> tüm testler (~30 sn)
#   make test T="ag nvme"      -> sadece adı bunları içerenler;  python3 tools/anka_test.py -l : liste
test: $(ISO)
	@python3 tools/anka_test.py $(T)

$(DISK):
	dd if=/dev/zero of=$@ bs=1m count=$(DISK_MB) 2>/dev/null

$(FAT_DISK):
	@command -v mkfs.fat >/dev/null || { echo "mkfs.fat yok: brew install dosfstools"; exit 1; }
	mkfs.fat -F 32 -n ANKAFAT -C $@ 65536 >/dev/null

disk-reset:
	rm -f $(DISK) $(FAT_DISK)

clean:
	rm -rf build $(ISO)

distclean: clean
	rm -rf vendor
