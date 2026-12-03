#!/usr/bin/env python3
"""AnkaOS <-> Mark (ANKA) AI köprüsü.

AnkaOS, QEMU'daki ikinci seri port (COM2) üzerinden bu scripte soru gönderir;
script soruyu Mark'ın /chat/stream endpoint'ine iletir ve cevabı akış halinde geri yollar.

Seri protokol (satır tabanlı komutlar, UTF-8):
  AnkaOS -> köprü:  Q<soru>\\n   soru sor
                    R\\n         sohbet geçmişini sıfırla
                    C\\n         süren cevabı iptal et
                    P\\n         ping (köprü canlı mı?)
  köprü -> AnkaOS:  ACK (0x06)  komut alındı
                    <cevap baytları...> EOT (0x04)
                    hata: NAK (0x15) <mesaj> EOT

API anahtarı ASLA AnkaOS'a veya repoya girmez; sadece bu script okur:
  ANKA_API_KEY ortam değişkeni ya da ~/.anka/config.json içindeki api_key.

Kullanım (genelde `make run-ai` otomatik başlatır):
  python3 tools/anka_bridge.py --socket build/anka-ai.sock [--url http://127.0.0.1:8000]
"""
import argparse
import http.client
import json
import os
import queue
import socket
import sys
import threading
import time
import urllib.parse

ACK, EOT, NAK = b"\x06", b"\x04", b"\x15"
HISTORY_TURNS = 6
IDLE_END_SECONDS = 8        # ilk tokendan sonra bu kadar sessizlik = cevap bitti
TOTAL_TIMEOUT_SECONDS = 170

# AnkaOS fontunda olan karakterler: ASCII + Türkçe harfler. Gerisini yakın karşılığa çevir.
FONT_EXTRA = set("çÇğĞıİöÖşŞüÜ")
REPLACEMENTS = {
    "‘": "'", "’": "'", "“": '"', "”": '"', "–": "-", "—": "-",
    "…": "...", " ": " ", "•": "*", "→": "->", "â": "a", "Â": "A",
    "î": "i", "û": "u", "é": "e", "°": " derece", "\r": "",
}


def log(*args):
    print("[köprü]", *args, file=sys.stderr, flush=True)


def to_anka_charset(text: str) -> str:
    out = []
    for ch in text.replace("**", ""):  # markdown kalınlık işaretleri terminalde gürültü
        if ch == "\n" or ch == "\t" or (" " <= ch < "\x7f") or ch in FONT_EXTRA:
            out.append(ch)
        elif ch in REPLACEMENTS:
            out.append(REPLACEMENTS[ch])
        elif ord(ch) > 0xFFFF or 0x2600 <= ord(ch) <= 0x27BF:
            continue  # emoji: at
        else:
            out.append("?")
    return "".join(out)


def load_api_key():
    key = os.environ.get("ANKA_API_KEY")
    if key:
        return key
    try:
        with open(os.path.expanduser("~/.anka/config.json")) as f:
            return json.load(f).get("api_key")
    except (OSError, ValueError):
        return None


def stream_mark(url, api_key, message, history, cancel: threading.Event):
    """Mark'ın /chat/stream SSE akışından token üretir."""
    u = urllib.parse.urlparse(url)
    conn_cls = http.client.HTTPSConnection if u.scheme == "https" else http.client.HTTPConnection
    conn = conn_cls(u.hostname, u.port or (443 if u.scheme == "https" else 80), timeout=180)
    headers = {"content-type": "application/json", "accept": "text/event-stream"}
    if api_key:
        headers["x-api-key"] = api_key
    body = json.dumps({"message": message, "history": history}, ensure_ascii=False).encode()
    conn.request("POST", u.path.rstrip("/") + "/chat/stream", body=body, headers=headers)
    resp = conn.getresponse()
    if resp.status != 200:
        raise RuntimeError(f"Mark HTTP {resp.status}: {resp.read(200).decode(errors='replace')}")
    # Satırları ayrı thread'de oku: böylece beklerken de iptal/zaman aşımı kontrol edilebilir.
    # (Mark bazen cevap bittikten sonra bağlantıyı uzun süre açık tutuyor.)
    lines = queue.Queue()

    def pump():
        try:
            while True:
                raw = resp.readline()
                lines.put(raw)
                if not raw:
                    return
        except Exception:  # noqa: BLE001 - bağlantı kapatılınca buraya düşer
            lines.put(b"")

    threading.Thread(target=pump, daemon=True).start()
    started = last_data = time.monotonic()
    got_token = False
    try:
        data_lines = []
        while not cancel.is_set():
            try:
                raw = lines.get(timeout=0.25)
            except queue.Empty:
                now = time.monotonic()
                if got_token and now - last_data > IDLE_END_SECONDS:
                    break  # cevap bitti, sunucu bağlantıyı kapatmadı
                if now - started > TOTAL_TIMEOUT_SECONDS:
                    raise TimeoutError("Mark zamanında cevap vermedi")
                continue
            if not raw:
                break
            last_data = time.monotonic()
            line = raw.decode("utf-8", errors="replace").rstrip("\n").rstrip("\r")
            if line.startswith("data:"):
                v = line[5:]
                data_lines.append(v[1:] if v.startswith(" ") else v)
            elif line == "" and data_lines:  # olay sonu: çok satırlı data birleşir
                token = "\n".join(data_lines)
                data_lines = []
                if token == "[DONE]":
                    break
                got_token = True
                yield token
    finally:
        conn.close()


class Session:
    def __init__(self, sock, url, api_key):
        self.sock = sock
        self.url = url
        self.api_key = api_key
        self.history = []
        self.commands = queue.Queue()
        self.cancel = threading.Event()
        self.lock = threading.Lock()

    def send(self, data: bytes):
        with self.lock:
            self.sock.sendall(data)

    def reader(self):
        buf = b""
        while True:
            try:
                chunk = self.sock.recv(4096)
            except OSError:
                chunk = b""
            if not chunk:
                self.commands.put(None)
                return
            buf += chunk
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                text = line.decode("utf-8", errors="replace")
                if text == "C":
                    self.cancel.set()  # akış döngüsü bunu hemen görür
                self.commands.put(text)

    def handle_question(self, question):
        self.cancel.clear()
        self.send(ACK)
        log("soru:", question)
        answer = []
        try:
            for token in stream_mark(self.url, self.api_key, question, self.history, self.cancel):
                if token.startswith("[error]"):
                    raise RuntimeError(token[7:].strip())
                if token.startswith("[CONFIRM]"):
                    token = "\n(Bu işlem onay istiyor; AnkaOS'tan henüz onaylanamıyor.)"
                answer.append(token)
                self.send(to_anka_charset(token).encode("utf-8"))
            self.send(EOT)
            if not self.cancel.is_set():
                self.history += [{"role": "user", "content": question},
                                 {"role": "assistant", "content": "".join(answer)}]
                self.history = self.history[-2 * HISTORY_TURNS:]
            log("cevap bitti" + (" (iptal)" if self.cancel.is_set() else ""))
        except Exception as exc:  # noqa: BLE001 - her hata AnkaOS'a mesaj olarak gitsin
            msg = str(exc)
            if isinstance(exc, (ConnectionRefusedError, OSError)) and "refused" in msg.lower():
                msg = f"Mark'a ulaşılamıyor ({self.url}). Mark (anka-api) çalışıyor mu?"
            log("hata:", msg)
            self.send(NAK + to_anka_charset(msg[:300]).encode("utf-8") + EOT)

    def run(self):
        threading.Thread(target=self.reader, daemon=True).start()
        while True:
            cmd = self.commands.get()
            if cmd is None:
                return
            if cmd.startswith("Q"):
                self.handle_question(cmd[1:])
            elif cmd == "R":
                self.history = []
                self.send(ACK + EOT)
                log("sohbet sıfırlandı")
            elif cmd == "P":
                self.send(ACK + EOT)
            # "C" reader'da işlendi; boşta gelirse yok sayılır


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--socket", default="build/anka-ai.sock", help="QEMU COM2 unix socket yolu")
    ap.add_argument("--url", default=os.environ.get("ANKA_URL", "http://127.0.0.1:8000"), help="Mark API adresi")
    args = ap.parse_args()
    api_key = load_api_key()
    log(f"Mark: {args.url} (API anahtarı: {'var' if api_key else 'yok'})")

    while True:  # QEMU kapanıp açılırsa yeniden bağlan
        try:
            s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            s.connect(args.socket)
        except OSError:
            time.sleep(0.3)
            continue
        log("AnkaOS bağlandı")
        Session(s, args.url, api_key).run()
        s.close()
        log("AnkaOS bağlantısı koptu, bekleniyor")


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
