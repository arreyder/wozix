/* mount.h -- the Minix mount table (A2-1391). The direct kernel's SYS_VROOT
 * ops 1/2 (MOUNT/UMOUNT) and op 6 (MNTROW) drive the Bank-59 table: the
 * root at "/", plus /mnt and /home. */
#ifndef MAUX_MOUNT_H
#define MAUX_MOUNT_H

#define MAUX_MNT_SLOTS 3        /* "/", "/mnt", "/home" */

/* Mount SmartPort `unit` (1..8) at `dir` ("/mnt" or "/home"). 0 or -1. */
int maux_mount(unsigned int unit, const char *dir);
/* Unmount the fixed point `dir`. 0 or -1 (EBUSY on "/" and on open files). */
int maux_umount(const char *dir);
/* Fill units[] with the mounted unit of each slot (0 = not mounted). */
int maux_mount_list(unsigned char *units);
/* The fixed point for a slot. */
const char *maux_mount_point(unsigned int slot);

#endif /* MAUX_MOUNT_H */
