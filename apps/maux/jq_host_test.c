/* jq host test: drives the real jq_main() (A2-649).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L
 *       -Dmain=jq_main -I apps/maux
 *       apps/maux/jq_host_test.c apps/maux/jq.c -o jq_host_test
 *
 * Each case writes JSON to a temp file, runs jq_main with argv, captures
 * stdout, and compares byte-for-byte. Exit 0 iff every check passes.
 */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "host_tmpdir.h"           /* A2-1698 */

int jq_run(int argc, char *argv[]);

static int checks, fails;
static char tmpath[512];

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

/* Run jq_main with stdout captured; returns malloc'd output. */
static char *run_cap(int argc, char *argv[], int *rc)
{
    FILE *cap = tmpfile();
    int saved, r;
    long len;
    char *out;

    if (!cap) {
        printf("FAIL: tmpfile\n");
        exit(1);
    }
    fflush(stdout);
    saved = dup(1);
    if (saved < 0 || dup2(fileno(cap), 1) < 0) {
        printf("FAIL: stdout redirect\n");
        exit(1);
    }
    r = jq_run(argc, argv);
    fflush(stdout);
    dup2(saved, 1);
    close(saved);
    if (fseek(cap, 0, SEEK_END) != 0) {
        printf("FAIL: capture seek\n");
        exit(1);
    }
    len = ftell(cap);
    rewind(cap);
    out = malloc((size_t)len + 1u);
    if (!out) {
        printf("FAIL: capture alloc\n");
        exit(1);
    }
    if (len > 0 && fread(out, 1, (size_t)len, cap) != (size_t)len) {
        printf("FAIL: capture read\n");
        exit(1);
    }
    out[len] = '\0';
    fclose(cap);
    if (rc)
        *rc = r;
    return out;
}

static void write_input(const char *doc)
{
    int fd;
    FILE *f;

    snprintf(tmpath, sizeof tmpath, "%s/jq-test-XXXXXX", host_tmpdir());
    fd = mkstemp(tmpath);

    if (fd < 0) {
        printf("FAIL: mkstemp\n");
        exit(1);
    }
    f = fdopen(fd, "w");
    if (!f) {
        printf("FAIL: fdopen\n");
        exit(1);
    }
    fputs(doc, f);
    fclose(f);
}

static void t(const char *what, const char *doc, const char *filter,
              int raw, int compact, const char *want, int wantrc)
{
    char a0[] = "jq";
    char a1[] = "-r";
    char a2[] = "-c";
    char *argv[5];
    int n = 0, rc = -1;
    char *got;

    argv[n++] = a0;
    if (raw)
        argv[n++] = a1;
    if (compact)
        argv[n++] = a2;
    argv[n++] = (char *)filter;
    argv[n++] = tmpath;
    write_input(doc);
    got = run_cap(n, argv, &rc);
    if (rc != wantrc) {
        printf("FAIL: %s (rc %d, want %d)\n", what, rc, wantrc);
        ++checks;
        ++fails;
    } else if (wantrc == 0 && strcmp(got, want) != 0) {
        printf("FAIL: %s\n--- got ---\n%s--- want ---\n%s---\n", what, got,
               want);
        ++checks;
        ++fails;
    } else {
        check(1, what);
    }
    free(got);
    remove(tmpath);
}

int main(void)
{
    /* Parsing and pretty printing. */
    t("empty object", "{}", ".", 0, 0, "{}\n", 0);
    t("empty array", "[]", ".", 0, 0, "[]\n", 0);
    t("nested pretty", "{\"a\":[1,{\"b\":null}]}", ".", 0, 0,
      "{\n  \"a\": [\n    1,\n    {\n      \"b\": null\n    }\n  ]\n}\n", 0);
    t("compact", "{\"a\":[1,2]}", ".", 0, 1, "{\"a\":[1,2]}\n", 0);
    t("literals", "[true,false,null]", ".", 0, 1, "[true,false,null]\n", 0);
    t("number verbatim", "[1E3,-0.5,123456789012345678901234567890]", ".", 0,
      1, "[1E3,-0.5,123456789012345678901234567890]\n", 0);
    t("escapes", "[\"\\\"\\\\\\/\\n\\t\\u0041\"]", ".", 0, 1,
      "[\"\\\"\\\\/\\n\\tA\"]\n", 0);
    t("unicode fallback", "[\"\\u00e9\"]", ".", 0, 1, "[\"?\"]\n", 0);
    t("surrogate pair fallback", "[\"\\ud83d\\ude00\"]", ".", 0, 1, "[\"?\"]\n",
      0);
    t("lone surrogate fallback", "[\"\\ud83d\"]", ".", 0, 1, "[\"?\"]\n", 0);

    /* Errors (rc 1, message on stderr which we do not capture). */
    t("truncated object", "{\"a\":1", ".", 0, 1, "", 1);
    t("trailing comma", "[1,]", ".", 0, 1, "", 1);
    t("missing colon", "{\"a\" 1}", ".", 0, 1, "", 1);
    t("trailing garbage", "{} {}", ".", 0, 1, "", 1);
    t("unterminated string", "{\"a\"", ".", 0, 1, "", 1);
    t("bad escape", "[\"\\q\"]", ".", 0, 1, "", 1);
    t("bad number", "-", ".", 0, 1, "", 1);
    t("leading-dot number", ".5", ".", 0, 1, "", 1);
    t("control char", "[\"\x01\"]", ".", 0, 1, "", 1);
    {
        /* 25-deep nesting exceeds JQ_MAX_DEPTH 24. */
        char deep[64];
        unsigned i;

        for (i = 0; i < 25; ++i)
            deep[i] = '[';
        for (; i < 50; ++i)
            deep[i] = ']';
        deep[50] = 0;
        t("too deep", deep, ".", 0, 1, "", 1);
    }

    /* Query: paths. */
    t("identity", "{\"a\":1}", ".", 0, 1, "{\"a\":1}\n", 0);
    t("field", "{\"a\":{\"b\":7}}", ".a.b", 0, 1, "7\n", 0);
    t("index", "{\"a\":[10,20,30]}", ".a[1]", 0, 1, "20\n", 0);
    t("missing key is null", "{\"a\":1}", ".zzz", 0, 1, "null\n", 0);
    t("oob index is null", "[1]", ".[5]", 0, 1, "null\n", 0);
    t("fan out", "[1,2,3]", ".[]", 0, 1, "1\n2\n3\n", 0);
    t("fan out then field", "[{\"x\":1},{\"x\":2}]", ".[].x", 0, 1, "1\n2\n",
      0);
    t("field on non-object", "[1]", ".a", 0, 1, "", 1);
    t("index on non-array", "{\"a\":1}", ".[0]", 0, 1, "", 1);
    t("iterate non-array", "{\"a\":1}", ".[]", 0, 1, "", 1);
    t("keys sorted", "{\"b\":1,\"a\":2,\"c\":3}", "keys", 0, 1,
      "[\"a\",\"b\",\"c\"]\n", 0);
    t("keys of array", "[\"x\",\"y\"]", "keys", 0, 1, "[0,1]\n", 0);
    t("length string", "{\"s\":\"hello\"}", ".s | length", 0, 1, "5\n", 0);
    t("length array", "{\"s\":[1,2,3]}", ".s | length", 0, 1, "3\n", 0);
    t("length null is 0", "{\"s\":null}", ".s | length", 0, 1, "0\n", 0);
    t("length number errors", "{\"s\":5}", ".s | length", 0, 1, "", 1);
    t("keys of number errors", "5", "keys", 0, 1, "", 1);
    t("field named keys", "{\"keys\":42}", ".keys", 0, 1, "42\n", 0);
    t("chained", "{\"a\":{\"b\":[10,20]}}", ".a.b[1]", 0, 1, "20\n", 0);
    t("pipe", "{\"a\":{\"b\":[10,20]}}", ".a | .b | .[0]", 0, 1, "10\n", 0);
    t("raw flag", "{\"a\":\"hi\"}", ".a", 1, 0, "hi\n", 0);
    t("raw nested stays quoted", "{\"a\":[\"hi\"]}", ".a", 1, 0,
      "[\n  \"hi\"\n]\n", 0);
    t("bad filter", "{\"a\":1}", "a", 0, 1, "", 1);
    t("bad index", "{\"a\":1}", ".a[", 0, 1, "", 1);

    printf("jq_host_test: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
