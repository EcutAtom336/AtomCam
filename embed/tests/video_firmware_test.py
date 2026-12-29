"""Exercise the linked BK7258 codecs, mp4lib, VFS bridge and FatFs without a board.

Requires the debug AP ELF, unicorn 2.1, pyelftools, Pillow, ffprobe and ffmpeg.
No RTOS scheduling or physical DMA is simulated. The hooks below depend on
Armino's debug allocator ABI and the current BK7258 AP memory map.
"""
import io
import json
import math
from pathlib import Path
import struct
import subprocess
import tempfile

from elftools.elf.elffile import ELFFile
from PIL import Image
from unicorn import Uc, UC_ARCH_ARM, UC_HOOK_CODE, UC_MODE_MCLASS, UC_MODE_THUMB
from unicorn.arm_const import (UC_CPU_ARM_CORTEX_M33, UC_ARM_REG_C1_C0_2,
                               UC_ARM_REG_FPEXC, UC_ARM_REG_LR, UC_ARM_REG_PC,
                               UC_ARM_REG_R0, UC_ARM_REG_SP)

ELF = Path(__file__).resolve().parents[1] / 'build/bk7258/embed/bk7258_ap/app.elf'
STACK = 0x28090000
RETURN = 0x02100000


class Firmware:
    def __init__(self):
        cpu = self.cpu = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        cpu.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M33)
        cpu.reg_write(UC_ARM_REG_C1_C0_2, 0xf00000)
        cpu.reg_write(UC_ARM_REG_FPEXC, 0x40000000)
        for base, size in [(0, 4096), (RETURN, 0x400000), (0x28000000, 0x100000),
                           (0x08010000, 4096), (0x60000000, 0x1000000)]:
            cpu.mem_map(base, size)
        with ELF.open('rb') as f:
            elf = ELFFile(f)
            for segment in elf.iter_segments():
                if segment['p_type'] == 'PT_LOAD' and segment['p_filesz']:
                    cpu.mem_write(segment['p_vaddr'], segment.data())
            self.symbols = {s.name: s['st_value'] for s in elf.get_section_by_name('.symtab').iter_symbols()}
        self.heap = 0x60010000
        for name in ('rtos_get_time', 'os_free_debug', '__wrap_free', '__wrap__free_r',
                     'rtos_init_recursive_mutex', 'bk_vfs_lock', 'bk_vfs_unlock',
                     'atomcam_storage_release', 'disk_initialize', 'disk_status',
                     'bk_printf', 'bk_printf_ext', 'bk_printf_static_nonblock',
                     'bk_pm_module_vote_cpu_freq', 'bk_gpio_enable_output',
                     'bk_gpio_set_output_high', 'bk_gpio_set_output_low', 'gpio_dev_unmap',
                     'onboard_mic_stream_init', 'onboard_speaker_stream_init'):
            self.hook(name, lambda *_: 0)
        for name in ('atomcam_storage_acquire', 'rtos_get_current_thread', 'start_stream'):
            self.hook(name, lambda *_: 1)
        for name in ('psram_malloc_debug', 'os_malloc_debug'):
            self.hook(name, lambda func, line, size, clear: self.alloc(size))
        self.hook('__wrap_malloc', lambda size, *_: self.alloc(size))
        self.hook('__wrap__malloc_r', lambda ctx, size, *_: self.alloc(size))
        self.hook('audio_element_get_state', lambda *_: 3)  # AEL_STATE_RUNNING
        assert self.call('bk_video_osi_funcs_init') == self.call('bk_audio_osi_funcs_init') == 0

    def alloc(self, size, data=b''):
        address = self.heap
        self.heap += (size + 15) & ~15
        assert self.heap < 0x60fc0000
        if data:
            self.cpu.mem_write(address, data)
        return address

    def hook(self, name, function):
        def invoke(cpu, pc, size, arg):
            result = function(*(cpu.reg_read(UC_ARM_REG_R0 + i) for i in range(4)))
            cpu.reg_write(UC_ARM_REG_R0, result or 0)
            cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))
        address = self.symbols[name] & ~1
        self.cpu.hook_add(UC_HOOK_CODE, invoke, begin=address, end=address)

    def call(self, name, *args):
        cpu = self.cpu
        cpu.reg_write(UC_ARM_REG_SP, STACK)
        cpu.reg_write(UC_ARM_REG_LR, RETURN | 1)
        for i, value in enumerate(args):
            if i < 4:
                cpu.reg_write(UC_ARM_REG_R0 + i, value)
            else:
                cpu.mem_write(STACK + 4 * (i - 4), struct.pack('<I', value))
        cpu.emu_start(self.symbols[name] | 1, RETURN, count=40_000_000)
        assert cpu.reg_read(UC_ARM_REG_PC) == RETURN, name
        return cpu.reg_read(UC_ARM_REG_R0)


def mount_disk(fw):
    disk = bytearray(16 * 1024 * 1024)
    fs = fw.alloc(4096)

    def volume(drive, out, *_):
        if drive != 0:
            return 1  # No external TF card
        if out:
            fw.cpu.mem_write(out, struct.pack('<I', fs))
        return 2  # ATOMCAM_VOLUME_MOUNTED

    def write(drive, buf, sector, count):
        disk[sector * 512:(sector + count) * 512] = fw.cpu.mem_read(buf, count * 512)

    def read(drive, buf, sector, count):
        fw.cpu.mem_write(buf, bytes(disk[sector * 512:(sector + count) * 512]))

    def ioctl(drive, code, buf, unused):
        if code:
            fw.cpu.mem_write(buf, struct.pack('<I', len(disk) // 512 if code == 1 else 1))

    fw.hook('disk_read', read)
    fw.hook('disk_write', write)
    fw.hook('disk_ioctl', ioctl)
    fw.hook('atomcam_storage_volume', volume)
    root = fw.alloc(4, b'0:\0')
    opt = fw.alloc(24, b'\x09')  # FM_FAT | FM_SFD
    assert fw.call('f_mkfs', root, opt, fw.alloc(8192), 8192) == 0
    assert fw.call('f_mount', fs, root, 1) == 0


def check_backpressure(fw, source, size):
    # Hold the writer off the CPU until the real producer fills its queue.
    # Then drain with the real writer. No media write has failed in this case.
    packets = []
    capacity = 0

    def init(handle, name, item_size, depth):
        nonlocal capacity
        assert item_size == 4
        capacity = depth
        fw.cpu.mem_write(handle, struct.pack('<I', 1))

    def push(handle, item, *_):
        if len(packets) == capacity:
            return -1
        packets.append(bytes(fw.cpu.mem_read(item, 4)))

    def pop(handle, item, *_):
        if not packets:
            return -1
        fw.cpu.mem_write(item, packets.pop(0))

    for name in ('rtos_enter_critical', 'rtos_exit_critical', 'rtos_create_thread',
                 'rtos_core1_create_thread', 'rtos_delete_thread', 'rtos_deinit_queue',
                 'bk_psram_frame_buffer_free'):
        fw.hook(name, lambda *_: 0)
    fw.hook('bk_psram_frame_buffer_malloc', lambda pool, n, *_: fw.alloc(n))
    fw.hook('rtos_init_queue', init)
    fw.hook('rtos_push_to_queue', push)
    fw.hook('rtos_pop_from_queue', pop)
    call = fw.call
    assert call('bsp_video_start', 320, 240) == 0
    # Embedded bsp_camera_frame_t also carries two preview-only words.
    frame = fw.alloc(24, struct.pack('<IIIIII', 320, 240, source, size, 0, 0))
    assert call('bsp_video_write', frame) == 0
    call('capture_audio', 0)
    assert len(packets) == capacity > 0
    assert fw.cpu.mem_read(fw.symbols['limit_preview'], 1) == b'\x01'
    call('write_movie', 0)
    assert not packets and call('bsp_video_stop') == 1  # BSP_VIDEO_SAVED_EARLY
    assert fw.cpu.mem_read(fw.symbols['limit_preview'], 1) == b'\x00'
    path = fw.alloc(32, b'0:/photo/IMG00002.MP4\0')
    movie = call('video_file_open', path)
    assert movie and call('MP4_has_index', movie)
    assert call('MP4_video_frames', movie) == call('MP4_audio_samples', movie) == capacity
    assert call('video_file_close', movie, 0)
    print(f'Queue saturation: saved all {capacity} queued pairs')


def check_snapshot(fw, source, jpeg):
    # Simulate a blocked disk first, then a video write releasing the mutex
    # after 201 ms (the observed worst frame write). No RTOS scheduler needed.
    waits = iter([3000, 201])

    def lock(mutex, timeout, *_):
        assert mutex == fw.symbols['storage_mutex'] and 0 < timeout <= 2000
        return 0 if next(waits) <= timeout else -1

    fw.cpu.mem_write(fw.symbols['storage_mutex'], struct.pack('<I', 1))
    fw.hook('rtos_lock_mutex_timeout', lock)
    call = fw.call
    assert call('bsp_photo_init') == 0
    frame = fw.alloc(24, struct.pack('<IIIIII', 320, 240, source, len(jpeg), 0, 0))
    path = fw.alloc(32, b'0:/photo/IMG00001.JPG\0')
    assert call('atomcam_photo_save_on', frame, 2) == 0xffffffff
    assert call('f_stat', path, 0) == 4  # Timeout did not reserve a name.
    assert call('atomcam_photo_save_on', frame, 2) == 0
    file, data, length = fw.alloc(2048), fw.alloc(len(jpeg) + 1), fw.alloc(4)
    assert call('f_open', file, path, 1) == 0
    assert call('f_read', file, data, len(jpeg) + 1, length) == 0
    assert call('f_close', file) == 0
    assert int.from_bytes(fw.cpu.mem_read(length, 4), 'little') == len(jpeg)
    assert fw.cpu.mem_read(data, len(jpeg)) == jpeg
    print('Snapshot during MP4 recording: timeout and successful handoff checked')


def check_movie(fw):
    call = fw.call
    buf, length = fw.alloc(4096), fw.alloc(4)
    tone = struct.pack('<1024h', *(int(10000 * math.sin(i * math.pi / 16)) for i in range(1024)))
    decoded = []

    def capture(port, dest, size, wait):
        assert size == len(tone)
        fw.cpu.mem_write(dest, tone)
        return size

    def playback(port, src, size, wait):
        decoded.append(struct.unpack('<1024h', fw.cpu.mem_read(src, size)))
        return size

    fw.hook('audio_port_read', capture)
    fw.hook('audio_port_write', playback)
    assert call('video_mic_open')
    audio = []
    for i in range(24):
        n = call('video_mic_read', buf, int(i >= 16))
        assert n <= 2048
        if n:
            audio.append(bytes(fw.cpu.mem_read(buf, n)))
        elif i >= 16:
            break
    else:
        raise AssertionError('AAC did not drain')
    call('video_mic_close')
    assert 16 <= len(audio) <= 18
    picture = io.BytesIO()
    Image.new('RGB', (320, 240), 'green').save(picture, 'JPEG', subsampling=1)
    jpeg = picture.getvalue()
    source = fw.alloc(len(jpeg), jpeg)
    movie = call('video_file_create', 2, 320, 240)
    assert movie
    audio *= 70  # Exceed the 16 KiB index cache and test backwards seeks.
    for i, au in enumerate(audio):
        if i == 16:
            check_snapshot(fw, source, jpeg)
        assert call('MP4_write_frame', movie, source, len(jpeg)) == 0
        fw.cpu.mem_write(buf, au)
        assert call('MP4_write_audio', movie, buf, len(au)) == 0
    assert call('video_file_close', movie, 1)
    path = fw.alloc(32, b'0:/photo/IMG00000.MP4\0')
    movie = call('video_file_open', path)
    assert movie and call('MP4_has_index', movie)
    assert call('MP4_video_frames', movie) == call('MP4_audio_samples', movie) == len(audio)
    assert call('video_speaker_open', 50)
    for i in [0, 1, 2, len(audio) - 1, 3, 0]:
        for track, expected in [('video', jpeg), ('audio', audio[i])]:
            assert call(f'MP4_set_{track}_read_index', movie, i, length) == 0
            assert int.from_bytes(fw.cpu.mem_read(length, 4), 'little') == len(expected)
            assert call(f'MP4_read_next_{track}_sample', movie, buf, len(expected)) == len(expected)
            assert fw.cpu.mem_read(buf, len(expected)) == expected
        assert call('video_speaker_write', buf, len(audio[i]))
    assert max(decoded[2]) > 1000
    call('video_speaker_close')
    assert call('video_file_close', movie, 0)
    file, data = fw.alloc(2048), fw.alloc(4 * 1024 * 1024)
    assert call('f_open', file, path, 1) == 0
    assert call('f_read', file, data, 4 * 1024 * 1024, length) == 0
    assert call('f_close', file) == 0
    size = int.from_bytes(fw.cpu.mem_read(length, 4), 'little')
    with tempfile.TemporaryDirectory() as tmp:
        clip = Path(tmp) / 'clip.mp4'
        clip.write_bytes(fw.cpu.mem_read(data, size))
        streams = json.loads(subprocess.check_output(['ffprobe', '-v', 'error', '-show_streams',
                                                      '-of', 'json', clip]))['streams']
        video, audio_track = streams
        assert video['codec_name'] == 'mjpeg' and video['r_frame_rate'] == '125/8'
        assert audio_track['codec_name'] == 'aac' and audio_track['profile'] == 'LC'
        assert audio_track['sample_rate'] == '16000' and audio_track['channels'] == 1
        assert video['duration'] == audio_track['duration']
        subprocess.run(['ffmpeg', '-v', 'error', '-xerror', '-i', clip, '-f', 'null', '-'], check=True)
        print(f"MJPEG + AAC-LC: {len(audio)} pairs, {video['duration']} seconds")

    check_backpressure(fw, source, len(jpeg))

    # FatFs returns FR_OK with a short write on a full volume. Do not publish
    # a truncated recording or remove the previous, successfully closed file.
    movie = call('video_file_create', 2, 320, 240)
    assert movie and call('MP4_write_frame', movie, source, len(jpeg)) == 0
    fw.hook('atomcam_storage_write_data', lambda *_: 0)
    assert call('MP4_write_frame', movie, source, len(jpeg)) != 0
    assert not call('video_file_close', movie, 1)
    assert call('f_stat', path, 0) == 0
    for suffix in ['MP4', 'TMP', 'TMP.idx']:
        name = f'0:/photo/IMG00003.{suffix}\0'.encode()
        assert call('f_stat', fw.alloc(40, name), 0) == 4  # FR_NO_FILE


if __name__ == '__main__':
    firmware = Firmware()
    mount_disk(firmware)
    check_movie(firmware)
