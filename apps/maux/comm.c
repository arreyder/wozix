/* comm -- select or reject lines common to two files
 *   comm [-123] file1 file2
 *
 * A2-1839: ported onto the cycle-opt line from the A2-1759/A2-1782 native
 * revision.  4 KiB block reads feed the same line assembler over RAM, so
 * the guest pays ~1 read() per 4 KiB instead of one per byte; comparison
 * (memcmp) and batched output are unchanged, and the maux text decode
 * (A2-1782: mask bit 7, 0x0D/0x8D -> LF) runs on every block.  Output
 * bytes and exit codes match the previous revision (A2-1759 A/B,
 * re-measured here with scripts/bench-userland-cycles.py --base a2b1b161).
 */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cli_help.h"

#define INBLK 4096

/* A2-1759: buffers are file-scope so the 4 KiB block never lands on the
 * soft stack (the baseline's 1-byte buffers were stack-safe, but 2 x 4 KiB
 * blew the frame and corrupted output; check-tool-stack catches this). */
static unsigned char rbuf[2][INBLK];

struct rdr {
	int fd;
	unsigned char *buf;
	int pos, len;
};

struct line {
	unsigned char *data;
	size_t cap, len;
};

static int shown = 7;		/* columns 1, 2, 3 all on */
static unsigned char obuf[512];
static int olen;

static void oflush(void)
{
	if (olen) {
		(void)!write(1, obuf, (unsigned)olen);
		olen = 0;
	}
}

static void och(int c)
{
	if (olen == (int)sizeof obuf)
		oflush();
	obuf[olen++] = (unsigned char)c;
}

static void outb(const unsigned char *p, size_t n)
{
	while (n--)
		och(*p++);
}

static int nextb(struct rdr *r)
{
	if (r->pos >= r->len) {
		int n = (int)read(r->fd, r->buf, INBLK);
		int i;

		if (n <= 0)
			return -1;
		/* A2-1782: decode maux text on file reads (bit 7 set, 0x8D/0x0D
		 * -> LF), exactly as rw.c does for fds 0-2. */
		for (i = 0; i < n; ++i) {
			unsigned char c = (unsigned char)(r->buf[i] & 0x7F);

			r->buf[i] = (unsigned char)(c == '\r' ? '\n' : c);
		}
		r->len = n;
		r->pos = 0;
	}
	return r->buf[r->pos++];
}

/* 1 = a line was read, 0 = EOF, -1 = error */
static int readline(struct rdr *r, struct line *l)
{
	size_t n = 0;
	int c;

	for (;;) {
		c = nextb(r);
		if (c < 0) {
			if (n) {
				l->len = n;
				return 1;
			}
			return 0;
		}
		if (n == l->cap) {
			size_t nc = l->cap ? l->cap * 2 : 256;
			unsigned char *np = realloc(l->data, nc);

			if (!np)
				return -1;
			l->data = np;
			l->cap = nc;
		}
		l->data[n++] = (unsigned char)c;
		if (c == '\n') {
			l->len = n;
			return 1;
		}
	}
}

static int linecmp(struct line *a, struct line *b)
{
	size_t m = a->len < b->len ? a->len : b->len;
	int d = m ? memcmp(a->data, b->data, m) : 0;

	if (d)
		return d;
	if (a->len == b->len)
		return 0;
	return a->len < b->len ? -1 : 1;
}

static void printline(int pos, struct line *l)
{
	int i;

	if (!((shown >> pos) & 1))
		return;
	for (i = 0; i < pos; i++)
		if ((shown >> i) & 1)
			och('\t');
	outb(l->data, l->len);
}

static void oerr(const char *f)
{
	(void)!write(2, "comm: fopen ", 12);
	(void)!write(2, f, (unsigned)strlen(f));
	(void)!write(2, ": ", 2);
	(void)!write(2, strerror(errno), (unsigned)strlen(strerror(errno)));
	(void)!write(2, "\n", 1);
}

static void usage(void)
{
	static const char msg[] = "usage: comm [-123] file1 file2\n";

	(void)!write(2, msg, sizeof msg - 1);
	_exit(1);
}

int main(int argc, char *argv[])
{
	struct rdr r[2];
	struct line ln[2];
	const char *path[2];
	int have[2], files = 0, i, ret = 0;

	/* A2-1860: the A2-1546 help contract (check-cli-help-sim) for the
	 * native C port: -h/--help print the usage and exit 0. */
	if (cli_help(argc, argv, CLI_H_PLAIN)) {
		static const char help[] = "usage: comm [-123] file1 file2\n";

		(void)!write(1, help, sizeof help - 1);
		return 0;
	}

	shown = 7;
	for (i = 1; i < argc; i++) {
		const char *a = argv[i];

		if (a[0] == '-' && a[1] && strcmp(a, "-")) {
			for (a++; *a; a++) {
				if (*a == '1')
					shown &= ~1;
				else if (*a == '2')
					shown &= ~2;
				else if (*a == '3')
					shown &= ~4;
				else
					usage();
			}
		} else {
			if (files == 2)
				usage();
			path[files++] = a;
		}
	}
	if (files != 2)
		usage();

	for (i = 0; i < 2; i++) {
		memset(&r[i], 0, sizeof r[i]);
		memset(&ln[i], 0, sizeof ln[i]);
		r[i].buf = rbuf[i];
		if (!strcmp(path[i], "-")) {
			r[i].fd = 0;
		} else {
			r[i].fd = open(path[i], O_RDONLY);
			if (r[i].fd < 0) {
				oerr(path[i]);
				return 1;
			}
		}
	}

	have[0] = readline(&r[0], &ln[0]);
	have[1] = readline(&r[1], &ln[1]);
	if (have[0] < 0 || have[1] < 0)
		ret = 1;

	while (ret == 0 && have[0] > 0 && have[1] > 0) {
		int d = linecmp(&ln[0], &ln[1]);

		if (d < 0)
			d = -1;
		else if (d > 0)
			d = 1;
		if (d == 0) {
			printline(2, &ln[0]);
			have[0] = readline(&r[0], &ln[0]);
			have[1] = readline(&r[1], &ln[1]);
		} else if (d < 0) {
			printline(0, &ln[0]);
			have[0] = readline(&r[0], &ln[0]);
		} else {
			printline(1, &ln[1]);
			have[1] = readline(&r[1], &ln[1]);
		}
		if (have[0] < 0 || have[1] < 0)
			ret = 1;
	}
	while (ret == 0 && have[0] > 0) {
		printline(0, &ln[0]);
		have[0] = readline(&r[0], &ln[0]);
		if (have[0] < 0)
			ret = 1;
	}
	while (ret == 0 && have[1] > 0) {
		printline(1, &ln[1]);
		have[1] = readline(&r[1], &ln[1]);
		if (have[1] < 0)
			ret = 1;
	}

	oflush();
	if (r[0].fd != r[1].fd)
		i = close(r[0].fd) | close(r[1].fd);
	else
		i = close(r[0].fd);
	/* A2-1759: the line buffers are heap-allocated; free them so a caller
	 * that runs comm more than once (the cycle bench) does not leak. */
	free(ln[0].data);
	free(ln[1].data);
	return (ret || i) ? 1 : 0;
}
