/* Shared PID-lease file helpers (A2-4141; originally A2-3696/A2-4120).
 * Used by both the Slot-1 WPU stream and the CoGS port so their flat
 * lease code is linked once into sha256sum.bin. */
#ifndef _MAUX_COGS_LEASE_H
#define _MAUX_COGS_LEASE_H

int maux_lease_unlink(const char *path);
int maux_lease_read_pid_at(const char *path);
int maux_lease_write_pid(int fd, int pid);
int maux_lock_release(int rfd, const char *rpath, int self);
void maux_lease_cleanup(int fd, const char *path, int self);

#endif
