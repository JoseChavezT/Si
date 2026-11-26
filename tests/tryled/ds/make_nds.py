# Wraps arm9.bin and arm7.bin in a minimal NDS header.
import struct, sys
a9 = open("arm9.bin", "rb").read(); a7 = open("arm7.bin", "rb").read()
def pad(b, n): return b + b"\0" * ((-len(b)) % n)
a9 = pad(a9, 0x200); a7 = pad(a7, 0x200)
h = bytearray(0x200)
h[0:12] = b"TRYLED BTNS "; h[12:16] = b"TTBT"; h[16:18] = b"00"
off9 = 0x200; off7 = off9 + len(a9)
struct.pack_into("<IIII", h, 0x20, off9, 0x02000000, 0x02000000, len(a9))
struct.pack_into("<IIII", h, 0x30, off7, 0x02380000, 0x02380000, len(a7))
struct.pack_into("<I", h, 0x80, off7 + len(a7)); struct.pack_into("<I", h, 0x84, 0x4000)
def crc16(d):
    c = 0xFFFF
    for b in d:
        c ^= b
        for _ in range(8): c = (c >> 1) ^ 0xA001 if c & 1 else c >> 1
    return c
struct.pack_into("<H", h, 0x15C, 0xCF56); struct.pack_into("<H", h, 0x15E, crc16(h[:0x15E]))
open(sys.argv[1] if len(sys.argv) > 1 else "Tryled Botones DS.nds", "wb").write(bytes(h) + a9 + a7)
