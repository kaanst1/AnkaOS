#!/usr/bin/env python3
"""BDF bitmap fontu AnkaOS'un kullandığı C dizisine çevirir.

Kullanım: python3 tools/bdf2c.py spleen-8x16.bdf > kernel/src/font_data.c

Sadece 8 piksel genişliğindeki fontları destekler. ASCII 32-126 her zaman,
ek olarak EXTRA_CODEPOINTS listesindeki karakterler (Türkçe) dahil edilir.
"""
import sys

EXTRA_CODEPOINTS = "çÇğĞıİöÖşŞüÜ"


def parse_bdf(path):
    glyphs = {}
    ascent = height = None
    with open(path, encoding="latin-1") as f:
        lines = iter(f.read().splitlines())
    for line in lines:
        if line.startswith("FONT_ASCENT "):
            ascent = int(line.split()[1])
        elif line.startswith("FONTBOUNDINGBOX "):
            _, w, h, _, _ = line.split()
            if int(w) != 8:
                sys.exit("sadece 8 piksel genislik destekleniyor")
            height = int(h)
        elif line.startswith("STARTCHAR"):
            cp = bbx = None
            for line in lines:
                if line.startswith("ENCODING "):
                    cp = int(line.split()[1])
                elif line.startswith("BBX "):
                    bbx = [int(v) for v in line.split()[1:]]
                elif line == "BITMAP":
                    break
            rows = []
            for line in lines:
                if line == "ENDCHAR":
                    break
                rows.append(int(line, 16))
            bw, bh, bx, by = bbx
            cell = [0] * height
            top = ascent - (bh + by)  # glifin hücredeki ilk satırı
            for i, bits in enumerate(rows):
                y = top + i
                if 0 <= y < height:
                    # BDF satırı byte'a sola yaslı; x ofsetini uygula
                    cell[y] = (bits >> bx) & 0xFF if bw <= 8 else bits >> (8 * ((bw + 7) // 8 - 1))
            glyphs[cp] = cell
    return glyphs, height


def main():
    glyphs, height = parse_bdf(sys.argv[1])
    cps = list(range(32, 127)) + [ord(c) for c in EXTRA_CODEPOINTS]
    missing = [hex(c) for c in cps if c not in glyphs]
    if missing:
        sys.exit(f"eksik glifler: {missing}")

    out = []
    out.append("// OTOMATİK ÜRETİLDİ — elle düzenleme. Kaynak: Spleen 8x16 (BSD-2, Frederic Cambus)")
    out.append("// Üretmek için: python3 tools/bdf2c.py spleen-8x16.bdf > kernel/src/font_data.c")
    out.append("#include <stdint.h>")
    out.append('#include "font.h"')
    out.append("")
    out.append(f"const uint32_t font_codepoints[FONT_GLYPH_COUNT] = {{")
    for i in range(0, len(cps), 8):
        out.append("    " + ", ".join(f"0x{c:04x}" for c in cps[i:i + 8]) + ",")
    out.append("};")
    out.append("")
    out.append(f"const uint8_t font_glyphs[FONT_GLYPH_COUNT][FONT_HEIGHT] = {{")
    for c in cps:
        label = chr(c) if c != 0x5C else "backslash"
        out.append(f"    {{{', '.join(f'0x{b:02x}' for b in glyphs[c])}}}, // {label}")
    out.append("};")
    print("\n".join(out))
    print(f"// {len(cps)} glif, yukseklik {height}", file=sys.stderr)


if __name__ == "__main__":
    main()
