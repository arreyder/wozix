#!/usr/bin/env python3
"""A2-1546: every shipped /bin tool that parses options must answer help.

The contract (apps/maux/cli_help.h):

  * a tool that parses options answers -h and --help by printing its usage
    and exiting 0;
  * a tool that reserves -h for a standard Unix flag (df/du/ls/lsx
    human-readable, rgrep no-filename, chown no-dereference, getty
    watch-carrier) answers --help only and includes the same helper with
    CLI_H_RESERVED_H;
  * tools with no options of their own are skipped with a reason here.

The tool set is the same shipped-name enumeration the A2-1431 audit uses
(scripts/audit-bin-commands.py), so a newly shipped option-parsing tool that
does not adopt the contract fails this gate.

Exit 0 when every option tool is covered; 1 with the offending names.
--list prints the table only.
"""
import argparse
import importlib.util
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# Tools that parse options but must not grow a help path here.
SKIP = {
    'msh': 'ultra-tight interactive shell; the wrapper owns its usage',
    'crond': 'no options (daemon reads /etc/crontab)',
    'mshwrap': 'internal console relay; options pass through to /bin/msh',
    'ping': 'ultra-tight: the helper import changes the LTO layout and '
            'blows check-tool-stack\'s 926 B frame / 256 B headroom rule',
}

# -h means a standard Unix flag, not help; --help is the help path.
RESERVED = {'df', 'du', 'lsx', 'rgrep', 'chown', 'getty'}

OPT_RE = re.compile(r'getopt\s*\(|"-\w|strncmp\([^)]*"-"|\[0\]\s*==\s*\'-\'')
# Either the shared helper (A2-1546) or a pre-existing hand-rolled handler.
HELPER_RE = re.compile(r'#include\s+"cli_help\.h"')
PLAIN_RE = re.compile(r'cli_help\s*\(\s*argc\s*,\s*argv\s*,\s*CLI_H_PLAIN\s*\)')
RESERVED_RE = re.compile(r'cli_help\s*\(\s*argc\s*,\s*argv\s*,\s*CLI_H_RESERVED_H\s*\)')
OWN_RE = re.compile(r'"-h"|"--help"')   # a real help comparison


def load_audit():
    spec = importlib.util.spec_from_file_location(
        'audit_bin_commands', ROOT / 'scripts/audit-bin-commands.py')
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--list', action='store_true',
                        help='print the table and exit 0')
    parser.add_argument('--self-test', action='store_true',
                        help='run the fixture assertions only')
    parser.add_argument('--names', action='store_true',
                        help='print "name flag" for each tool to exercise, in '
                             'the sim or on the bench')
    args = parser.parse_args()

    if args.self_test:
        assert PLAIN_RE.search('cli_help(argc, argv, CLI_H_PLAIN)')
        assert RESERVED_RE.search('cli_help(argc, argv, CLI_H_RESERVED_H)')
        assert not PLAIN_RE.search('cli_help(argc, argv, CLI_H_RESERVED_H)')
        assert OPT_RE.search('getopt(argc, argv, "s")')
        assert OPT_RE.search('if (!strcmp(argv[i], "-v"))')
        assert not OPT_RE.search('printf("%d\\n", argc)')
        print('check-cli-help: self-test PASS')
        return 0

    audit = load_audit()
    names, tools, classic = audit.shipped_names(ROOT)
    rows, bad = [], []
    for name in sorted(names):
        src, paths = audit.source_files(ROOT, name)
        if not paths:
            continue
        text = '\n'.join(p.read_text(errors='replace') for p in paths)
        if not OPT_RE.search(text):
            continue
        reserved = name in RESERVED
        if name in SKIP:
            rows.append((name, 'skip', SKIP[name]))
            continue
        if HELPER_RE.search(text):
            ok = (RESERVED_RE if reserved else PLAIN_RE).search(text)
            state = 'reserved' if reserved else 'updated'
        else:
            ok = OWN_RE.search(text)
            state = 'own'
        rows.append((name, state, src))
        if not ok:
            bad.append((name, src))

    if args.names:
        for name, state, note in rows:
            if state == 'skip':
                continue
            print('%s %s' % (name, '--help' if name in RESERVED else '-h'))
        return 0

    print('%-14s %-9s %s' % ('tool', 'state', 'source'))
    for name, state, note in rows:
        print('%-14s %-9s %s' % (name, state, note))
    counts = {}
    for _, state, _ in rows:
        counts[state] = counts.get(state, 0) + 1
    print('check-cli-help: %d option tools (%s)' % (
        len(rows), ', '.join('%d %s' % (n, s) for s, n in sorted(counts.items()))))
    if bad:
        for name, src in bad:
            print('FAIL: %s (%s) has no -h/--help path' % (name, src))
        return 1
    print('check-cli-help: PASS')
    return 0


if __name__ == '__main__':
    sys.exit(main())
