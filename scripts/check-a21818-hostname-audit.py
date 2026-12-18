#!/usr/bin/env python3
"""A2-1818 audit: no runtime userland emission may hardcode "apple2e".

`apple2e` is allowed to survive in exactly three roles, and nowhere else:

  * apps/maux/logfmt.h        #define LF_HOST "apple2e"  (fallback when
                              /etc/hostname is missing/empty; the formatters
                              emit lf_host_buf(), set by logger via hn_read)
  * apps/maux/hostname_core.h #define HN_FALLBACK "apple2e" (hostname(1))
  * apps/maux/httpd.c         host_name() fallback literals (httpd already
  * apps/maux/httpd_core.h    reads /etc/hostname; s->hostname defensive
                              fallback)

Every other non-test C/H source under apps/maux/ + sdk/maux/ must contain no
`"apple2e"` string literal.  Comments are stripped first, so the documented
fallback in a header comment is fine.  Test sources (*_host_test.c, tests/)
are fixtures and out of scope.

Exit 0 = audit PASS.
"""

import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
LIT = re.compile(r'"apple2e"')


def tracked(*patterns):
    out = subprocess.run(["git", "-C", str(ROOT), "ls-files", "--", *patterns],
                         capture_output=True, text=True, check=True).stdout
    return [ROOT / line for line in out.splitlines() if line]


def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


checks = 0
fails = 0


def check(cond, what, extra=""):
    global checks, fails
    checks += 1
    if cond:
        print("ok: " + what)
    else:
        print("FAIL: " + what + ((" [%s]" % extra) if extra else ""))
        fails += 1


def is_test(path):
    return "_host_test" in path.name or "/test/" in path.as_posix()


sources = [p for p in tracked("apps/maux", "sdk/maux")
           if p.suffix in (".c", ".h") and not is_test(p)]
texts = {p: strip_comments(p.read_text(errors="replace")) for p in sources}

lit = {p: [ln for ln in t.splitlines() if LIT.search(ln)]
       for p, t in texts.items()}
lit = {p: ls for p, ls in lit.items() if ls}

# 1. only the documented fallback sites may carry the literal.
allowed = {
    "apps/maux/logfmt.h": lambda ln: ln.strip().startswith("#define LF_HOST"),
    "apps/maux/hostname_core.h": lambda ln: ln.strip().startswith("#define HN_FALLBACK"),
    "apps/maux/httpd.c": lambda ln: "strcpy(buf," in ln,
    "apps/maux/httpd_core.h": lambda ln: "? s->hostname :" in ln,
}
for path, lines in lit.items():
    rel = path.relative_to(ROOT).as_posix()
    if rel not in allowed:
        check(False, "unexpected hardcoded \"apple2e\" literal", rel)
        continue
    check(all(allowed[rel](ln) for ln in lines),
          "%s: literals are fallbacks only" % rel,
          "; ".join(ln.strip() for ln in lines))
    check(len(lines) == {"apps/maux/logfmt.h": 1, "apps/maux/hostname_core.h": 1,
                         "apps/maux/httpd.c": 3, "apps/maux/httpd_core.h": 1}[rel],
          "%s: fallback literal count unchanged" % rel, str(len(lines)))

# 2. logger resolves the host at runtime and carries no literal.
logger = texts[ROOT / "apps/maux/logger.c"]
check('"apple2e"' not in logger, "apps/maux/logger.c carries no apple2e literal")
check("hn_read(" in logger and "lf_set_host(" in logger,
      "logger.c loads /etc/hostname via hn_read + lf_set_host")

# 3. logfmt.h emits the runtime buffer, LF_HOST is only the default.
logfmt = texts[ROOT / "apps/maux/logfmt.h"]
check(logfmt.count("lf_host_buf()") >= 3,
      "logfmt.h formatters/setter use lf_host_buf()",
      str(logfmt.count("lf_host_buf()")))
check(re.search(r"#define LF_HOST\s+\"apple2e\"", logfmt) is not None,
      "logfmt.h keeps LF_HOST = apple2e as the fallback")
check(re.search(r"static inline void lf_set_host\(const char \*host\)", logfmt)
      is not None, "logfmt.h exposes lf_set_host()")

# 4. hostname_core.h owns the reader; hostname.c uses it.
hnc = texts[ROOT / "apps/maux/hostname_core.h"]
check("hn_read_path(" in hnc and "hn_read(" in hnc,
      "hostname_core.h provides hn_read_path/hn_read")
hnc_c = texts[ROOT / "apps/maux/hostname.c"]
check("hn_read(" in hnc_c, "hostname.c reads via hn_read (no duplicate open/read)")

# 5. httpd names the machine from /etc/hostname (A2-1805 behavior, pinned).
httpd = texts[ROOT / "apps/maux/httpd.c"]
check("/etc/hostname" in httpd and "host_name" in httpd and
      "s->hostname = host_name()" in httpd,
      "httpd.c resolves its reported host from /etc/hostname")
httpd_core = texts[ROOT / "apps/maux/httpd_core.h"]
check("s->hostname ? s->hostname :" in httpd_core,
      "httpd_core.h emits s->hostname with a defensive fallback")

print("check-a21818-hostname-audit: %d checks, %d failures" % (checks, fails))
sys.exit(1 if fails else 0)
