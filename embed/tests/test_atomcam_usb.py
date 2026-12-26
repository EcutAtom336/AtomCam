import ctypes
import errno
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch, call
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import atomcam_usb as usb

ID = 'abcdef0-dirty_20260529-123456'
OLD = 'unknown_20250101-000000'


def package():
    meta = usb.TAG + ID.encode().ljust(39, b'\0')
    payload = b'test image'
    header = bytearray(96)
    header[:4] = b'RBL\0'
    struct.pack_into('<I', header, 76, zlib.crc32(payload))
    struct.pack_into('<I', header, 88, len(payload))
    struct.pack_into('<I', header, 92, zlib.crc32(header[:92]))
    return meta + struct.pack('<I', zlib.crc32(meta + header)) + header + payload


class UsbTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_validation(self):
        data = package()
        self.assertEqual(usb.validate(data), ID)
        for index in (0, 22, 59, 60, 64, 152, 156, 160):
            bad = bytearray(data)
            bad[index] ^= 1
            with self.assertRaises(ValueError):
                usb.validate(bad)
        for bad in (data[:160], data + b'x', data.ljust(usb.MAX_SIZE + 1, b'x')):
            with self.assertRaises(ValueError):
                usb.validate(bad)

    def test_current_build(self):
        header = self.root / 'bk7258_ap/armino/ap/atomcam_build_id.h'
        header.parent.mkdir(parents=True)
        header.write_text(f'#define ATOMCAM_BUILD_ID "{ID}"\n')
        folder = self.root / 'package'
        folder.mkdir()
        (folder / f'UPDATE_{OLD}.ACM').write_bytes(b'wrong')
        (folder / f'UPDATE_{ID}.ACM').write_bytes(package())
        raw = folder / 'app_pack.rbl'
        raw.write_bytes(package()[64:])
        with patch.object(usb, 'BUILD', self.root):
            self.assertEqual(usb.load_image(None), (ID, package()))
            raw.write_bytes(b'changed')
            with self.assertRaises(ValueError):
                usb.load_image(None)

    def test_unnumbered_feature(self):
        def ioctl(fd, op, buf):
            if op == 0xc0314807:
                self.assertEqual(buf, bytes(49))
                buf[:48] = (b'ACM2\x01' + ID.encode()).ljust(48, b'\0')
                return 48
            self.assertEqual(op, 0xc0314806)
            self.assertEqual(buf, expected.ljust(49, b'\0'))
            return 49
        with patch.object(usb.fcntl, 'ioctl', ioctl):
            self.assertEqual(usb.feature(3), (1, ID))
            expected = b'\0ACM2\x01' + ID.encode()
            usb.feature(3, 1, ID)
            expected = b'\0ACM2\x02'
            usb.feature(3, 2)

    def test_disconnect_after_set(self):
        node = self.root / 'hidraw0'
        node.touch()
        with patch.object(usb, 'DEV', self.root), patch.object(usb, 'check_fd'), \
                patch.object(usb, 'devices', return_value=[('p', node)]), \
                patch.object(usb, 'feature', side_effect=[(1, OLD), OSError(errno.ENODEV, 'gone')]):
            self.assertEqual(usb.control(command=1, target=ID), ('p', 1, OLD))
            self.assertIsNone(usb.control('different'))

    def test_sysfs_port_and_lun(self):
        block = self.root / 'class/block'
        block.mkdir(parents=True)
        def disk(port, name):
            node = port / 'block' / name
            node.mkdir(parents=True)
            (port / 'idVendor').write_text('1209')
            (port / 'idProduct').write_text('0001')
            (port / 'manufacturer').write_text('AtomCam')
            (port / 'product').write_text('Storage')
            (node / 'size').write_text('100')
            (node / 'device').mkdir()
            (node / 'device/vendor').write_text('AtomCam ')
            (node / 'device/model').write_text('Internal NAND   ')
            (block / name).symlink_to(node)
            (self.root / name).touch()
        port = self.root / '1-2.1'
        disk(self.root / '1-2.2', 'sda')
        with patch.object(usb, 'SYS', block.parent), patch.object(usb, 'DEV', self.root):
            self.assertIsNone(usb.storage(port))
            disk(port, 'sdb')
            self.assertEqual(usb.storage(port), (block / 'sdb', block / 'sdb'))
            (block / 'sdb/device/model').write_text('External SD')
            with self.assertRaises(RuntimeError):
                usb.storage(port)
            disk(port, 'sdc')
            with self.assertRaises(RuntimeError):
                usb.storage(port)

    def test_publish_and_no_clobber(self):
        fd = os.open(self.root, os.O_DIRECTORY)
        self.addCleanup(os.close, fd)
        photo = self.root / 'photo.jpg'
        photo.write_bytes(b'user')
        other = self.root / 'update_OTHER.acm'
        other.touch()
        with self.assertRaises(RuntimeError):
            usb.publish(fd, ID, package())
        other.unlink()
        usb.publish(fd, ID, package())
        dest = self.root / f'UPDATE_{ID}.ACM'
        self.assertEqual(dest.read_bytes(), package())
        with patch.object(usb.os, 'listdir', return_value=[]), self.assertRaises(FileExistsError):
            usb.publish(fd, ID, b'other')
        self.assertEqual(dest.read_bytes(), package())
        self.assertEqual(photo.read_bytes(), b'user')
        self.assertEqual(set(self.root.iterdir()), {photo, dest})

    def test_scsi_command(self):
        def ioctl(fd, op, hdr):
            self.assertEqual(op, 0x2285)
            self.assertEqual(ctypes.string_at(hdr.cmd, hdr.cmd_len), b'\x1b\0\0\0\x02\0')
        with patch.object(usb.os, 'open', return_value=5), patch.object(usb.os, 'close'), \
                patch.object(usb, 'check_fd'), patch.object(usb.fcntl, 'ioctl', ioctl):
            usb.eject(Path('mock'), lambda: None)

    def test_unmount_before_eject(self):
        disk = Path('mock')
        events = []
        with patch.object(usb.shutil, 'which', return_value=None), patch.object(usb.os, 'access', return_value=True), \
                patch.object(usb, 'storage', return_value=(disk, disk)), patch.object(usb, 'attr', return_value='5'), \
                patch.object(usb, 'devnum', return_value=self.root.stat().st_dev), \
                patch.object(usb, 'mountpoint', side_effect=[None, self.root, None]), \
                patch.object(usb, 'udisks', side_effect=lambda action, _: events.append(action)), \
                patch.object(usb, 'eject', side_effect=lambda *_: events.append('eject')):
            usb.transfer('p', ID, package())
        self.assertEqual(events, ['mount', 'unmount', 'eject'])

    def test_disk_acl_wait(self):
        disk = Path('mock')
        with patch.object(usb.shutil, 'which', return_value=None), patch.object(usb.time, 'sleep') as sleep, \
                patch.object(usb, 'storage', return_value=(disk, disk)), patch.object(usb, 'attr', return_value='5'), \
                patch.object(usb.os, 'access', side_effect=[False, True]), \
                patch.object(usb, 'mountpoint', return_value=None), patch.object(usb, 'eject') as eject:
            usb.transfer('p')
            sleep.assert_called_once()
            eject.assert_called_once()

    def test_disk_acl_timeout(self):
        disk = Path('mock')
        with patch.object(usb.shutil, 'which', return_value=None), patch.object(usb, 'wait', return_value=(disk, disk)), \
                patch.object(usb, 'attr', return_value='5'), patch.object(usb.os, 'access', return_value=False), \
                patch.object(usb.time, 'monotonic', side_effect=[0, 5]), patch.object(usb, 'mountpoint') as mountpoint:
            with self.assertRaisesRegex(PermissionError, '整盘 /dev/mock'):
                usb.transfer('p', ID, package())
            mountpoint.assert_not_called()

    def test_existing_storage_ota(self):
        port = self.root
        with patch.object(sys, 'argv', ['ota', '--build']), patch.object(usb.subprocess, 'run') as build, \
                patch.object(usb.shutil, 'which', return_value='mock'), patch.object(usb, 'load_image', return_value=(ID, package())), \
                patch.object(usb, 'devices', side_effect=lambda kind: [(port, port)] if kind == 'block' else []), \
                patch.object(usb, 'transfer') as transfer, \
                patch.object(usb, 'control', side_effect=[(port, 1, OLD), (port, 1, ID)]) as control:
            usb.main()
        build.assert_called_once()
        self.assertEqual(transfer.call_args_list, [call(port), call(port, ID, package())])
        self.assertEqual(control.call_args_list, [call(port, command=1, target=ID), call(port)])

    def test_dual_disk_session_refused(self):
        port = self.root
        with patch.object(sys, 'argv', ['ota']), patch.object(usb.shutil, 'which', return_value='mock'), \
                patch.object(usb, 'load_image', return_value=(ID, package())), patch.object(usb, 'transfer') as transfer, \
                patch.object(usb, 'devices', side_effect=lambda k: [(port, port/'sda'), (port, port/'sdb')] if k == 'block' else []):
            with self.assertRaisesRegex(RuntimeError, 'TF'):
                usb.main()
            transfer.assert_not_called()

    def test_handoff(self):
        disk = Path('mock')
        with patch.object(usb.shutil, 'which', return_value=None), patch.object(usb.os, 'access', return_value=True), \
                patch.object(usb, 'storage', return_value=(disk, disk)), patch.object(usb, 'attr', return_value='5'), \
                patch.object(usb, 'mountpoint', side_effect=[self.root, None, self.root, self.root]), \
                patch.object(usb, 'udisks') as udisks, patch.object(usb, 'eject') as eject, \
                patch.object(usb, 'publish') as publish:
            usb.transfer('p')
            udisks.assert_called_once_with('unmount', disk)
            self.assertTrue(eject.call_args.kwargs['handoff'])
            with self.assertRaises(RuntimeError):
                usb.transfer('p')
            eject.assert_called_once()
            publish.assert_not_called()

    def test_existing_storage_query(self):
        for option in ['--info', '--storage']:
            with patch.object(sys, 'argv', ['ota', option]), patch.object(usb, 'existing_storage', return_value=self.root), \
                    patch.object(usb, 'transfer') as transfer, patch.object(usb, 'control') as control:
                usb.main()
                transfer.assert_not_called()
                control.assert_not_called()

    def test_final_version_must_match(self):
        with patch.object(usb, 'existing_storage', return_value=None), \
                patch.object(sys, 'argv', ['ota']), patch.object(usb.shutil, 'which', return_value='mock'), \
                patch.object(usb, 'load_image', return_value=(ID, package())), patch.object(usb, 'transfer'), \
                patch.object(usb, 'control', return_value=(self.root, 1, OLD)) as control, \
                self.assertRaisesRegex(RuntimeError, '版本不符'):
            usb.main()
        self.assertEqual(control.call_args_list, [call(info=False, command=1, target=ID), call(self.root)])


if __name__ == '__main__':
    unittest.main()
