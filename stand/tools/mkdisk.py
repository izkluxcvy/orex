#!/usr/bin/env python3
"""A disk a BIOS can start orex from, made on the host: a GUID partition table, the MBR's
code in sector 0, stage2 in the BIOS boot partition, and a FAT32 EFI system partition with
the files named. What orex's own gpt, fat and installboot do on a real disk.

  mkdisk.py OUT --mbr bootmbr.bin --stage2 bootbios.bin [--size MiB] [--esp MiB]
            [--root IMAGE] [NAME=file ...]          e.g. KERNEL.ELF=build/bin/kernel.elf
"""
import argparse
import struct
import sys
import uuid
import zlib

SECTOR = 512
MIB = 1024 * 1024 // SECTOR  # sectors in a MiB
STAGE2_LBA = 2048            # 1 MiB in: where partitions begin, by custom


def guid_bytes(text):
    return uuid.UUID(text).bytes_le


BIOS_BOOT = guid_bytes("21686148-6449-6e6f-744e-656564454649")
ESP = guid_bytes("c12a7328-f81f-11d2-ba4b-00a0c93ec93b")
LINUX = guid_bytes("0fc63daf-8483-4772-8e79-3d69d8477de4")


def to_name83(name):
    """KERNEL.ELF as the 11 bytes a directory entry holds: 'KERNEL  ELF'."""
    base, _, ext = name.upper().partition(".")
    if not 1 <= len(base) <= 8 or len(ext) > 3:
        sys.exit(f"mkdisk: {name}: not an 8.3 name")
    return base.ljust(8).encode() + ext.ljust(3).encode()


class Fat32:
    """A FAT32 file system built in memory: files and directories, 8.3 names alone."""

    def __init__(self, sectors):
        self.sectors = sectors
        mib = sectors // MIB
        self.sectors_per_cluster = 1 if mib <= 260 else 8
        self.reserved_sectors, self.fat_count = 32, 2
        divisor = (256 * self.sectors_per_cluster + self.fat_count) // 2
        self.sectors_per_fat = (sectors - self.reserved_sectors + divisor - 1) // divisor
        data_start = self.reserved_sectors + self.fat_count * self.sectors_per_fat
        self.cluster_count = (sectors - data_start) // self.sectors_per_cluster
        if self.cluster_count < 65525:
            sys.exit("mkdisk: the EFI system partition is too small for FAT32 (33 MiB at least)")
        self.data_start = data_start  # cluster 2's sector
        self.image = bytearray(sectors * SECTOR)
        self.fat = [0x0FFFFFF8, 0x0FFFFFFF]  # entries 0 and 1 are not clusters
        self.tree = {}                       # the root: name -> bytes, or a dict for a directory

    def add(self, path, data):
        directory = self.tree
        *dirs, name = path.strip("/").split("/")
        for dir_name in dirs:
            directory = directory.setdefault(dir_name, {})
        directory[name] = data

    def alloc(self, data):
        """Clusters for data, chained one after another; the first, or 0 for nothing."""
        cluster_size = self.sectors_per_cluster * SECTOR
        count = (len(data) + cluster_size - 1) // cluster_size
        if count == 0:
            return 0
        first_cluster = len(self.fat)
        if first_cluster + count > self.cluster_count + 2:
            sys.exit("mkdisk: the EFI system partition is full")
        self.fat += [first_cluster + i + 1 for i in range(count - 1)] + [0x0FFFFFFF]
        offset = (self.data_start + (first_cluster - 2) * self.sectors_per_cluster) * SECTOR
        self.image[offset:offset + len(data)] = data
        return first_cluster

    @staticmethod
    def pack_entry(name, attr, cluster, size):
        return struct.pack("<11sB8xHHHHI", name, attr, cluster >> 16, 0, 0x21,
                           cluster & 0xFFFF, size)

    def build_dir(self, tree, cluster, parent_cluster):
        """The directory's entries written into its cluster, its files and directories placed."""
        entries = b""
        if cluster != 2:  # all but the root begin with themselves and their parent
            entries += self.pack_entry(b".          ", 0x10, cluster, 0)
            up = 0 if parent_cluster == 2 else parent_cluster  # the root is written as 0
            entries += self.pack_entry(b"..         ", 0x10, up, 0)
        for name, item in tree.items():
            if isinstance(item, dict):
                child = self.alloc(bytes(self.sectors_per_cluster * SECTOR))
                self.build_dir(item, child, cluster)
                entries += self.pack_entry(to_name83(name), 0x10, child, 0)
            else:
                entries += self.pack_entry(to_name83(name), 0x20, self.alloc(item), len(item))
        if len(entries) > self.sectors_per_cluster * SECTOR:
            sys.exit("mkdisk: too many entries in one directory")
        offset = (self.data_start + (cluster - 2) * self.sectors_per_cluster) * SECTOR
        self.image[offset:offset + len(entries)] = entries

    def build_image(self):
        root_cluster = self.alloc(bytes(self.sectors_per_cluster * SECTOR))  # cluster 2
        self.build_dir(self.tree, root_cluster, root_cluster)

        bpb = bytearray(SECTOR)
        bpb[0:3] = b"\xeb\x58\x90"
        bpb[3:11] = b"OREX    "
        struct.pack_into("<HBHB", bpb, 11, SECTOR, self.sectors_per_cluster,
                         self.reserved_sectors, self.fat_count)
        bpb[21] = 0xF8
        struct.pack_into("<HH", bpb, 24, 32, 64)
        struct.pack_into("<II", bpb, 32, self.sectors, self.sectors_per_fat)
        struct.pack_into("<I", bpb, 44, root_cluster)
        struct.pack_into("<HH", bpb, 48, 1, 6)  # FSInfo's sector, and the boot sector's copy
        bpb[64], bpb[66] = 0x80, 0x29
        struct.pack_into("<I", bpb, 67, 0x0E3E0001)
        bpb[71:82] = b"NO NAME    "
        bpb[82:90] = b"FAT32   "
        bpb[510:512] = b"\x55\xaa"

        fs_info = bytearray(SECTOR)
        struct.pack_into("<I", fs_info, 0, 0x41615252)
        struct.pack_into("<III", fs_info, 484, 0x61417272,
                         self.cluster_count + 2 - len(self.fat), len(self.fat))
        struct.pack_into("<I", fs_info, 508, 0xAA550000)

        for sector in (0, 6):
            self.image[sector * SECTOR:(sector + 1) * SECTOR] = bpb
            self.image[(sector + 1) * SECTOR:(sector + 2) * SECTOR] = fs_info
        table = struct.pack(f"<{len(self.fat)}I", *self.fat)
        for copy in range(self.fat_count):
            offset = (self.reserved_sectors + copy * self.sectors_per_fat) * SECTOR
            self.image[offset:offset + len(table)] = table
        return self.image


def build_gpt(total_sectors, partitions):
    """The protective MBR's entry, and both copies of the table: what goes where on the disk."""
    entries = bytearray(128 * 128)
    for i, (type_guid, first_lba, last_lba, name) in enumerate(partitions):
        own_guid = uuid.uuid5(uuid.NAMESPACE_DNS, name + ".orex").bytes_le
        struct.pack_into("<16s16sQQQ72s", entries, i * 128, type_guid, own_guid,
                         first_lba, last_lba, 0,
                         name.encode("utf-16-le"))
    disk_guid = uuid.uuid5(uuid.NAMESPACE_DNS, "disk.orex").bytes_le

    def build_header(own_lba, other_lba, table_lba):
        def pack_header(crc):
            return struct.pack("<8sIIIIQQQQ16sQIII", b"EFI PART", 0x10000, 92, crc, 0,
                               own_lba, other_lba, 34, total_sectors - 34, disk_guid,
                               table_lba, 128, 128, zlib.crc32(entries))
        return pack_header(zlib.crc32(pack_header(0))).ljust(SECTOR, b"\0")

    protective = struct.pack("<B3sB3sII", 0, b"\x00\x02\x00", 0xEE, b"\xff\xff\xff", 1,
                             min(total_sectors - 1, 0xFFFFFFFF))
    return protective, {
        1: build_header(1, total_sectors - 1, 2),
        2: bytes(entries),
        total_sectors - 33: bytes(entries),
        total_sectors - 1: build_header(total_sectors - 1, 1, total_sectors - 33),
    }


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("out")
    parser.add_argument("--mbr", required=True)
    parser.add_argument("--stage2", required=True)
    parser.add_argument("--size", type=int, default=128, help="the disk's, in MiB")
    parser.add_argument("--esp", type=int, default=64, help="the EFI system partition's, in MiB")
    parser.add_argument("--root", help="a file system image, to be the third partition")
    parser.add_argument("files", nargs="*", help="NAME=file, into the EFI system partition")
    args = parser.parse_args()

    total_sectors = args.size * MIB
    with open(args.mbr, "rb") as f:
        mbr = f.read()
    with open(args.stage2, "rb") as f:
        stage2 = f.read()
    if len(mbr) > 440:
        sys.exit(f"mkdisk: {args.mbr} is more than 440 bytes")
    stage2_sectors = (len(stage2) + SECTOR - 1) // SECTOR
    if stage2_sectors > MIB:
        sys.exit(f"mkdisk: {args.stage2} is more than a MiB")

    # Sector 0: the code, told where stage2 is and how long, then the partition table's place.
    sector0 = bytearray(SECTOR)
    sector0[:len(mbr)] = mbr
    struct.pack_into("<QH", sector0, 0x1A8, STAGE2_LBA, stage2_sectors)
    sector0[510:512] = b"\x55\xaa"

    esp_first = STAGE2_LBA + MIB
    esp_last = esp_first + args.esp * MIB - 1
    partitions = [(BIOS_BOOT, STAGE2_LBA, esp_first - 1, "boot"), (ESP, esp_first, esp_last, "esp")]
    root = b""
    if args.root:
        with open(args.root, "rb") as f:
            root = f.read()
        root_sectors = -(-len(root) // (MIB * SECTOR)) * MIB  # a whole number of MiB
        partitions.append((LINUX, esp_last + 1, esp_last + root_sectors, "root"))
    if partitions[-1][2] > total_sectors - 34:
        sys.exit("mkdisk: the partitions do not fit: a larger --size")
    protective, gpt_blocks = build_gpt(total_sectors, partitions)
    sector0[446:462] = protective

    fat = Fat32(args.esp * MIB)
    for file_arg in args.files:
        name, _, path = file_arg.partition("=")
        with open(path, "rb") as f:
            fat.add(name, f.read())

    with open(args.out, "wb") as f:
        f.truncate(total_sectors * SECTOR)
        f.write(sector0)
        f.seek(STAGE2_LBA * SECTOR)
        f.write(stage2)
        for lba, data in gpt_blocks.items():
            f.seek(lba * SECTOR)
            f.write(data)
        f.seek(esp_first * SECTOR)
        f.write(fat.build_image())
        if root:
            f.seek((esp_last + 1) * SECTOR)
            f.write(root)


if __name__ == "__main__":
    main()
