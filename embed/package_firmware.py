"""Publish versioned images from one completed BK7258 SDK build."""
from pathlib import Path
import re
import struct
import zlib

build = Path(__file__).resolve().parent / 'build/bk7258/embed'
package = build / 'package'
ap = build / 'bk7258_ap'
header = (ap / 'armino/ap/atomcam_build_id.h').read_text()
match = re.fullmatch(r'#define ATOMCAM_BUILD_ID "((?:[a-f0-9]{7,16}|unknown)(?:-dirty)?_\d{8}-\d{6})"\s*', header)
if not match:
    raise SystemExit('Invalid build ID header')
version = match[1]
if version.encode() + b'\0' not in (ap / 'app.bin').read_bytes():
    raise SystemExit('AP binary does not match build ID')

# Diagnostic firmware has no USB/update UI. Publish a UART image only.
diag = (ap / 'armino/ap/atomcam_scope.h').read_text()
if '#define ATOMCAM_' in diag:
    name = 'nand-read-diag' if 'ATOMCAM_NAND_READ_DIAG' in diag else 'spi1-scope'
    dest = build.parents[1] / f'{name}.bin'
    dest.write_bytes((package / 'all-app.bin').read_bytes())
    print(f'{name} only (UART): {dest}')
    raise SystemExit(0)

rbl = (package / 'app_pack.rbl').read_bytes()
if not (96 < len(rbl) <= 0x2fd000 and rbl[:4] == b'RBL\0' and
        struct.unpack_from('<II', rbl, 88) == (len(rbl) - 96, zlib.crc32(rbl[:92])) and
        struct.unpack_from('<I', rbl, 76)[0] == zlib.crc32(rbl[96:])):
    raise SystemExit('Invalid or oversized OTA image')
# CRC binds the build label to the RBL header (including its payload CRC).
meta = b'AtomCam-BK7258-8M-v2\n' + version.encode().ljust(39, b'\0')
update = meta + struct.pack('<I', zlib.crc32(meta + rbl[:96])) + rbl
for name, data in [(f'all-app_{version}.bin', (package / 'all-app.bin').read_bytes()),
                   (f'UPDATE_{version}.ACM', update)]:
    dest = package / name
    tmp = dest.with_suffix('.tmp')
    tmp.write_bytes(data)
    tmp.replace(dest)
    print(dest)
