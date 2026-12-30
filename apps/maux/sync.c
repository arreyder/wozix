/* sync -- flush all filesystem buffers (A2-697, M7+ Minix userland).
 *
 *   sync
 *
 * Calls sync(2): on the ProDOS-free kernel a flush of the file layer that
 * leaves the volume clean (A2-902), elsewhere a no-op (A2-701), then best-effort fsync(2) on the "/" and
 * "/mnt/MINIX" roots so dirty VFS/RamWorks cache blocks reach the device
 * even on kernels where sync(2) is not wired yet. Prints nothing on
 * success. Exit 0 ok, 2 usage. A root that cannot be opened is skipped
 * (it is not mounted); fsync failure on an opened root is also tolerated
 * because the SDK fsync is a documented no-op for non-file fds.
 */

#include "cli_help.h"
#include <fcntl.h>
#include <unistd.h>
#include "tinyfmt.h"

#include "sync_core.h"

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
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        tf_puts(2, "usage: sync\n");
        return 0;
    }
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
