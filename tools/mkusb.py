"""Makes Crimson OS's CD image start from a USB stick too (Ed11 V2): run by `make`.

  python3 -I tools/mkusb.py myos.iso boot/mbr.bin
  python3 -I tools/mkusb.py myos.iso boot/mbr.bin crimson-usb.img

The second makes a copy that's meant for sticks: Crimson OS started from it always
leaves the PC's own disks alone, also when the BIOS shows the stick as a CD.

A CD's first 32 KB are unused, and that's where a PC looks on a stick. We put
boot/mbr.s there, with where loader.bin is and a partition table: one "bootable"
partition that is the whole image, as Linux's ISOs have ("isohybrid"), because some
BIOSes only start a stick that has one. The CD itself is unchanged."""
import shutil, struct, sys
iso, mbr = sys.argv[1], bytearray(open(sys.argv[2], "rb").read())
stick = len(sys.argv) > 3
if stick: iso = shutil.copyfile(iso, sys.argv[3])
if len(mbr) > 440: sys.exit(f"mkusb: {sys.argv[2]} is {len(mbr)} bytes, and only 440 fit")
CD, HEADS, SECTORS = 2048, 64, 32                       # 64 x 32 x 512 bytes = 1 MB a "cylinder"
with open(iso, "r+b") as f:
    f.seek(17 * CD); record = f.read(CD)                # the boot record says where the boot catalogue is
    if record[1:6] != b"CD001" or not record[7:].startswith(b"EL TORITO"): sys.exit("mkusb: no El Torito boot record")
    f.seek(struct.unpack_from("<I", record, 71)[0] * CD); cat = f.read(64)
    if cat[32] != 0x88: sys.exit("mkusb: the CD isn't bootable")
    lba = struct.unpack_from("<I", cat, 40)[0]          # ... and that says where loader.bin is
    f.seek(lba * CD); head = f.read(72)
    if head[68:72] != b"MYL1" or struct.unpack_from("<I", head, 12)[0] != lba: sys.exit("mkusb: that isn't Crimson OS's loader")
    f.seek(lba * CD + 65)                               # stage 1's live byte
    if stick: f.write(b"\1")
    elif f.read(1) != b"\0": sys.exit("mkusb: the CD's loader says it's for a stick")
    struct.pack_into("<I", mbr, 4, lba * 4)
    size = f.seek(0, 2)
    size = (size + (1 << 20) - 1) >> 20 << 20           # whole cylinders
    f.truncate(size)
    c = min(size >> 20, 1024) - 1
    part = struct.pack("<8B2I", 0x80, 0, 1, 0, 0x17, HEADS - 1, SECTORS | (c >> 8) << 6, c & 255, 0, size // 512)
    f.seek(0); f.write(mbr.ljust(440, b"\0") + b"CRIM\0\0" + part + bytes(48) + b"\x55\xAA")
