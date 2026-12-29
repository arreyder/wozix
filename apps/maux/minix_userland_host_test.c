/* Host unit tests for the A2-697 Minix userland cores (pure C; no SDK).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I apps/maux \
 *       minix_userland_host_test.c -o /tmp/minix_userland_host_test
 *
 * Covers chmod_core (octal + symbolic edge cases), chown_core (passwd /
 * group lookup + numeric uid:gid), df_core (superblock parse/validate,
 * bitmap counters, usage, human sizes, arg parse), and the ln / readlink
 * / sync CLI argument parsers.
 */
#include <stdio.h>
#include <string.h>

#include "chmod_core.h"
#include "chown_core.h"
#include "df_core.h"
#include "ln_core.h"
#include "sync_core.h"
#include "du_core.h"
#include "touch_core.h"
#include "lsx_core.h"
#include "id_core.h"

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (!cond) {
        ++fails;
        printf("FAIL: %s\n", what);
    } else {
        printf("ok: %s\n", what);
    }
}

static void test_chmod(void)
{
    unsigned m = 0;
    check(chmod_apply(0, 0, "0755", &m) == 0 && m == 0755, "chmod octal 0755");
    check(chmod_apply(0, 0, "644", &m) == 0 && m == 0644, "chmod octal 644");
    check(chmod_apply(0, 0, "4755", &m) == 0 && m == 04755, "chmod octal setuid 4755");
    check(chmod_apply(0, 0, "0", &m) == 0 && m == 0, "chmod octal 0");
    check(chmod_apply(0644, 0, "888", &m) != 0, "chmod rejects 888");
    check(chmod_apply(0644, 0, "09", &m) != 0, "chmod rejects 09");
    check(chmod_apply(0644, 0, "10000", &m) != 0, "chmod rejects 5-digit octal");
    check(chmod_apply(0644, 0, "", &m) != 0, "chmod rejects empty mode");

    check(chmod_apply(0644, 0, "u+x", &m) == 0 && m == 0744, "chmod u+x");
    check(chmod_apply(0777, 0, "go-w", &m) == 0 && m == 0755, "chmod go-w");
    check(chmod_apply(0777, 0, "a=r", &m) == 0 && m == 0444, "chmod a=r");
    check(chmod_apply(0, 0, "u=rwx,go=rx", &m) == 0 && m == 0755, "chmod u=rwx,go=rx");
    check(chmod_apply(0500, 0, "u+r-x", &m) == 0 && m == 0400, "chmod chained u+r-x");
    check(chmod_apply(0644, 0, "a+X", &m) == 0 && m == 0644, "chmod a+X no-op on plain file");
    check(chmod_apply(0644, 1, "a+X", &m) == 0 && m == 0755, "chmod a+X on directory");
    check(chmod_apply(0744, 0, "a+X", &m) == 0 && m == 0755, "chmod a+X when an x bit exists");
    check(chmod_apply(0644, 0, "u+s", &m) == 0 && m == 04644, "chmod u+s setuid");
    check(chmod_apply(0644, 0, "g+s", &m) == 0 && m == 02644, "chmod g+s setgid");
    check(chmod_apply(0644, 0, "o+t", &m) == 0 && m == 01644, "chmod o+t sticky");
    check(chmod_apply(0644, 0, "+t", &m) == 0 && m == 01644, "chmod omitted-who +t sticky");
    check(chmod_apply(0777, 0, "u=", &m) == 0 && m == 0077, "chmod u= clears user class");
    check(chmod_apply(0777, 0, "a-x", &m) == 0 && m == 0666, "chmod a-x");
    check(chmod_apply(0644, 0, "u+q", &m) != 0, "chmod rejects bad perm q");
    check(chmod_apply(0644, 0, "u+r,", &m) != 0, "chmod rejects trailing comma");
    check(chmod_apply(0644, 0, "x+r", &m) != 0, "chmod rejects bad who x");
    check(chmod_apply(0644, 0, "u", &m) != 0, "chmod rejects who with no op");
}

static const char passwd_text[] =
    "root:x:0:0:superuser:/root:/bin/msh\n"
    "bin:x:1:2:daemon:/bin:/bin/msh\n"
    "user:x:1000:1000:lab user:/home/user:/bin/msh\n";
static const char group_text[] =
    "root:x:0:\n"
    "bin:x:2:\n"
    "grp:x:100:\n"
    "user:x:1000:\n";

static void test_chown(void)
{
    struct chown_spec s;
    long uid, gid;
    int plen = (int)strlen(passwd_text), glen = (int)strlen(group_text);

    check(chown_resolve("1000:100", passwd_text, plen, group_text, glen, &s) == 0 &&
          s.uid == 1000 && s.gid == 100, "chown numeric uid:gid");
    check(chown_resolve(":grp", passwd_text, plen, group_text, glen, &s) == 0 &&
          s.uid == -1 && s.gid == 100, "chown :group leaves uid");
    check(chown_resolve("7", passwd_text, plen, group_text, glen, &s) == 0 &&
          s.uid == 7 && s.gid == -1, "chown bare numeric uid");
    check(chown_resolve("user", passwd_text, plen, group_text, glen, &s) == 0 &&
          s.uid == 1000 && s.gid == -1, "chown bare passwd name");
    check(chown_resolve("user:grp", passwd_text, plen, group_text, glen, &s) == 0 &&
          s.uid == 1000 && s.gid == 100, "chown user:group names");
    check(chown_resolve("user:", passwd_text, plen, group_text, glen, &s) == 0 &&
          s.uid == 1000 && s.gid == 1000, "chown user: uses login group");
    check(chown_resolve("root:root", passwd_text, plen, group_text, glen, &s) == 0 &&
          s.uid == 0 && s.gid == 0, "chown root:root");
    check(chown_resolve("nosuchuser", passwd_text, plen, group_text, glen, &s) != 0,
          "chown rejects unknown user");
    check(chown_resolve("user:nosuchgroup", passwd_text, plen, group_text, glen, &s) != 0,
          "chown rejects unknown group");
    check(chown_resolve("65536", passwd_text, plen, group_text, glen, &s) != 0,
          "chown rejects uid > 65535");
    check(chown_resolve("1:2:3", passwd_text, plen, group_text, glen, &s) != 0,
          "chown rejects second colon");
    check(chown_resolve("", passwd_text, plen, group_text, glen, &s) != 0,
          "chown rejects empty spec");
    check(chown_lookup_passwd(passwd_text, plen, "bin", &uid, &gid) == 0 &&
          uid == 1 && gid == 2, "passwd lookup bin -> 1:2");
    check(chown_lookup_group(group_text, glen, "grp", &gid) == 0 && gid == 100,
          "group lookup grp -> 100");
    check(chown_lookup_passwd(passwd_text, plen, "bi", &uid, &gid) != 0,
          "passwd prefix is not a match");
}

static void put16(unsigned char *b, int off, unsigned v)
{
    b[off] = (unsigned char)v;
    b[off + 1] = (unsigned char)(v >> 8);
}

static void put32(unsigned char *b, int off, unsigned long v)
{
    put16(b, off, (unsigned)v);
    put16(b, off + 2, (unsigned)(v >> 16));
}

static void test_df(void)
{
    unsigned char sb[1024];
    unsigned char imap[1024], zmap[1024];
    struct df_sb f;
    struct df_usage u;
    char hb[16];
    int i, nops;

    memset(sb, 0, sizeof sb);
    memset(imap, 0, sizeof imap);
    memset(zmap, 0, sizeof zmap);
    put16(sb, 0, 48);            /* ninodes */
    put16(sb, 4, 1);             /* imap_blocks */
    put16(sb, 6, 1);             /* zmap_blocks */
    put16(sb, 8, 7);             /* firstdatazone = 2+1+1+3 */
    put16(sb, 10, 0);            /* log_zone_size */
    put16(sb, 12, 0);            /* max_size low */
    put16(sb, 16, 0x2478);       /* magic */
    put16(sb, 18, 1);            /* state clean */
    put32(sb, 20, 107);          /* zones */
    check(df_parse_sb(sb, sizeof sb, &f) == 0 && f.ninodes == 48 &&
          f.firstdatazone == 7 && f.zones == 107 && f.magic == 0x2478,
          "df parses a Minix v2 superblock");
    check(df_sb_validate(&f) == 0, "df validates a sound superblock (fsck-lite)");
    check(df_parse_sb(sb, 10, &f) != 0, "df rejects a short superblock");
    put16(sb, 16, 0x1234);
    check(df_parse_sb(sb, sizeof sb, &f) == 0 && df_sb_validate(&f) != 0,
          "df rejects a bad magic");
    put16(sb, 16, 0x2478);
    put16(sb, 8, 9);
    check(df_parse_sb(sb, sizeof sb, &f) == 0 && df_sb_validate(&f) != 0,
          "df rejects firstdatazone mismatch");
    put16(sb, 8, 7);
    check(df_parse_sb(sb, sizeof sb, &f) == 0 && df_sb_validate(&f) == 0,
          "df revalidates after geometry fix");

    /* imap: bit0 reserved + inodes 1..10 used; zmap: bit0 + 30 data zones */
    imap[0] = 0xFF; imap[1] = 0x07;         /* bits 0..10 set */
    zmap[0] = 0xFF; zmap[1] = 0xFF; zmap[2] = 0xFF; zmap[3] = 0x7F; /* bits 0..30 */
    check(df_free_inodes(&f, imap) == 38, "df counts 38 free inodes of 48");
    check(df_free_zones(&f, zmap) == 70, "df counts 70 free data zones of 100");
    check(df_bmap_bit(zmap, 30) == 1 && df_bmap_bit(zmap, 31) == 0,
          "df bitmap bit addressing");

    df_make_usage(100, 70, &u);
    check(u.total == 100 && u.used == 30 && u.pct == 30, "df zone usage 30/100 = 30%");
    df_make_usage(48, 38, &u);
    check(u.used == 10 && u.pct == 21, "df inode usage ceil(10/48) = 21%");
    df_make_usage(0, 0, &u);
    check(u.pct == 0 && u.used == 0, "df zero-total usage is safe");
    df_make_usage(10, 99, &u);
    check(u.free_n == 10 && u.used == 0, "df clamps free to total");

    check(df_human(0, hb, sizeof hb) == 1 && strcmp(hb, "0") == 0, "df -h 0");
    check(df_human(512, hb, sizeof hb) == 3 && strcmp(hb, "512") == 0, "df -h 512");
    check(df_human(1536, hb, sizeof hb) == 4 && strcmp(hb, "1.5K") == 0, "df -h 1.5K");
    check(df_human(2048, hb, sizeof hb) == 4 && strcmp(hb, "2.0K") == 0, "df -h 2.0K");
    check(df_human(1048576, hb, sizeof hb) == 4 && strcmp(hb, "1.0M") == 0, "df -h 1.0M");
    check(df_human(1234567, hb, sizeof hb) == 4 && strcmp(hb, "1.1M") == 0, "df -h 1.1M");
    check(df_human(512, hb, 2) == -1, "df -h rejects a tiny buffer");

    {
        struct df_opts o;
        char *a1[] = { "df", 0 };
        char *a2[] = { "df", "-h", "-i", "/tmp/img", 0 };
        char *a3[] = { "df", "--", "-weird", 0 };
        char *a4[] = { "df", "-x", 0 };
        char *a5[] = { "df", "one", "two", 0 };
        check(df_parse(1, a1, &o, &nops) == 0 && nops == 0 && !o.human && !o.inodes_only &&
              o.path == 0, "df parse bare (default /mnt/MINIX in CLI)");
        check(df_parse(4, a2, &o, &nops) == 0 && nops == 1 && o.human && o.inodes_only &&
              strcmp(o.path, "/tmp/img") == 0, "df parse -h -i image");
        check(df_parse(3, a3, &o, &nops) == 0 && nops == 1 &&
              strcmp(o.path, "-weird") == 0, "df parse -- operand");
        check(df_parse(2, a4, &o, &nops) != 0, "df parse rejects -x");
        check(df_parse(3, a5, &o, &nops) == 0 && nops == 2,
              "df parse counts extra operands for the CLI to reject");
    }
    (void)i;
}

static void test_ln_readlink_sync(void)
{
    struct ln_opts lo;
    struct readlink_opts ro;
    char *l1[] = { "ln", "a", "b", 0 };
    char *l2[] = { "ln", "-sf", "a", "b", 0 };
    char *l3[] = { "ln", "-s", "a", 0 };
    char *l4[] = { "ln", "a", "b", "c", 0 };
    char *l5[] = { "ln", "-x", "a", "b", 0 };
    char *l6[] = { "ln", "--", "-s", "b", 0 };
    char *r1[] = { "readlink", "p", 0 };
    char *r2[] = { "readlink", "-f", "p", 0 };
    char *r3[] = { "readlink", "-f", 0 };
    char *r4[] = { "readlink", "p", "q", 0 };
    char *s1[] = { "sync", 0 };
    char *s2[] = { "sync", "--", 0 };
    char *s3[] = { "sync", "/", 0 };
    char *s4[] = { "sync", "-f", 0 };

    check(ln_parse(3, l1, &lo) == 0 && !lo.symbolic && !lo.force &&
          strcmp(lo.target, "a") == 0 && strcmp(lo.link_name, "b") == 0,
          "ln parse plain");
    check(ln_parse(4, l2, &lo) == 0 && lo.symbolic && lo.force, "ln parse -sf combined");
    check(ln_parse(3, l3, &lo) != 0, "ln rejects one operand");
    check(ln_parse(4, l4, &lo) != 0, "ln rejects three operands");
    check(ln_parse(4, l5, &lo) != 0, "ln rejects unknown flag");
    check(ln_parse(4, l6, &lo) == 0 && !lo.symbolic &&
          strcmp(lo.target, "-s") == 0, "ln parse -- stops flag parsing");
    check(readlink_parse(2, r1, &ro) == 0 && !ro.canonical &&
          strcmp(ro.path, "p") == 0, "readlink parse plain");
    check(readlink_parse(3, r2, &ro) == 0 && ro.canonical, "readlink parse -f");
    check(readlink_parse(2, r3, &ro) != 0, "readlink rejects no operand");
    check(readlink_parse(3, r4, &ro) != 0, "readlink rejects two operands");
    check(sync_parse(1, s1) == 0, "sync parse bare");
    check(sync_parse(2, s2) == 0, "sync parse bare --");
    check(sync_parse(2, s3) != 0, "sync rejects a path operand");
    check(sync_parse(2, s4) != 0, "sync rejects flags");
}

static void test_du_touch(void)
{
    struct du_opts duo;
    struct touch_opts to;
    int first, nops;
    char *d1[] = { "du", 0 };
    char *d2[] = { "du", "-sk", "/a", "/b", 0 };
    char *d3[] = { "du", "-x", 0 };
    char *d4[] = { "du", "--", "-s", 0 };
    char *d5[] = { "du", "-a", "tarin", 0 };
    char *t1[] = { "touch", "f", 0 };
    char *t2[] = { "touch", "-c", "f", 0 };
    char *t3[] = { "touch", "-c", 0 };
    char *t4[] = { "touch", "-x", "f", 0 };

    check(du_parse(1, d1, &duo, &first, &nops) == 0 && nops == 0 && !duo.summarize,
          "du parse bare defaults to .");
    check(du_parse(4, d2, &duo, &first, &nops) == 0 && duo.summarize && duo.kilobs &&
          nops == 2 && first == 2, "du parse -sk two paths");
    check(du_parse(2, d3, &duo, &first, &nops) != 0, "du rejects unknown flag");
    check(du_parse(3, d4, &duo, &first, &nops) == 0 && nops == 1 && !duo.summarize,
          "du parse -- stops flags");
    check(du_parse(3, d5, &duo, &first, &nops) == 0 && duo.all && nops == 1,
          "du parse -a per-file lines (A2-2249)");
    check(du_kb_from_blocks512(0) == 0 && du_kb_from_blocks512(1) == 1 &&
          du_kb_from_blocks512(2) == 1 && du_kb_from_blocks512(3) == 2 &&
          du_kb_from_blocks512(1024) == 512, "du 512B blocks -> 1K rounding");

    check(touch_parse(2, t1, &to, &first) == 0 && !to.no_create && first == 1,
          "touch parse plain");
    check(touch_parse(3, t2, &to, &first) == 0 && to.no_create && first == 2,
          "touch parse -c");
    check(touch_parse(2, t3, &to, &first) != 0, "touch rejects -c with no path");
    check(touch_parse(3, t4, &to, &first) != 0, "touch rejects unknown flag");
}


static void test_lsx(void)
{
    struct lsx_opts o;
    int first;
    char perm[11];
    char date[13];
    char name[32];
    char *l1[] = { "lsx", "-la", 0 };
    char *l2[] = { "lsx", "-lRni1d", "/x", 0 };
    char *l3[] = { "lsx", "-z", 0 };
    char *l4[] = { "lsx", "--", "-l", 0 };
    static char sorted[4][LSX_NAME_CAP] = { "pear", "Apple", "apple", "10" };

    check(lsx_parse(2, l1, &o, &first) == 0 && o.long_fmt && o.all && first == 2,
          "lsx parse -la");
    check(lsx_parse(3, l2, &o, &first) == 0 && o.long_fmt && o.recursive &&
          o.numeric && o.inode && o.one_per_line && o.dir_only && first == 2,
          "lsx parse combined flags");
    check(lsx_parse(2, l3, &o, &first) != 0, "lsx rejects unknown flag");
    check(lsx_parse(3, l4, &o, &first) == 0 && !o.long_fmt && first == 2,
          "lsx parse -- stops flags");

    lsx_perm_string(0100644, perm);
    check(strcmp(perm, "-rw-r--r--") == 0, "lsx perm regular file");
    lsx_perm_string(0040755, perm);
    check(strcmp(perm, "drwxr-xr-x") == 0, "lsx perm directory");
    lsx_perm_string(0104755, perm);
    check(strcmp(perm, "-rwsr-xr-x") == 0, "lsx perm setuid with x");
    lsx_perm_string(0104644, perm);
    check(strcmp(perm, "-rwSr--r--") == 0, "lsx perm setuid without x is S");
    lsx_perm_string(0042770, perm);
    check(strcmp(perm, "drwxrws---") == 0, "lsx perm setgid dir");
    lsx_perm_string(0041777, perm);
    check(strcmp(perm, "drwxrwxrwt") == 0, "lsx perm sticky with x");
    lsx_perm_string(0120777, perm);
    check(strcmp(perm, "lrwxrwxrwx") == 0, "lsx perm symlink");
    lsx_perm_string(0060660, perm);
    check(strcmp(perm, "brw-rw----") == 0, "lsx perm block device-ish bits");

    lsx_format_date(0UL, 1796828700UL, date);
    check(strcmp(date, "------------") == 0, "lsx date zero renders dashes");
    lsx_format_date(1796828640UL, 1796828700UL, date);
    check(strcmp(date, "Dec  9 15:04") == 0, "lsx date recent 12-char");
    lsx_format_date(951868740UL, 0, date);
    check(strcmp(date, "Feb 29  2000") == 0, "lsx date leap day 2000");
    lsx_format_date(1709210040UL, 1709210100UL, date);
    check(strcmp(date, "Feb 29 12:34") == 0, "lsx date leap day 2024");
    lsx_format_date(60UL, 0, date);
    check(strcmp(date, "Jan  1  1970") == 0, "lsx date epoch+60s");

    lsx_sort_names(sorted, 4);
    check(strcmp(sorted[0], "10") == 0 && strcmp(sorted[1], "Apple") == 0 &&
          strcmp(sorted[2], "apple") == 0 && strcmp(sorted[3], "pear") == 0,
          "lsx sort is bytewise and stable enough");

    check(lsx_name_for_id(passwd_text, (int)strlen(passwd_text), 1000,
                          name, (int)sizeof name) == 0 &&
          strcmp(name, "user") == 0, "lsx uid 1000 -> user");
    check(lsx_name_for_id(passwd_text, (int)strlen(passwd_text), 1,
                          name, (int)sizeof name) == 0 &&
          strcmp(name, "bin") == 0, "lsx uid 1 -> bin (not a prefix match)");
    check(lsx_name_for_id(group_text, (int)strlen(group_text), 100,
                          name, (int)sizeof name) == 0 &&
          strcmp(name, "grp") == 0, "lsx gid 100 -> grp");
    check(lsx_name_for_id(passwd_text, (int)strlen(passwd_text), 4242,
                          name, (int)sizeof name) != 0,
          "lsx unknown id misses (numeric fallback)");

    check(lsx_depth_ok(0) && lsx_depth_ok(3) && !lsx_depth_ok(4) && !lsx_depth_ok(-1),
          "lsx -R depth bounds");
}


static void test_id(void)
{
    struct id_opts o;
    const char *user = (const char *)0;
    unsigned glist[ID_MAX_GROUPS];
    int gn;
    char *i1[] = { "id", 0 };
    char *i2[] = { "id", "-ugGn", "root", 0 };
    char *i3[] = { "id", "-x", 0 };
    char *i4[] = { "id", "a", "b", 0 };
    char *i5[] = { "id", "--", "-n", 0 };
    char *g1[] = { "groups", 0 };
    char *g2[] = { "groups", "user", 0 };
    char *g3[] = { "groups", "-n", 0 };
    char *w1[] = { "whoami", 0 };
    char *mem[3];

    check(id_parse(1, i1, &o) == 0 && !o.show_u && !o.names && !o.user,
          "id parse bare");
    check(id_parse(3, i2, &o) == 0 && o.show_u && o.show_g && o.show_G &&
          o.names && o.user && strcmp(o.user, "root") == 0,
          "id parse -ugGn user");
    check(id_parse(2, i3, &o) != 0, "id rejects unknown flag");
    check(id_parse(3, i4, &o) != 0, "id rejects two operands");
    check(id_parse(3, i5, &o) == 0 && !o.names && o.user &&
          strcmp(o.user, "-n") == 0, "id parse -- operand");
    check(single_user_parse(1, g1, &user) == 0 && !user, "groups parse bare");
    check(single_user_parse(2, g2, &user) == 0 && user &&
          strcmp(user, "user") == 0, "groups parse user");
    check(single_user_parse(2, g3, &user) != 0, "groups rejects flags");
    check(single_user_parse(1, w1, &user) == 0 && !user, "whoami parse bare");

    gn = id_add_group(glist, 0, 100);
    gn = id_add_group(glist, gn, 100);
    gn = id_add_group(glist, gn, 10);
    check(gn == 2 && glist[0] == 100 && glist[1] == 10,
          "id group list dedups");

    mem[0] = "root";
    mem[1] = "user";
    mem[2] = (char *)0;
    check(id_group_has_member(mem, "user") == 1 &&
          id_group_has_member(mem, "root") == 1 &&
          id_group_has_member(mem, "use") == 0 &&
          id_group_has_member(mem, "nobody") == 0,
          "id group membership exact match");
}

static void test_df_vfs(void)
{
    struct df_usage zones_u, inodes_u;

    /* 16 MiB A2-729 root shape: 16384 native 1 KiB blocks. */
    check(df_vfs_usage(16384UL, 9000UL, 4096UL, 3000UL, 1024u,
                       &zones_u, &inodes_u) == 0,
          "df vfs lane: 1024-byte geometry accepted");
    check(zones_u.total == 16384UL && zones_u.free_n == 9000UL &&
          zones_u.used == 7384UL,
          "df vfs lane: zone totals scale x1");
    check(inodes_u.total == 4096UL && inodes_u.free_n == 3000UL &&
          inodes_u.used == 1096UL,
          "df vfs lane: inode counts unscaled");
    check(df_vfs_usage(100UL, 30UL, 50UL, 10UL, 2048u,
                       &zones_u, &inodes_u) == 0 &&
          zones_u.total == 200UL && zones_u.used == 140UL,
          "df vfs lane: 2048-byte blocks scale x2");
    check(df_vfs_usage(100UL, 30UL, 50UL, 10UL, 4096u,
                       &zones_u, &inodes_u) == 0 &&
          zones_u.total == 400UL && zones_u.used == 280UL,
          "df vfs lane: 4096-byte blocks scale x4");
    check(df_vfs_usage(100UL, 130UL, 50UL, 60UL, 1024u,
                       &zones_u, &inodes_u) == 0 &&
          zones_u.free_n == 100UL && zones_u.used == 0UL &&
          inodes_u.free_n == 50UL && inodes_u.used == 0UL,
          "df vfs lane: free past total clamps to zero used");
    check(df_vfs_usage(100UL, 30UL, 50UL, 10UL, 0u,
                       &zones_u, &inodes_u) != 0,
          "df vfs lane: zero block_size refused");
    check(df_vfs_usage(100UL, 30UL, 50UL, 10UL, 512u,
                       &zones_u, &inodes_u) != 0,
          "df vfs lane: sub-KiB block_size refused");
    check(df_vfs_usage(100UL, 30UL, 50UL, 10UL, 1000u,
                       &zones_u, &inodes_u) != 0,
          "df vfs lane: non-multiple block_size refused");
    check(df_vfs_usage(100UL, 30UL, 50UL, 10UL, 1024u, 0, &inodes_u) != 0,
          "df vfs lane: NULL usage struct refused");

    check(df_vfs_fallthrough(0xE2) != 0, "df lane: $E2 stock kernel falls through");
    check(df_vfs_fallthrough(0x45) != 0, "df lane: $45 off-VFS falls through");
    check(df_vfs_fallthrough(0) == 0, "df lane: $00 reports, never falls through");
    check(df_vfs_fallthrough(0x44) == 0, "df lane: $44 on-mount miss reports");
    check(df_vfs_fallthrough(0x46) == 0, "df lane: $46 on-mount miss reports");
    check(df_vfs_fallthrough(0x53) == 0, "df lane: $53 engine error reports");
}

int main(void)
{
    test_id();
    test_lsx();
    test_chmod();
    test_chown();
    test_df();
    test_df_vfs();
    test_ln_readlink_sync();
    test_du_touch();
    printf("%d checks, %d failures\n", checks, fails);
    return fails != 0;
}
