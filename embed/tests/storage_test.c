/* Host-only FatFs RAM disks. Build command in embed/README.md. */
#include "photo_id.h"
#include "sd_crc.h"
#include "nand_write_window.h"
#include "diskio.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define SECTORS 4096
static BYTE media[2][SECTORS][512];
static FATFS fs[2];
static bool fail_write, nand_offline;
static nand_write_window_t window;
static unsigned eligible;

atomcam_storage_volume_status_t atomcam_storage_volume(unsigned drive, const FATFS **out)
{
    bool ready = drive < 2 && fs[drive].fs_type && !(drive == 0 && nand_offline);
    if (out) *out = ready ? &fs[drive] : NULL;
    return ready ? ATOMCAM_VOLUME_MOUNTED : ATOMCAM_VOLUME_ERROR;
}

DSTATUS disk_status(BYTE d) { return d < 2 && !(d == 0 && nand_offline) ? 0 : STA_NOINIT; }
DSTATUS disk_initialize(BYTE d) { return disk_status(d); }
DRESULT disk_read(BYTE d, BYTE *data, LBA_t sector, UINT count)
{
    assert(d < 2 && sector < SECTORS && count <= SECTORS - sector);
    memcpy(data, media[d][sector], count * 512u);
    return RES_OK;
}
DRESULT disk_write(BYTE d, const BYTE *data, LBA_t sector, UINT count)
{
    assert(d < 2 && sector < SECTORS && count <= SECTORS - sector);
    for (UINT i = 0; i < count; ++i) {
        if (nand_window_sector(&window, data + i * 512u, count > 1)) {
            assert(d == 0);
            ++eligible;
        }
    }
    if (fail_write && d == 0) return RES_ERROR;
    memcpy(media[d][sector], data, count * 512u);
    return RES_OK;
}
DRESULT disk_ioctl(BYTE d, BYTE cmd, void *data)
{
    assert(d < 2);
    switch (cmd) {
    case CTRL_SYNC: break;
    case GET_SECTOR_COUNT: *(LBA_t *)data = SECTORS; break;
    case GET_BLOCK_SIZE: *(DWORD *)data = 1; break;
    default: return RES_PARERR;
    }
    return RES_OK;
}

static void check_crc(void)
{
    for (unsigned state = 0; state <= UINT16_MAX; ++state) {
        for (unsigned byte = 0; byte <= UINT8_MAX; ++byte) {
            uint16_t crc = state ^ (byte << 8);
            for (unsigned bit = 0; bit < 8; ++bit)
                crc = (uint16_t)((crc << 1) ^ ((crc & 0x8000u) ? 0x1021u : 0));
            assert(sd_data_crc(state, byte) == crc);
        }
    }
}

static const char *const volume[] = {"0:", "1:"};
static const char *const dir[] = {"0:/photo", "1:/photo"};
static void mount_disk(unsigned d, bool format)
{
    BYTE work[512];
    assert(f_mount(NULL, volume[d], 0) == FR_OK);
    if (format) {
        MKFS_PARM opt = {.fmt = FM_FAT | FM_SFD};
        assert(f_mkfs(volume[d], &opt, work, sizeof(work)) == FR_OK);
    }
    assert(f_mount(&fs[d], volume[d], 1) == FR_OK);
    if (format) assert(f_mkdir(dir[d]) == FR_OK);
}
static void touch(const char *path)
{
    FIL file;
    assert(f_open(&file, path, FA_WRITE | FA_CREATE_NEW) == FR_OK);
    assert(f_close(&file) == FR_OK);
}
static void expect(unsigned d, unsigned expected)
{
    unsigned id;
    assert(photo_reserve_id(d, fs[d].id, dir[d], &id) == FR_OK);
    assert(id == expected);
}

static void check_write_window(void)
{
    static BYTE buf[16384 + 38];
    window = (nand_write_window_t){buf + 1, 16384 + 37};
    assert(!nand_window_sector(&window, buf, true));
    assert(!nand_window_sector(&window, buf + 1, false));
    assert(nand_window_sector(&window, buf + 1 + 31 * 512, true));
    assert(!nand_window_sector(&window, buf + 1 + 16384, true));
    window = (nand_write_window_t){0};
    for (unsigned d = 0; d < 2; ++d) {
        BYTE work[512];
        MKFS_PARM opt = {.fmt = FM_FAT | FM_SFD, .au_size = 4096};
        assert(f_mkfs(volume[d], &opt, work, sizeof(work)) == FR_OK);
        assert(f_mount(&fs[d], volume[d], 1) == FR_OK);
        const char *path = d ? "1:/TEST.TMP" : "0:/TEST.TMP";
        FIL file;
        UINT n;
        assert(f_open(&file, path, FA_WRITE | FA_CREATE_NEW) == FR_OK);
        eligible = 0;
        assert(nand_window_write(&window, &fs[0], &file, buf + 1, 16384 + 37, &n) == FR_OK);
        assert(n == 16384 + 37 && !window.base && window.bytes == 0);
        assert(f_sync(&file) == FR_OK && eligible == (d ? 0u : 32u));
        if (!d) {
            fail_write = true;
            assert(nand_window_write(&window, &fs[0], &file, buf, 16384, &n) != FR_OK);
            assert(!window.base && window.bytes == 0);
            fail_write = false;
        }
        (void)f_close(&file);
        assert(f_mount(NULL, volume[d], 0) == FR_OK);
    }
}

int main(void)
{
    check_crc();
    check_write_window();
    mount_disk(0, true);
    mount_disk(1, true);
    touch("0:/photo/IMG99999.BMP");
    touch("0:/photo/IMG1234567.BMP.bak");
    assert(f_unlink(dir[1]) == FR_OK);
    assert(photo_prepare_ids(0, fs[0].id, dir[0]) == FR_OK);
    assert(photo_prepare_ids(1, fs[1].id, dir[1]) == FR_OK);
    assert(f_stat(dir[1], NULL) == FR_NO_FILE); /* Entry leaves TF untouched. */
    assert(f_mkdir(dir[1]) == FR_OK);
    fail_write = true; /* Re-entry and first capture use the prepared ranges. */
    assert(photo_prepare_ids(0, fs[0].id, dir[0]) == FR_OK);
    expect(0, 100000);
    nand_offline = true; /* Already-reserved TF numbers need no NAND access. */
    expect(1, 0);
    assert(photo_prepare_ids(1, fs[1].id, dir[1]) == FR_OK);
    for (unsigned i = 1; i < 8; ++i) expect(1, i);
    unsigned blocked;
    assert(photo_reserve_id(1, fs[1].id, dir[1], &blocked) == FR_NOT_READY);
    nand_offline = false;
    fail_write = false;
    expect(1, 8);
    assert(f_unlink("0:/photo/IMG99999.BMP") == FR_OK);
    mount_disk(0, false);
    mount_disk(1, true); /* Blank replacement card. */
    nand_offline = true;
    assert(photo_reserve_id(1, fs[1].id, dir[1], &blocked) == FR_NOT_READY);
    nand_offline = false;
    expect(0, 100008); /* Remount abandons the tail of each reservation. */
    expect(1, 16);
    mount_disk(1, true);
    touch("1:/photo/img00300.tmp");
    assert(photo_prepare_ids(1, fs[1].id, dir[1]) == FR_OK);
    expect(1, 301);
    mount_disk(1, true);
    for (unsigned i = 309; i < 317; ++i) expect(1, i);
    expect(0, 100009);
    unsigned id;
    fail_write = true;
    assert(photo_reserve_id(1, fs[1].id, dir[1], &id) != FR_OK);
    fail_write = false;
    mount_disk(0, false);
    mount_disk(1, true);
    expect(1, 317);
    mount_disk(1, true);
    touch("1:/photo/IMG00500.JPEG");
    expect(1, 501);
    mount_disk(1, true);
    touch("1:/photo/img00777.mP4");
    expect(1, 778);
    mount_disk(1, true);
    touch("1:/photo/img4294967293.jpg");
    expect(1, UINT32_MAX - 1);
    assert(photo_reserve_id(1, fs[1].id, dir[1], &id) == FR_DENIED);
    puts("Storage tests passed");
}
