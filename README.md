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
make test   # otomatik testler (~1,5 dk): açılış, kabuk, betikler, diskler, ağ, ses, USB, çok çekirdek, UEFI, sızıntı
```

`make run` ile açtığın terminal de AnkaOS'a klavye gibi bağlı: orada yazdıkların (Türkçe karakterler,
ok tuşları dahil) kabuğa gider.

**Testler:** `make test` 26 testi aynı anda 3 sanal makinede çalıştırır. Her test AnkaOS'u ekransız bir
QEMU'da açar, kabuğa seri porttan komut yazar ve sonucu denetler: dosyaların elektrik kesintisinden sonra
da yerinde olması (SATA, NVMe 512/4K), FAT32 imajının Mac'te (`mtools`, `fsck.fat`) doğru okunması, ağdan
indirilen 300 KB dosyanın SHA-1'i (e1000e ve RTL8139), ses kaydındaki notanın frekansı, hub arkasındaki USB
klavyeyle yazma, ayarların kalıcılığı, `kur` ile paket kurma (bozuk dosya reddi dahil), düzenleyici ve dosya yöneticisi (seri porttan tuşlarla), 9 farklı resim dosyasının piksel piksel doğru çözülmesi, 4 çekirdekte paralellik, zamanlayıcı yarışları (4 makine aynı anda), kural çiğneyen programların sonlandırılması, UEFI açılış, kabuk sözdizimi ve betikler, cron tarihleri
(Python takvimiyle doğrulanmış) ve gerçek dakika tetiklemesi, **dayanıklılık**: program/boru/`$( )`/TCP/PNG/pencere
aç-öldür/disk yazma ve `sync`/zamanlayıcı karışık iş yükü 140 kez çalışır, fiziksel sayfa, görev ve dosya sayısı birebir aynı kalmalı (`mem ham`).
Kasıtlı bir sızıntıyla (görev ortamı serbest bırakılmadan) testin kaldığı doğrulandı; 1000 turda da değişim yok.
Sadece bazıları: `make test T="ag nvme"`; liste: `python3 tools/anka_test.py -l`; loglar: `build/test/`.

Açılınca terminalde `help` yazarak komutları görebilirsin (`echo`, `uptime`, `sleep`, `layout tr|us`, `history`, `clear`, `crash`, `reboot`...). Yukarı/aşağı ok: komut geçmişi, Ctrl+C: satırı iptal, Ctrl+L: ekranı temizle.

**Masaüstü:** Üst çubuktaki **Terminal / Sistem / Hakkında** düğmeleri uygulamaları açar; öndeki pencerenin
düğmesine tekrar basınca küçülür. Pencereler başlık çubuğundan sürüklenir, tıklanan öne gelir. Başlıktaki
düğmeler: kırmızı kapat, sarı küçült, yeşil tam ekran (terminal). Terminalden de açılabilir: `open sistem`,
`windows` açık pencereleri listeler. Üst çubukta saat Mac'in yerel saatini gösterir.

**Dosyalar:** Komutlar: `ls`, `cd`, `pwd`, `cat`, `tree`, `mkdir [-p]`, `touch`, `cp`, `rm [-r]`,
`echo metin > dosya` / `>> dosya`. Dosyalar **kalıcı**: `make run` repoda `anka-disk.img` (64 MB) disk
imajı oluşturup QEMU'ya SATA disk olarak bağlar. Değişiklikler 2 saniye içinde otomatik diske yazılır
(`sync` ile hemen); `kapat` kaydedip kapatır. İlk açılışta disk boşsa `rootfs/` içeriği (initrd) ile
biçimlendirilir. `disk` durum gösterir, `disk sifirla evet` diski sıfırlar, `make disk-reset` imajı siler.

**Kabuk sözdizimi:** boru `a | b | c`, çıktı `> dosya` / `>> dosya`, hata çıktısı `2> dosya` / `2>> dosya`,
ikisi birlikte `komut > dosya 2>&1` (ya da `komut 2>&1 | bul hata`), arka plan `komut &` (boru ve yönlendirmeyle de: `yuk 1000 | say > sonuc.txt &`). Boşluklu adlar
için tırnak: `cat "/ev/a (2)/not.txt"`, `'tek tırnak içi olduğu gibi'`, çift tırnakta `\"` kaçışı, tırnak dışında
`\ ` (ters bölü + karakter). Tırnaklı işaretler metindir: `echo "a > b"`. **Tab** komut ve dosya adını tamamlar
(birden çok seçenek varsa ortak kısmı ekler, sonra listeler; boşluklu adları kendisi kaçışlar). Satırda ←/→, Home/End
(Ctrl+A/E), Delete, Ctrl+U/Ctrl+K ile düzenleme; ↑/↓ geçmiş. Geçmiş `/ev/.kabuk_gecmis`'te kalır
(son 200 komut; boşlukla başlayan komut kaydedilmez, `history -c` siler); **Ctrl+R** geçmişte arar (yazdıkça
daralır, tekrar Ctrl+R daha eskisi, Enter çalıştırır, ok tuşları düzenlemek için satıra koyar).
**Değişkenler ve zincirler:** `A=elma; echo $A ${A}lar`, `$?` son çıkış kodu, `~` ev dizini, `set`/`unset`;
`a ; b`, `a && b` (a başarılıysa), `a || b` (a başarısızsa). `/ev/.kabukrc` açılışta satır satır çalışır.
**Ortam:** `export AD=değer` programlara geçer (`getenv`; kernel'de görev başına, çocuklar kopyalar), `A=1 program`
sadece o komuta verir; `ortam` programı listeler.
**Betikler:** `if/elif/else/fi`, `for x in …`, `while`/`until … do … done`, `break`/`continue`, `[ … ]`/`test`,
`$((i + 1))`; `kabuk betik.sh a b` ya da doğrudan `/ev/betik.sh` (ELF olmayan dosya kabukla çalışır), `$0 $1 $# $@`,
`shift`, `exit n`, `source dosya`, `kabuk -c 'komut'`, `a & b` (a arka planda), `$!` ve `wait [no]`. Tırnaksız değişkenler boşluktan kelimelere bölünür.
**Fonksiyonlar:** `selam() { echo merhaba $1; }` (ya da `function selam { …; }`), `selam dünya`; içinde `$1 $# $@`,
`return n`, `local AD=değer` (fonksiyon bitince eski değer döner), özyineleme (en fazla 32 derinlik). `set` tanımlıları
listeler, `unset -f ad` siler. Boru hattında (`echo abc | f | say`) ve arka planda (`f &`) da çalışır: ilk aşamadaysa
bu kabukta, değilse tanımları ve değişkenleri taşıyan ayrı bir kabuk sürecinde.
**Grup:** `{ echo a; echo b; } | say`, `{ …; } > dosya`, `{ …; } &` — komutlar bu kabukta çalışır (değişkenler kalır).
Boru hattının sağında da blok olabilir: `echo x | { …; }`, `cat f | while …; done | say` (alt kabukta çalışır;
içinde değişen değişkenler dışarı yansımaz).
**read:** `read [-r] [-p istem] ad soyad` standart girişten bir satır okur (son ada satırın kalanı; ad yoksa `REPLY`).
Klavyeden satır düzenleyiciyle, borudan bayt bayt okur; EOF'ta 1 döner. Örnek:
`cat /ev/liste.txt | while read ad not; do echo "$ad: $not"; done`.
**case:** `case $dosya in *.txt) …;; [0-9]*|-h) …;; *) …;; esac` (desenler: `*`, `?`, `[a-z]`, `[!x]`, `|` ile seçenek).
**Çok satırlı giriş:** terminalde yarım kalan komut (açık `if/for/while/case/{`, kapanmamış tırnak, sonda `|`, `&&`,
`||` ya da `\`) `> ` istemiyle devam eder; Ctrl+C vazgeçer. Geçmişe tek satır hâli yazılır (yukarı ok / Ctrl+R ile
geri gelir ve öyle de çalışır).
**Komut yerine koyma:** `n=$(cat x | say)`, `for f in $(ls); do …`, `"$(komut)"` (iç içe olabilir; komut kabuk
değişkenlerini görür, sondaki satır sonları atılır).
**Zamanlanmış görevler:** `zamanla ekle "*/10 9-17 * * 1-5" komut` (cron biçimi: dakika saat gün ay
haftanın-günü; `*`, `*/n`, `a-b`, `a,b`), `zamanla ekle @her 5dk komut`, `@acilis komut`. Görevler
`/sistem/zamanla.txt`'de; açılışta kernel `zamanla -d` servisini başlatır, komutlar `kabuk -c` ile çalışır,
çıktıları `/sistem/zamanla.log`'a gider (`zamanla gunluk`). `zamanla sonraki "<ifade>"` sonraki 3 zamanı gösterir.
`zamanla kapat 2` görevi silmeden durdurur, `zamanla ac 2` yeniden açar. Aynı işler **Ayarlar → Görevler**
sayfasından da yapılır: görev listesi ve sonraki çalışma zamanları, aç/kapat kutusu, sil, yeni görev ekleme
(`ayarlar gorevler` doğrudan bu sayfayı açar).

**Bildirimler:** `bildir "Toplantı 10 dakika sonra"` ekranın sağ üstünde birkaç saniye görünen bir kutu açar
(kısa bir ses de çalar; tıklayınca kapanır, klavye odağını almaz). Argümansız `bildir` son 20 bildirimi listeler.
Zamanlanmış hatırlatıcı için: `zamanla ekle "0 9 * * 1-5" bildir "Günaydın"`.

**FAT32 disk:** `make run` ikinci bir disk olarak `anka-fat.img` (64 MB FAT32, `mkfs.fat` ile; Mac'te
`brew install dosfstools mtools`) bağlar, AnkaOS onu `/fat`'e bağlar. Uzun dosya adları (Türkçe dahil) okunur
ve yazılır; Mac'ten `mdir -i anka-fat.img ::`, `mcopy -i anka-fat.img dosya ::/` ile erişilebilir. `fat`
komutu durum gösterir. Yazma bilerek sade: `/fat` altında değişiklik olunca birim baştan, geçerli bir FAT32
olarak yeniden yazılır (`fsck.fat` temiz); büyük birimlerde yavaştır ve yazma sırasında güç kesilirse birim
bozulabilir.

Disk biçimi bilerek basit: dosya sisteminin anlık görüntüsü bir **tar arşivi** olarak iki yuvadan birine
yazılır, sektör 0'daki süper blok (CRC32'li) geçerli yuvayı gösterir. Yazma yarıda kesilirse ya da görüntü
bozulursa önceki görüntüye dönülür. Görüntü Mac'te `tar -tvf` ile okunabilir.

**Kabuk:** Açılışta kernel, kullanıcı modunda çalışan `/bin/kabuk`'u başlatır (kapanır ya da çökerse
yeniden başlatır; hiç çalışamazsa kernel'in kendi shell'i devreye girer). Kabuk dosya komutlarını kendisi
yapar, programları ön planda ya da sonuna `&` koyarak arka planda çalıştırır (`jobs`), yukarı/aşağı ok ile
geçmiş, tırnaklı argümanlar (`echo "iki kelime" > dosya`). Kernel'e özgü komutlar (`mark`, `disk`,
`demo`, `open`, `mem`, `kapat`...) `kcmd` sistem çağrısıyla kernel'de çalışır.

**Oyun ve uygulamalar:** Programlar kendi penceresini açıp çizebilir (pencere sistem çağrıları; öndeki
pencere bir programınsa klavye ona gider, fare tıklama/sürükleme olayları gelir).
- `ucus`: **Anka Uçuşu** — yukarı/aşağı ok (W/S) ile ankayı yönet, mavi kıvılcımları topla, kırmızı
  meteorlardan kaç; zamanla hızlanır, rekor `/ev/ucus_rekor.txt`'de saklanır.
- `cizim`: fareyle boyama; renkler (1-8), fırça (+/-), Temizle, Kaydet (`/ev/cizim.ppm`).
- `duzenle [dosya]`: metin düzenleyici — Türkçe karakterler, satır numaraları, Ctrl+S kaydet, Ctrl+F ara
  (Enter: sonraki), Ctrl+G satıra git, **Ctrl+Z geri al / Ctrl+Y yinele**, **seçim** (fareyle sürükle, Ctrl+A
  tümü, Ctrl+B başlat + oklar), **Ctrl+C / Ctrl+X / Ctrl+V** (çok satırlı; seçim yoksa Ctrl+X satırı keser), Ctrl+Q çık.
- `dosyalar [klasör]`: dosya yöneticisi — Enter / çift tık açar (klasör, program, resim Resim'de, diğerleri
  düzenleyicide), Backspace üst klasör, Ctrl+N yeni klasör, **Ctrl+E yeniden adlandır**, **Ctrl+C / Ctrl+X /
  Ctrl+V kopyala / taşı** (klasörler içleriyle; ad çakışırsa "ad (2)"), Delete sil (onaylı). Araç çubuğunda düğmeleri de var.
- `boru [adres]`: **Börü** web tarayıcısı (üst çubukta da var) — sekmeler (Ctrl+T / Ctrl+W, Ctrl+Tab ile geçiş), adres
  çubuğu (Ctrl+L; adres, yerel `/yol.html` ya da Vikipedi'de aranacak kelimeler), geri/ileri/yenile (Backspace, Ctrl+R),
  tıklanabilir bağlantılar ve `#bölüm` atlamaları, **formlar** (kutuya tıkla ya da Tab, yaz, Enter; GET ile gönderilir:
  Vikipedi'nin kendi arama kutusu çalışır), **Ctrl+F sayfada bul** (aksan duyarsız), fare tekerleği, yönlendirme takibi, yüklerken donmaz (eski sayfa
  kaydırılabilir, ilerleme KB olarak görünür, Esc ya da X durdurur),
  UTF-8/Windows-1254, **resimler** (PNG/JPEG; görünenler önce, arka planda yüklenir, sayfa kaydırılabilir kalır).
  HTML'i betik ve CSS olmadan dizer (başlık, paragraf, liste, alıntı, pre/code, tablo satırı,
  kalın/eğik/altı çizili; menüler (`<nav>`, açılır listeler) tek paragrafa toplanır). Gösterilemeyen dosyalar (zip,
  program...) **`/ev/indirilenler`'e indirilir**. `boru -m adres` sayfayı terminale metin olarak yazar.
- `acar [-l] arşiv [hedef]`: **Açar** arşiv açıcı — zip (saklı/deflate), tar (ustar, pax ve GNU uzun adlar), tar.gz/.tgz,
  tek dosyalık .gz. Varsayılan hedef arşivin yanında aynı adlı klasör (varsa "ad (2)"); CRC32 denetlenir, `..` içeren ve
  mutlak yollar dışarı yazılmaz, 63 bayttan uzun adlar kısaltılır. Dosyalar'da arşive **Enter** açar ve klasörüne girer.
- `resim <dosya>`: resim görüntüleyici — PNG (gri/RGB/RGBA/paletli, kendi zlib açıcısıyla), **JPEG** (temel; kendi
  çözücüsü, tamsayı IDCT), BMP (24/32 bit), PPM (çözücüler `user/lib/resimcoz.c`, Börü ile ortak); +/- yakınlaştır, 0 sığdır, oklar kaydır, PgDn/PgUp klasördeki sonraki resim. Örnek: `/belgeler/resimler/gun_batimi.png`.
- `piyano`: iki oktav piyano (fare ya da a s d f g h j k l ş i / w e t y u o p).
- `cal <dosya.wav>`: WAV çalar (8/16 bit, mono/stereo, her örnekleme hızı); örnek: `cal /sistem/ses/ornek.wav`.
- `hesap`: hesap makinesi (fare ya da klavye; 6 ondalık basamak, binlik ayırıcı, taşma kontrolü).
**Ses:** Intel HDA sürücüsü; `make run` sesi Mac'in hoparlörüne verir. `ses test` kısa bir melodi çalar,
`ses 50` ana sesi ayarlar; oyunda ses efektleri var. Programlar `ses_ton()` / `ses_pcm()` ile ses çalar.
Uygulamalar üst çubuktaki **Dosyalar / Düzenle / Hesap / Çizim / Piyano / Uçuş / Ayarlar / Görevler** düğmelerinden de açılır; kabukta
`ucus &` gibi arka planda başlatılabilir.

**Ayarlar:** duvar kağıdı (anka, gece, deniz, orman, gri), ses seviyesi, klavye düzeni, saat farkı ve saatte
saniye gösterimi diske kaydedilir, yeniden açılışta korunur. **Ayarlar** uygulamasından ya da terminalden:
`ayar` (liste), `ayar duvar gece`, `ayar saat_farki +3` (gerçek bilgisayarın saati UTC tutuyorsa). Dosya:
`/sistem/ayarlar.txt` (elle de düzenlenebilir; geçersiz satırlar yok sayılır).
Ayarlar'ın **Ağ** sayfası ağ kartını, DHCP adreslerini ve trafiği gösterir, "İnterneti dene" ile example.com'a
bağlanır; Mark adresini (`/ev/mark.conf`, `adres=sunucu:port`) değiştirip "Bağlan" ile dener. API anahtarı
burada gösterilmez, dosyadaki `anahtar=` satırı olduğu gibi korunur (`ayarlar ag` doğrudan bu sayfayı açar).

**Görev Yöneticisi (`gorevler`):** çalışan görevleri işlemci yüzdesi (tek çekirdeğe göre) ve bellekle listeler,
son 60 saniyenin toplam işlemci grafiğini ve bellek kullanımını gösterir; saniyede bir yenilenir. Sütun başlığına
tıklamak sıralar. Görev adının ilk harflerini yazmak o göreve atlar; **Sonlandır** ya da Delete (iki kez) seçili
programı kapatır (kernel görevleri sonlandırılamaz), Ctrl+K kernel görevlerini gizler. Terminalde `ps` de artık
programların belleğini gösterir.

**Program kurma (`kur`):** ağdan program kurar. `kur liste` paketleri gösterir, `kur yilan` kurar,
`kur guncelle` yeni sürümleri getirir, `kur sil yilan` kaldırır. Paketler bu repodaki `paketler/` dizininden
(GitHub, HTTPS) iner; her dosyanın boyutu ve SHA-256 özeti `paketler/dizin.txt` ile doğrulanmadan kurulmaz.
Kurulanlar `/programlar`'a gider (diske kaydedilir, kabuk orada da arar). Şu an: `takvim` (resmi tatilli aylık
takvim), `yilan` (yılan oyunu), `2048` (sayı kaydırma oyunu), `mayin` (mayın tarlası). Yeni paket: kaynağı `paketler/kaynak/` altına koy, `paketler.txt`'ye ekle,
`make paketler` (ikili dosyaları ve dizini üretir), commit + push. Farklı kaynak: `kur kaynak http://...`.

**Borular ve yönlendirme:** `ls /bin | bul a`, `cat dosya | sirala | bas 5`, `ag | bul IP`,
`komut > dosya`, `komut >> dosya`, `komut < dosya`, `komut << SON` (burada belge), `komut <<< metin`.
Filtre programları: `say` (satır/kelime/bayt), `bul` (metin arar, renklendirir), `buyuk` (Türkçe kurallarıyla
büyük harf), `sirala [-r]`, `bas [n]`, `yaz dosya [-a]`, `oku dosya` (dosyayı çıktıya), `kes -d : -f 1,3` /
`kes -c 1-5` (alan/karakter seçer), `tekil [-c|-d|-u]` (art arda aynı satırlar), `degistir [-1] eski yeni`
(düz metin değiştirir). Her aşama program, fonksiyon ya da kabuk komutu olabilir (ilki bu kabukta,
sonrakiler alt kabukta). Ctrl+C tüm hattı durdurur. Betiklerde `set -e`, `set -x`, `trap 'komut' EXIT|ERR|INT`.
**Sistem panosu:** Düzenle, Börü (sayfada fareyle seç, Ctrl+C; adres/kutu/bul'da Ctrl+C / Ctrl+V), Dosyalar (ad
kutusunda Ctrl+V) ve kabuk (Ctrl+V satıra yapıştırır) aynı panoyu kullanır. `komut | tut` çıktıyı panoya koyar,
`tut kelimeler` kelimeleri, `tut` panodakini yazar, `tut -s` boşaltır.

**Programlar (user space):** `/bin` altındaki programlar ayrı bir adres alanında, kullanıcı modunda
(ring 3) çalışır ve kernel'den hizmeti sistem çağrılarıyla (`int 0x80`) ister. Hatalı bir program sistemi
değil sadece kendini çökertir; Ctrl+C ile durdurulabilir. Ağ programları (soket sistem çağrılarıyla): `getir http(s)://... [dosya]`, `hava [şehir]` (https). Örnekler: `merhaba`, `bilgi`, `sayac`,
`tahmin`, `not`, `hata oku|yaz|null|cli|syscall|sonsuz` (kasıtlı kural ihlalleri). Yeni program yazmak
için `user/programs/` altına bir `.c` dosyası ekle (`#include "anka.h"`); `make` onu `/bin`'e koyar.
Hata mesajları için `eprintf()` kullan: standart hataya gider, çıktı `|` ya da `>` ile yönlendirilmiş olsa
da ekranda görünür.

**Çok çekirdek:** QEMU 4 sanal çekirdekle (her biri ayrı Mac thread'inde, MTTCG) çalışır. Kullanıcı
programları tüm çekirdeklerde aynı anda çalışır; kernel kodu bir "büyük çekirdek kilidi" (BKL) altında
tek seferde tek çekirdekte çalışır (kesme/sistem çağrısında alınır, ring 3'e dönüşte bırakılır), böylece
tek çekirdek için yazılmış sürücüler güvende kalır. Her çekirdeğin kendi GDT/TSS'i ve boşta görevi var;
zaman dilimleri için BSP her tick'te diğerlerine IPI yollar. Denemek için:
`coklu 4 yuk 20000000` (dört kopya aynı anda; tek kopyaya göre ~3.2 kat iş), `cekirdek` (son 1 sn'de
çekirdek başına doluluk), `cekirdek test` (kernel içi paralel hesaplama). Kernel görevleri (sürücüler,
arayüz) ilk çekirdekte kalır. Ortak yapılara dokunmayan sık sistem çağrıları (zaman, pid, tuş var mı)
kilitsiz cevaplanır: dört çekirdek aynı anda çağırınca 5 kat daha hızlı (`coklu 4 yuk s 200000`).

**Multitasking:** `demo` (sakin) ve `demo yogun` (hiç uyumayan) komutları kendi görevinde çalışan sayaç
pencereleri açar; yoğun görevler CPU'yu sonuna kadar kullanırken bile terminal ve fare akıcı kalır.
`ps` görevleri ve CPU kullanımını gösterir, `kill <id>` bir görevi durdurur.

**Fare:** QEMU penceresine tıklayınca fare AnkaOS'a geçer (macOS'ta geri almak için Ctrl+Option+G).

**Ağ:** Intel e1000/e1000e sürücüsü ve sıfırdan yazılmış TCP/IP yığını (Ethernet, ARP, IPv4, ICMP, UDP,
DHCP, DNS, TCP). QEMU'nun user ağında AnkaOS açılışta DHCP ile 10.0.2.15 adresini alır; Mac'e 10.0.2.2
üzerinden, internete NAT ile çıkar. Komutlar: `ag` (durum), `ping`, `dns`, `getir http://... [dosya]`.
**HTTPS:** Kullanıcı programları [BearSSL](https://bearssl.org) (MIT) ile TLS 1.2 konuşur; sertifikalar gerçekten
doğrulanır (kök sertifikalar derlemede Mac'in `/etc/ssl/cert.pem` dosyasından üretilir, tarih RTC'den). BearSSL
ilk derlemede `vendor/`'a indirilir; SSE/AES-NI kodu kapalıdır. Rastgelelik için QEMU'da RDRAND açılır.
Sınırlamalar: TLS 1.3 yok, kernel'in kendi `getir`/`mark` komutları sadece HTTP; TCP sade (pencere ölçekleme/tıkanıklık kontrolü yok), kart kesme
yerine 1 ms'de bir yoklanıyor.

## Mark ile konuşmak (AI)

AnkaOS'un terminalinden [Mark (ANKA)](https://github.com/kaanst1) yapay zeka asistanıyla konuşulabilir:

```
anka> mark AnkaOS için bir slogan öner
anka> mark              # sohbet modu (çık / Ctrl+C ile çıkılır, /yeni geçmişi sıfırlar)
```

Nasıl çalışıyor: `mark` önce **ağ üzerinden** Mark'ın `/chat/stream` API'sine HTTP POST gönderir ve
cevabı (SSE) akış halinde gösterir. Varsayılan adres Mac'teki Mark: `10.0.2.2:8000` (Mac'te
`127.0.0.1:8000`). Farklı adres ya da API anahtarı için AnkaOS'ta `/ev/mark.conf` dosyası:
`adres=10.0.2.2:8000` ve `anahtar=...` satırları. Bu dosya sadece senin disk imajında durur, repoya girmez.
Ağdan ulaşılamazsa yedek olarak seri köprü (COM2 + Mac'te `tools/anka_bridge.py`) denenir.

```sh
make run-ai                                  # köprü + QEMU birlikte (Mark: http://127.0.0.1:8000)
make run-ai ANKA_URL=http://sunucu:8000      # farklı Mark adresi
```

## Gerçek bir bilgisayarda (USB bellekten)

`anka.iso` hem BIOS hem UEFI ile açılabilen "hibrit" bir imajdır; USB belleğe ham olarak yazılınca bilgisayar
ondan açılır. QEMU'da önce dene: `make run-uefi` (UEFI) ve `make run-usb` (ISO, USB bellek olarak takılı, UEFI).

**Gereken:** x86_64 (Intel/AMD) bir bilgisayar. Apple Silicon Mac'ler x86 işletim sistemi açamaz.

**Veri güvenliği:** AnkaOS bilgisayardaki diske, sadece disk tamamen boşsa ya da zaten bir AnkaOS diskiyse
yazar; bölüm tablosu ya da veri içeren disklere hiç dokunmaz (dosyalar o zaman kalıcı olmaz). FAT32 diskler
gerçek donanımda salt okunur bağlanır. Yine de önemli verisi olan bir bilgisayarda denemeden önce yedek al.

**USB'ye yazma (Mac):** Bu adım belleğin tamamını siler; disk numarasını iki kez kontrol et:
```sh
diskutil list                          # USB belleği bul, ör. /dev/disk4 (external, physical)
diskutil unmountDisk /dev/diskN        # N: USB belleğin numarası
sudo dd if=anka.iso of=/dev/rdiskN bs=4m status=progress
diskutil eject /dev/diskN
```
Sonra bilgisayarda açılış menüsünden (genelde F12/F8/Esc) USB'yi seç. **Secure Boot kapalı olmalı**
(Limine imzasız).

**Beklentiler (dürüstçe):** Ekran (UEFI GOP/VBE), zamanlayıcı, çok çekirdek ve bellek büyük ihtimalle
çalışır. USB klavye/fare kendi xHCI sürücüsüyle çalışır (doğrudan ya da USB 2 hub arkasında; `usb` komutu
takılı aygıtları gösterir); dizüstülerin dahili PS/2 klavyesi de çalışır. Eski (xHCI'si olmayan, ~2012
öncesi) bilgisayarlarda USB klavye sadece firmware PS/2 taklidi yaparsa çalışır. Diskler: SATA (AHCI) ve
NVMe SSD'ler (512 ya da 4096 bayt bloklu) görülür; içinde veri olan bir diske AnkaOS hiç yazmaz. Kablolu ağ:
Intel e1000/e1000e, Realtek RTL8139 ve Realtek RTL8111/8168/8169 (bugünkü masaüstülerin çoğu; QEMU bu kartı
taklit edemediği için **gerçek kartta henüz denenmedi**). Wi-Fi yok. Sorun olursa `disk` komutu
AHCI denetleyicisinin ham durumunu gösterir.

## Yapı

| Yol | Ne |
|---|---|
| `kernel/src/main.c` | Giriş noktası (`kmain`), açılış sırası |
| `kernel/src/gfx.c` | Surface (piksel tamponu) ve kırpmalı çizim: dikdörtgen, gölge, daire, blit, glif/metin |
| `kernel/src/console.c` | Terminal penceresinin metin konsolu (hücre tamponu, kaydırma, yeniden boyutlanma) |
| `kernel/src/kprintf.c` | `kprintf`, `ksnprintf`, renkli `klog_ok/warn/err` |
| `kernel/src/font.c`, `font_data.c` | Spleen 8x16 font (ASCII + Türkçe), `tools/bdf2c.py` ile üretilir |
| `kernel/src/serial.c` | COM1 seri port: log çıkışı + konsol girişi (UTF-8, ok tuşları) |
| `tools/anka_test.py` | Otomatik test paketi (`make test`) |
| `kernel/src/settings.c` | Kalıcı ayarlar (`/sistem/ayarlar.txt`, `ayar` komutu, `SYS_SETTING`) |
| `user/lib/http.c` | HTTP/HTTPS GET + SHA-256 (`getir`, `kur`, Börü ortak; `net_progress` bekleme kancası) |
| `user/lib/resimcoz.c` | Resim çözücüler: PNG, JPEG (temel), BMP, PPM; `inflate_raw` (tablolu deflate) ve `crc32` (`acar` da kullanır) |
| `user/lib/zamanlama.c` | Zamanlanmış görevler: cron ayrıştırma, sonraki zaman, görev dosyası (`zamanla` ve Ayarlar ortak) |
| `paketler/` | `kur` ile kurulan programlar: kaynak (`kaynak/`), ikili dosyalar, `dizin.txt` (`make paketler`) |
| `kernel/src/gdt.c` | GDT + TSS (double fault için ayrı IST stack) |
| `kernel/src/idt.c`, `isr.S` | IDT, kesme stub'ları, exception raporlama |
| `kernel/src/acpi.c` | ACPI: RSDP -> XSDT -> MADT (Local APIC, I/O APIC, IRQ yönlendirme istisnaları) |
| `kernel/src/irq.c` | Local APIC + I/O APIC (yoksa 8259 PIC), IRQ yönlendirme ve EOI |
| `kernel/src/smp.c` | Çok çekirdek: AP'leri zamanlayıcıya katma, tick IPI'ları, paralel iş dağıtma (`smp_run`) |
| `kernel/src/sched.c`, `switch.S` | Çok çekirdekli round-robin zamanlayıcı, büyük çekirdek kilidi (bilet kilidi), bağlam değiştirme, GUI kilidi |
| `kernel/src/timer.c` | PIT timer, 1000 Hz, `timer_sleep_ms` |
| `kernel/src/keyboard.c` | PS/2 klavye, Türkçe Q + US düzen, AltGr, Caps Lock, ok tuşları |
| `kernel/src/shell.c` | Kernel içi shell: satır düzenleme, geçmiş, yerleşik komutlar |
| `kernel/src/ai.c`, `tools/anka_bridge.py` | Mark AI istemcisi (ağ: HTTP+SSE; yedek: COM2 köprü) |
| `kernel/src/wm.c` | Pencere yöneticisi + compositor: z-sırası, kirli bölgeler, arka tampon, fare olayları |
| `kernel/src/ui.c` | Masaüstü: duvar kağıdı, üst çubuk (uygulama düğmeleri + saat), Terminal/Sistem/Hakkında |
| `kernel/src/mouse.c` | PS/2 fare (IRQ12) |
| `kernel/src/disk.c` | Blok aygıt katmanı: SATA ve NVMe disklerini tek listede toplar (512 baytlık sektörler) |
| `kernel/src/nvme.c` | NVMe sürücüsü: yönetim + G/Ç kuyrukları, PRP listeleri, 4K bloklarda oku-değiştir-yaz |
| `kernel/src/hda.c` | Ses: Intel HDA (CORB/RIRB, codec yolu bulma, DMA akışı), yazılım karıştırıcı (ton + PCM, 48 kHz) |
| `kernel/src/xhci.c` | USB: xHCI denetleyici, aygıt sayımı, hub'lar, tak-çıkar, HID klavye/fare (boot protokolü) |
| `kernel/src/rtc.c` | CMOS gerçek zamanlı saat |
| `kernel/src/pmm.c` | Fiziksel bellek: Limine bellek haritası + bitmap, 4 KiB sayfalar |
| `kernel/src/vmm.c` | Sanal bellek: 4 seviyeli sayfa tabloları, map/unmap/translate |
| `kernel/src/heap.c` | Kernel heap: `kmalloc`/`kfree`/`krealloc`, blok birleştirme, bozulma kontrolü |
| `kernel/src/vfs.c` | RAM dosya sistemi (dizin ağacı, yol çözümleme) + initrd (ustar) yükleyici |
| `kernel/src/pci.c` | PCI veri yolu taraması (`lspci`) |
| `kernel/src/ahci.c` | AHCI/SATA disk sürücüsü (DMA, sektör okuma/yazma, birden fazla disk) |
| `kernel/src/fat.c` | FAT32: okuma (LFN, UCS-2), birimi yeniden yazarak yazma, /fat bağlama |
| `kernel/src/store.c` | Kalıcılık: iki yuvalı, CRC32'li anlık görüntü (süper blok + tar) |
| `kernel/src/process.c` | ELF yükleyici, kullanıcı adres alanı, ring 3'e geçiş, program çıkışı |
| `kernel/src/handle.c` | Programların handle tablosu: TCP bağlantıları ve pipe uçları |
| `kernel/src/syscall.c` | Sistem çağrıları (`int 0x80`), kullanıcı işaretçisi doğrulama |
| `kernel/src/format.c` | printf biçimlendirici (kernel ve kullanıcı kütüphanesi ortak) |
| `kernel/src/uwin.c` | Programların pencereleri: çizim, tuş/fare/kapatma olay kuyruğu |
| `user/lib/gfx.c` | Kullanıcı tarafı pencere ve çizim (tuval, daire, metin; font kernel ile ortak) |
| `user/lib/tls.c` | TLS istemcisi: BearSSL'i TCP sistem çağrılarına bağlar |
| `user/` | Kullanıcı kütüphanesi (`anka.h`, `crt0.S`, libc, `malloc`) ve programlar |
| `user/programs/kabuk/` | Kullanıcı modundaki kabuk (açılışta başlatılır): `satir.c` düzenleme ve Tab, `ayristir.c` kelimeler/değişkenler, `komutlar.c`, `boru.c`, `betik.c` (dosyaların görevi `kabuk.h`'de). Klasördeki program tek ikiliye derlenir |
| `rootfs/` | initrd içeriği: ilk açılışta diske yazılan varsayılan dosyalar |
| `kernel/src/net/` | Ağ: `e1000.c`, `rtl8139.c`, `rtl8169.c` sürücüler (`struct nic_ops`), `net.c` Ethernet/ARP/IP/ICMP/UDP, `dhcp.c`, `dns.c`, `tcp.c` |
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
- [x] Pencere yöneticisi + compositor: çoklu pencere, odak, sürükleme, kapat/küçült/tam ekran, görev çubuğu
- [x] APIC + I/O APIC (ACPI MADT), kesintili multitasking (`ps`, `demo`, `kill`)
- [x] RAM dosya sistemi + initrd (dosya komutları, `echo >` yönlendirme)
- [x] Diske kalıcı yazma: PCI + AHCI sürücüsü, iki yuvalı anlık görüntü, otomatik sync, `kapat`
- [x] User space: ring 3, sistem çağrıları, ELF yükleyici, hata izolasyonu, `/bin` programları
- [x] Kabuk user space'te: `/bin/kabuk`, arka plan işleri, `malloc`/`sbrk`, süreç ve dosya sistem çağrıları
- [x] Kullanıcı programlarına soketler (`getir`, `hava`), pipe `|` ve yönlendirme `>`/`>>`, filtre programları
- [x] Programlar için pencereler; oyun (`ucus`) ve çizim uygulaması (`cizim`)
- [x] Uygulama geliştirmeleri: düzenleyicide geri al/yinele + seçim + pano, dosya yöneticisinde kopyala/taşı/yeniden adlandır, resim görüntüleyici (PNG/BMP/PPM)
- [x] Kalıcı ayarlar + Ayarlar uygulaması; paket yöneticisi `kur` (SHA-256 doğrulamalı, GitHub'dan HTTPS)
- [x] Otomatik test paketi (`make test`): 14 test, seri konsol girişiyle; ilk bulgusu: çok çekirdekli zamanlayıcıda yarış (düzeltildi)
- [x] Kabukta `a & b`, `$!`, `wait`; programa 1 KiB'a kadar argüman (eskiden 128 bayt)
- [x] Dayanıklılık testi: 1000 turluk karışık iş yükünde bellek/görev sızıntısı yok (`mem ham`)
- [x] Zamanlanmış görevler: `zamanla` (cron ifadeleri, `@her`, `@acilis`, açılışta servis, günlük, aç/kapat; Ayarlar'da Görevler sayfası)
- [x] Bildirimler (`bildir`; pencere yöneticisinde odak almayan üst katman)
- [x] Komut yerine koyma `$(komut)`; programlar ebeveynin çıktısını devralır
- [x] Kabuk betikleri: if/for/while/until/case, fonksiyonlar, test, `$(( ))`, argümanlar, source, `kabuk -c`
- [x] Ortam değişkenleri: kernel'de görev başına (`getenv`/`setenv`), `export`, `A=1 program`, `ortam`
- [x] Kabukta değişkenler (`$A`, `$?`, `~`), `;` `&&` `||` zincirleri, `/ev/.kabukrc`
- [x] Kabukta satır düzenleme (←/→, Home/End, Delete, Ctrl+U/K; terminalde `ESC [ n D/C` imleç hareketi)
- [x] Kabukta Tab tamamlama (komutlar, dosya yolları, tırnak içinde de)
- [x] Kalıcı kabuk geçmişi + Ctrl+R ile arama
- [x] Kabukta tırnak/kaçış ve `2>`, `2>>`, `2>&1` (kernel'de görev başına stderr, çocuklar devralır)
- [x] Standart hata (`eprintf`, borulara karışmaz); kilitsiz hızlı sistem çağrıları
- [x] Realtek ağ kartları: RTL8139 (QEMU'da test edildi), RTL8111/8168/8169 (gerçek kartta denenmedi)
- [x] Ses: Intel HDA, karıştırıcı, `ses_ton`/`ses_pcm`, `piyano`, WAV çalar (`cal`), oyunda efektler
- [x] Uygulamalar: metin düzenleyici (`duzenle`), dosya yöneticisi (`dosyalar`), hesap makinesi (`hesap`), üst çubuktan başlatma
- [x] NVMe SSD sürücüsü, ortak disk katmanı (kalıcılık ve FAT32 NVMe'de de çalışır)
- [x] USB: xHCI sürücüsü, USB klavye/fare (yazılımla tuş tekrarı), USB 2 hub'ları, tak-çıkar (`usb`)
- [x] Gerçek donanıma hazırlık: UEFI + USB'den açılış (QEMU'da test), disk koruması, AHCI başlatma
- [x] Çok çekirdek: programlar tüm çekirdeklerde (BKL, çekirdek başına GDT/TSS, tick IPI'ları), `coklu`, `yuk`
- [x] HTTPS: BearSSL ile TLS 1.2, sertifika doğrulamalı (`getir https://...`, `hava`)
- [x] Web tarayıcısı: Börü (sekmeler, adres çubuğu, geçmiş, HTML dizgisi, formlar, sayfada bul, resimler, indirme)
- [x] Arşiv açıcı: Açar (zip, tar, tar.gz, gz)
- [x] Fare tekerleği (PS/2 IntelliMouse ve USB): Börü, Düzenle, Dosyalar
- [x] FAT32 ikinci disk (/fat): uzun Türkçe adlar, Mac ile karşılıklı uyumlu
- [x] Ağ: e1000e, TCP/IP (ARP/IP/ICMP/UDP/DHCP/DNS/TCP), `ping`, `dns`, `getir`; Mark ağ üzerinden

## Lisanslar

TLS: [BearSSL](https://bearssl.org) © Thomas Pornin, MIT (derlemede indirilir, repoda yok).

Font: [Spleen](https://github.com/fcambus/spleen) © Frederic Cambus, BSD-2 (`third_party/spleen/LICENSE`).
