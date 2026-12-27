"""Linux USB bulk benchmark for AtomCam's F2 diagnostics (no PyUSB)."""
import argparse
import ctypes
import fcntl
from pathlib import Path
import struct
import sys
import time

# linux/usbdevice_fs.h, generic Linux ioctl encoding (x86/ARM).
BULK = struct.Struct('@IIIP')
USBDEVFS_BULK = 0xc0005502 | (BULK.size << 16)
USBDEVFS_CLAIMINTERFACE = 0x8004550f
SIZE = 64 * 1024
PATTERN = bytes(range(256)) * (SIZE // 256)


def find_device():
    matches = []
    for dev in Path('/sys/bus/usb/devices').glob('*'):
        try:
            if all((dev / name).read_text().strip() == value for name, value in
                   [('idVendor', '1209'), ('idProduct', '0003'),
                    ('manufacturer', 'AtomCam'), ('product', 'HS Bench')]):
                matches.append(dev)
        except FileNotFoundError:
            continue
    if len(matches) != 1:
        sys.exit('请仅连接一台 AtomCam，在硬件检测页按 F2 进入 HS Bench')
    dev = matches[0]
    bus, num = (int((dev / name).read_text()) for name in ('busnum', 'devnum'))
    print(f"{dev.name}: {(dev / 'speed').read_text().strip()} Mbit/s")
    return Path(f'/dev/bus/usb/{bus:03d}/{num:03d}')


def measure(fd, ep, seconds):
    incoming = ep == 0x81
    direction = 'IN  设备 → PC' if incoming else 'OUT PC → 设备'
    buf = ctypes.create_string_buffer(bytes(SIZE) if incoming else PATTERN, SIZE)
    request = bytearray(BULK.pack(ep, SIZE, 3000, ctypes.addressof(buf)))

    def transfer():
        n = fcntl.ioctl(fd, USBDEVFS_BULK, request)
        if n != SIZE:
            raise OSError(f'{direction}: 短传输 {n}/{SIZE}')

    transfer()  # Exclude first-request latency and initial pattern check.
    if incoming and buf.raw != PATTERN:
        raise OSError('IN 预热数据不匹配')
    total = 0
    start = time.monotonic()
    while True:
        transfer()
        total += SIZE
        elapsed = time.monotonic() - start
        if elapsed >= seconds:
            break
    if incoming and buf.raw != PATTERN:
        raise OSError('IN 末包数据不匹配')
    print(f'{direction}: {total / 2**20:.2f} MiB / {elapsed:.3f} s = '
          f'{total / 2**20 / elapsed:.2f} MiB/s ({total * 8 / 1e6 / elapsed:.2f} Mbit/s)', flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--seconds', type=int, default=5, help='每个方向的测量秒数（默认 5）')
    args = parser.parse_args()
    if args.seconds <= 0:
        parser.error('--seconds 必须大于 0')
    with find_device().open('r+b', buffering=0) as fd:
        fcntl.ioctl(fd, USBDEVFS_CLAIMINTERFACE, struct.pack('I', 0))
        for ep in (0x81, 0x02):
            measure(fd, ep, args.seconds)
    print('完成，按 F2 返回 HID')


if __name__ == '__main__':
    try:
        main()
    except PermissionError:
        sys.exit('USB 权限不足，请安装 70-atomcam.rules 并重新连接')
    except OSError as exc:
        sys.exit(f'USB 测速失败：{exc}')
