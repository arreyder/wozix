#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <kstat.h>

struct snap { unsigned long vbl, tick, idle, kern, psum; int n; };

static void snap(struct snap *s)
{
    struct maux_kstat_sys ks;
    struct maux_kstat_mask m;
    int i;
    unsigned long p = 0;
    struct maux_tickinfo ti;
    if (maux_kstat_sys(&ks) != 0 || maux_kstat_mask(&m) != 0 || maux_tick(&ti) != 0) {
        puts("KPERR");
        exit(1);
    }
    for (i = 0; i < MAUX_PCB_MAX; ++i) {
        if (maux_kstat_live(&m, i)) {
            struct maux_kstat_proc kp;
            if (maux_kstat_proc((unsigned char)i, &kp) == 0)
                p += (unsigned long)kp.cpu_ticks;
        }
    }
    s->vbl = ks.ticks; s->tick = ti.ticks; s->idle = ks.idle_ticks;
    s->kern = ks.kern_ticks; s->psum = p; s->n = m.count;
}

/* lsbin/dubin repeat counts: the test needs >= 500 ticks per run and
 * stable tick-vs-cycle ratios. Raise them if the walks get faster
 * (GETDENTS took 6 passes under the floor, A2-3857). */
static int walk_dir(const char *path, int recurse, int do_lstat, unsigned long *files)
{
    DIR *d = opendir(path);
    struct dirent *de;
    if (!d) return -1;
    while ((de = readdir(d)) != 0) {
        const char *nm = de->d_name;
        if (!nm[0] || (nm[0] == '.' && (!nm[1] || (nm[1] == '.' && !nm[2]))))
            continue;
        ++*files;
        if (do_lstat) {
            char p[256];
            struct stat st;
            unsigned n = (unsigned)strlen(path);
            if (n > 240) n = 240;
            memcpy(p, path, n);
            if (n && p[n-1] != '/') p[n++] = '/';
            strncpy(p+n, nm, sizeof(p)-1-n);
            p[sizeof(p)-1] = 0;
            if (lstat(p, &st) == 0) (void)st.st_size;
        }
        if (recurse && de->d_type == DT_DIR) {
            char p[256];
            unsigned n = (unsigned)strlen(path);
            if (n > 240) n = 240;
            memcpy(p, path, n);
            if (n && p[n-1] != '/') p[n++] = '/';
            strncpy(p+n, nm, sizeof(p)-1-n);
            p[sizeof(p)-1] = 0;
            (void)walk_dir(p, recurse, do_lstat, files);
        }
    }
    closedir(d);
    return 0;
}

int main(int argc, char **argv)
{
    struct snap a, b;
    const char *mode = argc > 1 ? argv[1] : "idle";
    unsigned long files = 0;
    int i;
    snap(&a);
    if (!strcmp(mode, "noop")) {
    } else if (!strcmp(mode, "idle")) {
        sleep(30);
    } else if (!strcmp(mode, "lsbin")) {
        for (i = 0; i < 24; ++i) walk_dir("/bin", 0, 0, &files);
    } else if (!strcmp(mode, "dubin")) {
        struct stat st;
        for (i = 0; i < 24; ++i) {
            if (lstat("/bin", &st) == 0) (void)st.st_size;
            walk_dir("/bin", 1, 0, &files);
        }
    } else if (!strcmp(mode, "lsalg")) {
        for (i = 0; i < 100; ++i) walk_dir("/", 0, 1, &files);
    }
    snap(&b);
    printf("KSTAT vbl=%lu tick=%lu idle=%lu kern=%lu psum=%lu user=%lu files=%lu n=%d\n",
           b.vbl - a.vbl, b.tick - a.tick, b.idle - a.idle, b.kern - a.kern,
           b.psum - a.psum,
           (b.psum - a.psum) - (b.idle - a.idle), files, b.n);
    return 0;
}
