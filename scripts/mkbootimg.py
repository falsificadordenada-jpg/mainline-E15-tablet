#!/usr/bin/env python3
"""Build initramfs + Android v0 boot image using the E15 stock load addresses."""
import gzip
import hashlib
import struct
import sys

kernel_path, dtb_path, init_path, out_path = sys.argv[1:5]
PAGE = 2048
LIMIT = 16 * 1024 * 1024  # stock boot partition size


def cpio_entry(ino, name, mode, data=b"", rmajor=0, rminor=0):
    name = name.encode() + b"\0"
    fields = (ino, mode, 0, 0, 1, 0, len(data), 0, 0, rmajor, rminor, len(name), 0)
    out = b"070701" + b"".join(b"%08X" % f for f in fields) + name
    out += b"\0" * (-len(out) % 4)
    return out + data + b"\0" * (-len(data) % 4)


def pad(blob):
    return blob + b"\0" * (-len(blob) % PAGE)


with open(init_path, "rb") as f:
    init = f.read()
cpio = b"".join((
    cpio_entry(1, "dev", 0o040755),
    cpio_entry(2, "dev/console", 0o020600, rmajor=5, rminor=1),
    cpio_entry(3, "proc", 0o040755),
    cpio_entry(4, "sys", 0o040755),
    cpio_entry(5, "init", 0o100755, init),
    cpio_entry(0, "TRAILER!!!", 0),
))
ramdisk = gzip.compress(cpio, mtime=0)

with open(kernel_path, "rb") as f:
    kernel = f.read()
with open(dtb_path, "rb") as f:
    kernel += f.read()  # lk expects Image.gz with the DTB appended

sha = hashlib.sha1()
for blob in (kernel, ramdisk, b""):
    sha.update(blob)
    sha.update(struct.pack("<I", len(blob)))

header = struct.pack(
    "<8s10I16s512s32s",
    b"ANDROID!",
    len(kernel), 0x40080000,
    len(ramdisk), 0x44000000,
    0, 0x40F00000,
    0x4E000000, PAGE,
    0, 0x10040194,
    b"",
    b"bootopt=64S3,32N2,64N2 buildvariant=user",
    sha.digest(),
)
image = pad(header) + pad(kernel) + pad(ramdisk)
if len(image) > LIMIT:
    sys.exit("image too big: %d bytes" % len(image))
with open(out_path, "wb") as f:
    f.write(image)
print("%s: %d bytes" % (out_path, len(image)))
