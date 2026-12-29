"""Check camera -> gallery PSRAM handoff in the linked BK7258 AP firmware.

Uses the same environment as video_firmware_test.py. Run the real camera
worker and frame allocator, substituting synthetic frames for DVP hardware.
"""
import struct

from unicorn.arm_const import UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_SP

from video_firmware_test import Firmware, STACK


VIEW = 320 * 240 * 2
SLOT = 1280 * 1024 + 320 * 240 * 4
UXGA = 1600 * 1200 * 2


def test_gallery_memory():
    fw = Firmware()
    cpu, call = fw.cpu, fw.call
    cpu.mem_map(0x44010000, 4096)  # Video clock registers
    fw.heap = 0x60b20000  # Keep test data outside the SDK frame heaps
    samples = fw.alloc(320 * 240 * 4)
    view = fw.alloc(24)  # bsp_camera_frame_t
    for name in ('rtos_enter_critical', 'rtos_exit_critical', 'rtos_init_semaphore',
                 'rtos_set_semaphore', 'rtos_core0_create_thread', 'bk_pm_module_vote_psram_ctrl',
                 'gpio_dev_map', 'atomcam_gc2145_boot', 'atomcam_gc2145_shutdown',
                 'sys_drv_set_clk_div_mode1_clkdiv_jpeg', 'sys_drv_set_jpeg_clk_sel',
                 'dvp_stream_release', 'dvp_stream_close', 'bsp_video_write'):
        fw.hook(name, lambda *_: 0)
    fw.hook('dvp_stream_open', lambda *_: 1)

    def acquire(frame, *_):
        nonlocal remaining
        if not remaining:
            return 0
        remaining -= 1
        cpu.mem_write(frame, struct.pack('<5I', 0, 0, 1, 0, samples))
        return 1

    fw.hook('dvp_stream_acquire', acquire)
    call('bk_psram_frame_buffer_init')
    for _ in range(2):  # LCD buffers remain allocated across pages
        assert call('frame_buffer_display_malloc', VIEW)
    assert call('bsp_camera_init') == 0

    # Switch tasks at the worker's semaphore waits. UI calls use STACK.
    cpu.reg_write(UC_ARM_REG_SP, STACK - 0x4000)
    worker = cpu.context_save()
    resume = fw.symbols['camera_worker']
    wait = fw.symbols['rtos_get_semaphore'] & ~1

    def run_worker(timeout):
        nonlocal worker, resume
        cpu.context_restore(worker)
        cpu.emu_start(resume | 1, wait, count=10_000_000)
        assert cpu.reg_read(UC_ARM_REG_PC) == wait and cpu.reg_read(UC_ARM_REG_R1) == timeout
        assert remaining == 0
        resume = cpu.reg_read(UC_ARM_REG_LR)
        cpu.reg_write(UC_ARM_REG_R0, 0)  # Semaphore acquired on resume
        worker = cpu.context_save()

    for frames in (1, 2, 3, 1):
        # Model dvp_stream_open/close with the same two large allocations.
        slots = [call('frame_buffer_display_malloc', SLOT) for _ in range(2)]
        assert all(slots)
        assert call('bsp_camera_capture', view) == 0xffffffff  # Request preview
        remaining = 1
        run_worker(100)
        assert call('bsp_camera_capture', view) == 0  # UI holds the first frame
        remaining = frames  # Two more publications recycle an unconsumed frame
        run_worker(100)
        call('bsp_camera_stop')
        call('bsp_camera_free', view)
        run_worker(0xffffffff)  # Idle, not deinitialized
        for slot in slots:
            call('frame_buffer_display_free', slot)
        output = call('frame_buffer_display_malloc', UXGA)
        assert output, f'No contiguous UXGA decode buffer after {frames} preview publications'
        call('frame_buffer_display_free', output)
    print('AP ELF: camera stop -> contiguous UXGA gallery buffer passed')


if __name__ == '__main__':
    test_gallery_memory()
