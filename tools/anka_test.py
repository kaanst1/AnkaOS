#!/usr/bin/env python3
"""AnkaOS otomatik test paketi.

Her test AnkaOS'u QEMU'da (ekransız) yeni bir sanal makinede açar, kabuğa seri port üzerinden
komut yazar (kernel COM1'den gelen baytları klavye girdisi gibi işler) ve çıktıyı denetler.

  make test                      # tüm testler
  make test T="kabuk dosya"      # sadece adı bu kelimeleri içeren testler
  python3 tools/anka_test.py -l  # test listesi
  python3 tools/anka_test.py -j 2 --keep ag

Loglar build/test/<test>/ altında kalır (seri.log: tüm konsol çıktısı).
İnternet gerektiren adımlar (DNS, HTTPS) Mac'te internet yoksa atlanır.
"""
import argparse, concurrent.futures, functools, hashlib, http.server, os, re, shutil, signal
import socket, struct, subprocess, sys, threading, time, traceback

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ISO = os.path.join(ROOT, "anka.iso")
OUT = os.path.join(ROOT, "build", "test")
QEMU = "qemu-system-x86_64"
PROMPT_RE = re.compile(r"anka:[^\n]*?> $")
ANSI_RE = re.compile(r"\x1b\[[0-9;=?]*[A-Za-z]")


def brew_share(name):
    try:
        prefix = subprocess.run(["brew", "--prefix", "qemu"], capture_output=True, text=True).stdout.strip()
    except FileNotFoundError:
        prefix = "/opt/homebrew"
    return os.path.join(prefix or "/opt/homebrew", "share", "qemu", name)


class TestFail(Exception):
    pass


class Skip(Exception):
    pass


# ---------------------------------------------------------------------------------------------
# Sanal makine
# ---------------------------------------------------------------------------------------------

class VM:
    """Tek bir QEMU örneği. Seri port (COM1) bir unix soketine bağlanır; çıktı burada toplanır."""

    def __init__(self, workdir, name="vm", ahci=None, ahci2=None, nvme=None, nvme_bs=None, nic="e1000e",
                 sound=None, usb=False, usb_hub=False, uefi=False, smp=4, extra=()):
        self.dir = workdir
        self.name = name
        os.makedirs(workdir, exist_ok=True)
        self.sock = os.path.join(workdir, name + ".ser")
        self.mon_path = os.path.join(workdir, name + ".mon")
        self.log_path = os.path.join(workdir, name + ".log")
        for p in (self.sock, self.mon_path):
            if os.path.exists(p):
                os.remove(p)
        args = [QEMU, "-M", "q35", "-m", "512M", "-cpu", "qemu64,+rdrand", "-smp", str(smp),
                "-accel", "tcg,thread=multi", "-rtc", "base=localtime", "-display", "none", "-no-reboot",
                "-cdrom", ISO, "-boot", "d",
                "-chardev", f"socket,id=ser0,path={self.sock},server=on,wait=on", "-serial", "chardev:ser0",
                "-monitor", f"unix:{self.mon_path},server,nowait"]
        if uefi:
            vars_copy = os.path.join(workdir, "ovmf-vars.fd")
            shutil.copy(brew_share("edk2-i386-vars.fd"), vars_copy)
            args += ["-drive", f"if=pflash,format=raw,readonly=on,file={brew_share('edk2-x86_64-code.fd')}",
                     "-drive", f"if=pflash,format=raw,file={vars_copy}"]
        if ahci:
            args += ["-drive", f"file={ahci},format=raw,if=none,id=d0", "-device", "ide-hd,drive=d0,bus=ide.0"]
        if ahci2:
            args += ["-drive", f"file={ahci2},format=raw,if=none,id=d1", "-device", "ide-hd,drive=d1,bus=ide.1"]
        if nvme:
            dev = "nvme,serial=anka0,drive=nv0"
            if nvme_bs:
                dev += f",logical_block_size={nvme_bs},physical_block_size={nvme_bs}"
            args += ["-drive", f"file={nvme},format=raw,if=none,id=nv0", "-device", dev]
        if nic and os.environ.get("ANKA_PCAP"):      # hata ayıklama: ağ trafiğini <ad>.pcap'e yaz
            args += ["-netdev", "user,id=n0", "-device", f"{nic},netdev=n0",
                     "-object", f"filter-dump,id=d0,netdev=n0,file={os.path.join(workdir, name + '.pcap')}"]
        else:
            args += ["-nic", f"user,model={nic}"] if nic else ["-nic", "none"]
        if sound:
            args += ["-audiodev", f"wav,id=snd0,path={sound}", "-device", "intel-hda",
                     "-device", "hda-output,audiodev=snd0"]
        if usb or usb_hub:
            args += ["-device", "qemu-xhci,id=xhci"]
            if usb_hub:
                args += ["-device", "usb-hub,bus=xhci.0,port=1,id=hub1",
                         "-device", "usb-kbd,bus=xhci.0,port=1.2", "-device", "usb-mouse,bus=xhci.0,port=1.3"]
            else:
                args += ["-device", "usb-kbd,bus=xhci.0", "-device", "usb-mouse,bus=xhci.0"]
        args += list(extra)
        self.args = args
        self.buf = ""
        self.lock = threading.Lock()
        self.log = open(self.log_path, "w", encoding="utf-8")
        self.proc = subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=open(os.path.join(workdir, name + ".qemu"), "w"))
        self.ser = self._connect(self.sock)
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()
        self.mon = None

    def _connect(self, path, timeout=20):
        end = time.time() + timeout
        while time.time() < end:
            if self.proc.poll() is not None:
                raise TestFail(f"QEMU açılmadı: {open(os.path.join(self.dir, self.name + '.qemu')).read()[-500:]}")
            try:
                s = socket.socket(socket.AF_UNIX)
                s.connect(path)
                return s
            except (FileNotFoundError, ConnectionRefusedError):
                time.sleep(0.05)
        raise TestFail("QEMU seri soketine bağlanılamadı")

    def _read(self):
        dec = __import__("codecs").getincrementaldecoder("utf-8")("replace")
        while True:
            try:
                data = self.ser.recv(4096)
            except OSError:
                break
            if not data:
                break
            t = dec.decode(data).replace("\r", "")
            with self.lock:
                self.buf += t
            self.log.write(t)
            self.log.flush()

    # ---- çıktı -------------------------------------------------------------------------------
    def text(self):
        with self.lock:
            return ANSI_RE.sub("", self.buf)

    def wait_for(self, pattern, timeout=60, start=0):
        """pattern (düz metin ya da derlenmiş regex) start konumundan sonra görünene kadar bekler."""
        end = time.time() + timeout
        while True:
            t = self.text()
            if isinstance(pattern, str):
                i = t.find(pattern, start)
                if i >= 0:
                    return i
            else:
                m = pattern.search(t, start)
                if m:
                    return m.start()
            self.check_alive(t)
            if time.time() > end:
                raise TestFail(f"beklenen çıktı gelmedi ({timeout} sn): {pattern if isinstance(pattern, str) else pattern.pattern!r}"
                               + self.hang_dump())
            time.sleep(0.05)

    def hang_dump(self):
        """Takılmada (bir kez): kernel'in görev dökümü (seri Ctrl+\\: görev, durum, içindeki sistem çağrısı)
        ve ekran görüntüsü. Döküm vm.log'a da düşer."""
        if getattr(self, "_dumped", False) or self.proc.poll() is not None:
            return ""
        self._dumped = True
        try:
            n0 = len(self.text())
            self.ser.sendall(b"\x1c")
            time.sleep(1.0)
            self.screenshot("zaman_asimi")
            d = self.text()[n0:]
            i = d.find("--- gorev dokumu")
            return "\n" + d[i:i + 3000] if i >= 0 else ""
        except OSError:
            return ""

    def check_alive(self, t=None):
        t = self.text() if t is None else t
        if "*** EXCEPTION" in t or "KERNEL PANIC" in t:
            raise TestFail("kernel panic:\n" + t[t.rfind("*** EXCEPTION") - 200:][:1500])
        if self.proc.poll() is not None:
            raise TestFail(f"QEMU beklenmedik şekilde kapandı (kod {self.proc.returncode})")

    def boot(self, timeout=90):
        self.wait_for(PROMPT_RE, timeout)
        time.sleep(0.3)        # kabuk satır okumaya geçsin
        return self.text()

    # ---- giriş -------------------------------------------------------------------------------
    def send(self, s):
        # Kernel tamponu 128 tuş: parça parça yolla
        # (ESC [ ... dizileri bölünmez: kernel parçanın sonunda kalan ESC'yi tek başına Esc tuşu sayar)
        data = s.encode("utf-8")
        i = 0
        while i < len(data):
            j = min(i + 32, len(data))
            k = data.rfind(b"\x1b", i, j)
            if k > i and j < len(data) and not re.match(rb"\x1b\[[0-9;]*[A-Za-z~]", data[k:j]):
                j = k
            self.ser.sendall(data[i:j])
            i = j
            time.sleep(0.02)

    def run(self, cmd, timeout=60, ok_errors=False):
        """Komutu yazar, yeni istem gelene kadar bekler, komutun çıktısını döner."""
        start = len(self.text())
        self.send(cmd + "\r")
        # Yankılanan komut satırının sonu
        try:
            line_end = self.wait_for("\n", 10, start)
        except TestFail:
            raise TestFail(f"komut yankılanmadı: {cmd!r}")
        p = self.wait_for(PROMPT_RE, timeout, line_end)
        out = self.text()[line_end + 1:p]
        # İstemin satır başı (renk kodları silindi): çıktının sonundaki "anka:/> " öncesi
        return out

    def ctrl_c(self):
        start = len(self.text())
        self.send("\x03")
        self.wait_for(PROMPT_RE, 30, start)

    # ---- QEMU monitörü -----------------------------------------------------------------------
    def monitor(self, cmd, wait=0.3):
        if self.mon is None:
            self.mon = socket.socket(socket.AF_UNIX)
            self.mon.connect(self.mon_path)
            self.mon.settimeout(0.2)
        self.mon.sendall((cmd + "\n").encode())
        time.sleep(wait)
        try:
            while self.mon.recv(65536):
                pass
        except OSError:
            pass

    def sendkeys(self, text):
        """Metni QEMU monitörü üzerinden gerçek tuş basışı olarak yollar (USB/PS2 klavye yolu)."""
        for ch in text:
            if ch == "\n":
                k = "ret"
            elif ch == " ":
                k = "spc"
            elif ch.isdigit() or ("a" <= ch <= "z"):
                k = ch
            else:
                raise ValueError(f"sendkeys: desteklenmeyen karakter {ch!r}")
            self.monitor(f"sendkey {k}", 0.06)

    def screenshot(self, name):
        ppm = os.path.join(self.dir, name + ".ppm")
        self.monitor(f"screendump {ppm}", 1.0)
        return ppm

    def stop(self, clean=True):
        """clean: diskler senkron olsun diye 'sync' sonra QEMU 'quit'; değilse elektrik kesintisi gibi öldür."""
        if self.proc.poll() is None:
            if clean:
                try:
                    self.monitor("quit", 0.5)
                    self.proc.wait(10)
                except Exception:
                    pass
            if self.proc.poll() is None:
                self.proc.kill()
                self.proc.wait()
        for s in (self.ser, self.mon):
            try:
                s and s.close()
            except OSError:
                pass
        self.reader.join(2)
        self.log.close()


# ---------------------------------------------------------------------------------------------
# Yardımcılar
# ---------------------------------------------------------------------------------------------

def expect(cond, msg):
    if not cond:
        raise TestFail(msg)


def expect_in(needle, hay, what="çıktı"):
    if needle not in hay:
        raise TestFail(f"{what} içinde {needle!r} yok:\n{hay[-1500:]}")


def blank_disk(path, mb):
    with open(path, "wb") as f:
        f.truncate(mb * 1024 * 1024)
    return path


def fat_disk(path, mb=64, label="ANKATEST"):
    if os.path.exists(path):
        os.remove(path)
    subprocess.run(["mkfs.fat", "-F", "32", "-n", label, "-C", path, str(mb * 1024)], check=True, capture_output=True)
    return path


def mtools_read(img, path):
    r = subprocess.run(["mtype", "-i", img, "::" + path], capture_output=True)
    if r.returncode:
        raise TestFail(f"FAT imajında {path} okunamadı: {r.stderr.decode(errors='replace')}")
    return r.stdout


def online():
    try:
        socket.create_connection(("example.com", 443), 3).close()
        return True
    except OSError:
        return False


class QuietHandler(http.server.SimpleHTTPRequestHandler):
    requests = None                  # FileServer'ın istek listesi (yol + sorgu)

    def log_message(self, *a):
        pass

    def do_GET(self):
        if self.requests is not None:
            self.requests.append(self.path)
        if self.path.startswith("/yavas"):                  # yavaş sunucu: başlığı yolla, gövdeyi 6 sn sonra
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.end_headers()
            try:
                self.wfile.write(b"<p>bas")
                self.wfile.flush()
                time.sleep(6)
                self.wfile.write(b"lik</p>")
            except OSError:
                pass
            return
        super().do_GET()


class FileServer:
    """Mac'te geçici HTTP sunucusu: QEMU içinden http://10.0.2.2:<port>/ adresinden erişilir."""

    def __init__(self, root):
        self.requests = []
        handler = functools.partial(type("H", (QuietHandler,), {"requests": self.requests}), directory=root)
        self.httpd = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        self.port = self.httpd.server_address[1]
        threading.Thread(target=self.httpd.serve_forever, daemon=True).start()

    def close(self):
        self.httpd.shutdown()
        self.httpd.server_close()


def wav_analyze(path):
    """WAV verisi (başlık bitmemiş olabilir: 44. bayttan itibaren ham okur) -> (tepe genlik, baskın frekans)."""
    raw = open(path, "rb").read()
    if len(raw) < 44 + 4:
        return 0, 0, 0.0
    hdr = raw[:44]
    rate = struct.unpack_from("<I", hdr, 24)[0] or 44100
    ch = struct.unpack_from("<H", hdr, 22)[0] or 2
    data = raw[44:]
    n = len(data) // (2 * ch)
    samples = struct.unpack_from(f"<{n * ch}h", data)[::ch]
    peak = max((abs(s) for s in samples), default=0)
    # Sesli bölgenin ilk 0.1 sn'sinde sıfır geçişleri -> frekans
    first = next((i for i, s in enumerate(samples) if abs(s) > 1000), None)
    if first is None:
        return peak, 0, n / rate
    seg = samples[first:first + rate // 10]
    crossings = sum(1 for a, b in zip(seg, seg[1:]) if a < 0 <= b)
    return peak, crossings * rate / max(len(seg), 1), n / rate


# ---------------------------------------------------------------------------------------------
# Testler
# ---------------------------------------------------------------------------------------------

TESTS = []


def test(fn):
    TESTS.append(fn)
    return fn


@test
def acilis(t):
    """Açılış: tüm alt sistemler hatasız kalkar (4 çekirdek, disk, USB, ses, ağ)."""
    vm = t.vm(ahci=blank_disk(t.path("disk.img"), 64), usb=True, sound=t.path("ses.wav"))
    log = vm.boot()
    expect("[HATA]" not in log, "açılışta [HATA] satırı var:\n" + "\n".join(l for l in log.splitlines() if "[HATA]" in l))
    for s in ["Çok çekirdek: 4 işlemci", "Kernel heap hazır", "Dosya sistemi", "USB klavye", "USB fare",
              "Ses: Intel HDA", "Ağ: Intel", "Kullanıcı kabuğu başlatıldı"]:
        expect_in(s, log, "açılış logu")
    out = vm.run("cekirdek")
    expect_in("4", out, "cekirdek çıktısı")


@test
def kabuk(t):
    """Kabuk: dosya komutları, boru, yönlendirme (>, >>, 2>, 2>>, 2>&1), tırnak/kaçış, Türkçe karakter."""
    vm = t.vm(ahci=blank_disk(t.path("disk.img"), 64))
    vm.boot()
    expect_in("merhaba dünya", vm.run("echo merhaba dünya"))
    vm.run("mkdir -p /tmp/a/b")
    vm.run("echo çılgın şöför > /tmp/a/b/x.txt")
    vm.run("echo ikinci satır >> /tmp/a/b/x.txt")
    out = vm.run("cat /tmp/a/b/x.txt")
    expect_in("çılgın şöför\nikinci satır", out)
    expect_in("x.txt", vm.run("ls /tmp/a/b"))
    out = vm.run("cat /tmp/a/b/x.txt | say")
    expect_in("2 satır", out)
    out = vm.run("cat /tmp/a/b/x.txt | bul ikinci")
    expect("ikinci satır" in out and "çılgın" not in out, f"bul yanlış süzdü:\n{out}")
    vm.run("echo zeytin > /tmp/s.txt")
    vm.run("echo armut >> /tmp/s.txt")
    vm.run("echo muz >> /tmp/s.txt")
    out = vm.run("cat /tmp/s.txt | sirala")
    expect(out.index("armut") < out.index("muz") < out.index("zeytin"), f"sirala sırası yanlış:\n{out}")
    vm.run("cp /tmp/s.txt /tmp/kopya.txt")
    expect_in("zeytin", vm.run("cat /tmp/kopya.txt"))
    vm.run("rm /tmp/kopya.txt")
    expect_in("bulunamadı", vm.run("cat /tmp/kopya.txt").lower().replace("yok", "bulunamadı"))
    # stderr: hata mesajı boruya/dosyaya karışmamalı
    out = vm.run("cal /yok.wav > /tmp/e.txt")
    expect(out.strip() != "", "stderr ekrana düşmedi")
    expect(vm.run("cat /tmp/e.txt").strip() == "", "stderr dosyaya karıştı")
    out = vm.run("coklu | say")
    expect_in("Kullanım", out)
    expect_in("0 satır", out)
    # Tırnaklar ve kaçışlar: boşluklu adlar, tırnaklı işleçler metindir
    vm.run('mkdir "/ev/a (2)"')
    vm.run("echo içerik > '/ev/a (2)/not.txt'")
    expect_in("içerik", vm.run("cat /ev/a\\ \\(2\\)/not.txt"))
    expect_in("1 satır, 3 kelime", vm.run('echo "tırnak > içinde" | say'))
    expect(vm.run('echo a"b c"d').strip() == "ab cd", "kelime içi tırnak")
    expect(vm.run("echo 'tek \"çift\" içinde'").strip() == 'tek "çift" içinde', "tek tırnak")
    expect(vm.run('echo "k: \\"x\\""').strip() == 'k: "x"', "çift tırnakta kaçış")
    expect_in("kapanmamış çift tırnak", vm.run("""kabuk -c 'echo "yarım'"""))
    # Standart hata yönlendirmesi: 2>, 2>>, 2>&1
    expect(vm.run("cat /yok.txt 2> /tmp/h.txt").strip() == "", "2> ekrana yazmamalı")
    vm.run("cat /yok2.txt 2>> /tmp/h.txt")
    out = vm.run("cat /tmp/h.txt")
    expect("/yok.txt" in out and "/yok2.txt" in out, f"2> / 2>> dosyası:\n{out}")
    expect_in("1 satır", vm.run("cal /yok.wav 2>&1 | say"))
    vm.run("cal /yok.wav > /tmp/o.txt 2>&1")
    expect_in("cal:", vm.run("cat /tmp/o.txt"))
    # Tab tamamlama: dosya yolu, boşluklu ad (kaçışlanır), tırnak içi, borudan sonra komut adı, liste
    expect_in("çılgın şöför", vm.run("cat /tmp/a/b/x.t\t"))
    expect_in("içerik", vm.run("cat /ev/a\tnot\t"))
    expect_in("içerik", vm.run("cat '/ev/a (2)/n\t"))
    expect(vm.run("cat /tmp/s.txt | sir\t").split()[:3] == ["armut", "muz", "zeytin"], "boru sonrası komut tamamlama")
    start = len(vm.text())
    vm.send("ls /tmp/\t")
    vm.wait_for("s.txt", 10, start)
    shown = vm.text()[start:]
    expect("a/" in shown and "h.txt" in shown, f"Tab listesi eksik:\n{shown}")
    vm.ctrl_c()
    # Satır düzenleme: ←/→, Home/End, Delete, Backspace ortada, Ctrl+U/K, satır ortasında Tab
    L, R, HOME, END, DEL = "\x1b[D", "\x1b[C", "\x1b[H", "\x1b[F", "\x1b[3~"
    expect(vm.run("echo ab" + L * 2 + "X").strip() == "Xab", "ortaya ekleme")
    expect(vm.run("merhaba" + HOME + "echo ").strip() == "merhaba", "Home")
    expect(vm.run("echo abcd" + L * 2 + "\x7f").strip() == "acd", "ortada geri silme")
    expect(vm.run("Xecho q" + HOME + DEL).strip() == "q", "Delete")
    expect(vm.run("echo şğü" + L + "\x7f" + END + "ç").strip() == "şüç", "Türkçe karakterle düzenleme")
    expect(vm.run("yanlış\x15echo doğru").strip() == "doğru", "Ctrl+U")
    expect(vm.run("echo iyi kötü" + L * 5 + "\x0b").strip() == "iyi", "Ctrl+K")
    expect(vm.run("echo 12345" + L * 3 + R + "-").strip() == "123-45", "sağ ok")
    expect_in("3 satır", vm.run("cat /tmp/s.t | say" + L * 6 + "\t"))
    # Ctrl+C ile uzun süren programı durdur
    start = len(vm.text())
    vm.send("yuk 900000000\r")
    time.sleep(1.5)
    vm.ctrl_c()
    expect_in("> ", vm.text()[start:])


@test
def degisken(t):
    """Kabuk değişkenleri: $A ${A} $? ~, ; && || zincirleri, /ev/.kabukrc (yeniden açılışta)."""
    disk = blank_disk(t.path("disk.img"), 64)
    vm = t.vm(ahci=disk)
    vm.boot()
    def out(cmd):     # kabuğun "[x çıkış kodu n]" notları hariç
        return "\n".join(l for l in vm.run(cmd).strip().split("\n") if not re.match(r"\[.* çıkış kodu \d+\]$", l))
    expect(out("A=elma; echo $A ${A}lar") == "elma elmalar", "atama ve açma")
    expect(out("echo \"$A suyu\" '$A'") == "elma suyu $A", "tırnak içinde açma / tek tırnakta değil")
    expect(out("echo \\$A") == "$A", "kaçışlı $")
    expect(out("echo x$YOKx-$YOK-") == "x--", "tanımsız değişken boş")
    expect(out("echo $ a $5") == "$ a", "değişken olmayan $ düz kalır, boş $5 düşer")
    out("A='iki kelime'")
    expect(out("echo [$A]") == "[iki kelime]", "boşluklu değer bölünmez")
    expect(out("echo ~ ~/x") == "/ev /ev/x", "~ ev dizini")
    out("cat /yok")
    expect(out("echo $?") == "1", "$? hata sonrası 1")
    expect(out("echo $?") == "0", "$? başarı sonrası 0")
    out("olmayankomut")
    expect(out("echo $?") == "127", "$? bilinmeyen komut 127")
    expect(out("echo bir; echo iki") == "bir\niki", "; sırayla")
    expect(out("cat /yok 2> /tmp/e && echo EVET") == "", "&& başarısızsa atlar")
    expect(out("cat /yok 2> /tmp/e || echo HAYIR") == "HAYIR", "|| başarısızsa çalışır")
    expect(out("echo a && echo b || echo c") == "a\nb", "&& || zinciri")
    expect(out("cat /yok 2> /tmp/e && echo x || echo y") == "y", "&& atlanınca || çalışır")
    expect(out("echo 'a;b' \"c && d\" e\\;f") == "a;b c && d e;f", "tırnaklı işleçler metin")
    expect(out("B=1 C=2; echo $B$C") == "12", "çoklu atama")
    expect_in("B=1", vm.run("set"))
    out("unset B")
    expect(out("echo [$B]") == "[]", "unset")
    expect_in("komut yok", vm.run("; echo x"))
    # Ortam: export edilenler programlara geçer (ortam = printenv)
    expect(out("ortam X; echo $?") == "1", "tanımsız ortam değişkeni")
    expect(out("X=yerel; ortam X; echo $?") == "1", "export edilmemiş değişken programa geçmez")
    expect(out("export X=deniz; ortam X") == "deniz", "export")
    expect(out("X=göl; ortam X") == "göl", "export edilmiş değişkene atama ortamı günceller")
    expect(out("Y=geçici ortam Y") == "geçici", "A=1 program: sadece o komuta")
    expect(out("ortam Y; echo [$Y]") == "[]", "geçici değer kalıcı olmamalı")
    expect(out("X=anlık ortam X; ortam X") == "anlık\ngöl", "geçici değer eskisini geri getirir")
    expect_in("2 kelime", vm.run("export Z='iki kelime'; ortam Z | say"))
    expect_in("export EV=/ev", vm.run("export"))
    out("unset X")
    expect(out("ortam X; echo $?") == "1", "unset ortamdan da siler")
    expect(vm.run("echo $A | say; echo $A $A | say").count("1 satır") == 2, "boru + zincir")
    # .kabukrc: açılışta çalışır
    vm.run("echo 'SELAM=merhaba' > /ev/.kabukrc")
    vm.run("echo '# yorum' >> /ev/.kabukrc")
    vm.run("echo 'cd /belgeler' >> /ev/.kabukrc")
    vm.run("sync")
    vm.stop()
    vm = t.vm(ahci=disk, name="vm2")
    vm.boot()
    expect(out("echo $SELAM") == "merhaba", ".kabukrc değişkeni")
    expect(out("pwd") == "/belgeler", ".kabukrc cd")


@test
def betik(t):
    """Betikler: if/for/while, [ ], $(( )), break/continue, dosyadan betik ve argümanlar, source, Ctrl+C."""
    vm = t.vm()
    vm.boot()
    def out(cmd):
        return "\n".join(l for l in vm.run(cmd).strip().split("\n") if not re.match(r"\[.* çıkış kodu \d+\]$", l))
    expect(out("for i in 1 2 3; do echo s$i; done") == "s1\ns2\ns3", "for")
    expect(out("L='x y z'; for k in $L; do echo -$k; done") == "-x\n-y\n-z", "tırnaksız değişken kelimelere bölünür")
    expect(out("if [ -d /ev ]; then echo var; else echo yok; fi") == "var", "if/else")
    expect(out("if false; then echo a; elif true; then echo b; else echo c; fi") == "b", "elif")
    expect(out("if [ -f /yok ]; then echo a; fi; echo $?") == "0", "dal çalışmayan if 0")
    expect(out("i=0; while [ $i -lt 3 ]; do echo w$i; i=$((i+1)); done") == "w0\nw1\nw2", "while + aritmetik")
    expect(out("n=3; until [ $n -eq 0 ]; do echo u$n; n=$((n-1)); done") == "u3\nu2\nu1", "until")
    expect(out("echo $((2+3*4)) $(( (2+3)*4 )) $((7/2)) $((7%3)) $((-5+1)) $((3>2)) $((2==3))") == "14 20 3 1 -4 1 0", "aritmetik")
    expect_in("aritmetik hatası", vm.run("echo $((1/0))"))
    expect(out("for x in a b c d; do if [ $x = c ]; then break; fi; echo $x; done") == "a\nb", "break")
    expect(out("for x in 1 2 3 4; do if [ $((x % 2)) -eq 0 ]; then continue; fi; echo t$x; done") == "t1\nt3", "continue")
    expect(out("for a in 1 2; do for b in x y; do echo $a$b; done; done") == "1x\n1y\n2x\n2y", "iç içe döngü")
    expect(out('[ abc = abc ] && echo eş; [ 5 -gt 3 ] && echo büyük; [ -z "" ] && echo boş; [ ! -e /yok ] && echo yok') == "eş\nbüyük\nboş\nyok", "test / [")
    expect_in("sözdizimi hatası", vm.run("kabuk -c 'if true; then echo a'"))
    expect_in("beklenmeyen 'done'", vm.run("done"))
    # Dosyadan betik: argümanlar, yorumlar, çok satırlı yapı, exit kodu
    lines = ["#!/bin/kabuk", "# toplama betiği", 'echo "betik: $0 $# $1 $2"', "toplam=0",
             "for n in $@; do", "    toplam=$((toplam + n))   # biriktir", "done", "echo toplam $toplam",
             "if [ $toplam -gt 5 ]", "then", "    echo büyük", "fi", "exit 3"]
    vm.run("rm /ev/b.sh 2> /tmp/x")
    for l in lines:
        vm.run("echo '" + l + "' >> /ev/b.sh")
    expect(out("kabuk /ev/b.sh 1 2 3; echo kod $?") == "betik: /ev/b.sh 3 1 2\ntoplam 6\nbüyük\nkod 3", "kabuk betik.sh")
    expect(out("/ev/b.sh 4 5 | bul toplam") == "toplam 9", "betik doğrudan ve boruda")
    expect(out("kabuk -c 'echo c:$1 $#' bir iki") == "c:bir 2", "kabuk -c")
    uzun = "x" * 500                                  # satır sınırı 600 bayt; argüman sınırı eskiden 128 idi
    expect(out(f"kabuk -c 'echo {uzun} | say'").startswith("1 satır, 1 kelime, 501"), "uzun -c argümanı")
    # & ayırıcı, $!, wait
    r = out("kabuk -c 'yuk 1000 & echo önce; wait $!; echo kod $?'")
    expect(r.startswith("önce") and "asal" in r and r.endswith("kod 0"), f"a & b, wait $!:\n{r}")
    r = out("kabuk -c 'merhaba & p=$!; [ $p -gt 0 ] && echo pid-var; wait'")
    expect("pid-var" in r and "Merhaba!" in r, f"$! ve wait:\n{r}")
    expect_in("bu kabuğun programı değil", vm.run("wait 99999"))
    # Yönlendirmeli / borulu arka plan işi: beklemeden döner, wait hepsini toplar
    r = out("kabuk -c 'yuk 300 > /tmp/bg.txt & echo hemen; wait $!; echo kod $?'; cat /tmp/bg.txt")
    expect(r.startswith("hemen\nkod 0") and "asal" in r, f"komut > dosya &:\n{r}")
    r = out("kabuk -c 'echo a b c | say > /tmp/bg2.txt & wait; cat /tmp/bg2.txt'")
    expect(r.startswith("1 satır, 3 kelime"), f"kabuk komutu | program > dosya &:\n{r}")
    r = vm.run("yuk 200 | say > /tmp/bg3.txt &")
    expect_in("arka planda", r, "etkileşimli boru hattı &")
    expect_in("yuk | ...", vm.run("jobs"))
    vm.run("wait")
    expect_in("satır", vm.run("cat /tmp/bg3.txt"))
    expect_in("arka planda iş yok", vm.run("jobs"))
    expect(out("echo 2 2>&1 | say").startswith("1 satır"), "2>&1 & ayırıcı sayılmaz")
    vm.run("echo 'V=kaynak; shift' > /ev/v.sh")
    expect(out(". /ev/v.sh; echo $V") == "kaynak", "source / .")
    # $(komut)
    expect(out('echo "[$(echo merhaba)]"') == "[merhaba]", "$( )")
    expect(out("A=5; echo $(echo $A)") == "5", "$( ) kabuk değişkenini görür")
    expect(out("echo $(echo $(echo iç))") == "iç", "iç içe $( )")
    expect(out("echo $(echo a; echo b)") == "a b", "$( ) içinde ; ve satır sonları kelimelere bölünür")
    expect(out("""A="$(echo 'x  y')"; echo "[$A]" """) == "[x  y]", "çift tırnakta boşluklar korunur")
    expect_in("2 kelime", out("echo $(echo bir iki | say)"))
    expect(out("for w in $(echo p q r); do echo -$w; done") == "-p\n-q\n-r", "for ... in $( )")
    expect(out("echo $(exit 3; echo hayır)evet") == "evet", "$( ) içindeki exit kabuğu kapatmaz")
    expect(out("echo [$(cat /yok 2> /tmp/x)]") == "[]", "$( ) hata çıktısını almaz")
    expect(out("n=$(cat /belgeler/merhaba.txt | say); echo ${n}") == out("cat /belgeler/merhaba.txt | say"), "program çıktısı")
    expect(out('echo "$(cat /belgeler/merhaba.txt)" | say') == out("cat /belgeler/merhaba.txt | say"), "çok satırlı çıktı")
    # Ctrl+C döngüyü durdurur
    start = len(vm.text())
    vm.send("while true; do yuk 50000000; done\r")
    time.sleep(1.5)
    vm.ctrl_c()
    expect(out("echo sonra") == "sonra", "Ctrl+C sonrası kabuk çalışıyor")


@test
def fonksiyon(t):
    """Fonksiyonlar, case ve çok satırlı giriş: return, local, özyineleme, boru hattı, { }; desenler; "> " devam istemi."""
    vm = t.vm()
    vm.boot()
    def out(cmd):
        return "\n".join(l for l in vm.run(cmd).strip().split("\n") if not re.match(r"\[.* çıkış kodu \d+\]$", l))
    expect(out("selam() { echo merhaba $1 $#; }; selam dünya x") == "merhaba dünya 2", "fonksiyon + argümanlar")
    expect(out("selam 'iki kelime'") == "merhaba iki kelime 1", "fonksiyon sonraki satırda da tanımlı")
    expect(out("f() { return 3; echo hayır; }; f; echo kod $?") == "kod 3", "return n")
    expect(out("x=dış; g() { local x=iç; echo $x; }; g; echo $x") == "iç\ndış", "local")
    expect(out("h() { local yeni=1; }; h; echo [$yeni]") == "[]", "local önceden yoksa silinir")
    expect(out("f() { for i in 1 2 3; do if [ $i = 2 ]; then return 7; fi; echo i$i; done; echo son; }; f; echo $?")
           == "i1\n7", "döngü içinden return")
    expect(out("fak() { if [ $1 -le 1 ]; then echo 1; return; fi; local r=$(fak $(($1 - 1))); echo $(($1 * $r)); }; fak 5")
           == "120", "özyineleme ve $( ) içinde fonksiyon")
    expect(out("ok() { return 0; }; if ok; then echo evet; fi; ok && echo ve") == "evet\nve", "if / && koşulu")
    expect(out("d() { x=$(return 5; echo iç); echo dış[$x]; }; d") == "dış[]", "$( ) içindeki return dış fonksiyonu bitirmez")
    expect(out("function yaz2 { echo [$@]; }; yaz2 a b c") == "[a b c]", "function ad { }")
    expect_in("yaz2() { echo [$@]; }", vm.run("set"))
    # Boru hattında ve arka planda fonksiyonlar, { } grupları
    expect(out("selam a b | say").startswith("1 satır, 3 kelime"), "fonksiyon boru hattının ilk aşaması")
    expect(out("bh() { buyuk; }; echo abc | bh") == "ABC", "fonksiyon sonraki aşamada (alt kabuk, stdin)")
    expect(out("""ek=!; son() { echo $1$ek; }; echo x | son "a'b c" | buyuk""") == "A'B C!", "alt kabuk değişkenleri ve tırnaklı argüman")
    expect(out("bgf() { echo arka > /tmp/bg.txt; }; bgf & wait; cat /tmp/bg.txt").endswith("arka"), "fonksiyon arka planda")
    expect(out("{ echo a; echo b; } | say").startswith("2 satır"), "{ } | program")
    expect(out("{ echo x; echo y; } > /tmp/g.txt; cat /tmp/g.txt") == "x\ny", "{ } > dosya")
    expect(out("{ gv=1; }; echo $gv") == "1", "{ } bu kabukta çalışır")
    expect(out("gf() { { echo arg:$1; } | buyuk; }; gf abc") == "ARG:ABC", "grup dış fonksiyonun $1'ini görür")
    expect("arg2:q" in out("gf2() { { echo arg2:$1; } & wait; }; gf2 q").split("\n"), "alt kabuktaki (&) grup $1'i görür")
    expect(out("rf() { { return 4; }; echo hayır; }; rf; echo $?") == "4", "grup içindeki return")
    expect(".kabuk_" not in vm.run("ls /tmp"), "alt kabuk betikleri silinmedi")
    expect_in("sadece fonksiyon içinde", vm.run("return 1"))
    expect_in("'}' eksik", vm.run("kabuk -c 'k() { echo a'"))
    vm.run("unset -f selam")
    expect_in("Bilinmeyen komut", vm.run("selam"))
    expect_in("çok derin", vm.run("sonsuz() { sonsuz; }; sonsuz"))
    # case
    expect(out("for w in elma armut kiraz 12 not.txt zz; do case $w in elma|armut) echo meyve;; k*) echo k;; "
               "[0-9]*) echo sayı;; *.txt) echo metin;; *) echo diğer;; esac; done")
           == "meyve\nmeyve\nk\nsayı\nmetin\ndiğer", "case desenleri")
    expect(out("p='a*'; case abc in $p) echo eşleşti;; esac") == "eşleşti", "değişkenli desen")
    expect(out("case çay in ?ay) echo tek-harf;; esac") == "tek-harf", "? bir UTF-8 karakter")
    expect(out("case x in a) echo a;; esac; echo $?") == "0", "eşleşmeyen case 0")
    expect_in("'esac' eksik", vm.run("kabuk -c 'case x in a) echo a;;'"))
    # Dosyadan: çok satırlı fonksiyon + case
    lines = ["tur() {", "    case $1 in", "        -h|--yardım)", "            echo yardım", "            ;;",
             "        [a-z]*) echo kelime:$1 ;;", "        *)", "            echo bilinmiyor", "            return 4", "    esac", "}",
             "for a in $@; do tur $a; done", "tur 9; echo son $?"]
    vm.run("rm /ev/c.sh 2> /tmp/x")
    for l in lines:
        vm.run("echo '" + l + "' >> /ev/c.sh")
    expect(out("kabuk /ev/c.sh -h abc") == "yardım\nkelime:abc\nbilinmiyor\nson 4", "betikte fonksiyon + case")
    # Etkileşimli çok satırlı giriş: "> " devam istemi
    def multi(*lines):
        for l in lines[:-1]:
            start = len(vm.text())
            vm.send(l + "\r")
            vm.wait_for(re.compile(r"\n> $"), 10, start)
        return "\n".join(l for l in vm.run(lines[-1]).strip().split("\n")
                         if not re.match(r"\[.* çıkış kodu \d+\]$", l))
    expect(multi("for i in 1 2", "do", "  echo s$i", "done") == "s1\ns2", "çok satırlı for")
    multi("topla() {", "  echo $(($1 + $2))  # yorum", "}")
    expect(out("topla 2 3") == "5", "çok satırlı fonksiyon")
    expect(multi("case b in", "  a) echo A ;;", "  b) echo B ;;", "esac") == "B", "çok satırlı case")
    expect(multi("echo bir iki |", "say") .startswith("1 satır, 2 kelime"), "sonda | ile devam")
    expect(multi("echo 'a", "b'") == "a\nb", "tırnak içinde satır sonu")
    expect(multi("echo uzun \\", "satır") == "uzun satır", "\\ ile devam")
    hist = vm.run("history")
    expect("for i in 1 2 do echo s$i; done" not in hist and "for i in 1 2; do echo s$i; done" in hist
           and "topla() { echo $(($1 + $2)); }" in hist and "case b in a) echo A ;; b) echo B ;; esac" in hist
           and "echo bir iki | say" in hist and "echo uzun satır" in hist and "echo 'a" not in hist,
           f"çok satırlı girişin geçmişi:\n{hist}")
    expect(out("\x12for i in") == "s1\ns2", "geçmişten (Ctrl+R) tek satır hâli çalışır")
    # read ve a | while read ...
    vm.run("echo 'bir iki üç' > /tmp/r.txt; echo dört >> /tmp/r.txt")
    expect(out("cat /tmp/r.txt | while read a b; do echo [$a][$b]; done") == "[bir][iki üç]\n[dört][]", "while read a b")
    expect(out("n=0; cat /tmp/r.txt | while read s; do n=$((n+1)); echo $n:$s; done") == "1:bir iki üç\n2:dört",
           "döngü alt kabukta dıştaki değişkeni görür")
    expect(out("cat /tmp/r.txt | while read s; do echo x$s; done | say").startswith("2 satır"), "done | program")
    expect(out("echo a | { read x; read y; echo $x $?; }") == "a 1", "EOF'ta read 1 döner")
    expect(out("satirlar() { cat $1 | while read l; do echo -$l; done; }; satirlar /tmp/r.txt") == "-bir iki üç\n-dört",
           "fonksiyon içinde boru + while read")
    expect(multi("cat /tmp/r.txt | while read s", "do", "  echo +$s", "done") == "+bir iki üç\n+dört", "çok satırlı while read")
    vm.run("echo 'x\\y' > /tmp/b.txt")
    expect(out("cat /tmp/b.txt | while read -r s; do echo $s; done; cat /tmp/b.txt | while read s; do echo $s; done")
           == "x\\y\nxy", "read -r ve ters bölü")
    # Giriş yönlendirmesi: < dosya (blok kapanışında da; döngü bu kabukta çalışır)
    expect(out("n=0; while read s; do n=$((n+1)); echo $n:$s; done < /tmp/r.txt; echo toplam $n")
           == "1:bir iki üç\n2:dört\ntoplam 2", "while read ... done < dosya (bu kabukta)")
    expect(out("say < /tmp/r.txt").startswith("2 satır, 4 kelime"), "program < dosya")
    expect(out("buyuk < /tmp/r.txt | bas 1") == "BİR İKİ ÜÇ", "< dosya | program")
    expect(out("read a b < /tmp/r.txt; echo [$a][$b]") == "[bir][iki üç]", "read < dosya")
    expect(out("{ read x; read y; echo $y$x; } < /tmp/r.txt") == "dörtbir iki üç", "{ } < dosya")
    expect(out("for i in 1 2; do echo f$i; done > /tmp/f.txt; while read l; do echo -$l; done</tmp/f.txt")
           == "-f1\n-f2", "done > dosya ve done<dosya")
    expect(out("if true; then echo e; fi | buyuk") == "E", "fi | program")
    expect(out("while read s; do echo $s; done < /tmp/r.txt | say").startswith("2 satır"), "done < dosya | program")
    expect(out("lf() { while read s; do echo [$s]; done; }; lf < /tmp/f.txt") == "[f1]\n[f2]", "fonksiyon < dosya")
    expect(out("buyuk < /tmp/r.txt > /tmp/u.txt & wait; oku /tmp/u.txt").endswith("BİR İKİ ÜÇ\nDÖRT"), "< ve > arka planda; oku")
    expect_in("/tmp/yok.txt: böyle bir dosya", vm.run("say < /tmp/yok.txt"))
    expect_in("sadece boru hattının ilk", vm.run("echo a | say < /tmp/r.txt"))
    # <<< metin ve << SON belgesi
    expect(out("say <<< 'bir iki'").startswith("1 satır, 2 kelime"), "<<< metin")
    expect(out("s='x y z'; read a b <<< \"$s\"; echo [$a][$b]") == "[x][y z]", "read <<< \"$s\"")
    expect(out("cat <<< abc") == "abc", "cat girişi yönlendirmeden")
    # Borunun sonraki aşamalarında kabuk komutları (alt kabukta)
    expect(out("echo a | cat") == "a", "| cat (kabuk komutu)")
    expect(out("printf '%s\\n' b a | sirala | cat | say").startswith("2 satır"), "ortada kabuk komutu")
    expect(out("echo 3 | read yx9; echo [$yx9]") == "[]", "| read alt kabukta (sh gibi)")
    expect(out("echo q | printf '<%s>\\n' x > /tmp/p.txt; cat /tmp/p.txt") == "<x>", "| printf > dosya")
    expect_in("Bilinmeyen komut: yokkomut", vm.run("echo q | yokkomut"))
    expect(multi("A=dünya; cat << SON", "merhaba $A", "  \"t\" \\$A $((1+2))", "SON")
           == 'merhaba dünya\n  "t" $A 3', "etkileşimli << SON ($ açılır)")
    expect(multi("cat <<'S' | buyuk", "$A 'a'", "S") == "$A 'A'", "<<'S' aynen, | program")
    lines = ["n=0", "while read s; do", "  n=$((n+1))", "done <<- BITTI", "\tbir", "\tiki", "\tBITTI", "echo n=$n",
             "f() {", "  cat << E", "f:$1", "E", "}", "f 7", "cat <<A; cat <<B", "1", "A", "2", "B",
             "x=$(cat << E", "ic", "E", ")", "echo x=$x", "cat << E 2> /tmp/hd.err", "case done in", "E"]
    vm.run("rm /tmp/h.sh")
    for l in lines:
        vm.run("echo '" + l.replace("\t", "\\t") + "' >> /tmp/h.sh") if "\t" not in l else \
            vm.run("printf '\\t%s\\n' '" + l[1:] + "' >> /tmp/h.sh")
    expect(out("kabuk /tmp/h.sh") == "n=2\nf:7\n1\n2\nx=ic\ncase done in", "betikte <<- , fonksiyonda, iki belge, $( ) içinde")
    expect_in("sonlandırıcı satırı yok", vm.run("kabuk -c 'cat << SON\nabc'"))
    expect(out("echo 'a<b' \\< c") == "a<b < c", "tırnaklı/kaçışlı < metindir")
    # set -e, set -x, trap
    expect(out("kabuk -c 'set -e; echo a; false; echo b'; echo durum $?") == "a\ndurum 1", "set -e betiği durdurur")
    expect(out("kabuk -c 'set -e; if false; then echo x; fi; false || echo y; while false; do :; done; echo son'")
           == "y\nson", "set -e koşullarda durdurmaz")
    expect(out("kabuk -c 'set -e; f() { return 3; }; f; echo yok'; echo $?") == "3", "set -e fonksiyon dönüşü")
    expect(out("kabuk -c 'trap \"echo bitti \\$?\" EXIT; echo calis; exit 4'; echo $?") == "calis\nbitti 4\n4", "trap EXIT")
    expect(out("kabuk -c 'trap \"echo hata \\$?\" ERR; false; echo devam; true'") == "hata 1\ndevam", "trap ERR")
    expect(out("kabuk -c 'set -x; echo $((1+1))' 2>&1") == "+ echo 2\n2", "set -x")
    expect(out("set -e; false; echo hala; set +e; set -o | bas 1") == "hala\nerrexit  kapalı", "etkileşimli set -e kabuğu kapatmaz")
    expect(out("trap 'echo x' EXIT; trap; trap - EXIT; trap; echo bos") == "trap 'echo x' EXIT\nbos", "trap listele/kaldır")
    vm.run("trap 'echo kesildi' INT")
    start = len(vm.text())
    vm.send("while true; do :; done\r")
    time.sleep(1)
    vm.ctrl_c()
    expect_in("kesildi", vm.text()[start:])
    vm.run("trap - INT")
    expect(out("! false && echo a; ! true || echo b; if ! [ -d /yok ]; then echo c; fi; ! ! true; echo $?") == "a\nb\nc\n0", "! komut")
    expect(out("kabuk -c 'set -e; ! true; echo gecti; trap \"echo E\" ERR; f() { false; }; f; echo son'") == "gecti\nE", "set -e'de ! ve fonksiyonda tek ERR")
    expect(out("kabuk -c 'trap \"echo E\" ERR; f() { false; }; f; echo son'") == "E\nson", "fonksiyonda tek ERR")
    # kes, tekil, degistir
    expect(out("printf 'a:b:c\\nd:e:f\\nyok\\n' | kes -d : -f 1,3") == "a:c\nd:f\nyok", "kes -d -f")
    expect(out("printf 'a:b:c\\nyok\\n' | kes -s -d: -f 2-") == "b:c", "kes -s, N-")
    expect(out("echo çiçekler | kes -c 2-4,-1") == "çiçe", "kes -c (UTF-8)")
    expect(out("printf 'x\\tY\\n' | kes -f 2") == "Y", "kes sekme")
    expect_in("kes: /tmp/yok.txt", vm.run("kes -f 1 /tmp/yok.txt"))
    expect(out("printf 'b\\na\\nb\\nc\\nc\\n' | sirala | tekil") == "a\nb\nc", "tekil")
    expect(out("printf 'b\\na\\nb\\nc\\nc\\n' | sirala | tekil -c | degistir '      ' ''") == "1 a\n2 b\n2 c", "tekil -c")
    expect(out("printf 'a\\nb\\nb\\n' | tekil -d; printf 'a\\nb\\nb\\n' | tekil -u") == "b\na", "tekil -d / -u")
    expect(out("echo 'elma elma armut' | degistir elma kiraz") == "kiraz kiraz armut", "degistir")
    expect(out("echo a.b.c | degistir -1 . _") == "a_b.c", "degistir -1")
    expect(out("printf 'x\\ny\\n' > /tmp/d.txt; degistir -s y Y /tmp/d.txt; echo -a- | degistir -a +b") == "Y\n+b-", "degistir -s, dosya, - ile başlayan metin")
    # printf
    expect(out("printf '%s-%d\\n' a 5 b 6") == "a-5\nb-6", "printf biçimi tekrar kullanır")
    expect(out("printf '[%-6s|%5s]\\n' şık ab") == "[şık   |   ab]", "printf genişlik (UTF-8)")
    expect(out("printf '%05d %x %X %o %+d %.3d\\n' -42 255 255 8 3 7") == "-0042 ff FF 10 +3 007", "printf sayılar")
    expect(out("printf \"%.2s %c [%s][%s]\\n\" çiçek ürün a") == "çi ü [a][]", "printf %.Ns %c, eksik değer")
    expect(out("printf yok; echo !") == "yok!", "printf satır sonu eklemez")
    expect(out("printf '%b|%%\\n' 'a\\nb'") == "a\nb|%", "printf %b ve %%")
    expect(out("x=$(printf '%03d' 7); echo $x") == "007", "printf $( ) içinde")
    expect(out("printf '%s\\n' a b | say").startswith("2 satır"), "printf | program")
    expect_in("geçersiz sayı: abc", vm.run("printf '%d\\n' abc; echo durum $?"))
    expect_in("durum 1", vm.run("printf '%d\\n' abc; echo durum $?"))
    start = len(vm.text())
    vm.send("read -p 'Adın: ' ad soyad\r")
    vm.wait_for("Adın: ", 10, start)
    vm.send("Ada  Deniz Kaya\r")
    vm.wait_for(PROMPT_RE, 10, start)
    expect(out("echo [$ad][$soyad]") == "[Ada][Deniz Kaya]", "klavyeden read -p")
    start = len(vm.text())
    vm.send("if true\r")
    vm.wait_for(re.compile(r"\n> $"), 10, start)
    vm.ctrl_c()
    expect(out("echo sonra") == "sonra", "devam isteminde Ctrl+C")


@test
def zamanla(t):
    """Zamanlayıcı: cron ifadeleri, ekle/sil, @her, dakika tetiklemesi, @acilis ve açılışta servis."""
    disk = blank_disk(t.path("disk.img"), 64)
    vm = t.vm(ahci=disk)
    vm.boot()
    def out(cmd):
        return "\n".join(l for l in vm.run(cmd).strip().split("\n") if not re.match(r"\[.* çıkış kodu \d+\]$", l))
    # Sonraki zamanlar (gün adları Python'un takvimiyle doğrulandı)
    cases = {
        '"30 14 * * *" 2026-12-05 10:00': "05.12.2026 Ct 14:30\n06.12.2026 Pz 14:30\n07.12.2026 Pt 14:30",
        '"0 12 * * 0" 2026-12-05 10:00': "06.12.2026 Pz 12:00\n13.12.2026 Pz 12:00\n20.12.2026 Pz 12:00",
        '"0 0 29 2 *" 2026-12-05 10:00': "29.02.2028 Sa 00:00\n29.02.2032 Pz 00:00\n29.02.2036 Cu 00:00",
        '"*/15 9-17 * * 1-5" 2026-12-05 17:50': "07.12.2026 Pt 09:00\n07.12.2026 Pt 09:15\n07.12.2026 Pt 09:30",
        '"0 9 13 * 5" 2026-12-05 10:00': "11.12.2026 Cu 09:00\n13.12.2026 Pz 09:00\n18.12.2026 Cu 09:00",
        '"5,35 0-23/12 1 1 7" 2026-12-31 23:59': "01.01.2027 Cu 00:05\n01.01.2027 Cu 00:35\n01.01.2027 Cu 12:05",
    }
    for args, want in cases.items():
        got = out("zamanla sonraki " + args)
        expect(got == want, f"zamanla sonraki {args}:\n{got}\nbeklenen:\n{want}")
    expect_in("0-59 aralığında", vm.run('zamanla sonraki "61 * * * *"'))
    expect_in("geçersiz ay alanı: echo", vm.run('zamanla ekle "1 2 3" echo x'))
    expect_in("5 zaman alanı", vm.run('zamanla sonraki "1 2"'))
    expect_in("komut eksik", vm.run('zamanla ekle "1 2 3 4 5"'))
    expect_in("sn, dk, sa ya da gun", vm.run("zamanla ekle @her 5yıl echo x"))
    expect_in("Servis çalışıyor", vm.run("zamanla"))
    # Ekle / liste / sil
    vm.run('zamanla ekle "0 3 * * *" echo gece')
    vm.run("zamanla ekle @her 2sn echo tik")
    vm.run("zamanla ekle @her 2sn echo a b c '|' say")
    vm.run("zamanla ekle @her 2sn cat /yok")
    lst = vm.run("zamanla")
    expect("0 3 * * * echo gece" in lst and "sonraki:" in lst and "her 2 saniyede" in lst, f"liste:\n{lst}")
    time.sleep(8)                                   # servis saniyede bir bakar: 2 sn aralık ~3 sn'de bir
    log = vm.run("zamanla gunluk 100")
    expect(log.count("] echo tik") >= 2 and log.count("\ntik") >= 2, f"@her çalışmadı:\n{log}")
    expect_in("1 satır, 3 kelime", log)            # komut kabukla çalışır (boru)
    expect_in("cat: /yok", log)                     # hata çıktısı da günlüğe
    for _ in range(4):
        vm.run("zamanla sil 2")
    expect("tik" not in vm.run("zamanla"), "sil")
    # Gerçek dakika tetiklemesi
    vm.run('zamanla ekle "* * * * *" echo dakika $((6*7))')
    deadline = time.time() + 75
    while "\ndakika 42" not in vm.run("zamanla gunluk 100"):
        expect(time.time() < deadline, "dakika görevi 75 sn içinde çalışmadı")
        time.sleep(5)
    # @acilis: yeniden açılışta servis kendiliğinden başlar
    vm.run("zamanla sil 2")
    vm.run("zamanla ekle @acilis echo açıldı $EV")
    vm.run("sync")
    vm.stop()
    vm = t.vm(ahci=disk, name="vm2")
    vm.boot()
    time.sleep(2)
    expect_in("açıldı /ev", vm.run("zamanla gunluk"))
    expect_in("0 3 * * * echo gece", vm.run("zamanla"))
    # Kapat / aç: kapalı görev listede kalır ("#- " önekiyle), servis çalıştırmaz
    vm.run("zamanla ekle @her 1sn echo tok")
    vm.run("zamanla kapat 3")
    expect_in("#- @her 1sn echo tok", vm.run("cat /sistem/zamanla.txt"))
    time.sleep(1.5)                                 # servis değişikliği görsün
    n = vm.run("zamanla gunluk 1000").count("] echo tok")
    time.sleep(4)
    expect(vm.run("zamanla gunluk 1000").count("] echo tok") == n, "kapalı görev çalıştı")
    vm.run("zamanla ac 3")
    deadline = time.time() + 15
    while vm.run("zamanla gunluk 1000").count("] echo tok") == n:
        expect(time.time() < deadline, "yeniden açılan görev çalışmadı")
        time.sleep(1)
    vm.run("zamanla sil 3")
    vm.run("zamanla kapat 1")
    # Ayarlar > Görevler, klavyeyle: hatalı ifade reddedilir, görev eklenir, aç/kapat, iki basışla sil
    UP, DOWN, DEL, TAB = "\x1b[A", "\x1b[B", "\x1b[3~", "\t"
    start = len(vm.text())
    vm.send("ayarlar gorevler\r")
    time.sleep(1.5)
    seq = ["@her 5yıl", TAB, "echo x", "\r",              # reddedilir (birim yanlış)
           TAB, "\b" * 9, "*/5 9-17 * * 1-5", TAB, "\b" * 6, "echo mesai", "\r",
           UP * 5, "\x0b",                                # 1. görev (kapalı) -> açık
           DOWN, DEL, DEL,                                # 2. görev (@acilis) silinir
           "\x1b"]
    for k in seq:
        vm.send(k)
        time.sleep(0.3)
    vm.wait_for(PROMPT_RE, 20, start)
    f = vm.run("cat /sistem/zamanla.txt")
    expect("\n0 3 * * * echo gece" in f and "#- 0 3" not in f, f"Ayarlar aç/kapat:\n{f}")
    expect("*/5 9-17 * * 1-5 echo mesai" in f, f"Ayarlar ekle:\n{f}")
    expect("@acilis" not in f and "5yıl" not in f, f"Ayarlar sil / hatalı ifade:\n{f}")


@test
def dayaniklilik(t):
    """Dayanıklılık: aynı iş yükü 140 kez (program, boru, $( ), ortam, dosya, pencere, disk, TCP, zamanla) -> sızıntı yok."""
    www = t.path("www")
    os.makedirs(www)
    with open(os.path.join(www, "veri.bin"), "wb") as f:
        f.write(os.urandom(20000))
    srv = FileServer(www)
    try:
        vm = t.vm(ahci=blank_disk(t.path("disk.img"), 64))
        vm.boot()
        work = [
            "merhaba > /tmp/m.txt",
            "echo a b c | say | bul satır > /tmp/s.txt",
            "x=$(cat /tmp/s.txt | say)",
            "export K=$i; ortam K > /tmp/o.txt",
            "mkdir -p /tmp/d/$i; echo x > /tmp/d/$i/f; rm -r /tmp/d",
            'kabuk -c "for j in 1 2 3; do echo \\$j; done" | say > /tmp/k.txt',
            "cat /yok 2> /tmp/e.txt",
            "resim -b /belgeler/resimler/gun_batimi.png > /tmp/r.txt",
            f"getir http://10.0.2.2:{srv.port}/veri.bin > /tmp/g.txt",
            "getir http://10.0.2.2:1/yok > /tmp/g2.txt 2> /tmp/e2.txt",
            "resim /belgeler/resimler/gun_batimi.png & sleep 100 > /tmp/sl.txt; kill $! > /tmp/kl.txt; wait $!",
            "merhaba & wait $!",
            "echo a b | say | bul satır > /tmp/bgs.txt & wait $!",
            "echo $i > /ev/kalici.txt",
            "if [ $((i % 10)) -eq 0 ]; then sync; fi",
            "echo $i > /tmp/sayac.txt",
        ]
        script = ["i=0", "while [ $i -lt $1 ]; do"] + ["  " + w for w in work] + ["  i=$((i+1))", "done"]
        for k, l in enumerate(script):
            vm.run(f"echo '{l}' {'>' if k == 0 else '>>'} /tmp/yuk.sh")
        vm.run("zamanla ekle @her 1sn echo z '|' say")     # arka planda eşzamanlı başlatmalar

        def mem():
            # Saniyede bir çalışan zamanla görevine denk gelmemek için birkaç örnekten en sakini (en az görev)
            samples = []
            for _ in range(4):
                vm.run("rm /sistem/zamanla.log 2> /tmp/x")
                samples.append({k: int(v) for k, v in (kv.split("=") for kv in vm.run("mem ham").split())})
                time.sleep(0.35)
            # (diske görüntü yazan sync görevi de yazarken ~80 KiB tampon tutar: en küçük heap)
            return min(samples, key=lambda m: (m["gorev"], m["sayfa"], m["heap"]))

        def rounds(n):
            t0 = time.time()
            vm.run(f"kabuk /tmp/yuk.sh {n}", timeout=600)
            # Ölçümü yapan uzun ömürlü kabukta da arka plan boru hattı (betik kabuğu çıkınca çocukları zaten temizlenir)
            vm.run(f"j=0; while [ $j -lt {n // 3} ]; do echo a b | say | bul satır > /tmp/bgi.txt & wait $!; j=$((j+1)); done", timeout=120)
            expect(vm.run("cat /tmp/sayac.txt").strip() == str(n - 1), f"{n} tur tamamlanmadı")
            return time.time() - t0

        rounds(20)                                         # ısınma (ilk kullanımda ayrılan önbellekler)
        a = mem()
        d1 = rounds(60)
        b = mem()
        d2 = rounds(60)
        c = mem()
        t.note(f"60 tur {d1:.1f} sn / {d2:.1f} sn; sayfa {a['sayfa']}->{c['sayfa']}, heap {a['heap']}->{c['heap']} B, görev {a['gorev']}->{c['gorev']}")
        for m in (b, c):
            expect(m["heap_saglam"] == 1, "kernel heap bozuldu")
            expect(m["sayfa"] == a["sayfa"], f"fiziksel sayfa sızıntısı: {a} -> {m}")
            expect(m["gorev"] == a["gorev"], f"görev sızıntısı: {a} -> {m}")
            expect(m["dosya"] == a["dosya"], f"dosya sayısı değişti: {a} -> {m}")
            expect(abs(m["heap"] - a["heap"]) <= 4096 and abs(m["blok"] - a["blok"]) <= 8, f"heap sızıntısı: {a} -> {m}")
        expect_in("20001 bayt", vm.run("cat /tmp/g.txt | say"))
        expect_in("bağlanılamadı", vm.run("cat /tmp/e2.txt"))
        expect_in("3 satır", vm.run("cat /tmp/k.txt"))
        expect_in("durma sinyali", vm.run("cat /tmp/kl.txt"))
        expect(vm.run("cat /ev/kalici.txt").strip() == "59", "disk dosyası")
    finally:
        srv.close()


@test
def kalicilik(t):
    """Kalıcılık (AHCI/SATA): dosya ve kabuk geçmişi elektrik kesintisinden (sync sonrası) sonra yerinde; Ctrl+R."""
    disk = blank_disk(t.path("disk.img"), 64)
    vm = t.vm(ahci=disk)
    vm.boot()
    vm.run("mkdir /ev/test")
    vm.run("echo kalıcı veri 12345 > /ev/test/k.txt")
    vm.run("echo birinci")
    vm.run("echo ikinci")
    vm.run(" echo gizli")                # boşlukla başlayan komut geçmişe yazılmaz

    def keys(k):                         # tuşları yolla, istemi bekle, aradaki çıktıyı döndür
        s = len(vm.text())
        vm.send(k)
        vm.wait_for(PROMPT_RE, 20, s + 1)
        return vm.text()[s:]
    # Ctrl+R: yazdıkça arar, tekrar Ctrl+R daha eskisini bulur, Enter çalıştırır
    expect("\nbirinci\n" in keys("\x12ech\x12\r"), "Ctrl+R iki kez: echo birinci")
    # Sağ ok eşleşmeyi düzenlemek için satıra koyar
    expect("\nikinci ek\n" in keys("\x12iki\x1b[C ek\r"), "Ctrl+R + düzenleme")
    vm.run("sync")
    vm.stop(clean=False)                 # elektrik kesintisi
    vm = t.vm(ahci=disk, name="vm2")
    vm.boot()
    expect_in("kalıcı veri 12345", vm.run("cat /ev/test/k.txt"))
    h = vm.run("history")
    expect("echo ikinci ek" in h and "echo birinci" in h and "gizli" not in h, f"geçmiş korunmadı:\n{h}")
    # yukarı ok: history, cat, sync, sonra önceki açılışın "echo ikinci ek" komutu
    expect("\nikinci ek\n" in keys("\x1b[A" * 4 + "\r"), "yukarı ok önceki açılışın komutu")
    vm.run("history -c")
    expect("birinci" not in vm.run("history") and "birinci" not in vm.run("cat /ev/.kabuk_gecmis 2>&1"), "history -c")


def _nvme(t, bs):
    disk = blank_disk(t.path("nvme.img"), 32)
    vm = t.vm(nvme=disk, nvme_bs=bs)
    log = vm.boot()
    expect_in(f"NVMe: QEMU NVMe Ctrl", log)
    expect_in(f"({bs} bayt blok)", log)
    # 100 satırlık dosya: birden fazla blok
    vm.run("echo nvme başlangıç > /ev/n.txt")
    for i in range(10):
        vm.run(f"echo satır {i} abcdefghijklmnopqrstuvwxyz0123456789abcdefghijklmnopqrstuvwxyz >> /ev/n.txt")
    vm.run("sync")
    vm.stop(clean=False)
    vm = t.vm(nvme=disk, nvme_bs=bs, name="vm2")
    vm.boot()
    out = vm.run("cat /ev/n.txt")
    expect_in("nvme başlangıç", out)
    expect_in("satır 9 abcdef", out)
    expect_in("11 satır", vm.run("cat /ev/n.txt | say"))


@test
def nvme(t):
    """NVMe (512 bayt blok): kalıcılık, elektrik kesintisi sonrası okuma."""
    _nvme(t, 512)


@test
def nvme_4k(t):
    """NVMe (4096 bayt blok): okuma-değiştir-yaz yolu."""
    _nvme(t, 4096)


@test
def fat32(t):
    """FAT32: AnkaOS'un yazdığı dosya Mac'te (mtools) birebir okunur; Mac'in yazdığı AnkaOS'ta okunur."""
    img = fat_disk(t.path("fat.img"))
    src = t.path("mac.txt")
    with open(src, "w") as f:
        f.write("Mac'ten geldi\n")
    subprocess.run(["mcopy", "-i", img, src, "::/MAC.TXT"], check=True)
    vm = t.vm(ahci=blank_disk(t.path("disk.img"), 64), ahci2=img)
    log = vm.boot()
    expect_in("FAT32 disk /fat'e bağlandı", log)
    expect_in("Mac'ten geldi", vm.run("cat /fat/MAC.TXT"))
    vm.run("mkdir /fat/klasor")
    vm.run("echo AnkaOS yazdı > /fat/klasor/anka.txt")
    vm.run("sync")
    vm.stop()
    expect(mtools_read(img, "/klasor/anka.txt").decode() == "AnkaOS yazdı\n", "FAT dosyası Mac'te farklı okundu")
    r = subprocess.run(["fsck.fat", "-n", img], capture_output=True, text=True)
    expect(r.returncode == 0, f"fsck.fat FAT imajında hata buldu:\n{r.stdout}{r.stderr}")


def _network(t, nic, expect_model):
    # 300 KB rastgele dosya: indirme bütünlüğü (FAT'e yazılır, Mac'te SHA-1 karşılaştırılır)
    www = t.path("www")
    os.makedirs(www, exist_ok=True)
    blob = os.urandom(300 * 1024)
    with open(os.path.join(www, "buyuk.bin"), "wb") as f:
        f.write(blob)
    srv = FileServer(www)
    try:
        img = fat_disk(t.path("fat.img"))
        vm = t.vm(ahci=blank_disk(t.path("disk.img"), 64), ahci2=img, nic=nic)
        log = vm.boot()
        expect_in(expect_model, log)
        expect_in("10.0.2.15", vm.run("ag"))
        out = vm.run("ping 10.0.2.2 3", 30)
        expect_in("3 yanıt", out)
        out = vm.run(f"getir http://10.0.2.2:{srv.port}/buyuk.bin > /fat/buyuk.bin", 120)
        vm.run("sync")
        vm.stop()
        got = mtools_read(img, "/buyuk.bin")
        expect(len(got) == len(blob), f"indirilen boyut {len(got)}, beklenen {len(blob)}")
        expect(hashlib.sha1(got).digest() == hashlib.sha1(blob).digest(), "indirilen dosyanın SHA-1'i farklı")
    finally:
        srv.close()
    if not t.online:
        t.note("internet yok: DNS/HTTPS atlandı")
        return
    vm = t.vm(ahci=blank_disk(t.path("disk2.img"), 64), nic=nic, name="vm2")
    vm.boot()
    expect_in("->", vm.run("dns example.com", 30))
    out = vm.run("getir https://example.com/ | bul Example | say", 60)
    expect(re.search(r"[1-9]\d* satır", out), f"HTTPS sayfası alınamadı:\n{out}")


@test
def ag_e1000(t):
    """Ağ (Intel e1000e): DHCP, ping, HTTP indirme bütünlüğü (SHA-1), DNS + HTTPS."""
    _network(t, "e1000e", "Ağ: Intel")


@test
def ag_rtl8139(t):
    """Ağ (Realtek RTL8139): DHCP, ping, HTTP indirme bütünlüğü (SHA-1), DNS + HTTPS."""
    _network(t, "rtl8139", "Ağ: Realtek RTL8139")


@test
def ses(t):
    """Ses (Intel HDA): 'ses test' melodisi çalınır; QEMU'nun WAV kaydında ilk nota do5 (523 Hz)."""
    wav = t.path("ses.wav")
    vm = t.vm(ahci=blank_disk(t.path("disk.img"), 64), sound=wav)
    log = vm.boot()
    expect_in("Ses: Intel HDA", log)
    vm.run("ses 100")
    expect_in("Melodi", vm.run("ses test"))
    time.sleep(2.5)
    vm.stop()
    peak, freq, dur = wav_analyze(wav)
    t.note(f"tepe {peak}, ilk nota ~{freq:.0f} Hz, kayıt {dur:.1f} sn")
    expect(peak > 3000, f"ses kaydı sessiz (tepe genlik {peak})")
    expect(500 <= freq <= 545, f"ilk nota do5 (523 Hz) olmalıydı, ölçülen {freq:.0f} Hz")


@test
def usb(t):
    """USB (xHCI): klavye + fare hub arkasında tanınır, USB klavyeyle yazılan komut çalışır."""
    vm = t.vm(ahci=blank_disk(t.path("disk.img"), 64), usb_hub=True)
    vm.boot()
    out = vm.run("usb")
    expect_in("klavye", out)
    expect_in("fare", out)
    expect_in("hub", out.lower())
    start = len(vm.text())
    vm.sendkeys("echo usb 42\n")
    vm.wait_for("usb 42\n", 20, start)
    vm.wait_for(PROMPT_RE, 20, start)
    expect(len(re.findall(r"^usb 42$", vm.text()[start:], re.M)) == 1, "USB klavye girdisi çıktıda yok")


@test
def smp(t):
    """Çok çekirdek: 4 paralel hesaplama, tek kopyadan belirgin şekilde yavaş olmamalı (paralellik)."""
    vm = t.vm(ahci=blank_disk(t.path("disk.img"), 64))
    vm.boot()
    n = 3000000

    def ms(out):
        m = re.findall(r"(\d+) ms", out)
        expect(m, f"süre bulunamadı:\n{out}")
        return int(m[-1])

    one = ms(vm.run(f"coklu 1 yuk {n}", 120))
    four = ms(vm.run(f"coklu 4 yuk {n}", 240))
    t.note(f"1 kopya {one} ms, 4 kopya {four} ms (verim x{4 * one / max(four, 1):.1f})")
    expect(four < one * 2.5, f"4 kopya çok yavaş: {four} ms (1 kopya {one} ms) -> paralel çalışmıyor")
    # Paralel sistem çağrıları (kilitsiz hızlı yol) + stres: 16 program
    vm.run("coklu 4 yuk s 20000", 120)
    vm.run(f"coklu 16 yuk 200000", 240)
    expect_in("hâlâ ayakta", vm.run("echo hâlâ ayakta"))


@test
def zamanlayici(t):
    """Zamanlayıcı stresi: 4 makinede aynı anda kısa uykular + ağ (çok çekirdek yarışları)."""
    # Uyumaya giden görev, kilit el değiştirirken başka işlemcide uyandırılıp aynı anda iki
    # işlemcide çalışabiliyordu (v0.23'te düzeltildi; eski kernel bu testte neredeyse hep çöker).
    # Makineler aynı anda koşar: Mac'teki işlemci rekabeti zamanlamaları karıştırır, yarış çıkar.
    def one(i):
        vm = t.vm(name=f"vm{i}", keep_others=True, ahci=blank_disk(t.path(f"disk{i}.img"), 64), nic="rtl8139")
        vm.boot()
        for _ in range(3):
            expect_in("5 yanıt", vm.run("ping 10.0.2.2 5", 30))
        vm.run("coklu 8 yuk s 3000", 60)
        expect_in("sağlam", vm.run("echo sağlam"))
    with concurrent.futures.ThreadPoolExecutor(4) as ex:
        for f in [ex.submit(one, i) for i in range(4)]:
            f.result()


@test
def bildirim(t):
    """Bildirimler: sağ üstte kutu (odak almaz), kendiliğinden kapanır, geçmiş, zamanla'dan; argüman sınırı hatası."""
    try:
        from PIL import Image
    except ImportError:
        t.note("Pillow yok: ekran denetimi atlandı")
        Image = None
    vm = t.vm(ahci=blank_disk(t.path("disk.img"), 64))
    vm.boot()
    expect_in("Henüz bildirim yok", vm.run("bildir"))
    vm.run('bildir "Toplantı 10 dakika sonra"')
    time.sleep(0.5)
    def accent():              # kutunun sol şeridi: x = 1280 - 340 - 16 + 2, y = 28 + 12 + 10
        return Image.open(vm.screenshot("ekran")).convert("RGB").getpixel((926, 50))
    if Image:
        expect(accent() == (0xF4, 0x8C, 0x06), f"bildirim kutusu görünmüyor: {accent()}")
    expect_in("hâlâ terminal", vm.run("echo hâlâ terminal"))      # klavye odağı terminalde kaldı
    if Image:
        time.sleep(6)
        expect(accent() != (0xF4, 0x8C, 0x06), "bildirim 6.5 sn sonra kapanmadı")
    uzun = "uzun " * 60
    vm.run(f'bildir "{uzun}"')
    hist = vm.run("bildir")
    expect("Toplantı 10 dakika sonra" in hist and "uzun uzun" in hist, f"geçmiş:\n{hist}")
    # 16'dan fazla argüman sessizce kesilmez: hata
    out = vm.run("bildir " + " ".join(str(i) for i in range(20)))
    expect_in("çok fazla argüman", out)
    expect("0 1 2" not in vm.run("bildir"), "fazla argümanlı bildirim gösterilmemeli")
    vm.run("echo 'echo $#' > /tmp/say.sh")
    expect_in("en fazla 14", vm.run("/tmp/say.sh " + " ".join("x" * 15)))
    expect(vm.run("/tmp/say.sh " + " ".join("x" * 14)).strip() == "14", "betiğe 14 argüman")
    # zamanla'dan hatırlatıcı
    vm.run("zamanla ekle @her 1sn bildir 'zamanlı hatırlatma'")
    deadline = time.time() + 15
    while "zamanlı hatırlatma" not in vm.run("bildir"):
        expect(time.time() < deadline, "zamanla'dan bildirim gelmedi")
        time.sleep(1)
    vm.run("zamanla sil 1")


@test
def gorevler(t):
    """Görev Yöneticisi: ps'te bellek sütunu, işlemci grafiği, adı yazarak seçip Delete (iki kez) ile sonlandırma."""
    try:
        from PIL import Image
    except ImportError:
        t.note("Pillow yok: ekran denetimi atlandı")
        Image = None
    vm = t.vm()
    vm.boot()
    out = vm.run("ps")
    expect_in("BELLEK", out, "ps başlığı")
    expect(re.search(r"kabuk\s+ring3\s+\S+\s+\d+\s+\d+ KB", out), f"ps'te kabuğun belleği yok:\n{out}")
    vm.run("yuk 4000000000 &")
    start = len(vm.text())
    vm.send("gorevler\r")
    time.sleep(4)
    if Image:
        # işlemci grafiği: yeşil (06D6A0) çubuklar; yazılardaki yeşil 12 px'ten kısa
        img = Image.open(vm.screenshot("gorevler")).convert("RGB")
        px, (w, h) = img.load(), img.size
        best = 0
        for x in range(0, w, 1):
            run = 0
            for y in range(h):
                run = run + 1 if px[x, y] == (0x06, 0xD6, 0xA0) else 0
                best = max(best, run)
        expect(best >= 12, f"işlemci grafiğinde yük görünmüyor (en uzun yeşil sütun {best} px)")
    for k in ["yuk", "\x1b[3~", "\x1b[3~"]:
        vm.send(k)
        time.sleep(0.5)
    time.sleep(1)
    vm.send("\x1b")
    vm.wait_for(PROMPT_RE, 20, start)
    out = vm.run("ps")
    expect(not re.search(r"\byuk\b", out), f"yuk sonlandırılmadı:\n{out}")


@test
def ayarlar(t):
    """Ayarlar: ayar komutu, doğrulama, elle bozulmuş dosya, elektrik kesintisi; Ağ sayfasında Mark adresi ve bağlantı."""
    disk = blank_disk(t.path("disk.img"), 64)
    vm = t.vm(ahci=disk, sound=t.path("ses.wav"))
    vm.boot()
    expect_in("duvar      anka", vm.run("ayar"))
    for k, v in [("duvar", "orman"), ("ses", "35"), ("klavye", "us"), ("saat_farki", "-5:30"), ("saniye", "hayir")]:
        expect_in(f"{k} = {v}", vm.run(f"ayar {k} {v}"))
    expect_in("geçersiz", vm.run("ayar ses 300"))
    expect_in("geçersiz", vm.run("ayar saat_farki +15"))
    expect_in("geçersiz", vm.run("ayar duvar mor"))
    expect_in("diye bir ayar yok", vm.run("ayar renk mavi"))
    expect_in("ana ses 35%", vm.run("ses"))
    expect_in("US", vm.run("layout"))
    expect_in("Türkçe", vm.run("layout tr"))            # eski komut da ayarı kalıcı değiştirir
    vm.run("sync")
    vm.stop(clean=False)
    vm = t.vm(ahci=disk, name="vm2", sound=t.path("ses2.wav"))
    vm.boot()
    out = vm.run("cat /sistem/ayarlar.txt")
    for line in ["duvar=orman", "ses=35", "klavye=tr", "saat_farki=-5:30", "saniye=hayir"]:
        expect_in(line, out, "ayar dosyası")
    expect_in("ana ses 35%", vm.run("ses"))
    # Elle bozulmuş dosya: geçersiz satırlar yok sayılır, geçerliler uygulanır
    vm.run("echo ses=999 > /sistem/ayarlar.txt")
    vm.run("echo duvar=gece >> /sistem/ayarlar.txt")
    vm.run("echo çöp satır >> /sistem/ayarlar.txt")
    vm.run("sync")
    vm.stop(clean=False)
    vm = t.vm(ahci=disk, name="vm3")
    vm.boot()
    out = vm.run("ayar")
    expect_in("duvar      gece", out)
    expect_in("ses        80", out)
    # Ayarlar > Ağ: geçersiz adres reddedilir; geçerli adres kaydedilir (anahtar satırı korunur),
    # "Bağlan" (Ctrl+T) o adrese HTTP isteği yollar
    reqs = []
    srv = socket.socket()
    srv.bind(("127.0.0.1", 0))
    srv.listen(4)
    def serve():
        try:
            while True:
                c, _ = srv.accept()
                reqs.append(c.recv(1000).decode(errors="replace"))
                c.sendall(b"HTTP/1.0 404 Not Found\r\n\r\n")
                c.close()
        except OSError:
            pass
    threading.Thread(target=serve, daemon=True).start()
    try:
        vm.run("echo anahtar=gizli123 > /ev/mark.conf")
        start = len(vm.text())
        vm.send("ayarlar ag\r")
        time.sleep(1.5)
        for k in ["\b" * 20, "abc:99999\r", "\b" * 20, f"10.0.2.2:{srv.getsockname()[1]}\r", "\x14"]:
            vm.send(k)
            time.sleep(0.4)
        time.sleep(1.5)
        vm.send("\x1b")
        vm.wait_for(PROMPT_RE, 20, start)
        conf = vm.run("cat /ev/mark.conf")
        expect(f"adres=10.0.2.2:{srv.getsockname()[1]}" in conf and "anahtar=gizli123" in conf
               and "99999" not in conf, f"mark.conf:\n{conf}")
        expect(any("User-Agent: AnkaOS-Ayarlar" in r for r in reqs), f"Mark'a istek gelmedi: {reqs}")
    finally:
        srv.close()


@test
def tarayici(t):
    """Börü: HTML dizgisi (başlık, liste, varlık, pre, tablo), göreli bağlantı, yönlendirme, Windows-1254, pencere."""
    www = t.path("www")
    os.makedirs(os.path.join(www, "alt"))
    with open(os.path.join(www, "index.html"), "w", encoding="utf-8") as f:
        f.write("""<!DOCTYPE html><html><head><title>Deneme &amp; Sayfa</title>
<style>body { color: red }</style><script>var x = "<b>betikici</b>";</script></head>
<body><nav><ul><li><a href="/menu1">Menü1</a></li><li><a href="/menu2">Menü2</a></li></ul></nav>
<h1>Merhaba Dünya</h1>
<form action="/ara.html?eski=1" method="get"><input type="hidden" name="k" value="1">
<input type="text" name="q" placeholder="Ara" size="12"><input type="checkbox" name="c" checked>
<button type="submit" name="b" value="x">Git</button></form>
<p>Bu bir   <b>kalın</b> ve <i>eğik</i>
metin; &lt;etiket&gt; &#304;stanbul &ccedil; &mdash; “tırnak” café</p>
<ul><li>bir</li><li>iki <a href="alt/sayfa.html">alt sayfa</a></li></ul>
<ol><li>ilk</li><li>ikinci</li></ol>
<pre>satır 1
  girintili</pre>
<table><tr><th>Ad</th><td>Değer</td></tr></table>
<!-- yorum <b>görünmez</b> -->
<div hidden><p>saklı1</p></div><span style="display: none">saklı2 <span>iç</span></span><p>görünür</p>
<p>Son<br>satır <a href="https://ornek.com/x?a=1&amp;b=2">dış</a></p></body></html>""")
    with open(os.path.join(www, "alt", "sayfa.html"), "w", encoding="utf-8") as f:
        f.write('<title>Alt</title><p>Alt sayfa. <a href="../index.html">geri</a> <a href="/alt/">dizin</a></p>')
    with open(os.path.join(www, "alt", "index.html"), "w", encoding="utf-8") as f:
        f.write("<title>Dizin</title><h2>Dizin sayfası</h2>")
    with open(os.path.join(www, "ara.html"), "w", encoding="utf-8") as f:
        f.write("<title>Sonuç</title>" + "".join(f"<p>sonuç satırı {i}</p>" for i in range(200)))
    with open(os.path.join(www, "buyuk.bin"), "wb") as f:      # 1 MiB'lık recv sınırı: eskiden 2 MiB'ta kesiliyordu
        f.write(os.urandom(3_000_000))
    from PIL import Image
    Image.new("RGB", (160, 100), (230, 20, 20)).save(os.path.join(www, "kirmizi.jpg"), "JPEG", quality=90)
    Image.new("RGBA", (120, 80), (20, 40, 230, 255)).save(os.path.join(www, "mavi.png"))
    with open(os.path.join(www, "resimler.html"), "w", encoding="utf-8") as f:
        f.write('<title>Resimler</title><p>Önce <img src="kirmizi.jpg" width="160" height="100" alt="kırmızı"> sonra</p>'
                '<p><a href="index.html"><img src="/mavi.png" alt="mavi"></a> <img src="yok.png" alt="kayıp"></p>'
                '<p><img src="x.svg" alt="vektör"> <img src="iz.gif" width="1" height="1"></p>')
    # Arşivler (Açar): zip (deflate + saklı + klasör + kaçış denemesi), tar.gz (pax uzun ad), tar, tek .gz
    import zipfile, tarfile, gzip, io
    metin = "".join(f"{i}. satır: Açar arşiv denemesi ğüşıöç\n" for i in range(8000))
    rnd = os.urandom(150 * 1024)
    with zipfile.ZipFile(os.path.join(www, "paket.zip"), "w") as z:
        z.writestr("benioku.txt", "Merhaba arşiv\n", zipfile.ZIP_DEFLATED)
        z.writestr("klasör/iç içe/şiir.txt", metin, zipfile.ZIP_DEFLATED)
        z.writestr("klasör/rastgele.bin", rnd, zipfile.ZIP_STORED)
        z.writestr("boş/", "")
        z.writestr("../kacak.txt", "kaçmamalı", zipfile.ZIP_DEFLATED)
    uzun = "uzun_" + "a" * 120 + ".txt"
    with tarfile.open(os.path.join(www, "yedek.tar.gz"), "w:gz", format=tarfile.PAX_FORMAT) as tf:
        for name, data in ((f"yedek/{uzun}", b"uzun ad\n"), ("yedek/veri.txt", metin.encode()), ("yedek/rastgele.bin", rnd)):
            ti = tarfile.TarInfo(name); ti.size = len(data); tf.addfile(ti, io.BytesIO(data))
    with tarfile.open(os.path.join(www, "duz.tar"), "w", format=tarfile.GNU_FORMAT) as tf:
        ti = tarfile.TarInfo("a/b.txt"); ti.size = 3; tf.addfile(ti, io.BytesIO(b"abc"))
    with open(os.path.join(www, "tek.txt.gz"), "wb") as f:
        f.write(gzip.compress(metin.encode()))
    with open(os.path.join(www, "bozuk.zip"), "wb") as f:
        zb = open(os.path.join(www, "paket.zip"), "rb").read()
        i = zb.index(b"rastgele.bin") + 12 + 30 + 5000                     # saklı verinin ortası
        f.write(zb[:i] + bytes([zb[i] ^ 0xFF]) + zb[i + 1:])
    with open(os.path.join(www, "eski.html"), "wb") as f:
        f.write("<p>Türkçe şğıİ eski kodlama</p>".encode("cp1254"))
    srv = FileServer(www)
    try:
        vm = t.vm()
        vm.boot()
        base = f"http://10.0.2.2:{srv.port}"
        out = vm.run(f"boru -m {base}/index.html", 30)
        expect_in("Başlık: Deneme & Sayfa", out)
        expect_in("Merhaba Dünya", out)
        expect_in("Menü1[1] | Menü2[2]", out)                   # menü tek satır
        expect_in("[Ara_________] Git", out)
        expect_in(f"Form 1: GET {base}/ara.html?eski=1\n   gizli k=1\n   kutu q=\n   gizli c=on\n   düğme b=x", out)
        expect_in("Bu bir kalın ve eğik metin; <etiket> İstanbul ç - \"tırnak\" cafe", out)
        expect("betikici" not in out and "görünmez" not in out and "color" not in out and "saklı" not in out,
               f"betik/stil/yorum/gizli öğe görünmemeli:\n{out}")
        expect_in("görünür", out)
        expect_in("iki alt sayfa[3]", out)
        expect_in("1. ilk", out)
        expect_in("2. ikinci", out)
        expect_in("satır 1\n  girintili", out)              # pre: girinti korunur
        expect_in("Ad   Değer", out)
        expect_in("Son\n", out)
        expect_in(f"[3] {base}/alt/sayfa.html", out)
        expect_in("[4] https://ornek.com/x?a=1&b=2", out)
        out = vm.run(f"boru -m {base}/alt/sayfa.html", 30)
        expect_in(f"[1] {base}/index.html", out)
        expect_in(f"[2] {base}/alt/", out)
        out = vm.run(f"boru -m {base}/alt", 30)          # 301 -> /alt/
        expect_in(f"Adres: {base}/alt/", out)
        expect_in("Dizin sayfası", out)
        expect_in("3000000 bayt", vm.run(f"getir {base}/buyuk.bin /tmp/buyuk", 60))
        # Sistem panosu: tut ve kabukta Ctrl+V
        vm.run("echo merhaba pano | tut")
        expect_in("merhaba pano", vm.run("tut"))
        vm.run("tut echo yapıştırıldı")
        start = len(vm.text())
        vm.send("\x16\r")
        vm.wait_for(re.compile(r"\nyapıştırıldı"), 10, start)
        vm.wait_for(PROMPT_RE, 10, start)
        out = vm.run(f"boru -m {base}/resimler.html", 30)
        expect(re.search(r"Önce \[kırmızı\] {10,}sonra", out), f"resim kutusu 160 px yer kaplamalı:\n{out}")
        expect_in("[mavi][1] [kayıp]", out)
        expect_in("[vektör]", out)
        # Açar + Börü indirme: gösterilemeyen dosya /ev/indirilenler'e kaydedilir
        out = vm.run(f"boru -m {base}/paket.zip", 30)
        expect_in("İndirildi", out)
        expect_in("/ev/indirilenler/paket.zip", out)
        out = vm.run("acar /ev/indirilenler/paket.zip", 30, ok_errors=True)
        expect_in("açıldı: 3 dosya, 1 klasör", out)
        expect_in("atlandı (güvensiz yol): ../kacak.txt", out)
        expect_in("Merhaba arşiv", vm.run("oku /ev/indirilenler/paket/benioku.txt"))
        expect_in(f"8000 satır, {len(metin.split())} kelime, {len(metin)} karakter ({len(metin.encode())} bayt)",
                  vm.run("oku '/ev/indirilenler/paket/klasör/iç içe/şiir.txt' | say"))
        expect_in("153600 bayt", vm.run("oku /ev/indirilenler/paket/klasör/rastgele.bin | say"))
        expect("kacak" not in vm.run("ls /ev/indirilenler"), "../ girdisi dışarı yazıldı")
        expect_in("paket (2)", vm.run("acar /ev/indirilenler/paket.zip", 30, ok_errors=True))
        vm.run(f"getir {base}/yedek.tar.gz /ev/yedek.tar.gz", 30)
        expect_in("3 dosya", vm.run("acar -l /ev/yedek.tar.gz", 30))
        expect_in("açıldı: 3 dosya", vm.run("acar /ev/yedek.tar.gz /ev/y", 30))
        expect_in("uzun ad", vm.run(f"oku /ev/y/yedek/{uzun[:58]}~.txt"))
        expect_in(f"({len(metin.encode())} bayt)", vm.run("oku /ev/y/yedek/veri.txt | say"))
        vm.run(f"getir {base}/duz.tar /ev/duz.tar", 30)
        vm.run("acar /ev/duz.tar", 30)
        expect_in("abc", vm.run("oku /ev/duz/a/b.txt"))
        vm.run(f"getir {base}/tek.txt.gz /ev/tek.txt.gz", 30)
        expect_in("açıldı: 1 dosya", vm.run("acar /ev/tek.txt.gz", 30))
        expect_in(f"({len(metin.encode())} bayt)", vm.run("oku /ev/tek.txt | say"))
        vm.run(f"getir {base}/bozuk.zip /ev/bozuk.zip", 30)
        out = vm.run("acar /ev/bozuk.zip; echo kod=$?", 30, ok_errors=True)
        expect_in("CRC hatası: klasör/rastgele.bin", out)
        expect_in("kod=1", out)
        expect_in("Türkçe şğıİ eski kodlama", vm.run(f"boru -m {base}/eski.html", 30))
        expect_in("Bu siteye ulaşılamıyor", vm.run("boru -m http://10.0.2.2:1/", 30))
        expect_in("Börü", vm.run("boru -m boru:yeni", 30))
        # Pencere: sayfayı açar, başlık sekmede
        from PIL import Image
        vm.run(f"boru {base}/index.html &")
        time.sleep(3)
        img = Image.open(vm.screenshot("boru")).convert("RGB")
        white = sum(1 for p in img.get_flattened_data() if p == (255, 255, 255))
        expect(white > 300000, f"tarayıcı sayfası görünmüyor ({white} beyaz piksel)")
        # Form: Tab ile kutuya geç, yaz, Enter -> GET /ara.html?k=1&q=anka+os&c=on (sorgu eylemdekinin yerine)
        vm.monitor("sendkey tab", 0.3)
        vm.sendkeys("anka os\n")
        time.sleep(3)
        expect(any(r.startswith("/ara.html?k=1&q=anka+os&c=on") for r in srv.requests), f"form gönderilmedi: {srv.requests}")
        # Yüklerken pencere donmaz: yavaş sayfa açılırken Esc yüklemeyi durdurur, eski sayfa kalır
        # (seri girdi öndeki pencereye gider: adres çubuğuna oradan yazılır)
        start = len(vm.text())
        vm.send("\x0c")
        time.sleep(0.3)
        vm.send(f"{base}/yavas\n")
        time.sleep(2)
        vm.monitor("sendkey esc", 0.3)
        vm.wait_for(re.compile(r"boru: durduruldu: \S*/yavas"), 10, start)
        time.sleep(0.5)
        # Tekerlek: form sonucu uzun bir sayfa
        before = vm.screenshot("tekerlek0")
        # İmleç açılıştan beri ekranın ortasında = sayfanın üstünde (QEMU'nun PS/2 kuyruğu 16 bayt: büyük
        # mouse_move'ların artığı sonraki harekete eklendiği için imleci hiç oynatmıyoruz)
        for _ in range(3):
            vm.monitor("mouse_move 0 0 -1", 0.2)               # tekerlek aşağı
        time.sleep(1)
        after = vm.screenshot("tekerlek1")
        a = Image.open(before).convert("L").crop((170, 160, 1180, 700)).tobytes()
        b = Image.open(after).convert("L").crop((170, 160, 1180, 700)).tobytes()
        expect(a != b, "fare tekerleği sayfayı kaydırmadı")
        # Resimler: JPEG (boyutlu) ve PNG (boyutsuz: gelince sayfa yeniden dizilir) arka planda yüklenir
        vm.send("\x0c")
        time.sleep(0.3)
        vm.send(f"{base}/resimler.html\n")
        time.sleep(5)
        px = list(Image.open(vm.screenshot("resimler")).convert("RGB").get_flattened_data())
        red = sum(1 for p in px if p[0] > 200 and p[1] < 60 and p[2] < 60)
        blue = sum(1 for p in px if p[2] > 200 and p[0] < 60 and p[1] < 80)
        expect(15000 <= red <= 16500, f"JPEG görünmüyor ({red} kırmızı piksel, 16000 beklenirdi)")
        expect(9000 <= blue <= 9800, f"PNG görünmüyor ({blue} mavi piksel, 9600 beklenirdi)")
        expect(any(r.startswith("/yok.png") for r in srv.requests), "kayıp resim istenmedi")
        expect(not any(".svg" in r or ".gif" in r for r in srv.requests), f"SVG / iz pikseli istenmemeliydi: {srv.requests}")
        # Pano: Börü'de adresi kopyala (Ctrl+L, Ctrl+C), pencereyi kapat, kabukta tut ile oku
        vm.send("\x0c")
        time.sleep(0.3)
        vm.send("\x03")
        time.sleep(0.3)
        vm.monitor("sendkey ctrl-w", 0.5)
        time.sleep(1)
        expect_in(f"{base}/resimler.html", vm.run("tut"))
    finally:
        srv.close()


@test
def kur(t):
    """Paket yöneticisi: yerel kaynaktan kur/çalıştır/güncelle/sil; bozuk dosya ve sistem programı reddedilir."""
    www = t.path("www")
    shutil.copytree(os.path.join(ROOT, "paketler"), www, ignore=shutil.ignore_patterns("kaynak"))
    srv = FileServer(www)
    try:
        disk = blank_disk(t.path("disk.img"), 64)
        vm = t.vm(ahci=disk)
        vm.boot()
        expect_in(f"10.0.2.2:{srv.port}", vm.run(f"kur kaynak http://10.0.2.2:{srv.port}"))
        out = vm.run("kur liste", 30)
        expect_in("takvim", out)
        expect_in("yilan", out)
        expect_in("2048", out)
        out = vm.run("kur takvim yilan 2048", 60)
        expect(out.count("SHA-256 doğrulandı") == 3, f"üç paket kurulmalıydı:\n{out}")
        out = vm.run("2048 -d")
        expect_in("kurallar tamam", out, "2048 kuralları")
        expect_in("SHA-256 doğrulandı", vm.run("kur mayin", 60))
        out = vm.run("mayin -d")
        expect_in("kurallar tamam", out, "mayın kuralları")
        # Pencere: boşlukla ortadaki kare açılır (ilk tık güvenli: en az 9 kare açık renkte)
        vm.run("mayin &")
        time.sleep(1.5)
        vm.sendkeys(" ")
        time.sleep(1.0)
        from PIL import Image
        img = Image.open(vm.screenshot("mayin")).convert("RGB")
        opened = sum(1 for p in img.getdata() if p == (0x1C, 0x1E, 0x2C))
        expect(opened > 9 * 24 * 24, f"mayın penceresinde açılmış kare yok ({opened} piksel)")
        vm.sendkeys("2")                 # orta: pencere 16x16 tahtayla yeniden açılır
        time.sleep(1.0)
        vm.screenshot("mayin2")
        vm.monitor("sendkey esc", 0.5)
        out = vm.run("takvim 5 2026")
        expect_in("Mayıs 2026", out)
        expect_in("19 Atatürk'ü Anma", out)
        expect_in("            1  2  3\n 4  5  6  7  8  9 10\n", out, "takvim (1 Mayıs 2026 cuma)")
        expect_in("zaten kurulu", vm.run("kur takvim", 30))
        expect_in("sistem programı", vm.run("kur sil getir"))
        expect_in("geçersiz paket adı", vm.run("kur ../bin/kabuk", 30))
        # Kaynakta bozulmuş dosya: SHA-256 tutmaz, kurulmaz; eski sürüm yerinde kalır
        with open(os.path.join(www, "takvim"), "r+b") as f:
            f.seek(200)
            f.write(b"\x00\x01\x02\x03")
        lines = open(os.path.join(www, "dizin.txt"), encoding="utf-8").read().replace("takvim|1.0|", "takvim|1.1|")
        open(os.path.join(www, "dizin.txt"), "w", encoding="utf-8").write(lines)
        out = vm.run("kur guncelle", 60)
        expect_in("SHA-256 özeti tutmuyor", out)
        expect_in("Mayıs 2026", vm.run("takvim 5 2026"))
        expect_in("güncellenebilir", vm.run("kur liste", 30))
        # Kalıcılık: kurulan program yeniden açılışta da var
        vm.run("sync")
        vm.stop(clean=False)
        vm = t.vm(ahci=disk, name="vm2")
        vm.boot()
        expect_in("Ocak 2027", vm.run("takvim 1 2027"))
        expect_in("yilan kaldırıldı", vm.run("kur sil yilan"))
        expect_in("bilinmeyen komut", vm.run("yilan").lower())
        expect_in("yilan kurulu değil", vm.run("kur sil yilan"))
        # Gerçek kaynak: GitHub'dan HTTPS (internet varsa)
        if t.online:
            vm.run("kur kaynak varsayilan")
            out = vm.run("kur yilan", 90)
            expect_in("SHA-256 doğrulandı", out, "GitHub'dan kurulum")
        else:
            t.note("internet yok: GitHub'dan kurulum atlandı")
    finally:
        srv.close()


@test
def duzenle(t):
    """Düzenle: seç/kopyala/yapıştır, geri al/yinele, satır kes, Ctrl+B seçimi; Ctrl+C programı kapatmaz."""
    vm = t.vm(ahci=blank_disk(t.path("disk.img"), 64))
    vm.boot()
    PGDN, PGUP, END, HOME, RIGHT = "\x1b[6~", "\x1b[5~", "\x1b[F", "\x1b[H", "\x1b[C"
    SEL_ALL, COPY, CUT, PASTE, UNDO, REDO, SAVE, QUIT, MARK = "\x01", "\x03", "\x18", "\x16", "\x1a", "\x19", "\x13", "\x11", "\x02"

    def edit(*seq):
        """Düzenle'yi önde (kabuk bekliyor) açar, tuşları yollar, kaydedip çıkar, dosyanın satırlarını döner."""
        start = len(vm.text())
        vm.send("duzenle /tmp/d.txt\r")
        time.sleep(1.5)
        for k in seq + (SAVE, QUIT):
            vm.send(k)
            time.sleep(0.2)
        vm.wait_for(PROMPT_RE, 20, start)
        return vm.run("cat /tmp/d.txt").strip("\n").split("\n")

    for w in ["bir", "iki", "üç"]:
        vm.run(f"echo {w} >> /tmp/d.txt")
    # Tümünü kopyala, sona yapıştır (seçimsiz Ctrl+C programı kapatmamalı: kabuk önde bekliyor)
    got = edit(SEL_ALL, COPY, PGDN, END, "\r", PASTE, COPY)
    expect(got == ["bir", "iki", "üç", "bir", "iki", "üç"], f"kopyala/yapıştır: {got}")
    # Yaz, iki kez geri al, iki kez yinele: yazılan kelime tek adımda geri alınır
    got = edit(PGDN, END, "\r", "dünya", UNDO, UNDO, REDO, REDO)
    expect(got[-1] == "dünya" and len(got) == 7, f"geri al/yinele: {got}")
    got = edit(PGDN, END, "\r", "silinecek", UNDO, UNDO)
    expect(got[-1] == "dünya" and len(got) == 7, f"geri al: {got}")
    # Seçimsiz Ctrl+X ilk satırı keser, son satırın önüne yapıştırılır
    got = edit(PGUP, HOME, CUT, PGDN, PASTE)
    expect(got == ["iki", "üç", "bir", "iki", "üç", "bir", "dünya"], f"satır kes/yapıştır: {got}")
    # Ctrl+B ile oklarla seçim
    got = edit(PGUP, HOME, MARK, RIGHT, RIGHT, RIGHT, COPY, END, PASTE)
    expect(got[0] == "ikiiki", f"Ctrl+B seçimi: {got}")
    # Seçimin üzerine yazmak seçimi değiştirir; tek geri alma ikisini de geri alır
    got = edit(PGUP, HOME, MARK, END, "X", UNDO)
    expect(got[0] == "ikiiki", f"seçim üzerine yazma + geri al: {got}")
    got = edit(PGUP, HOME, MARK, END, "X")
    expect(got[0] == "X", f"seçim üzerine yazma: {got}")


@test
def dosyalar(t):
    """Dosyalar: klasörü içiyle kopyala, ad çakışması, taşı (kes/yapıştır), yeniden adlandır, kendi içine taşıma reddi."""
    vm = t.vm(ahci=blank_disk(t.path("disk.img"), 64))
    vm.boot()
    for c in ["mkdir -p /ev/a/alt", "mkdir /ev/b", "echo x > /ev/a/f.txt", "echo y > /ev/a/alt/g.txt"]:
        vm.run(c)
    DOWN, HOME, END = "\x1b[B", "\x1b[H", "\x1b[F"
    COPY, CUT, PASTE, RENAME = "\x03", "\x18", "\x16", "\x05"
    start = len(vm.text())
    vm.send("dosyalar /ev\r")
    time.sleep(1.5)
    seq = [COPY, DOWN, "\r", PASTE,            # a -> /ev/b/a (içiyle)
           "\b", PASTE,                        # /ev'e tekrar: "a (2)"
           HOME, "\r", DOWN, CUT, "\b",        # /ev/a/f.txt kes
           DOWN, "\r", PASTE,                  # "a (2)" içine: f.txt zaten var -> "f (2).txt"
           END, RENAME] + ["\b"] * 5 + ["yeni.txt", "\r",   # f.txt -> yeni.txt
           HOME, CUT, "\r", PASTE,             # alt klasörünü kendi içine: reddedilmeli
           "\x11"]
    for k in seq:
        vm.send(k)
        time.sleep(0.3)
    vm.wait_for(PROMPT_RE, 20, start)
    out = vm.run("tree /ev")
    for need in ["b", "g.txt", "a (2)", "f (2).txt", "yeni.txt"]:
        expect_in(need, out, "tree /ev")
    expect_in("y", vm.run("cat /ev/b/a/alt/g.txt"))
    expect("f.txt" not in vm.run("ls /ev/a"), "kesilen f.txt kaynakta kalmış")
    expect(out.count("alt") == 3, f"alt klasörü 3 yerde olmalı (a, a (2), b/a):\n{out}")


def _fnv_rgb(img):
    h = 2166136261
    for v in img.convert("RGB").tobytes():
        h = ((h ^ v) * 16777619) & 0xFFFFFFFF
    return f"{h:08x}"


@test
def resim(t):
    """Resim: PNG (RGB/RGBA/gri/paletli/1 bit/sıkıştırmasız, Apple kodlayıcısı), BMP, PPM; pikseller Python ile aynı."""
    try:
        from PIL import Image, ImageDraw
    except ImportError:
        raise Skip("Pillow yok (pip install pillow)")
    img = fat_disk(t.path("fat.img"))
    src = t.path("resimler")
    os.makedirs(src, exist_ok=True)
    base = Image.new("RGB", (173, 97))
    d = ImageDraw.Draw(base)
    for y in range(97):
        d.line([(0, y), (172, y)], fill=(y * 2, 255 - y * 2, (y * 7) % 256))
    d.ellipse([40, 20, 120, 80], fill=(250, 200, 30))
    d.text((5, 5), "AnkaOS", fill=(255, 255, 255))
    cases = {
        "rgb.png": base, "gri.png": base.convert("L"), "palet.png": base.convert("P", palette=Image.ADAPTIVE, colors=37),
        "bir.png": base.convert("1"), "rgba.png": base.convert("RGBA"), "duz.png": base, "resim.bmp": base, "resim.ppm": base,
    }
    expected = {}
    for name, im in cases.items():
        kw = {"compress_level": 0} if name == "duz.png" else {}
        im.save(os.path.join(src, name), **kw)
        expected[name] = _fnv_rgb(im)
    # Apple'ın kodlayıcısı (farklı filtre/sıkıştırma seçimleri)
    subprocess.run(["sips", "-s", "format", "png", os.path.join(src, "resim.bmp"), "--out", os.path.join(src, "apple.png")],
                   capture_output=True, check=True)
    expected["apple.png"] = _fnv_rgb(Image.open(os.path.join(src, "apple.png")))
    for name in expected:
        subprocess.run(["mcopy", "-i", img, os.path.join(src, name), "::/" + name], check=True)
    with open(os.path.join(src, "bozuk.png"), "wb") as f:
        f.write(open(os.path.join(src, "rgb.png"), "rb").read()[:400])
    subprocess.run(["mcopy", "-i", img, os.path.join(src, "bozuk.png"), "::/bozuk.png"], check=True)

    # JPEG (kayıplı: özet yerine 4x4 ızgara ortalamaları Pillow'unkiyle ±4 içinde)
    jpegs = {"j420.jpg": dict(quality=85, subsampling=2), "j444.jpg": dict(quality=92, subsampling=0),
             "j422.jpg": dict(quality=75, subsampling=1), "jgri.jpg": dict(quality=80),
             "jrst.jpg": dict(quality=85, subsampling=2, restart_marker_blocks=3),
             "jprog.jpg": dict(quality=85, progressive=True)}
    grids = {}
    for name, kw in jpegs.items():
        im = base.convert("L") if name == "jgri.jpg" else base
        try:
            im.save(os.path.join(src, name), "JPEG", **kw)
        except TypeError:                                      # eski Pillow: yeniden başlatma seçeneği yok
            kw.pop("restart_marker_blocks", None)
            im.save(os.path.join(src, name), "JPEG", **kw)
        subprocess.run(["mcopy", "-i", img, os.path.join(src, name), "::/" + name], check=True)
        dec = Image.open(os.path.join(src, name)).convert("RGB")
        cells = []
        for gy in range(4):
            for gx in range(4):
                box = dec.crop((173 * gx // 4, 97 * gy // 4, 173 * (gx + 1) // 4, 97 * (gy + 1) // 4))
                px = list(box.get_flattened_data())
                cells.append(tuple(sum(p[k] for p in px) // len(px) for k in range(3)))
        grids[name] = cells

    vm = t.vm(ahci=blank_disk(t.path("disk.img"), 64), ahci2=img)
    vm.boot()
    for name, h in expected.items():
        out = vm.run(f"resim -b /fat/{name}", 30)
        expect_in(f"173x97 özet {h}", out, f"resim -b {name}")
    for name, cells in grids.items():
        out = vm.run(f"resim -b /fat/{name}", 30)
        if name == "jprog.jpg":
            expect_in("progresif", out)
            continue
        expect_in("JPEG 173x97", out, f"resim -b {name}")
        m = re.search(r"ızgara((?: \d+,\d+,\d+){16})", out)
        expect(m, f"{name}: ızgara satırı yok:\n{out}")
        got = [tuple(int(v) for v in c.split(",")) for c in m.group(1).split()]
        worst = max(abs(a - b) for g, e in zip(got, cells) for a, b in zip(g, e))
        expect(worst <= 4, f"{name}: renkler Pillow'dan {worst} farklı\n bizim: {got}\n pillow: {cells}")
    expect_in("bozuk", vm.run("resim -b /fat/bozuk.png", 30))
    # Örnek resim (rootfs) pencerede açılır
    out = vm.run("resim -b /belgeler/resimler/gun_batimi.png", 30)
    expect_in("PNG 480x300", out)
    start = len(vm.text())
    vm.send("resim /belgeler/resimler/gun_batimi.png\r")
    time.sleep(1.5)
    vm.send("\x1b")
    vm.wait_for(PROMPT_RE, 20, start)


@test
def koruma(t):
    """Bellek koruması: kural çiğneyen programlar sonlandırılır, kernel ayakta kalır."""
    vm = t.vm(ahci=blank_disk(t.path("disk.img"), 64))
    vm.boot()
    for m in ["oku", "yaz", "null", "cli", "syscall"]:
        out = vm.run(f"hata {m}", 30)
        expect("bunu görmemelisin" not in out, f"hata {m}: koruma çalışmadı:\n{out}")
        expect_in("sonlandırıldı", out + vm.text()[-400:], f"hata {m} çıktısı")
    expect_in("ayakta", vm.run("echo ayakta"))


@test
def uefi(t):
    """UEFI açılış (OVMF): kabuk açılır, 4 çekirdek çalışır."""
    vm = t.vm(ahci=blank_disk(t.path("disk.img"), 64), uefi=True)
    log = vm.boot(150)
    expect_in("Çok çekirdek: 4 işlemci", log)
    expect_in("uefi-ok", vm.run("echo uefi-ok"))


# ---------------------------------------------------------------------------------------------
# Çalıştırıcı
# ---------------------------------------------------------------------------------------------

class Ctx:
    def __init__(self, name, is_online):
        self.name = name
        self.dir = os.path.join(OUT, name)
        shutil.rmtree(self.dir, ignore_errors=True)
        os.makedirs(self.dir)
        self.vms = []
        self.notes = []
        self.online = is_online

    def path(self, p):
        return os.path.join(self.dir, p)

    def vm(self, name="vm", keep_others=False, **kw):
        for v in self.vms:                 # aynı diskleri kullanan eski makineyi kapat
            if not keep_others and v.proc.poll() is None and name != v.name:
                v.stop()
        v = VM(self.dir, name, **kw)
        self.vms.append(v)
        return v

    def note(self, s):
        self.notes.append(s)

    def close(self):
        for v in self.vms:
            try:
                v.stop()
            except Exception:
                pass


def run_one(fn, is_online):
    t = Ctx(fn.__name__, is_online)
    start = time.time()
    try:
        fn(t)
        status, detail = "GEÇTİ", ""
    except Skip as e:
        status, detail = "ATLANDI", str(e)
    except TestFail as e:
        status, detail = "KALDI", str(e)
    except Exception:
        status, detail = "KALDI", traceback.format_exc()
    finally:
        t.close()
    return fn, status, detail, time.time() - start, t.notes


def main():
    ap = argparse.ArgumentParser(description="AnkaOS otomatik testleri")
    ap.add_argument("names", nargs="*", help="sadece adı bunları içeren testler")
    ap.add_argument("-j", type=int, default=3, help="aynı anda çalışacak sanal makine (varsayılan 3)")
    ap.add_argument("-l", action="store_true", help="testleri listele")
    a = ap.parse_args()
    if a.l:
        for fn in TESTS:
            print(f"  {fn.__name__:12} {fn.__doc__.strip()}")
        return 0
    tests = [fn for fn in TESTS if not a.names or any(n in fn.__name__ for n in a.names)]
    if not tests:
        print("Eşleşen test yok (liste: -l)")
        return 2
    if not os.path.exists(ISO):
        print("anka.iso yok: önce make")
        return 2
    is_online = online()
    print(f"AnkaOS testleri: {len(tests)} test, aynı anda {a.j} sanal makine"
          f"{'' if is_online else ' (internet yok: DNS/HTTPS adımları atlanır)'}\n")
    signal.signal(signal.SIGINT, lambda *x: os._exit(130))
    t0 = time.time()
    results = []
    with concurrent.futures.ThreadPoolExecutor(a.j) as ex:
        futs = [ex.submit(run_one, fn, is_online) for fn in tests]
        for f in concurrent.futures.as_completed(futs):
            fn, status, detail, dur, notes = f.result()
            results.append((fn, status))
            mark = {"GEÇTİ": "\033[32mGEÇTİ\033[0m", "KALDI": "\033[31mKALDI\033[0m"}.get(status, "\033[33mATLANDI\033[0m")
            print(f"  {mark}  {fn.__name__:12} {dur:5.1f} sn  {fn.__doc__.strip().split(':')[0]}")
            for n in notes:
                print(f"           · {n}")
            if detail:
                print("           " + detail.replace("\n", "\n           ")[:3000])
                if status == "KALDI":
                    print(f"           loglar: {os.path.relpath(os.path.join(OUT, fn.__name__), ROOT)}/")
    failed = [fn.__name__ for fn, s in results if s == "KALDI"]
    print(f"\n{len(results) - len(failed)}/{len(results)} test geçti, {time.time() - t0:.0f} sn"
          + (f"  — kalanlar: {' '.join(failed)}" if failed else ""))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
