#!/usr/bin/env python3
"""A2-922: the poll guard of the two network daemons stays the shared predicate.

pppnetd's target xport_poll carried `if (dev_fd < 8) return 0;` -- the inverse of
what SYS_POLL needs -- and no host gate could see it: the host e2e builds the
PPPNETD_HOST_SIM branch, a socket poll. This reads the source the TARGET build
compiles (the #else of xport_poll, and netd's main loop) and requires
netd_fd_pollable() (unit-tested in netd_host_test.c) and no raw comparison of the
device fd against 8 or 0.

  python3 -I -B scripts/check-net-fd-guard.py [--selftest]
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def target_xport_poll(src):
    """The body of xport_poll in the #else (target) branch of the transport."""
    m = re.search(r'#else\s*\nstatic int xport_poll\(void\)\s*\{(.*?)\n\}', src, re.S)
    if not m:
        raise SystemExit("check-net-fd-guard: no target xport_poll in pppnetd.c")
    return m.group(1)


def problems_ppp(src):
    body = target_xport_poll(src)
    out = []
    if not re.search(r'if\s*\(\s*!\s*netd_fd_pollable\(\s*dev_fd\s*\)\s*\)\s*return\s+0\s*;', body):
        out.append("xport_poll must start with `if (!netd_fd_pollable(dev_fd)) return 0;`")
    if re.search(r'dev_fd\s*(<|>|<=|>=)\s*\d', body):
        out.append("xport_poll compares dev_fd to a number (use netd_fd_pollable)")
    if '1u << dev_fd' in body and 'netd_fd_pollable' not in body.split('1u << dev_fd')[0]:
        out.append("the SYS_POLL mask is built before dev_fd is checked")
    return out


def problems_netd(src):
    out = []
    if not re.search(r'if\s*\(\s*netd_fd_pollable\(\s*fd\s*\)\s*\)\s*\{\s*dbg_polls\+\+', src):
        out.append("netd's loop must poll only `if (netd_fd_pollable(fd))`")
    if re.search(r'\bfd\s*<\s*8\b', src):
        out.append("netd.c compares fd < 8 directly (use netd_fd_pollable)")
    return out


GOOD_PPP = """#else
static int xport_poll(void)
{
    if (!netd_fd_pollable(dev_fd))
        return 0;
    return maux_poll((unsigned char)(1u << dev_fd), 1) > 0 ? 1 : 0;
}
#endif"""


def selftest():
    bad = [
        GOOD_PPP.replace('!netd_fd_pollable(dev_fd)', 'dev_fd < 8'),
        GOOD_PPP.replace('!netd_fd_pollable(dev_fd)', 'dev_fd < 0 || dev_fd >= 8'),
        GOOD_PPP.replace('if (!netd_fd_pollable(dev_fd))\n        return 0;\n', ''),
    ]
    assert not problems_ppp(GOOD_PPP), problems_ppp(GOOD_PPP)
    for i, b in enumerate(bad):
        assert problems_ppp(b), "mutation %d not caught" % i
    assert problems_netd("if (netd_fd_pollable(fd)) {\n dbg_polls++;") == []
    assert problems_netd("if (fd < 8) {\n dbg_polls++;")
    print("check-net-fd-guard: selftest PASS (3 pppnetd mutations and 1 netd mutation caught)")


def main():
    if '--selftest' in sys.argv:
        selftest()
    ppp = (ROOT / 'apps/maux/pppnetd.c').read_text()
    netd = (ROOT / 'apps/maux/netd.c').read_text()
    bad = problems_ppp(ppp) + problems_netd(netd)
    for b in bad:
        print("check-net-fd-guard: FAIL: " + b)
    if bad:
        return 1
    print("check-net-fd-guard: PASS (pppnetd xport_poll and netd's loop use netd_fd_pollable)")
    return 0


if __name__ == '__main__':
    sys.exit(main())
