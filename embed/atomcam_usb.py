"""Linux AtomCam USB 控制与 BK7258 OTA；仅依赖 Python 标准库及 udisksctl。"""
import argparse
import ctypes as c
import errno
import fcntl
import os
from pathlib import Path
import re
import secrets
import shutil
import struct
import subprocess
import sys
import time
import zlib

HERE = Path(__file__).resolve().parent
BUILD = HERE / 'build/bk7258/embed'
SYS = Path('/sys/class')
DEV = Path('/dev')
VERSION = r'(?:[a-f0-9]{7,16}|unknown)(?:-dirty)?_[0-9]{8}-[0-9]{6}'
TAG = b'AtomCam-BK7258-8M-v2\n'
MAX_SIZE = 64 + 0x2fd000
STATES = ('忙碌', '就绪', '已接受', '错误')


def version_field(field):
    version = field.rstrip(b'\0').decode('ascii')
    if not re.fullmatch(VERSION, version):
        raise ValueError('无效的构建版本或填充')
    return version


def validate(data):
    if not 160 < len(data) <= MAX_SIZE or not data.startswith(TAG):
        raise ValueError('不是有效的 BK7258 8M v2 升级包或大小越界')
    version = version_field(data[len(TAG):60])
    rbl = data[64:]
    if (rbl[:4] != b'RBL\0' or
            struct.unpack_from('<I', data, 60)[0] != zlib.crc32(data[:60] + rbl[:96]) or
            struct.unpack_from('<II', rbl, 88) != (len(rbl)-96, zlib.crc32(rbl[:92])) or
            struct.unpack_from('<I', rbl, 76)[0] != zlib.crc32(rbl[96:])):
        raise ValueError('升级包长度、RBL 或 CRC 校验失败')
    return version


def load_image(image):
    expected = None
    if image is None:
        header = BUILD / 'bk7258_ap/armino/ap/atomcam_build_id.h'
        match = re.fullmatch(r'#define ATOMCAM_BUILD_ID "(' + VERSION + r')"\s*', header.read_text())
        if not match:
            raise ValueError('构建版本无效，请使用 --build 重新构建')
        expected = match[1]
        image = BUILD / 'package' / f'UPDATE_{expected}.ACM'
    with image.open('rb') as src:
        data = src.read(MAX_SIZE + 1)
    target = validate(data)
    if expected and (target != expected or data[64:] != (image.parent / 'app_pack.rbl').read_bytes()):
        raise ValueError('升级包与当前构建不一致，请使用 --build')
    return target, data


def feature(fd, command=None, target=''):
    # 48-byte feature + report number 0; keep EP0 OUT shorter than 64 bytes.
    buf = bytearray(49)
    if command is not None:
        buf[1:6] = b'ACM2' + bytes([command])
        buf[6:45] = target.encode('ascii').ljust(39, b'\0')
        if fcntl.ioctl(fd, 0xc0314806, buf) not in (48, 49):
            raise RuntimeError('HID 命令发送不完整')
        return
    size = fcntl.ioctl(fd, 0xc0314807, buf)
    if size == 49 and buf[0] == 0:
        buf = buf[1:]
        size -= 1
    if size != 48 or buf[:4] != b'ACM2' or buf[4] >= len(STATES):
        raise RuntimeError('HID 状态报告无效，请检查固件协议')
    current = buf[5:44].rstrip(b'\0').decode('ascii')
    if not current.isprintable() or (not current and buf[4] == 1):
        raise RuntimeError('HID 当前版本无效')
    return buf[4], current


def attr(node, name):
    return (node / name).read_text().strip()


def devices(kind):
    hid = kind == 'hidraw'
    for node in (SYS / kind).iterdir():
        try:
            port = next((p for p in node.resolve(strict=True).parents if (p / 'idVendor').exists()), None)
            if not port or attr(port, 'idVendor') != '1209' or attr(port, 'idProduct') != ('0002' if hid else '0001'):
                continue
            if (attr(port, 'manufacturer'), attr(port, 'product')) != ('AtomCam', 'AtomCam Control' if hid else 'Storage'):
                continue
            yield port, node
        except FileNotFoundError:  # 热插拔期间节点可能消失
            continue


def unique(items):
    items = list(items)
    if len(items) > 1:
        raise RuntimeError('发现多个设备、逻辑盘或分区，请只连接一台 AtomCam，确认内置盘布局')
    return items[0] if items else None


def wait(probe, seconds, what):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        result = probe()
        if result:
            return result
        time.sleep(.25)
    raise RuntimeError(f'等待{what}超时，请检查数据线、设备状态和权限')


def devnum(node):
    return os.makedev(*map(int, attr(node, 'dev').split(':')))


def check_fd(fd, node):
    if os.fstat(fd).st_rdev != devnum(node):
        raise RuntimeError('设备节点已变更，停止操作')


def control(port=None, info=False, command=None, target=''):
    pair = unique(devices('hidraw'))
    if pair and port is None and any(p != pair[0] for p, _ in devices('block')):
        raise RuntimeError('另一个 USB 端口已有 AtomCam 存储设备，请只连接一台设备')
    if not pair or (port and port != pair[0]):
        return None
    port, node = pair
    try:
        with (DEV / node.name).open('r+b', buffering=0) as handle:
            fd = handle.fileno()
            check_fd(fd, node)
            state, current = feature(fd)
            if not info:
                if state == 3:
                    raise RuntimeError('AtomCam 报告错误，请检查设备')
                if state != 1:
                    return None
                if command and current != target:
                    try:
                        feature(fd, command, target)
                    except OSError as exc:
                        # 接受后可能立即重启；不要重发，只认同端口出现的 MSC。
                        if exc.errno not in (errno.ENODEV, errno.EIO, errno.EPIPE, errno.ESHUTDOWN):
                            raise
            return port, state, current
    except FileNotFoundError:
        return None


def storage(port):
    nodes = [node for p, node in devices('block') if p == port]
    disk = unique(n for n in nodes if not (n / 'partition').exists())
    part = unique(n for n in nodes if (n / 'partition').exists())
    if disk and (DEV / (part or disk).name).exists() and int(attr(disk, 'size')):
        if (attr(disk / 'device', 'vendor'), attr(disk / 'device', 'model')) != ('AtomCam', 'Internal NAND'):
            raise RuntimeError('目标不是 AtomCam 板载 NAND，拒绝写入')
        return disk, part or disk


def mountpoint(volume):
    number = attr(volume, 'dev')
    rows = [line.split() for line in Path('/proc/self/mountinfo').read_text().splitlines()]
    row = unique(r for r in rows if r[2] == number)
    if row:
        if row[3] != '/' or row[row.index('-') + 1] not in ('vfat', 'exfat'):
            raise RuntimeError('预期为内置 FAT 文件系统根目录')
        return Path(re.sub(r'\\([0-7]{3})', lambda m: chr(int(m[1], 8)), row[4]))


def udisks(action, volume):
    cmd = ['udisksctl', action, '--no-user-interaction', '-b', str(DEV / volume.name)]
    result = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
    if result.returncode:
        raise RuntimeError(f'{action} 失败：{result.stderr.strip()}。请检查 UDisks2/polkit 授权并关闭占用磁盘的程序')


def publish(root, target, data):
    def candidates():
        return [n for n in os.listdir(root) if n.upper().startswith('UPDATE_') and n.upper().endswith('.ACM')]

    name = f'UPDATE_{target}.ACM'
    if candidates():
        raise RuntimeError('内置盘已有升级包，请手动检查并移走，不会覆盖或自动弹出')
    temp = 'AC' + secrets.token_hex(3).upper() + '.TMP'
    fd = os.open(temp, os.O_CREAT | os.O_EXCL | os.O_RDWR, 0o600, dir_fd=root)
    try:
        with os.fdopen(fd, 'w+b') as out:
            out.write(data)
            out.flush()
            os.fsync(fd)
            out.seek(0)
            if out.read(len(data)+1) != data:
                raise RuntimeError('升级包回读校验失败')
        # Linux renameat2(RENAME_NOREPLACE)：FAT 不支持硬链接，不能用会覆盖的 rename。
        rename = c.CDLL(None, use_errno=True).renameat2
        if rename(root, temp.encode(), root, name.encode(), 1):
            err = c.get_errno()
            raise OSError(err, os.strerror(err), name)
    except BaseException:
        os.unlink(temp, dir_fd=root)
        raise
    os.fsync(root)
    if candidates() != [name]:
        raise RuntimeError('升级包目录发生变化，请手动检查，不会自动弹出')


class SgHeader(c.Structure):
    # Linux <scsi/sg.h> sg_io_hdr_t (v3)，按本机指针宽度对齐。
    _fields_ = [('interface_id', c.c_int), ('direction', c.c_int), ('cmd_len', c.c_ubyte),
                ('sense_len', c.c_ubyte), ('iovecs', c.c_ushort), ('length', c.c_uint),
                ('data', c.c_void_p), ('cmd', c.c_void_p), ('sense', c.c_void_p),
                ('timeout', c.c_uint), ('flags', c.c_uint), ('pack_id', c.c_int),
                ('user', c.c_void_p), ('status', c.c_ubyte), ('masked', c.c_ubyte),
                ('msg', c.c_ubyte), ('written', c.c_ubyte), ('host', c.c_ushort),
                ('driver', c.c_ushort), ('resid', c.c_int), ('duration', c.c_uint), ('info', c.c_uint)]


def eject(disk, verify, handoff=False):
    # O_EXCL 防止卸载后被重新挂载。仅发送 START STOP UNIT (LoEj=1, Start=0)。
    fd = os.open(DEV / disk.name, os.O_RDWR | os.O_EXCL | os.O_NONBLOCK)
    try:
        check_fd(fd, disk)
        verify()
        # SCSI CONTROL vendor bit 7: abandon the old session, never install from it.
        cmd = c.create_string_buffer(bytes([0x1b, 0, 0, 0, 2, 0x80 if handoff else 0]))
        sense = c.create_string_buffer(64)
        hdr = SgHeader(ord('S'), -1, 6, 64, cmd=c.addressof(cmd), sense=c.addressof(sense), timeout=10000)
        fcntl.ioctl(fd, 0x2285, hdr)  # SG_IO
        if hdr.status or hdr.host or hdr.driver or hdr.info & 1:
            raise RuntimeError(f'SCSI 弹出失败：{hdr.status}/{hdr.host}/{hdr.driver}，请检查设备状态')
    finally:
        os.close(fd)


def transfer(port, target=None, data=None):
    handoff = data is None
    if not handoff:
        print('等待同一 USB 端口重新枚举为板载盘…')
    wait(lambda: storage(port), 35, '同一 USB 端口的内置盘')
    # The disk node appears before its partitions and before udisks has probed it.
    if shutil.which('udevadm'):
        subprocess.run(['udevadm', 'settle', '--timeout=10'], check=True, timeout=12)
    disk, volume = wait(lambda: storage(port), 10, '磁盘分区')
    try:
        identity = attr(disk, 'diskseq')
    except FileNotFoundError as exc:
        raise RuntimeError('缺少 diskseq，请确认内置盘仍连接且 Linux 内核支持 diskseq（5.15+）') from exc

    def verify():
        if storage(port) != (disk, volume) or attr(disk, 'diskseq') != identity:
            raise RuntimeError('内置盘已变更，停止操作')

    # 设备节点可能先于 uaccess ACL 就绪；等待期间不能接受同名替换盘。
    device = DEV / disk.name
    deadline = time.monotonic() + 5
    while not os.access(device, os.R_OK | os.W_OK):
        if time.monotonic() >= deadline:
            raise PermissionError(f'等待 5 秒后仍无整盘 {device} 的读写权限，未复制升级包。请检查 getfacl {device}')
        time.sleep(.25)
        verify()
    if handoff:
        verify()
        if mountpoint(volume):
            udisks('unmount', volume)
        verify()
        if mountpoint(volume):
            raise RuntimeError('原存储会话仍在使用，拒绝切换')
        eject(disk, verify, handoff=True)
        return

    if not mountpoint(volume):
        verify()
        try:
            udisks('mount', volume)
        except RuntimeError:
            if not mountpoint(volume):  # A desktop automounter may have won the race.
                raise
    path = wait(lambda: mountpoint(volume), 10, '挂载点')
    root = os.open(path, os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        verify()
        if os.fstat(root).st_dev != devnum(volume):
            raise RuntimeError('挂载点不属于目标内置盘')
        print(f'复制并校验：{path}/UPDATE_{target}.ACM')
        publish(root, target, data)
    finally:
        os.close(root)
    verify()
    udisks('unmount', volume)
    verify()
    if mountpoint(volume):
        raise RuntimeError('内置盘仍已挂载，拒绝弹出')
    eject(disk, verify)


def existing_storage():
    ports = {p for p, _ in devices('block')}
    if not ports:
        return None
    port = unique(ports)
    if next(iter(devices('hidraw')), None):
        raise RuntimeError('同时检测到 AtomCam HID 和存储设备，请只连接一台并等待枚举完成')
    return port


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group()
    group.add_argument('--info', action='store_true', help='仅读取设备版本和状态')
    group.add_argument('--storage', action='store_true', help='只进入存储模式，交由用户操作')
    group.add_argument('--image', type=Path, help='指定 v2 ACM 包，默认使用当前构建')
    group.add_argument('--build', action='store_true', help='先调用 build_bk7258.sh 构建再升级')
    args = parser.parse_args()
    target, data = '', None
    if not (args.info or args.storage):
        if args.build:
            subprocess.run([HERE / 'build_bk7258.sh'], check=True)
        target, data = load_image(args.image)
        if not shutil.which('udisksctl') or not hasattr(c.CDLL(None), 'renameat2'):
            raise RuntimeError('需要安装 udisks2 并使用支持 renameat2 的 Linux libc')
        print('目标版本：', target)
    previous = existing_storage()
    if previous:
        if args.info or args.storage:
            print(f'{previous.name} 已处于 USB 存储模式，当前无法通过 HID 读取版本')
            return
        disks = [n for p, n in devices('block') if p == previous and not (n / 'partition').exists()]
        if len(disks) > 1:
            raise RuntimeError('当前同时共享板载盘和 TF 卡，不自动断开。请安全弹出全部卷、按 F2 后重试')
        print(f'{previous.name} 已处于 USB 存储模式，先安全退出原会话…')
        transfer(previous)
        # Do not issue an OTA command to a different camera if the cable moves.
        port, state, current = wait(lambda: control(previous, command=1, target=target),
                                    25, '原端口恢复 HID（旧版 F5 手动共享请在弹出后按 F2）')
    else:
        port, state, current = wait(lambda: control(info=args.info, command=2 if args.storage else 1, target=target),
                                    20, 'AtomCam HID')
    print(f'{port.name} 当前版本：{current}，状态：{STATES[state]}')
    if args.info:
        return
    if args.storage:
        disk, _ = wait(lambda: storage(port), 35, '同端口内置盘')
        print(f'已进入存储模式：{DEV / disk.name}，使用完毕请安全弹出')
        return
    if current == target:
        print('已是目标版本，无需升级')
        return
    transfer(port, target, data)
    print('已弹出，等待安装和重启，请勿断电')
    _, _, actual = wait(lambda: control(port), 180, '原端口 HID 重新就绪')
    if actual != target:
        raise RuntimeError(f'升级后版本不符：期望 {target}，实际 {actual}')
    print('升级验证成功：', actual)


if __name__ == '__main__':
    try:
        main()
    except PermissionError as exc:
        sys.exit(f'权限不足：{exc}。请为 AtomCam 配置限定 VID/PID 的 udev 规则，允许读写 hidraw、内置盘及 SG_IO 弹出')
    except (RuntimeError, ValueError, OSError, subprocess.SubprocessError) as exc:
        sys.exit(f'操作失败：{exc}')
