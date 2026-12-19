/* maux SDK: POSIX directory reading over ProDOS directory blocks
 * (common/dir.c). Several directories may be open at once; each DIR holds
 * a 512-byte block buffer from malloc. "/", "/dev" and "/mnt" (maux's
 * synthetic directories) are not readable this way. */
#ifndef _MAUX_DIRENT_H
#define _MAUX_DIRENT_H
#ifndef _DIRENT_H
#define _DIRENT_H
#endif
#include <sys/types.h>
#define DT_UNKNOWN 0
#define DT_FIFO    1
#define DT_CHR     2
#define DT_DIR     4
#define DT_BLK     6
#define DT_REG     8
struct dirent {
    ino_t d_ino;            /* entry index in the directory (1-based) */
    unsigned char d_type;   /* DT_DIR or DT_REG */
    char d_name[31];        /* NUL-terminated, case-decoded; Minix v2 names
                             * reach 30 characters (ProDOS: 15) */
    /* ProDOS extras */
    unsigned char d_ptype;
    unsigned char d_storage;
    unsigned d_auxtype;
    unsigned long d_size;
    unsigned d_blocks;
};
typedef struct maux_dir DIR;
DIR *opendir(const char *path);
struct dirent *readdir(DIR *dir);
int closedir(DIR *dir);
void rewinddir(DIR *dir);
#endif
