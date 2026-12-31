#!/usr/bin/env python3
"""Makes an empty SD card image for QEMU: one partition with FAT32.

Usage: make_sdcard.py FILE [MEGABYTES]

The size must be a power of 2, because QEMU wants that. The default is 64 MB.
"""

import os
import struct
import sys

SECTOR = 512
START = 2048            # First sector of the partition
RESERVED = 32           # Sectors before the first FAT
FATS = 2


def main():
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    path = sys.argv[1]
    megabytes = int(sys.argv[2]) if len(sys.argv) == 3 else 64
    if not 64 <= megabytes <= 32768 or megabytes & (megabytes - 1):
        sys.exit("The size must be a power of 2, from 64 to 32768 MB")

    sectors = megabytes * 1024 * 1024 // SECTOR - START
    # FAT32 needs at least 65525 clusters, so small cards have small clusters
    cluster = 1 if megabytes <= 64 else 8 if megabytes <= 8192 else 32
    if megabytes in (128, 256):
        cluster = megabytes // 64
    fat = 1
    while (sectors - RESERVED - FATS * fat) // cluster + 2 > fat * SECTOR // 4:
        fat += 1
    clusters = (sectors - RESERVED - FATS * fat) // cluster

    # Sector 0 of the card: the list of partitions
    disk = bytearray(SECTOR)
    disk[446:462] = struct.pack("<B3sB3sII", 0, b"\xfe\xff\xff", 0x0C, b"\xfe\xff\xff",
                                START, sectors)
    disk[510:512] = b"\x55\xaa"

    # First sector of the partition
    boot = bytearray(SECTOR)
    boot[0:90] = struct.pack(
        "<3s8sHBHBHHBHHHIIIHHIHH12sBBBI11s8s",
        b"\xeb\x58\x90", b"RPI4OS  ", SECTOR, cluster, RESERVED, FATS, 0, 0, 0xF8, 0,
        63, 255, START, sectors, fat, 0, 0, 2, 1, 6, bytes(12), 0x80, 0, 0x29,
        int.from_bytes(os.urandom(4), "little"), b"RPI4 SD    ", b"FAT32   ")
    boot[510:512] = b"\x55\xaa"

    # How many clusters are free. The root folder uses one.
    info = bytearray(SECTOR)
    struct.pack_into("<I", info, 0, 0x41615252)
    struct.pack_into("<III", info, 484, 0x61417272, clusters - 1, 3)
    info[510:512] = b"\x55\xaa"

    label = struct.pack("<11sB20s", b"RPI4 SD    ", 0x08, bytes(20))

    # "x": never replace a card that has files on it
    with open(path, "xb") as image:
        def put(sector, data):
            image.seek(sector * SECTOR)
            image.write(data)

        put(0, disk)
        for copy in (0, 6):
            put(START + copy, boot)
            put(START + copy + 1, info)
        for i in range(FATS):
            put(START + RESERVED + i * fat,
                struct.pack("<III", 0x0FFFFFF8, 0x0FFFFFFF, 0x0FFFFFFF))
        put(START + RESERVED + FATS * fat, label)
        image.truncate(megabytes * 1024 * 1024)
    print(f"Made {path}, an empty {megabytes} MB SD card")


if __name__ == "__main__":
    main()
