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
       FULL = 0x48, EOF_CODE = 0x4c, ACCESS = 0x4e, PARAM = 0x53 };

static struct entry {
    char name[31];
    uint16_t size, uid, mode;
    uint8_t gid, mount, head;
} files[32];

#include "pages.inc"

/* A2-1073: zero-page promotions (a2zp-advisor). dispatch() copies the request
 * into args and sets uid before any reader runs; args is the copy target of
 * the bounded b59_copy_* hooks ($0200-$C000) so it stays in RAM, while uid is
 * a plain value and moves. clang-only keeps host builds unchanged. */
#if defined(__clang__)
#define B58_ZP __attribute__((section(".zp.bss")))
#else
#define B58_ZP
#endif

static B58_ZP uint16_t uid;   /* A2-1073: 12 refs, set from args before use */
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

static uint8_t args[18];   /* the request (copy target: stays RAM) */
static char path[130], second[130];
static uint8_t dir_block[512];
static struct entry roots[2] = {
    {.mode = 01777, .mount = 0},
    {.mode = 0755, .mount = 1},
};

static unsigned file_count(uint8_t mount)
{
    unsigned count = 0;
    for (unsigned i = 0; i < 32; ++i)
        count += files[i].name[0] && files[i].mount == mount;
    return count;
}

static unsigned dir_size(uint8_t mount)
{
    return (file_count(mount) + 13) / 13 * 512;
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
    if ((block + 1) * 512 < dir_size(root->mount))
        dir_block[2] = block + 2;
    unsigned slot = 0, skip = block ? 13 * block - 1 : 0;
    if (!block) {
        uint8_t *head = dir_block + 4;
        directory_entry(head, "DIR", 0x0e);
        head[0x1e] = access_of(root);
        head[0x1f] = 39;
        head[0x20] = 13;
        head[0x21] = file_count(root->mount);
        ++slot;
    }
    for (unsigned i = 0; i < 32 && slot < 13; ++i) {
        struct entry *entry = &files[i];
        if (!entry->name[0] || entry->mount != root->mount)
            continue;
        if (skip) {
            --skip;
            continue;
        }
        uint8_t *item = dir_block + 4 + 39 * slot++;
        directory_entry(item, entry->name, entry->size <= 512 ? 1 : 2);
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
    struct entry *root, *entry = 0, *vacant = 0, *dest = 0;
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
    bool dir = !*name || !strcmp(name, ".");
    if (dir)
        entry = root;
    else {
        if (strchr(name, '/'))
            return MISSING;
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
    if (cmd == 0xc0) {
        if (entry)
            return DUP;
        if (!allowed(root, 3))
            return ACCESS;
        if (strlen(name) >= sizeof files[0].name)
            return PARAM;
        if (!vacant)
            return FULL;
        if (b59_copy_in(0, args, list, 12))
            return PARAM;
        if (args[4] == 0x0f || args[7] == 0x0d)
            return ACCESS;
        vacant->mount = root->mount;
        vacant->mode = args[3] & 2 ? 0644 : 0444;
        if (args[4] == 6 || args[4] == 0xff)
            vacant->mode |= 0111;
        vacant->uid = uid;
        vacant->gid = gid;
        strcpy(vacant->name, name);
        return 0;
    }
    if (!entry)
        return MISSING;
    if (cmd == 0xc2) {
        if (dir || !may_remove(root, entry))
            return ACCESS;
        if (!*target || !strcmp(target, ".") || !strcmp(target, "..") ||
            strchr(target, '/') || strlen(target) >= sizeof entry->name)
            return PARAM;
        if (!strcmp(name, target))
            return 0;
        for (unsigned i = 0; i < 32; ++i) {
            mx_irq_gap();
            if (files[i].mount == root->mount && !strcmp(files[i].name, target)) {
                if (!may_remove(root, &files[i]))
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
        if (dir || !may_remove(root, entry))
            return ACCESS;
        for (unsigned i = 0; i < 8; ++i)
            if (handles[i].entry == entry && !handles[i].dir)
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
        args[5] = dir ? dir_size(root->mount) >> 9 : (entry->size + 511) >> 9;
        return b59_copy_out(0, list + 3, args, 15) ? PARAM : 0;
    }
    if (cmd == 0xc3 || cmd == 0xd8) {
        if (dir || (uid && uid != entry->uid))
            return ACCESS;
        if (b59_copy_in(0, args, list, 14))
            return PARAM;
        if (cmd == 0xc3)
            entry->mode = args[3] & 2 ? entry->mode | 0200 : entry->mode & ~0222;
        else {
            if (uid && (args[3] & 2))
                return ACCESS;
            if (args[3] & 1)
                entry->mode = get16(args + 4) & 0777;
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
    uint16_t size = h->dir ? dir_size(entry->mount) : entry->size;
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

    unsigned len = cmd <= 0xcb ? 6 : cmd <= 0xcd ? 2 : 5;
    if (b59_copy_in(0, args, list, len))
        return PARAM;
    return by_handle(cmd, list);
}
