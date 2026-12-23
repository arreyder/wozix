/* cmp -- compare two files byte by byte
 *   cmp [-l | -s] file1 file2
 *
 * A2-1839: ported onto the cycle-opt line from the A2-1759/A2-1782 native
 * revision.  Block reads plus a memcmp equal-span skip replace the
 * baseline's read() per byte; the maux text decode (A2-1782: mask bit 7,
 * 0x0D/0x8D -> LF) runs on every block.  Both are byte-identical in
 * output, messages and exit codes to the previous revision (A2-1759 A/B,
 * re-measured here with scripts/bench-userland-cycles.py --base a2b1b161).
 *
 * A2-1839 audit fix: the byte and line counters were size_t, which is
 * 16-bit on maux (__SIZEOF_SIZE_T__ 2), so a difference past byte 65,535
 * wrapped and reported a bogus position.  They are unsigned long (32-bit
 * on maux) like other file-offset tools on this line (hexdump, bsort).
 * sbase semantics: 0 same, 1 differ or EOF on one side, 2 usage or open
 * error.
 *
 * A2-3166: accept the conventional "--" end-of-options separator
 * (sbase ARGBEGIN and GNU agree); before, "--" fell into the option
 * cluster loop and its second '-' was rejected as a bad option.
 */
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include "cli_help.h"

#define INBLK 4096

static int fd[2];
static unsigned char ib[2][INBLK];
static int ipos[2], ilen[2];

static int fill(int side)
{
	int r = (int)read(fd[side], ib[side], INBLK);
	int i;

	if (r <= 0) {
		ipos[side] = ilen[side] = 0;
		return 0;
	}
	/* A2-1782: decode maux text on file reads (bit 7 set, 0x8D/0x0D -> LF),
	 * exactly as rw.c does for fds 0-2. */
	for (i = 0; i < r; ++i) {
		unsigned char c = (unsigned char)(ib[side][i] & 0x7F);

		ib[side][i] = (unsigned char)(c == '\r' ? '\n' : c);
	}
	ilen[side] = r;
	ipos[side] = 0;
	return 1;
}

/* ---- minimal output/format helpers (raw write, no stdio) ---- */

static unsigned char obuf[256];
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

static void ostr(const char *s)
{
	while (*s)
		och(*s++);
}

static void odec(unsigned long v)
{
	char t[12];
	int n = 0;

	do {
		t[n++] = (char)('0' + (int)(v % 10));
		v /= 10;
	} while (v);
	while (n)
		och(t[--n]);
}

static void ooct(unsigned v)
{
	char t[12];
	int n = 0;

	do {
		t[n++] = (char)('0' + (int)(v & 7));
		v >>= 3;
	} while (v);
	while (n)
		och(t[--n]);
}

static void usage(void)
{
	static const char msg[] = "usage: cmp [-l | -s] file1 file2\n";

	(void)!write(2, msg, sizeof msg - 1);
	_exit(2);
}

int main(int argc, char *argv[])
{
	const char *name[2], *path[2];
	int lflag = 0, sflag = 0, differ = 0, i, files = 0, seen_dashdash = 0;
	unsigned long pos = 1, line = 1;

	/* A2-1860: the A2-1546 help contract (check-cli-help-sim) for the
	 * native C port: -h/--help print the usage and exit 0. */
	if (cli_help(argc, argv, CLI_H_PLAIN)) {
		static const char help[] = "usage: cmp [-l | -s] file1 file2\n";

		(void)!write(1, help, sizeof help - 1);
		return 0;
	}

	for (i = 1; i < argc; i++) {
		const char *a = argv[i];

		if (!seen_dashdash && !strcmp(a, "--")) {
			seen_dashdash = 1;
			continue;
		}
		if (!seen_dashdash && a[0] == '-' && a[1] && strcmp(a, "-"))
			for (a++; *a; a++)
				if (*a == 'l')
					lflag = 1;
				else if (*a == 's')
					sflag = 1;
				else
					usage();
		else {
			if (files == 2)
				usage();
			path[files++] = a;
		}
	}
	if (files != 2 || (lflag && sflag))
		usage();

	for (i = 0; i < 2; i++) {
		if (!strcmp(path[i], "-")) {
			fd[i] = 0;
			name[i] = "<stdin>";
		} else {
			fd[i] = open(path[i], O_RDONLY);
			name[i] = path[i];
			if (fd[i] < 0) {
				if (!sflag) {
					(void)!write(2, "cmp: ", 5);
					(void)!write(2, path[i], (unsigned)strlen(path[i]));
					(void)!write(2, ": ", 2);
					(void)!write(2, strerror(errno),
						     (unsigned)strlen(strerror(errno)));
					(void)!write(2, "\n", 1);
				}
				return 2;
			}
		}
		ipos[i] = ilen[i] = 0;
	}

	for (;;) {
		size_t m, j;
		int eq;

		if (ipos[0] >= ilen[0] && !fill(0)) {
			if (ipos[1] >= ilen[1] && !fill(1))
				break;	/* both at EOF: identical */
			if (!sflag) {
				(void)!write(2, "cmp: EOF on ", 12);
				(void)!write(2, name[0], (unsigned)strlen(name[0]));
				(void)!write(2, "\n", 1);
			}
			differ = 1;
			break;
		}
		if (ipos[1] >= ilen[1] && !fill(1)) {
			if (!sflag) {
				(void)!write(2, "cmp: EOF on ", 12);
				(void)!write(2, name[1], (unsigned)strlen(name[1]));
				(void)!write(2, "\n", 1);
			}
			differ = 1;
			break;
		}

		m = (size_t)(ilen[0] - ipos[0]);
		if ((size_t)(ilen[1] - ipos[1]) < m)
			m = (size_t)(ilen[1] - ipos[1]);
		eq = memcmp(ib[0] + ipos[0], ib[1] + ipos[1], m);
		if (eq == 0) {
			for (j = 0; j < m; j++)
				if (ib[0][ipos[0] + j] == '\n')
					line++;
			ipos[0] += (int)m;
			ipos[1] += (int)m;
			pos += m;
			continue;
		}
		/* step to the mismatching byte pair */
		for (j = 0; j < m && ib[0][ipos[0] + j] == ib[1][ipos[1] + j]; j++) {
			if (ib[0][ipos[0] + j] == '\n')
				line++;
			pos++;
		}
		ipos[0] += (int)j;
		ipos[1] += (int)j;

		if (!lflag) {
			if (!sflag) {
				ostr(name[0]);
				och(' ');
				ostr(name[1]);
				ostr(" differ: byte ");
				odec(pos);
				ostr(", line ");
				odec(line);
				och('\n');
				oflush();
			}
			differ = 1;
			break;
		}
		odec(pos);
		och(' ');
		ooct(ib[0][ipos[0]]);
		och(' ');
		ooct(ib[1][ipos[1]]);
		och('\n');
		differ = 1;
		ipos[0]++;
		ipos[1]++;
		pos++;
	}

	oflush();
	if (fd[0] != fd[1])
		i = close(fd[0]) | close(fd[1]);
	else
		i = close(fd[0]);
	return i ? 2 : (differ ? 1 : 0);
}
