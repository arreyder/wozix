/* pwhash_host_test.c -- the C password hash, for scripts/test-multiuser-host.sh
 * to hold to scripts/a2pw.py: "pwhash_host_test SALT PASSWORD" prints the field. */
#include <stdio.h>
#include <string.h>

#include "pwhash.h"

int main(int argc, char **argv)
{
    char out[PW_FIELD];

    if (argc != 3 || strlen(argv[1]) != 4) {
        fprintf(stderr, "usage: pwhash_host_test SALT PASSWORD\n");
        return 2;
    }
    pw_hash(argv[2], argv[1], out);
    puts(out);
    return pw_check(out, argv[2]) && !pw_check(out, "x") == (strcmp(argv[2], "x") != 0)
               ? 0 : 1;
}
