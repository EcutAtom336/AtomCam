/* Exercise the same list across bus resets and other-speed probes. */
static void check_usb_speeds(uint8_t *d, bool hid)
{
    const uint8_t qualifier[] = {10, 6, 0, 2, d[4], d[5], d[6], 64, 1, 0};
    uint8_t *cfg = d + 18;
    unsigned length = hid ? 100 : 32;
    assert(cfg[2] == length && !cfg[3]);
    for (int high = 1; high >= 0; --high) {
        uint8_t requests[][8] = {{0x80, 6, 0, 2}, {0x80, 6, 0, 7}, {0, 9, 1}};
        for (unsigned i = 0; i < 3; ++i) {
            atomcam_usb_select_speed(d, requests[i], high);
            bool hs = i == 1 ? !high : high;
            assert(cfg[1] == (i == 1 ? 7 : 2));
            assert(!memcmp(cfg + length, qualifier, sizeof(qualifier)));
            if (hid) {
                assert(cfg[31] == 64 && !cfg[32] && cfg[33] == (hs ? 7 : 8));
                assert(cfg[81] == 2 && cfg[82] == 0x0a);
                assert(cfg[74] == 8 && !cfg[75] && cfg[76] == (hs ? 7 : 8));
            }
            for (unsigned j = length - 14; j < length; j += 7) {
                assert(cfg[j] == 7 && cfg[j+1] == 5 && cfg[j+3] == 2);
                assert((cfg[j+4] | cfg[j+5] << 8) == (hs ? 512 : 64));
            }
        }
    }
}
