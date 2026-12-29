"""Run the linked AP LVGL blitter and SDK M2M register writes without a board.

Uses the same ELF and Python environment as video_firmware_test.py. Model the
peripheral at the completion wait, not the LVGL hook or SDK transfer helper:
a missing hook must fail even if software produces identical pixels.
"""
import struct

from video_firmware_test import Firmware


DMA2D = 0x48080000
STRIDE = 320 * 2


def test_blit():
    fw = Firmware()
    cpu = fw.cpu
    cpu.mem_map(DMA2D, 4096)
    src = fw.alloc(240 * STRIDE)
    dst = fw.alloc(240 * STRIDE)
    desc = fw.alloc(68)
    transfers = []
    semaphores = []

    def reg(offset):
        return int.from_bytes(cpu.mem_read(DMA2D + offset, 4), 'little')

    def wait(sem, timeout, *_):
        if sem == semaphores[0]:  # Uncontended owner
            return 0
        assert sem == semaphores[1] and 0 < timeout < 1000
        control = reg(0x10)
        assert control & 0x2301 == 0x2301  # START and error/completion interrupts
        source, target = reg(0x1c), reg(0x4c)
        words, rows = divmod(reg(0x54), 65536)
        transfers.append((source, target, words, rows))
        assert words * 4 == STRIDE and rows == 120
        cpu.mem_write(DMA2D + 0x10, struct.pack('<I', control & ~1))
        if len(transfers) == 3:  # No completion signal, no data written
            return -1
        size = rows * words * 4
        cpu.mem_write(target, bytes(cpu.mem_read(source, size)))
        return 0

    fw.hook('bk_dma2d_driver_init', lambda *_: 0)
    fw.hook('rtos_init_semaphore_ex', lambda address, *_: semaphores.append(address))
    fw.hook('rtos_get_semaphore', wait)
    fw.hook('rtos_set_semaphore', lambda *_: 0)
    fw.hook('bk_delay_us', lambda *_: 0)
    fw.call('atomcam_ui_dma2d_init', dst, 320, 240)

    def draw(y, width, height, value):
        # SDK LVGL 9.3, ARM short enums: RGB565 (0x12), opaque, normal blend.
        offset = y * STRIDE
        cpu.mem_write(desc, struct.pack('<8I3B33x', dst + offset, width, height, STRIDE,
                                       0, 0, src + offset, STRIDE, 0x12, 255, 0))
        image = bytes([value]) * (STRIDE * height)
        cpu.mem_write(src + offset, image)
        cpu.mem_write(dst + offset, bytes(len(image)))
        fw.call('lv_draw_sw_blend_image_to_rgb565', desc)
        row = image[:width * 2] + bytes(STRIDE - width * 2)
        assert cpu.mem_read(dst + offset, len(image)) == row * height

    draw(0, 320, 120, 31)
    draw(120, 320, 120, 79)
    draw(50, 100, 10, 92)  # Clipped rectangle: normal software path
    assert transfers == [(src + i, dst + i, 160, 120) for i in (0, 120 * STRIDE)]
    draw(0, 320, 120, 101)  # Timeout: LVGL finishes the same rows in software
    draw(120, 320, 120, 117)  # Remains disabled after failure
    assert len(transfers) == 3
    print('AP ELF: LVGL -> DMA2D M2M registers, clipping and timeout fallback passed')


if __name__ == '__main__':
    test_blit()
