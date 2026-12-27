/* Direct-workstation Bank 58 flat filesystem. */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "kbind.h"

extern int b59_copy_in(void *ctx, void *dst, uint16_t src, uint16_t len);
extern int b59_copy_out(void *ctx, uint16_t dst, const void *src, uint16_t len);
extern void mx_irq_gap(void);

static void zero_bytes(uint8_t *bytes, unsigned length)
{
    while (length) {
        unsigned chunk = length > 16 ? 16 : length;
        memset(bytes, 0, chunk);
        bytes += chunk;
        length -= chunk;
        mx_irq_gap();
    }
}

enum { ROOT_FS = 0x01, BAD_REF = 0x43, MISSING = 0x46, DUP = 0x47,
       FULL = 0x48, EOF_CODE = 0x4c, ACCESS = 0x4e, PARAM = 0x53,
       NOTDIR = 0xec, ISDIR = 0xed, NOTEMPTY = 0xee };    /* pdos.c E_NOTDIR etc. */

static struct entry {
    char name[31];
    uint16_t size, uid, mode;
    uint8_t gid, mount, head;
} files[32];

#include "pages.inc"

static uint16_t uid;
static uint8_t gid;

static bool allowed(const struct entry *entry, unsigned want)
{
    unsigned shift = uid == entry->uid ? 6 : gid == entry->gid ? 3 : 0;
    return !uid || ((entry->mode >> shift) & want) == want;
}

static struct handle {
    struct entry *entry;
    uint32_t pos;
    uint8_t dir, exec;
} handles[8];

static uint8_t args[18];
static char path[130], second[130];
static uint8_t dir_block[512];
static struct entry roots[2] = {
    {.mode = 01777, .mount = 0},
    {.mode = 0755, .mount = 1},
};

/* A2-1820: one level of directories.  The table stays flat: a directory
 * is an entry with DIRF in its mode, and a file inside it is the entry
 * named "dir/file".  The two mount roots are directories too.  This is what
 * `mktemp -d` (and any `mkdir /tmp/x`) needs; deeper trees stay refused. */
#define DIRF 0x4000u

static bool is_root(const struct entry *e)
{
    return e == &roots[0] || e == &roots[1];
}

static bool is_dir(const struct entry *e)
{
    return is_root(e) || (e->mode & DIRF);
}

static bool in_scope(const struct entry *d, const struct entry *f)
{
    if (!f->name[0] || f->mount != d->mount)
        return false;
    if (is_root(d))
        return !strchr(f->name, '/');
    size_t n = strlen(d->name);
    return !strncmp(f->name, d->name, n) && f->name[n] == '/';
}

static const char *leaf(const struct entry *d, const struct entry *f)
{
    return is_root(d) ? f->name : f->name + strlen(d->name) + 1;
}

static unsigned file_count(const struct entry *d)
{
    unsigned count = 0;
    for (unsigned i = 0; i < 32; ++i)
        count += in_scope(d, &files[i]);
    return count;
}

static unsigned dir_size(const struct entry *d)
{
    return (file_count(d) + 13) / 13 * 512;
}

static uint8_t access_of(const struct entry *entry)
{
    return entry->mode & 0222 ? 0xe3 : 0x21;
}

static uint16_t get16(const uint8_t *p)
{
    return p[0] | (uint16_t)p[1] << 8;
}

static uint32_t get24(const uint8_t *p)
{
    return get16(p) | (uint32_t)p[2] << 16;
}

static void put24(uint8_t *p, uint32_t value)
{
    p[0] = value;
    p[1] = value >> 8;
    p[2] = value >> 16;
}

static uint16_t entry_ino(const struct entry *entry)
{
    if (entry == &roots[0])
        return 1;
    if (entry == &roots[1])
        return 2;
    return (uint16_t)(entry - files + 3);
}

/* A2-3860: 22-byte little-endian stat record, pdos.h PD_STAT layout. */
static void fill_stat(const struct entry *entry, uint8_t *out)
{
    unsigned mode = (entry->mode & 07777) |
                    (is_dir(entry) ? 0040000 : 0100000);
    unsigned size = is_dir(entry) ? 0 : entry->size;
    unsigned blocks = size ? (size + 511) >> 9 : 1;
    uint16_t ino = entry_ino(entry);

    memset(out, 0, 22);
    out[0] = ino;
    out[1] = ino >> 8;
    out[2] = mode;
    out[3] = mode >> 8;
    out[4] = entry->uid;
    out[5] = entry->uid >> 8;
    out[6] = entry->gid;
    out[8] = is_dir(entry) ? 2 : 1;
    out[10] = size;
    out[11] = size >> 8;
    out[14] = blocks;
    out[15] = blocks >> 8;
    out[20] = 0x80;                 /* dev: tmpfs mount marker */
}

static uint8_t directory_entry(uint8_t *item, const char *name, uint8_t type)
{
    uint8_t length = 0;

    while (*name && length < 15)
        item[++length] = *name++;
    item[0] = type << 4 | length;
    return length;
}

static void make_directory(struct entry *root, unsigned block)
{
    zero_bytes(dir_block, sizeof dir_block);
    dir_block[0] = block;
    if ((block + 1) * 512 < dir_size(root))
        dir_block[2] = block + 2;
    unsigned slot = 0, skip = block ? 13 * block - 1 : 0;
    if (!block) {
        uint8_t *head = dir_block + 4;
        directory_entry(head, "DIR", 0x0e);
        head[0x1e] = access_of(root);
        head[0x1f] = 39;
        head[0x20] = 13;
        head[0x21] = file_count(root);
        ++slot;
    }
    for (unsigned i = 0; i < 32 && slot < 13; ++i) {
        struct entry *entry = &files[i];
        if (!in_scope(root, entry))
            continue;
        if (skip) {
            --skip;
            continue;
        }
        uint8_t *item = dir_block + 4 + 39 * slot++;
        if (entry->mode & DIRF) {
            directory_entry(item, leaf(root, entry), 0x0d);
            item[0x10] = 0x0f;
            item[0x1e] = access_of(entry);
            item[0x11] = i + 3;
            continue;
        }
        directory_entry(item, leaf(root, entry), entry->size <= 512 ? 1 : 2);
        item[0x10] = entry->mode & 0111 ? 6 : 4;
        item[0x11] = i + 3;
        item[0x13] = (entry->size + 511) >> 9;
        put24(item + 0x15, entry->size);
        item[0x1d] = 0x80;
        item[0x1e] = access_of(entry);
    }
}

static char prefix[66];
static uint8_t raw_name[64];

static bool read_path(uint16_t list, char *out)
{
    uint8_t param[2], len;

    if (b59_copy_in(0, param, list, 2))
        return false;
    uint16_t start = get16(param);
    if (b59_copy_in(0, &len, start, 1) || !len || len > sizeof raw_name ||
        b59_copy_in(0, raw_name, start + 1, len))
        return false;
    char *marker = out;
    if ((raw_name[0] & 0x7f) != '/') {
        strcpy(out, prefix);
        marker += strlen(out);
        if (marker > out && marker[-1] == '/')
            --marker;
    }
    unsigned i = 0;
    while (i < len) {
        while (i < len && (raw_name[i] & 0x7f) == '/')
            ++i;
        unsigned first = i;
        while (i < len && (raw_name[i] & 0x7f) != '/') {
            if (!(raw_name[i] & 0x7f))
                return false;
            ++i;
        }
        unsigned count = i - first;
        if (!count || (count == 1 && (raw_name[first] & 0x7f) == '.'))
            continue;
        if (count == 2 && (raw_name[first] & 0x7f) == '.' &&
            (raw_name[first + 1] & 0x7f) == '.') {
            while (marker > out && *--marker != '/')
                ;
            continue;
        }
        *marker++ = '/';
        while (first < i)
            *marker++ = raw_name[first++] & 0x7f;
    }
    if (marker == out)
        *marker++ = '/';
    *marker = 0;
    return true;
}

static struct entry *mount_name(const char **name)
{
    const char *p = *name;
    struct entry *root;

    if (!strncmp(p, "/tmp", 4)) {
        root = &roots[0];
        p += 4;
    } else if (!strncmp(p, "/var/run", 8)) {
        root = &roots[1];
        p += 8;
    } else {
        return 0;
    }
    if (*p && *p != '/')
        return 0;
    *name = *p ? p + 1 : p;
    return root;
}

static bool may_remove(const struct entry *root, const struct entry *entry)
{
    return allowed(root, 3) &&
        (!(root->mode & 01000) || !uid || uid == root->uid || uid == entry->uid);
}

static uint8_t names(uint8_t cmd, uint16_t list)
{
    struct entry *root, *parent, *entry = 0, *vacant = 0, *dest = 0;
    const char *name = path, *target = second;

    if (b59_copy_in(0, prefix, 0x0820, sizeof prefix))
        return PARAM;
    if (!read_path(list + 1, path))
        return ROOT_FS;
    root = mount_name(&name);
    if (cmd == 0xc2 || cmd == 0xda) {
        if (!read_path(list + 3, second))
            return ROOT_FS;
        dest = mount_name(&target);
        if (root != dest || (root && cmd == 0xda))
            return ACCESS;
    }
    if (!root)
        return ROOT_FS;
    parent = root;
    bool dir = !*name || !strcmp(name, ".");
    if (dir)
        entry = root;
    else {
        const char *slash = strchr(name, '/');
        if (slash) {                    /* A2-1820: "dir/leaf", one level */
            size_t n = (size_t)(slash - name);
            if (!slash[1] || strchr(slash + 1, '/') || n >= sizeof files[0].name)
                return MISSING;
            parent = 0;
            for (unsigned i = 0; i < 32; ++i)
                if (files[i].name[0] && files[i].mount == root->mount &&
                    (files[i].mode & DIRF) && !strncmp(files[i].name, name, n) &&
                    !files[i].name[n]) {
                    parent = &files[i];
                    break;
                }
            if (!parent)
                return MISSING;
        }
        for (unsigned i = 0; i < 32; ++i) {
            mx_irq_gap();
            if (!files[i].name[0]) {
                if (!vacant)
                    vacant = &files[i];
            } else if (files[i].mount == root->mount && !strcmp(name, files[i].name)) {
                entry = &files[i];
                break;
            }
        }
    }
    if (entry && is_dir(entry))
        dir = true;
    if (cmd == 0xc0) {
        if (entry)
            return DUP;
        if (!allowed(parent, 3))
            return ACCESS;
        if (strlen(name) >= sizeof files[0].name)
            return PARAM;
        if (!vacant)
            return FULL;
        if (b59_copy_in(0, args, list, 12))
            return PARAM;
        vacant->mount = root->mount;
        if (args[4] == 0x0f || args[7] == 0x0d) {
            if (parent != root)         /* one level of directories */
                return ACCESS;
            vacant->mode = DIRF | 0755;
        } else {
            vacant->mode = args[3] & 2 ? 0644 : 0444;
            if (args[4] == 6 || args[4] == 0xff)
                vacant->mode |= 0111;
        }
        vacant->uid = uid;
        vacant->gid = gid;
        strcpy(vacant->name, name);
        return 0;
    }
    if (!entry)
        return MISSING;
    if (cmd == 0xde) {                  /* A2-3860 PD_STAT path/access */
        if (!allowed(parent, 1))
            return ACCESS;
        if (b59_copy_in(0, args, list, 6))
            return PARAM;
        if (args[0] == 4) {
            if (args[4] || (args[3] & (uint8_t)~7))
                return PARAM;
            if ((args[3] & 1) && !is_dir(entry) && !(entry->mode & 0111))
                return ACCESS;
            return allowed(entry, args[3]) ? 0 : ACCESS;
        }
        {
            uint16_t out = get16(args + 3);
            if (args[0] != 2)
                return PARAM;
            if (out < 0x200 || out >= 0xc000 || 22 > 0xc000 - out)
                return PARAM;
            fill_stat(entry, dir_block);
            return b59_copy_out(0, out, dir_block, 22) ? PARAM : 0;
        }
    }
    if (cmd == 0xc6) {                  /* A2-1820: SET_PREFIX (cd) */
        if (!dir)
            return NOTDIR;
        size_t n = strlen(path);        /* read_path: absolute, ".." folded */
        if (n + 2 > sizeof prefix)
            return 0x40;
        strcpy(prefix, path);
        if (prefix[n - 1] != '/') {
            prefix[n++] = '/';
            prefix[n] = 0;
        }
        return b59_copy_out(0, 0x0820, prefix, n + 1) ? PARAM : 0;
    }
    if (cmd == 0xc2) {
        if (dir || !may_remove(parent, entry))
            return ACCESS;
        {   /* A2-1820: same directory only -- target's "dir/" must match */
            size_t pre = is_root(parent) ? 0 : strlen(parent->name) + 1;
            if (strncmp(target, name, pre) || strchr(target + pre, '/'))
                return PARAM;
            if (!target[pre] || !strcmp(target + pre, ".") || !strcmp(target + pre, ".."))
                return PARAM;
        }
        if (strlen(target) >= sizeof entry->name)
            return PARAM;
        if (!strcmp(name, target))
            return 0;
        for (unsigned i = 0; i < 32; ++i) {
            mx_irq_gap();
            if (files[i].mount == root->mount && !strcmp(files[i].name, target)) {
                if ((files[i].mode & DIRF) || !may_remove(parent, &files[i]))
                    return ACCESS;
                for (unsigned j = 0; j < 8; ++j)
                    if (handles[j].entry == &files[i])
                        return ACCESS;
                resize(&files[i], 0);
                files[i].name[0] = 0;
                break;
            }
        }
        strcpy(entry->name, target);
        return 0;
    }
    if (cmd == 0xc1) {
        uint8_t count;
        if (b59_copy_in(0, &count, list, 1))
            return PARAM;
        if (count & 0x80) {             /* A2-3692: SYS_XUNLINK, see pdos.c */
            if (count != 0x81 && count != 0x82)
                return PARAM;
            if (dir != (count == 0x82))
                return dir ? ISDIR : NOTDIR;
        }
        if (is_root(entry) || !may_remove(parent, entry))
            return ACCESS;
        if (dir && file_count(entry))   /* A2-1820: rmdir needs it empty */
            return NOTEMPTY;
        for (unsigned i = 0; i < 8; ++i)
            if (handles[i].entry == entry)
                return ACCESS;
        resize(entry, 0);
        entry->name[0] = 0;
        return 0;
    }
    if (cmd == 0xc4) {
        uint8_t run;
        if (b59_copy_in(0, &run, KB_XGFI, 1))
            return PARAM;
        if (run && !(entry->mode & 0111))
            return ACCESS;
        memset(args, 0, 15);
        args[0] = access_of(entry);
        args[1] = dir ? 0x0f : entry->mode & 0111 ? 6 : 4;
        args[4] = dir ? 0x0d : 1;
        args[5] = dir ? dir_size(entry) >> 9 : (entry->size + 511) >> 9;
        return b59_copy_out(0, list + 3, args, 15) ? PARAM : 0;
    }
    if (cmd == 0xc3 || cmd == 0xd8) {
        if (is_root(entry) || (uid && uid != entry->uid))
            return ACCESS;
        if (b59_copy_in(0, args, list, 14))
            return PARAM;
        if (cmd == 0xc3)
            entry->mode = args[3] & 2 ? entry->mode | 0200 : entry->mode & ~0222;
        else {
            if (uid && (args[3] & 2))
                return ACCESS;
            if (args[3] & 1)
                entry->mode = (get16(args + 4) & 0777) | (entry->mode & DIRF);
            if (args[3] & 2)
                entry->uid = get16(args + 6);
            if (args[3] & 4)
                entry->gid = args[8];
        }
        return 0;
    }
    if (cmd == 0xc8) {
        uint8_t intent = 0;
        if (list == KB_LOADER) {
            if (dir || !(entry->mode & 0111) || !allowed(entry, 1))
                return ACCESS;
        } else {
            if (b59_copy_in(0, &intent, KB_ROI, 1))
                return PARAM;
            if (intent & KB_OFTF_RO ? !allowed(entry, 4)
                : intent & KB_OFTF_AP ? !allowed(entry, 2)
                : !allowed(entry, 4) && !allowed(entry, 2))
                return ACCESS;
        }
        unsigned i;
        for (i = 0; i < 8 && handles[i].entry; ++i)
            ;
        if (i == 8)
            return 0x42;
        args[0] = i + 0x10;
        if (b59_copy_out(0, list + 5, args, 1))
            return PARAM;
        handles[i].entry = entry;
        handles[i].dir = dir;
        handles[i].exec = list == KB_LOADER;
        handles[i].pos = 0;
        return 0;
    }
    return ACCESS;
}

static uint8_t by_handle(uint8_t cmd, uint16_t list)
{
    if (cmd == 0xcc && !args[1]) {
        for (unsigned i = 0; i < 8; ++i)
            handles[i].entry = 0;
        return 0;
    }
    unsigned ref = (uint8_t)(args[1] - 0x10);
    if (ref >= 8 || !handles[ref].entry)
        return BAD_REF;
    struct handle *h = &handles[ref];
    struct entry *entry = h->entry;
    if (cmd == 0xcc) {
        h->entry = 0;
        return 0;
    }
    if (cmd == 0xcd)
        return 0;
    uint16_t size = h->dir ? dir_size(entry) : entry->size;
    if (cmd == 0xce) {
        h->pos = get24(args + 2);
        return 0;
    }
    if (cmd == 0xcf || cmd == 0xd1) {
        put24(args, cmd == 0xcf ? h->pos : size);
        return b59_copy_out(0, list + 2, args, 3) ? PARAM : 0;
    }
    if (cmd == 0xd0) {
        uint32_t value = get24(args + 2);
        if (h->dir || !allowed(entry, 2))
            return ACCESS;
        if (value > 0xffff || !resize(entry, value))
            return FULL;
        if (h->pos > value)
            h->pos = value;
        return 0;
    }
    if (cmd == 0xde) {                  /* A2-3860 PD_STAT handle/ref */
        uint16_t out = get16(args + 3);
        if (out < 0x200 || out >= 0xc000 || 22 > 0xc000 - out)
            return PARAM;
        fill_stat(entry, dir_block);
        return b59_copy_out(0, out, dir_block, 22) ? PARAM : 0;
    }
    if (cmd == 0xdc) {                  /* gh#33 PD_GETDENTS: see pdos.h */
        uint16_t buf = get16(args + 2), max = get16(args + 4), off = 0;
        uint8_t flags = args[6], hdr = flags & 2 ? 21 : 4;
        /* The cursor is a file-table slot, not a count of entries returned:
         * unlinking an earlier entry between calls must not skip a later one. */
        unsigned next = h->pos < 32 ? (unsigned)h->pos : 32;
        bool eof = true;
        if (!h->dir)
            return NOTDIR;
        if (max > 512)
            max = 512;                  /* dir_block / kernel XFER cap */
        if (buf < 0x200 || buf >= 0xc000 || max > 0xc000 - buf)
            return PARAM;
        for (unsigned i = next; i < 32; ++i) {
            struct entry *f = &files[i];
            const char *nm;
            unsigned nl, reclen;
            uint8_t *r;
            if (!in_scope(entry, f))
                continue;
            nm = leaf(entry, f);
            nl = strlen(nm);
            reclen = hdr + nl;
            if (off + reclen > max) { eof = false; break; }
            r = dir_block + off;
            r[0] = i + 3;
            r[1] = 0;
            if (flags & 2) {
                unsigned mode = (f->mode & 07777) | (is_dir(f) ? 0040000 : 0100000);
                unsigned size = is_dir(f) ? 0 : f->size;
                unsigned blocks = size ? (size + 511) >> 9 : 1;
                if (flags & 1)
                    memset(r + 2, 0, 18);
                else {
                    r[2] = mode; r[3] = mode >> 8;
                    r[4] = f->uid; r[5] = f->uid >> 8;
                    r[6] = f->gid; r[7] = 0;
                    r[8] = is_dir(f) ? 2 : 1; r[9] = 0;
                    r[10] = size; r[11] = size >> 8;
                    r[12] = 0; r[13] = 0;   /* tmpfs sizes are u16 */
                    r[14] = blocks; r[15] = blocks >> 8;
                    r[16] = r[17] = r[18] = r[19] = 0;
                }
                r[20] = nl;
            } else {
                r[2] = flags & 1 ? 0 : is_dir(f) ? 4 : 8;
                r[3] = nl;
            }
            memcpy(r + hdr, nm, nl);
            off += reclen;
            next = i + 1;
        }
        if (!off && !eof)
            return PARAM;               /* nothing fit, cursor unmoved */
        if (off && b59_copy_out(0, buf, dir_block, off))
            return PARAM;
        args[0] = off;
        args[1] = off >> 8;
        if (b59_copy_out(0, list + 7, args, 2))
            return PARAM;
        h->pos = next;                  /* only once the caller has it all */
        return 0;
    }
    uint16_t len = get16(args + 4), buffer = get16(args + 2);
    if (!len)
        return b59_copy_out(0, list + 6, args + 4, 2) ? PARAM : 0;
    if (buffer < 0x200 || buffer >= 0xc000 || len > 0xc000 - buffer)
        return PARAM;
    if (cmd == 0xca) {
        if (!h->exec && !allowed(entry, 4))
            return ACCESS;
        if (h->pos >= size)
            len = 0;
        else if (len > size - h->pos)
            len = size - h->pos;
        if (h->dir) {
            unsigned off = h->pos & 511;
            if (len > 512 - off)
                len = 512 - off;
            if (len) {
                make_directory(entry, h->pos >> 9);
                if (b59_copy_out(0, buffer, dir_block + off, len))
                    return PARAM;
            }
        } else if (len && !transfer(entry, h->pos, buffer, len, false))
            return PARAM;
    } else if (cmd == 0xcb) {
        if (h->dir || !allowed(entry, 2))
            return ACCESS;
        uint32_t end = h->pos + len;
        if (end > 0xffff || (end > size && !resize(entry, end)))
            return FULL;
        if (len && !transfer(entry, h->pos, buffer, len, true))
            return PARAM;
    } else {
        return PARAM;
    }
    h->pos += len;
    args[0] = len;
    args[1] = len >> 8;
    if (b59_copy_out(0, list + 6, args, 2))
        return PARAM;
    return cmd == 0xca && !len ? EOF_CODE : 0;
}

uint8_t backend_call(uint8_t cmd)
{
    volatile const uint8_t *copy_cells = (volatile const uint8_t *)0xf7;
    uint16_t list = copy_cells[0] | (uint16_t)copy_cells[1] << 8;
    static bool initialized;
    if (!initialized) {
        init_pages();
        initialized = true;
    }
    if (b59_copy_in(0, args, 0xbf10, 8))
        return PARAM;
    uid = get16(args + 5);
    gid = args[7];
    if (cmd < 0xca || cmd == 0xd8 || cmd == 0xda)
        return names(cmd, list);
    if (cmd == 0xde) {
        uint8_t kind;
        if (b59_copy_in(0, &kind, list, 1))
            return PARAM;
        if (kind != 3)
            return names(cmd, list);
    }

    unsigned len = cmd == 0xdc ? 7 : cmd == 0xde ? 6 :
                   cmd <= 0xcb ? 6 : cmd <= 0xcd ? 2 : 5;
    if (b59_copy_in(0, args, list, len))
        return PARAM;
    return by_handle(cmd, list);
}
