/* Host unit tests for the Bank-59 mount table core (A2-1391; pure C).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -o build/mount_core_host_test \
 *       os/maux/direct/mount_host_test.c
 *   ./build/mount_core_host_test
 *
 * Covers the fixed-point lookup/resolve (root, /mnt, /home), component
 * boundaries, the exact-point rule, unit occupancy, and the device-name
 * grammar the tools and /etc/fstab use. pdos_test.c drives the mounted
 * table end to end.
 */
#include <stdio.h>
#include <string.h>

#include "mount_core.h"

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

static int find(const char *p, unsigned *skip)
{
    return mxm_find(p, skip);
}

static void test_points(void)
{
    check(strcmp(mxm_point(0), "/") == 0 && strcmp(mxm_point(1), "/mnt") == 0 &&
          strcmp(mxm_point(2), "/home") == 0, "fixed points / /mnt /home");
    check(mxm_point_slot("/") == 0, "point /");
    check(mxm_point_slot("/mnt") == 1, "point /mnt");
    check(mxm_point_slot("/home") == 2, "point /home");
    check(mxm_point_slot("/home/") == -1 && mxm_point_slot("/mnt/x") == -1 &&
          mxm_point_slot("/mntx") == -1 && mxm_point_slot("/var") == -1 &&
          mxm_point_slot("mnt") == -1, "not fixed points: /mnt/x /mntx /var mnt /home/");
}

static void test_find(void)
{
    unsigned skip = 99;

    check(find("/", &skip) == 0 && skip == 0, "/ -> root, skip 0");
    check(find("/bin/msh", &skip) == 0 && skip == 0, "/bin/msh -> root");
    check(find("/mnt", &skip) == 1 && skip == 4, "/mnt -> slot 1, skip 4");
    check(find("/mnt/", &skip) == 1 && skip == 4, "/mnt/ -> slot 1");
    check(find("/mnt/disk", &skip) == 1 && skip == 4, "/mnt/disk -> slot 1");
    check(find("/mntx", &skip) == 0 && skip == 0, "/mntx -> root (boundary)");
    check(find("/home/apple", &skip) == 2 && skip == 5, "/home/apple -> slot 2, skip 5");
    check(find("/homes", &skip) == 0 && skip == 0, "/homes -> root (boundary)");
    check(find("mnt", &skip) == -1, "a relative path is refused");
}

static void test_units(void)
{
    uint8_t units[MXM_SLOTS] = { 1, 2, 0 };

    check(mxm_unit_slot(units, 1) == -1, "the root unit is not an add target");
    check(mxm_unit_slot(units, 2) == 1, "unit 2 is at /mnt");
    check(mxm_unit_slot(units, 3) == -1, "unit 3 is free");
    units[1] = 0;
    check(mxm_unit_slot(units, 2) == -1, "after the unmount unit 2 is free");
}

static void test_dev(void)
{
    unsigned slot, unit;
    char buf[16];

    check(mxm_parse_dev("/dev/s7d1", &slot, &unit) == MXM_OK &&
          slot == 7 && unit == 1, "parse /dev/s7d1");
    check(mxm_parse_dev("/dev/s7d2", &slot, &unit) == MXM_OK &&
          slot == 7 && unit == 2, "parse /dev/s7d2");
    check(mxm_parse_dev("/dev/s5u8", &slot, &unit) == MXM_OK &&
          slot == 5 && unit == 8, "parse /dev/s5u8 (high unit)");
    check(mxm_parse_dev("/dev/s7d3", &slot, &unit) == MXM_EINVAL,
          "/dev/s7d3 refused (d ends at 2)");
    check(mxm_parse_dev("/dev/s8d1", &slot, &unit) == MXM_EINVAL,
          "slot 8 refused");
    check(mxm_parse_dev("/dev/s7u9", &slot, &unit) == MXM_EINVAL,
          "unit 9 refused");
    check(mxm_parse_dev("/dev/s7d", &slot, &unit) == MXM_EINVAL,
          "missing unit refused");
    check(mxm_parse_dev("/mnt/MINIX", &slot, &unit) == MXM_EINVAL,
          "a path that is not a device refused");

    check(mxm_devname(buf, 7, 1) == 9 && strcmp(buf, "/dev/s7d1") == 0,
          "devname unit 1");
    check(mxm_devname(buf, 7, 2) == 9 && strcmp(buf, "/dev/s7d2") == 0,
          "devname unit 2");
    check(mxm_devname(buf, 7, 5) == 9 && strcmp(buf, "/dev/s7u5") == 0,
          "devname unit 5 (u form)");
}

int main(void)
{
    test_points();
    test_find();
    test_units();
    test_dev();
    printf("mount_core: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
