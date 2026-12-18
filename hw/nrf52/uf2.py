#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Converts a raw binary to UF2 for the nRF52840's UF2 bootloader, and reads flash back
out of the CURRENT.UF2 file that the bootloader offers.

usage: uf2.py pack <in.bin> <base address> <out.uf2>
       uf2.py tag <file.uf2> <word>   (sets word 8 of the first block's data)
       uf2.py read <CURRENT.UF2> <address> <size> <out.bin>
"""
import struct
import sys

MAGIC0, MAGIC1, MAGIC_END = 0x0A324655, 0x9E5D5157, 0x0AB16F30
FAMILY_ID_PRESENT = 0x2000
NRF52840 = 0xADA52840  # The family the bootloader expects.
PAYLOAD = 256


def pack(data, base):
    blocks = [data[i:i + PAYLOAD] for i in range(0, len(data), PAYLOAD)]
    out = bytearray()
    for n, chunk in enumerate(blocks):
        header = struct.pack("<8I", MAGIC0, MAGIC1, FAMILY_ID_PRESENT, base + n * PAYLOAD,
                             PAYLOAD, n, len(blocks), NRF52840)
        out += header + chunk.ljust(476, b"\0") + struct.pack("<I", MAGIC_END)
    return bytes(out)


def read(uf2, address, size):
    memory = {}
    for at in range(0, len(uf2), 512):
        block = uf2[at:at + 512]
        magic0, magic1, _, target, length = struct.unpack_from("<5I", block)
        if magic0 != MAGIC0 or magic1 != MAGIC1:
            continue
        memory[target] = block[32:32 + length]
    out = bytearray()
    for offset in range(0, size, PAYLOAD):
        chunk = memory.get(address + offset)
        if chunk is None:
            raise SystemExit(f"CURRENT.UF2 does not hold {address + offset:#x}")
        out += chunk
    return bytes(out[:size])


def main():
    if len(sys.argv) == 5 and sys.argv[1] == "pack":
        with open(sys.argv[2], "rb") as f:
            data = f.read()
        with open(sys.argv[4], "wb") as f:
            f.write(pack(data, int(sys.argv[3], 0)))
    elif len(sys.argv) == 4 and sys.argv[1] == "tag":
        with open(sys.argv[2], "r+b") as f:
            f.seek(32 + 32)
            f.write(struct.pack("<I", int(sys.argv[3], 16)))
    elif len(sys.argv) == 6 and sys.argv[1] == "read":
        with open(sys.argv[2], "rb") as f:
            uf2 = f.read()
        with open(sys.argv[5], "wb") as f:
            f.write(read(uf2, int(sys.argv[3], 0), int(sys.argv[4], 0)))
    else:
        raise SystemExit(__doc__)


main()
