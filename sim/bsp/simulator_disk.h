#ifndef SIMULATOR_DISK_H
#define SIMULATOR_DISK_H

#define SIM_INTERNAL_DISK "./.int_disk"
#define SIM_EXTERNAL_DISK "./.ext_disk"

/* These functions never create a disk root. */
int simulator_external_available(void);
const char *simulator_media_disk(void);
int simulator_prepare_photo_dir(const char *disk);

#endif
