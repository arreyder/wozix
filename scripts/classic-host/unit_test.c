/* Host tests for the pure parts of the classic //e tools (A2-876):
 * ssc_core.h, stty_core.h, utmp.h, who_core.h, getty_core.h, mem_core.h.
 * UTMP_PATH0/1 come from the build (scripts/test-classic-tools.sh). Kept
 * out of apps/maux: it is too big to build as a 6502 program. */
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

#include "getty_core.h"
#include "mem_core.h"
#include "stty_core.h"
#include "utmp.h"
#include "who_core.h"

static int fails, checks;
#define CHECK(c, ...)                                           \
    do {                                                        \
        checks++;                                               \
        if (!(c)) {                                             \
            fails++;                                            \
            printf("  FAIL %s:%d ", __FILE__, __LINE__);        \
            printf(__VA_ARGS__);                                \
            printf("\n");                                       \
        }                                                       \
    } while (0)

#define ARGS(...) (sizeof((char *[]){ __VA_ARGS__ }) / sizeof(char *)), \
                  ((char *[]){ __VA_ARGS__ })

static void test_ssc(void)
{
    struct ssc_line l, d;

    CHECK(ssc_baud_code("9600") == 14, "9600");
    CHECK(ssc_baud_code("19200") == 15, "19200");
    CHECK(ssc_baud_code("300") == 6, "300");
    CHECK(ssc_baud_code("115200") == 0, "115200");
    CHECK(ssc_baud_code("110") == 3 && ssc_baud_code("135") == 4, "110/135");
    CHECK(ssc_baud_code("9601") < 0 && ssc_baud_code("") < 0 &&
          ssc_baud_code("96a") < 0 && ssc_baud_code("99999999999") < 0, "bad");
    CHECK(!ssc_framing("8n1", &l) && l.bits == 8 && l.parity == 'n' &&
          l.stop == 1, "8n1");
    CHECK(!ssc_framing("7E1", &l) && l.bits == 7 && l.parity == 'e', "7E1");
    CHECK(ssc_framing("9n1", &l) && ssc_framing("8x1", &l) &&
          ssc_framing("8n3", &l) && ssc_framing("8n", &l) &&
          ssc_framing("8n11", &l), "bad framings");

    /* the 6551 values everyone knows: 9600 8n1 = $1E, $0B */
    ssc_framing("8n1", &l);
    CHECK(ssc_control(&l, 14) == 0x1E, "ctl %02X", ssc_control(&l, 14));
    CHECK(ssc_command(&l, SSC_CMD_IRQ_ON) == 0x09, "cmd");
    CHECK(!(ssc_command(&l, SSC_CMD_IRQ_ON) & SSC_CMD_IRD),
          "getty/stty command leaves RX IRQ on (kernel mode, A2-1252)");
    CHECK(ssc_control(&l, 0) == 0x10, "115200 control");
    ssc_framing("7e1", &l);
    CHECK(ssc_control(&l, 15) == 0x3F, "19200 7e1 ctl %02X", ssc_control(&l, 15));
    CHECK(ssc_command(&l, SSC_CMD_IRQ_ON) == 0x69, "even parity");
    ssc_framing("8n2", &l);
    CHECK(ssc_control(&l, 14) == 0x9E, "two stop bits");

    /* every framing and rate survives a round trip */
    {
        const char *bits = "5678", *par = "noems", *stop = "12";
        int b, p, s, code, bad = 0;

        for (b = 0; b < 4; b++)
            for (p = 0; p < 5; p++)
                for (s = 0; s < 2; s++)
                    for (code = 0; code < 16; code++) {
                        char f[4] = { bits[b], par[p], stop[s], 0 };

                        if (ssc_framing(f, &l)) {
                            bad++;
                            continue;
                        }
                        ssc_decode(ssc_command(&l, SSC_CMD_IRQ_ON),
                                   ssc_control(&l, (unsigned char)code), &d);
                        bad += d.bits != l.bits || d.parity != l.parity ||
                               d.stop != l.stop || d.baud != ssc_bauds[code];
                    }
        CHECK(!bad, "%d round trips differ", bad);
    }
    CHECK(ssc_rom_matches(0x38, 0x18, 0x01, 0x31), "ssc rom");
    CHECK(!ssc_rom_matches(0x38, 0x18, 0x01, 0x20), "other card");
    /* A2-1252: no command-register bit proves ownership any more; the
     * kernel line-lock holder (ssc_net_holder) is the test, covered in
     * session_test.py. The kernel-mode command value is $09. */
    CHECK(SSC_CMD_IRQ_ON == 0x09 && (SSC_CMD_IRQ_ON & SSC_CMD_IRD) == 0 &&
          (SSC_CMD_IRQ_ON & SSC_CMD_DTR) != 0, "kernel SER_CMD_ON shape");
}

static void test_stty(void)
{
    struct stty_req r;
    unsigned char c, t;

    CHECK(!stty_parse(ARGS("stty"), &r) && !r.set && !r.clr &&
          !r.have_code && !r.have_frame, "bare");
    CHECK(!stty_parse(ARGS("stty", "RAW", "-ECHO"), &r) &&
          r.clr == (ST_ICANON | ST_ECHO) && !r.set, "upstream verbs, any case");
    CHECK(!stty_parse(ARGS("stty", "cooked"), &r) && r.set == ST_ICANON,
          "cooked");
    CHECK(!stty_parse(ARGS("stty", "raw", "sane"), &r) && r.set == ST_ALL &&
          !r.clr, "later verb wins");
    CHECK(!stty_parse(ARGS("stty", "-f", "/dev/ttya0", "19200", "7e1"), &r) &&
          r.serial && r.have_code && r.code == 15 && r.have_frame &&
          r.frame.bits == 7, "serial settings");
    CHECK(!stty_parse(ARGS("stty", "9600"), &r) && r.have_code && !r.serial,
          "a rate alone");
    CHECK(!stty_parse(ARGS("stty", "-f", "/DEV/TTYA0", "raw"), &r) && !r.clr,
          "raw on the line is a no-op");
    CHECK(stty_parse(ARGS("stty", "-f", "/dev/ttya0", "cooked"), &r) != 0,
          "the line cannot be cooked");
    CHECK(stty_parse(ARGS("stty", "-f", "/dev/ttya0", "-echo"), &r) != 0,
          "nor have echo");
    CHECK(stty_parse(ARGS("stty", "-f", "/dev/tty1"), &r) != 0, "other device");
    CHECK(stty_parse(ARGS("stty", "-f"), &r) != 0, "-f alone");
    CHECK(stty_parse(ARGS("stty", "1234"), &r) != 0, "bad rate");
    CHECK(stty_parse(ARGS("stty", "-s", "8"), &r) != 0, "bad slot");
    CHECK(stty_parse(ARGS("stty", "wibble"), &r) != 0, "unknown");

    /* a fresh card gets DTR and 9600; settings keep what was not named */
    stty_parse(ARGS("stty", "7e1"), &r);
    stty_registers(&r, 0x00, 0x00, &c, &t);
    CHECK(c == 0x69 && t == 0x3E, "fresh card: %02X %02X", c, t);
    stty_parse(ARGS("stty", "19200"), &r);
    stty_registers(&r, 0x6B, 0x3E, &c, &t);
    CHECK(c == 0x69 && t == 0x3F, "rate keeps framing, RX IRQ forced on: %02X %02X", c, t);
    stty_parse(ARGS("stty", "8n1"), &r);
    stty_registers(&r, 0x09, 0x1F, &c, &t);
    CHECK(c == 0x09 && t == 0x1F, "interrupt setting kept: %02X %02X", c, t);
}

static void test_utmp(void)
{
    struct utmp_ent e, out[UT_MAX];
    const char *path;
    FILE *f;
    int n;

    remove(UTMP_PATH0);
    remove(UTMP_PATH1);
    CHECK(ut_read_any(out, UT_MAX) == -1, "no file");
    f = fopen(UTMP_PATH0, "w");
    fclose(f);
    CHECK(ut_read_any(out, UT_MAX) == 0, "empty file");

    memset(&e, 0, sizeof e);
    e.type = UT_USER;
    e.pid = 7;
    e.getty = 3;
    strcpy(e.line, "ttya0");
    strcpy(e.user, "root");
    e.login = 0x65432100UL;
    path = ut_write(&e);
    CHECK(path && !strcmp(path, UTMP_PATH0), "first path");
    n = ut_read_any(out, UT_MAX);
    CHECK(n == 1 && out[0].pid == 7 && out[0].getty == 3 &&
          out[0].login == 0x65432100UL && !strcmp(out[0].line, "ttya0") &&
          !strcmp(out[0].user, "root"), "round trip, n=%d", n);

    e.pid = 9;                              /* same line: replaced */
    ut_write(&e);
    n = ut_read_any(out, UT_MAX);
    CHECK(n == 1 && out[0].pid == 9, "replace, n=%d", n);
    strcpy(e.line, "ttyb0");                /* another line: added */
    ut_write(&e);
    CHECK(ut_read_any(out, UT_MAX) == 2, "two lines");
    CHECK(!ut_update(UTMP_PATH0, "ttya0", 0), "remove");
    n = ut_read_any(out, UT_MAX);
    CHECK(n == 1 && !strcmp(out[0].line, "ttyb0"), "the other stays");

    f = fopen(UTMP_PATH0, "a");             /* a torn record is ignored */
    fputc(UT_MAGIC, f);
    fclose(f);
    CHECK(ut_read_any(out, UT_MAX) == 1, "short tail");
    f = fopen(UTMP_PATH0, "w");
    fputs("this is not a utmp file, whatever it says it is", f);
    fclose(f);
    CHECK(ut_read_any(out, UT_MAX) == 0, "junk");

    /* first path unusable (read-only ProDOS): the second takes the record,
     * and an empty first file does not hide it */
    remove(UTMP_PATH0);
    mkdir(UTMP_PATH0, 0755);
    strcpy(e.line, "ttya0");
    path = ut_write(&e);
    CHECK(path && !strcmp(path, UTMP_PATH1), "falls back");
    CHECK(ut_read_any(out, UT_MAX) == 1, "read from the second");
    rmdir(UTMP_PATH0);
    f = fopen(UTMP_PATH0, "w");
    fclose(f);
    CHECK(ut_read_any(out, UT_MAX) == 1, "empty first does not shadow");
    remove(UTMP_PATH0);
    remove(UTMP_PATH1);
}

static void test_who(void)
{
    /* getty 2 -> msh 3 -> make 4 -> cc 6; make 4 -> sh 5; netd 9 apart */
    struct wc_proc p[] = {
        { 0, 1, 0, 5 }, { 1, 2, 1, 10 }, { 2, 3, 2, 100 },
        { 3, 4, 3, 20 }, { 4, 5, 4, 30 }, { 5, 6, 4, 40 }, { 6, 9, 1, 999 }
    };
    char t[24];
    unsigned long cpu;
    int at;

    at = wc_session(p, 7, 3, &cpu);
    CHECK(at >= 0 && p[at].pid == 6 && cpu == 190, "what=%d cpu=%lu",
          at < 0 ? -1 : p[at].pid, cpu);
    at = wc_session(p, 7, 6, &cpu);
    CHECK(at >= 0 && p[at].pid == 6 && cpu == 40, "a leaf shell");
    CHECK(wc_session(p, 7, 42, &cpu) == -1 && !cpu, "gone");
    CHECK(wc_alive(p, 7, 9) && !wc_alive(p, 7, 8), "alive");
    {   /* a parent loop must not hang */
        struct wc_proc loop[] = { { 0, 3, 4, 1 }, { 1, 4, 3, 1 } };

        CHECK(wc_session(loop, 2, 7, &cpu) == -1, "loop");
    }
    wc_clock(0, t);
    CHECK(!strcmp(t, "--:--"), "%s", t);
    wc_clock(86400UL * 20000 + 14 * 3600 + 5 * 60, t);
    CHECK(!strcmp(t, "14:05"), "%s", t);
    wc_span(420, t);
    CHECK(!strcmp(t, "7 min"), "%s", t);
    wc_span(7380, t);
    CHECK(!strcmp(t, "2:03"), "%s", t);
    wc_span(86400UL + 7380, t);
    CHECK(!strcmp(t, "1d 2:03"), "%s", t);
    wc_span(86400UL + 120, t);
    CHECK(!strcmp(t, "1d 0:02"), "%s", t);
}

static void test_getty(void)
{
    struct gt_state s = { 0, 0 };
    unsigned char out[64], in[32];
    unsigned n;

    /* maux text from a program: high bit, CR newlines */
    n = gt_to_line(&s, (const unsigned char *)"\xC8\xE9\x8D", 3, out);
    CHECK(n == 4 && !memcmp(out, "Hi\r\n", 4), "maux text, %u", n);
    n = gt_to_line(&s, (const unsigned char *)"a\nb\r", 4, out);
    CHECK(n == 6 && !memcmp(out, "a\r\nb\r\n", 6), "LF and CR, %u", n);
    n = gt_to_line(&s, (const unsigned char *)"\n", 1, out);
    CHECK(n == 0, "LF of a CR LF split across reads");
    n = gt_to_line(&s, (const unsigned char *)"\n\n", 2, out);
    CHECK(n == 4, "two plain LFs are two lines, %u", n);

    memcpy(in, "ls\r\n", 4);
    n = gt_from_line(&s, in, 4, in);        /* in place, as getty does */
    CHECK(n == 3 && !memcmp(in, "\xEC\xF3\x8D", 3), "CR LF is one Enter, %u", n);
    n = gt_from_line(&s, (const unsigned char *)"\r", 1, out);
    CHECK(n == 1 && out[0] == 0x8D, "CR");
    n = gt_from_line(&s, (const unsigned char *)"\n", 1, out);
    CHECK(n == 0, "its LF, in the next read");
    n = gt_from_line(&s, (const unsigned char *)"x\ny\x7F\x04\0z", 7, out);
    CHECK(n == 6 && !memcmp(out, "\xF8\x8D\xF9\x88\x84\xFA", 6),
          "LF Enter, DEL, ^D, NUL, %u", n);
}

static const char *mm(struct mem_req *r, int argc, char **argv)
{
    const char *why = mem_parse(argc, argv, r);

    return why ? why : mem_check(r, 3, 64);     /* we are bank 3 of 64 */
}

static void test_mem(void)
{
    struct mem_req r;

    CHECK(!mm(&r, ARGS("mem", "400")) && r.cmd == MEM_DUMP && r.addr == 0x400 &&
          r.len == 64 && r.bank == MEM_MAIN, "dump main");
    CHECK(!mm(&r, ARGS("mem", "$2000", "16")) && r.addr == 0x2000 &&
          r.len == 16, "$ and a decimal length");
    CHECK(!mm(&r, ARGS("/bin/PEEK", "0x300")) && r.cmd == MEM_PEEK &&
          r.len == 1, "by name");
    CHECK(!mm(&r, ARGS("mem", "peek", "300")) && r.cmd == MEM_PEEK, "verb");
    CHECK(!mm(&r, ARGS("poke", "-w", "400", "C1", "c2")) && r.cmd == MEM_POKE &&
          r.nvals == 2 && r.vals[0] == 0xC1 && r.vals[1] == 0xC2, "poke");

    /* nothing is written without -w */
    CHECK(mm(&r, ARGS("poke", "400", "41")) != 0, "no -w");
    CHECK(mm(&r, ARGS("poke", "-w", "400")) != 0, "no value");
    CHECK(mm(&r, ARGS("poke", "-w", "400", "100")) != 0, "not a byte");

    /* main memory is the kernel but for the text screen */
    CHECK(!mm(&r, ARGS("poke", "-w", "7FF", "0")), "screen end");
    CHECK(mm(&r, ARGS("poke", "-w", "3FF", "0")) != 0, "below the screen");
    CHECK(mm(&r, ARGS("poke", "-w", "800", "0")) != 0, "above the screen");
    CHECK(mm(&r, ARGS("poke", "-w", "7FF", "0", "0")) != 0,
          "a run that leaves the screen");
    CHECK(mm(&r, ARGS("poke", "-w", "2000", "0")) != 0, "kernel");
    CHECK(mm(&r, ARGS("poke", "-w", "0", "0")) != 0, "zero page");
    CHECK(mm(&r, ARGS("poke", "-w", "D000", "0")) != 0, "language card");
    CHECK(mm(&r, ARGS("poke", "-w", "--io", "FFFE", "0")) != 0,
          "no flag opens the vectors");

    /* I/O: refused until --io, reads too */
    CHECK(mm(&r, ARGS("peek", "C000")) != 0, "reading I/O");
    CHECK(mm(&r, ARGS("mem", "BFF0", "32")) != 0, "a dump running into I/O");
    CHECK(mm(&r, ARGS("peek", "CFFF")) != 0, "the ROM release");
    CHECK(!mm(&r, ARGS("peek", "--io", "C0A9")), "with --io");
    CHECK(!mm(&r, ARGS("peek", "C100")) && !mm(&r, ARGS("peek", "C600")),
          "card ROM reads");
    CHECK(mm(&r, ARGS("poke", "-w", "C030", "0")) != 0, "I/O write");
    CHECK(!mm(&r, ARGS("poke", "-w", "--io", "C030", "0")), "with --io");
    CHECK(mm(&r, ARGS("poke", "-w", "--io", "C600", "0")) != 0, "ROM write");

    /* and the switches no flag opens */
    {
        static const char *const never[] = { "C000", "C002", "C003", "C005",
            "C008", "C009", "C071", "C073", "C080", "C083", "C08B" };
        unsigned i;

        for (i = 0; i < sizeof never / sizeof never[0]; i++)
            CHECK(mm(&r, ARGS("poke", "-w", "--io", (char *)never[i], "0")),
                  "write %s allowed", never[i]);
        CHECK(mm(&r, ARGS("peek", "--io", "C081")) != 0,
              "a read that switches the language card");
        CHECK(!mm(&r, ARGS("peek", "--io", "C010")), "keyboard strobe read");
    }

    /* other banks: $0200-$BFFF, never bank 0 for writing */
    CHECK(!mm(&r, ARGS("mem", "-b", "5", "2000")), "another bank");
    CHECK(mm(&r, ARGS("mem", "-b", "5", "100")) != 0, "its stack");
    CHECK(mm(&r, ARGS("mem", "-b", "5", "D000")) != 0, "its upper memory");
    CHECK(mm(&r, ARGS("mem", "-b", "5", "BFF0", "32")) != 0, "past $BFFF");
    CHECK(!mm(&r, ARGS("poke", "-w", "-b", "5", "2000", "1")), "write it");
    CHECK(mm(&r, ARGS("poke", "-w", "-b", "0", "2000", "1")) != 0, "bank 0");
    CHECK(!mm(&r, ARGS("mem", "-b", "0", "2000")), "but it can be read");
    CHECK(mm(&r, ARGS("mem", "-b", "64", "2000")) != 0, "no such bank");
    CHECK(!mm(&r, ARGS("mem", "-b", "3", "0", "16")), "our own zero page");
    CHECK(!mm(&r, ARGS("poke", "-w", "-b", "3", "2000", "1")), "our own bank");

    /* arguments */
    CHECK(mm(&r, ARGS("mem")) != 0, "no address");
    CHECK(mm(&r, ARGS("mem", "10000")) != 0, "address too big");
    CHECK(mm(&r, ARGS("mem", "FFF0", "32")) != 0, "wraps");
    CHECK(mm(&r, ARGS("mem", "400", "0")) != 0, "zero length");
    CHECK(mm(&r, ARGS("mem", "400", "5000")) != 0, "too long");
    CHECK(mm(&r, ARGS("mem", "-b", "x", "400")) != 0, "bad bank");
    CHECK(mm(&r, ARGS("mem", "-q", "400")) != 0, "unknown option");
}

int main(void)
{
    test_ssc();
    test_stty();
    test_utmp();
    test_who();
    test_getty();
    test_mem();
    printf("classic-tools unit tests: %s (%d checks, %d failed)\n",
           fails ? "FAIL" : "PASS", checks, fails);
    return fails != 0;
}
