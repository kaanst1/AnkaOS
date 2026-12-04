#!/usr/bin/env python3
"""paketler/dizin.txt üretir: kur programının indirdiği paket dizini.
Satır biçimi: ad|sürüm|boyut|sha256|açıklama  (kur indirdiği dosyanın boyutunu ve SHA-256'sını doğrular)"""
import hashlib, os, sys
root = sys.argv[1] if len(sys.argv) > 1 else "paketler"
lines = ["# AnkaOS paket dizini (tools/paket_dizin.py üretir; elle düzenleme)"]
for row in open(os.path.join(root, "kaynak", "paketler.txt"), encoding="utf-8"):
    row = row.strip()
    if not row or row.startswith("#"):
        continue
    name, ver, desc = row.split("|", 2)
    data = open(os.path.join(root, name), "rb").read()
    lines.append(f"{name}|{ver}|{len(data)}|{hashlib.sha256(data).hexdigest()}|{desc}")
open(os.path.join(root, "dizin.txt"), "w", encoding="utf-8").write("\n".join(lines) + "\n")
print(f"paketler/dizin.txt: {len(lines) - 1} paket")
