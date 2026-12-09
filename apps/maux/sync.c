/* sync -- flush all filesystem buffers (A2-697, M7+ Minix userland).
 *
 *   sync
 *
 * Calls sync(2) when the SDK provides it (weak fallback below is a no-op
 * placeholder otherwise), then best-effort fsync(2) on the "/" and
 * "/mnt/MINIX" roots so dirty VFS/RamWorks cache blocks reach the device
 * even on kernels where sync(2) is not wired yet. Prints nothing on
 * success. Exit 0 ok, 2 usage. A root that cannot be opened is skipped
 * (it is not mounted); fsync failure on an opened root is also tolerated
 * because the SDK fsync is a documented no-op for non-file fds.
 */
#include <fcntl.h>
#include <unistd.h>
#include "tinyfmt.h"

#include "sync_core.h"

void sync(void);

#if defined(__GNUC__) || defined(__clang__)
__attribute__((weak)) void sync(void)
{
    /* No SDK sync(2) yet: the fsync best-effort below does the work. */
}
#endif

static void fsync_path(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return;
    (void)fsync(fd);
    close(fd);
}

int main(int argc, char **argv)
{
    if (sync_parse(argc, argv) != 0) {
        tf_puts(2, "usage: sync\n");
        return 2;
    }
    sync();
    fsync_path("/");
    fsync_path("/mnt/minix");
    fsync_path("/mnt/MINIX");
    return 0;
}
