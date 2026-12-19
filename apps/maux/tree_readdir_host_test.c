/* tree_readdir_host_test.c -- A2-1835 shared-buffer readdir regression.
 *
 * sdk/maux dir.c returns one shared per-DIR slot (&d->ent.p) from every
 * readdir() call, so a caller that keeps the previous `struct dirent *`
 * across the next call reads the *new* entry's bytes.  glibc returns a
 * distinct buffer per entry, which is why the host differential for tree
 * (scripts/test-a21822-tools.py) did not catch the A2-1826 rejection.
 *
 * This test links the real apps/maux/tree.c against a mock opendir/readdir/
 * closedir that emulates the SDK's single-slot semantics (and can include or
 * omit "." / ".." the way ProDOS and synthetic directories do), then checks
 * the exact tree output for a nested fixture.  scripts/
 * test-a21835-tree-readdir.sh compiles it twice: the fixed tree.c must print
 * OK and exit 0, the base revision (3cb965f5) must print MISMATCH and exit 3
 * -- that is the reproduction half of the regression.
 *
 * The test binary is built with -Dmain=tree_main so tree.c's entry point can
 * be called directly; stdout is redirected to a scratch file to compare bytes.
 */
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int tree_main(int argc, char **argv);

/* ---- fixture: /a21835 (and /nodots) ------------------------------------- */

struct md_ent {
    const char *name;
    unsigned char type;
    const struct md_ent *kids; /* NULL, or a list ended by name == NULL */
};

static const struct md_ent kids_inner[] = {
    { "leaf", DT_REG, 0 },
    { 0, 0, 0 }
};
static const struct md_ent kids_sub[] = {
    { "inner", DT_DIR, kids_inner },
    { "note", DT_REG, 0 },
    { 0, 0, 0 }
};
static const struct md_ent kids_root[] = {
    { "alpha", DT_REG, 0 },
    { "sub", DT_DIR, kids_sub },
    { "zeta", DT_REG, 0 },
    /* A2-1920: a Minix v2 30-character name must survive tree's copy */
    { "abcdefghijklmnopqrstuvwxyz1234", DT_REG, 0 },
    { 0, 0, 0 }
};

/* ---- single-slot mock --------------------------------------------------- */

struct md_dir {
    const struct md_ent *kids;
    int pos;              /* 0 = ".", 1 = "..", 2+i = kids[i] */
    int dots;             /* return "." / ".." like some directories do */
    struct dirent slot;   /* the ONE buffer per DIR, as in sdk/maux dir.c */
};

static int md_dots = 1;   /* current mode, set by run_tree() */

static int md_isroot(const char *path, const char **rest)
{
    if (!strcmp(path, "/a21835") || !strcmp(path, "/nodots")) {
        *rest = 0;
        return 1;
    }
    if (!strncmp(path, "/a21835/", 8)) {
        *rest = path + 8;
        return 1;
    }
    if (!strncmp(path, "/nodots/", 8)) {
        *rest = path + 8;
        return 1;
    }
    return 0;
}

static const struct md_ent *md_lookup(const char *path)
{
    const struct md_ent *kids = kids_root;
    const char *p;

    if (!md_isroot(path, &p))
        return 0;
    if (!p)
        return kids_root;
    for (;;) {
        const char *slash = strchr(p, '/');
        size_t n = slash ? (size_t)(slash - p) : strlen(p);
        const struct md_ent *e;

        for (e = kids; e->name; ++e)
            if (strlen(e->name) == n && !strncmp(e->name, p, n))
                break;
        if (!e->name)
            return 0;
        if (!slash)
            return e->kids;
        kids = e->kids;
        if (!kids)
            return 0;
        p = slash + 1;
    }
}

DIR *opendir(const char *path)
{
    const struct md_ent *kids = md_lookup(path);
    struct md_dir *d;

    if (!kids)
        return 0;
    d = malloc(sizeof *d);
    if (!d)
        return 0;
    d->kids = kids;
    d->pos = 0;
    d->dots = md_dots;
    memset(&d->slot, 0, sizeof d->slot);
    return (DIR *)d;
}

struct dirent *readdir(DIR *dirp)
{
    struct md_dir *d = (struct md_dir *)dirp;
    const struct md_ent *e;

    if (d->dots && d->pos == 0) {
        snprintf(d->slot.d_name, sizeof d->slot.d_name, ".");
        d->slot.d_type = DT_DIR;
        d->pos = 1;
        return &d->slot;
    }
    if (d->dots && d->pos == 1) {
        snprintf(d->slot.d_name, sizeof d->slot.d_name, "..");
        d->slot.d_type = DT_DIR;
        d->pos = 2;
        return &d->slot;
    }
    e = &d->kids[d->dots ? d->pos - 2 : d->pos];
    if (!e->name)
        return 0;
    d->pos++;
    snprintf(d->slot.d_name, sizeof d->slot.d_name, "%s", e->name);
    d->slot.d_type = e->type;
    return &d->slot;
}

int closedir(DIR *dirp)
{
    free(dirp);
    return 0;
}

/* ---- run tree and capture fd 1 ------------------------------------------ */

static char got[4096];

static int run_tree(const char *root, int dots)
{
    char tmp[] = "/tmp/a21835-tree.XXXXXX";
    char rootarg[32];
    char *argv[2];
    int fd, saved, rc;
    ssize_t n;
    size_t len = 0;

    fd = mkstemp(tmp);
    if (fd < 0 || (saved = dup(1)) < 0 || dup2(fd, 1) < 0) {
        perror("a21835: scratch");
        exit(2);
    }
    close(fd);
    snprintf(rootarg, sizeof rootarg, "%s", root);
    argv[0] = (char *)"tree";
    argv[1] = rootarg;
    md_dots = dots;
    rc = tree_main(2, argv);
    fflush(stdout);
    if (dup2(saved, 1) < 0) {
        perror("a21835: restore");
        exit(2);
    }
    close(saved);
    fd = open(tmp, O_RDONLY);
    if (fd < 0) {
        perror("a21835: open");
        exit(2);
    }
    while (len + 1 < sizeof got &&
           (n = read(fd, got + len, sizeof got - 1 - len)) > 0)
        len += (size_t)n;
    close(fd);
    unlink(tmp);
    got[len] = 0;
    return rc;
}

static const char *want(const char *root)
{
    static char buf[512];

    snprintf(buf, sizeof buf,
             "%s\n"
             "|-- alpha\n"
             "|-- sub\n"
             "|   |-- inner\n"
             "|   |   `-- leaf\n"
             "|   `-- note\n"
             "|-- zeta\n"
             "`-- abcdefghijklmnopqrstuvwxyz1234\n"
             "\n"
             "2 directories, 5 files\n", root);
    return buf;
}

int main(int argc, char **argv)
{
    int checks = 0, failed = 0;
    struct dirent *a, *b, *c;
    const char *root;
    int dots, rc;
    DIR *d;

    /* tree.c keeps its walk state in file-scope statics, so one process runs
     * ONE case; the driver (scripts/test-a21835-tree-readdir.sh) invokes this
     * binary once with dots and once without (ProDOS has no dot entries). */
    if (argc != 2) {
        fprintf(stderr, "usage: %s /a21835|/nodots\n", argv[0]);
        return 2;
    }
    root = argv[1];
    if (!strcmp(root, "/a21835"))
        dots = 1;
    else if (!strcmp(root, "/nodots"))
        dots = 0;
    else {
        fprintf(stderr, "usage: %s /a21835|/nodots\n", argv[0]);
        return 2;
    }

    /* The mock must be single-slot, or this test cannot catch the bug:
     * three consecutive readdir() reads return the same address. */
    d = opendir(root);
    a = d ? readdir(d) : 0;
    b = d ? readdir(d) : 0;
    c = d ? readdir(d) : 0;
    checks++;
    if (!(d && a && b && c && a == b && b == c)) {
        failed++;
        fprintf(stderr, "FAIL: mock readdir() is not single-slot (%p %p %p)\n",
                (void *)a, (void *)b, (void *)c);
    }
    checks++;
    if (!(c && !strcmp(c->d_name, "alpha") && c->d_type == DT_REG)) {
        failed++;
        fprintf(stderr, "FAIL: mock entry after the dots is not alpha\n");
    }
    if (d)
        closedir(d);

    rc = run_tree(root, dots);
    checks++;
    if (rc != 0 || strcmp(got, want(root))) {
        failed++;
        fprintf(stderr,
                "FAIL: %s (dots=%d) rc=%d\n--- got ---\n%s--- want ---\n%s",
                root, dots, rc, got, want(root));
    }

    printf("tree_readdir %s: %d checks, %d failed\n", root, checks, failed);
    if (failed) {
        printf("MISMATCH\n");
        return 3;
    }
    printf("OK\n");
    return 0;
}
