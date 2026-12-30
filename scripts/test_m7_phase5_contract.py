#!/usr/bin/env python3
"""A2-845: host contract between the M7 Phase 5 guest scripts, the image
checker and the harness, so an unreachable expectation fails before MAME.

The two scripts are replayed against a model of the Minix root. Model
rules, from the kernel design: before cutover mv copies and unlinks (a new
inode) and chmod is refused (A2-747); after cutover both are native, and
"/X" names the same file as "/mnt/MINIX/X". ProDOS paths are not modelled.
"""
import importlib.util
import sys
import os
import re
import unittest

SCRIPTS = os.path.dirname(os.path.abspath(__file__))


def read(name):
    with open(os.path.join(SCRIPTS, name)) as f:
        return f.read()


spec = importlib.util.spec_from_file_location(
    'check_m7_phase5_run', os.path.join(SCRIPTS, 'check-m7-phase5-run.py'))
checker = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = checker
spec.loader.exec_module(checker)

PRE = read('m7-phase5-smoke.msh')
POST = read('m7-phase5-post.msh')
MNT = '/mnt/MINIX/'
SELFMAKE = {'C_SELFMAKE', 'C_SELFMAKE_SKIP'}
# Measured in EMU (A2-841 boot 3): 56 run/chk/okr/echo lines reached P5-DONE
# at 798 guest seconds. 64 lines did not finish in 900 (A2-846..854).
SECONDS_PER_LINE = 798 / 56
MARGIN = 1.4


def markers(script):
    found = re.findall(r'^(?:chk|okr) (\w+)', script, re.M)
    found += re.findall(r'\bhit (C_\w+)', script)
    found += re.findall(r'\bexport P5_(\w+)=', script)
    return set(found)


class Model:
    """Minix root: names -> inode numbers, inodes -> [bytes, mode]."""

    def __init__(self):
        self.names, self.inodes, self.problems = {}, {}, []
        self.next = 1

    def path(self, arg, post):
        if arg.startswith(MNT):
            return '/' + arg[len(MNT):]
        if post and re.fullmatch(r'/P5\w+', arg):
            return arg
        return None

    def create(self, path, data, mode='0644'):
        self.names[path] = self.next
        self.inodes[self.next] = [data, mode]
        self.next += 1

    def command(self, argv, post):
        """Return the command's exit status, or None if not modelled."""
        name, args = argv[0], argv[1:]
        paths = [self.path(a, post) for a in args if not a.isdigit()]
        if name not in ('ln', 'mv', 'rm', 'cat', 'chmod') or not paths \
                or None in paths:
            return None
        if paths[0] not in self.names:
            return 1
        if name == 'ln':
            if paths[1] in self.names:
                return 1
            self.names[paths[1]] = self.names[paths[0]]
        elif name == 'mv':
            inode = self.names.pop(paths[0])
            if post:
                self.names[paths[1]] = inode
            else:
                self.create(paths[1], *self.inodes[inode])
        elif name == 'rm':
            del self.names[paths[0]]
        elif name == 'chmod':
            if not post:
                return 1
            self.inodes[self.names[paths[0]]][1] = '0' + args[0]
        return 0

    def replay(self, script, post):
        out, rc = '', None
        for line in script.splitlines():
            words = line.split()
            if not words:
                continue
            if words[0] == 'echo' and '>' in words:
                data = (' '.join(words[1:words.index('>')]) + '\n').encode()
                self.create(self.path(words[-1], post), data)
            elif words[0] == 'run':
                argv = words[1:]
                rc = self.command(argv, post)
                out = ''
                if argv[0] == 'cat' and rc == 0:
                    path = self.path(argv[1], post)
                    out = self.inodes[self.names[path]][0].decode()
                elif argv[0] in ('df', 'cat'):
                    # what an error message would echo back
                    out = '%s: %s: cannot access' % (argv[0], argv[-1])
                    out += '\n%s: %s: cannot statfs' % (argv[0], argv[-1])
                last = argv
            elif words[0] == 'okr':
                if rc is not None and str(rc) != words[2]:
                    self.problems.append('%s unreachable: %s exits %d' %
                                         (words[1], ' '.join(last), rc))
            elif words[0] == 'chk':
                pattern = line.split(None, 2)[2].strip('"')
                if last[0] == 'cat' and pattern not in out:
                    self.problems.append('%s unreachable: %s' %
                                         (words[1], ' '.join(last)))
                if last[0] == 'df' and pattern != 'cannot access' \
                        and pattern in out:
                    self.problems.append('%s passes on an error message' %
                                         words[1])


def end_state_problems(pre, post):
    m = Model()
    m.replay(pre, False)
    m.replay(post, True)
    bad = list(m.problems)
    for path, want in checker.CONTENT:
        if path not in m.names or m.inodes[m.names[path]][0] != want:
            bad.append('%s content' % path)
    a, b = (m.names.get(p) for p in checker.LINKED)
    if a is None or a != b:
        bad.append('%s and %s not linked' % checker.LINKED)
    for path, mode in checker.MODES:
        if path not in m.names or m.inodes[m.names[path]][1] != mode:
            bad.append('%s mode %s' % (path, mode))
    bad += ['%s should be absent' % p for p in checker.ABSENT if p in m.names]
    return bad


class ContractTest(unittest.TestCase):
    def test_scripts_reach_checker_end_state(self):
        self.assertEqual(end_state_problems(PRE, POST), [])

    def test_markers_align(self):
        pre, post = markers(PRE), markers(POST)
        self.assertEqual(pre & post, set())
        self.assertEqual((pre | post) - SELFMAKE, set(checker.REQUIRED))
        harness = read('test-m7-phase5-mame.sh')
        for var, want in (('PRE_REQUIRED', pre),
                          ('POST_REQUIRED', post - SELFMAKE)):
            listed = re.search(r'^%s="([^"]*)"' % var, harness, re.M)
            self.assertEqual(set(listed.group(1).split()), want, var)

    def test_staged_size(self):
        for script in (PRE, POST):
            staged = script.replace('@SELFMAKE_DIR@', '/mnt/MINIX')
            self.assertLessEqual(len(staged.replace('@SELFMAKE@', '0')), 2200)

    def test_time_budget_covers_the_script(self):
        """A2-855: a run cut off by -t looks exactly like a hang."""
        lines = sum(len(re.findall(r'^(?:run|chk|okr|echo) ', s, re.M))
                    for s in (PRE, POST))
        harness = read('test-m7-phase5-mame.sh')
        secs = int(re.search(r'^SECS=(\d+)$', harness, re.M).group(1))
        self.assertGreaterEqual(secs, lines * SECONDS_PER_LINE * MARGIN)

    # -- the model must reject the defects it exists for ---------------
    def test_catches_pre_cutover_chmod(self):
        bad = end_state_problems(
            PRE + 'run chmod 644 /mnt/MINIX/P5B\nokr X 0\n', POST)
        self.assertTrue(any('X unreachable' in b for b in bad), bad)

    def test_catches_pre_cutover_linked_mv(self):
        pre = PRE.replace('cutover 2>&1', 'cutover 2>&1',
                          1) + 'run mv /mnt/MINIX/P5A /mnt/MINIX/P5C\n'
        post = POST.replace('run mv /mnt/MINIX/P5A /mnt/MINIX/P5C\n', '')
        self.assertIn('/P5B and /P5C not linked',
                      end_state_problems(pre, post))

    def test_catches_command_on_moved_file(self):
        bad = end_state_problems(
            PRE, POST + 'run chmod 644 /mnt/MINIX/P5A\nokr X 0\n')
        self.assertTrue(any('X unreachable' in b for b in bad), bad)

    def test_catches_vacuous_pattern(self):
        bad = end_state_problems(
            PRE + 'run df /mnt/MAUX/x\nchk X MAUX\n', POST)
        self.assertIn('X passes on an error message', bad)


if __name__ == '__main__':
    unittest.main()
