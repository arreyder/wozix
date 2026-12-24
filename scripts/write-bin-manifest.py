#!/usr/bin/env python3
"""A2-3093/A2-3123: deterministic machine-readable /bin manifest for the card.

Bar 1 of the 65C02 Port & Command Promotion Standard requires a
machine-readable /bin manifest (name -> source/version/build/hash/toolchain)
for the actual shipped binary.  Every entry is read back from the finished
image with a2minix, so the recorded hash and size are the shipped bytes,
not the staging directory.  Promoted sbase commands also carry their exact
build flags, upstream pin, patch series and source hash.  The document also
contains the A2-3123 `bin` map keyed by /bin name and verifies --native-tools
against the patched maux build outputs.

usage: write-bin-manifest.py --image FILE --manifest FILE [--root DIR]
                             [--a2minix FILE] [--git-sha HEX]
                             [--native-tools TOOL ...]
"""
import argparse
import hashlib
import json
import re
import subprocess
import sys
from pathlib import Path

SBASE_PIN = 'c546c3a5724c81cee9a11d816a38ccdf17472129'
KERNEL_TREE = {'bye', 'shutdown', 'halt', 'reboot'}
SOURCE_ALIAS = {'peek': 'mem', 'poke': 'mem'}
# A2-3356 MAN-02: explicit upstream maux 1.0 release /bin inventory.  Any
# image /bin entry not covered by a known staging list, source alias, kernel
# hard link, msh.real or this explicit release list is a hard build error
# instead of being silently attributed to the release overlay.
RELEASE_BINS = frozenset({
    'basename', 'cal', 'cat', 'chtyp', 'chvt', 'cp', 'csplit', 'diff',
    'dirname', 'echo', 'env', 'ex', 'expand', 'expr', 'false', 'file',
    'fold', 'grep', 'head', 'join', 'kill', 'make', 'man', 'mkdir', 'more',
    'mv', 'nl', 'nm', 'nohup', 'nulib2', 'od', 'patch', 'pathchk', 'pr',
    'printf', 'ps', 'pwd', 'realpath', 'reset', 'rm', 'rmdir', 'sed', 'sh',
    'sleep', 'split', 'strings', 'sum', 'tee', 'timeout', 'tip',
    'true', 'tsort', 'tty', 'uname', 'unexpand', 'uudecode',
    'uuencode', 'vi', 'xargs',
})


def extract_list(text, var):
    out = set()
    # A2-3356 MAN-02: allow a trailing comment (e.g. CLASSIC="$CLASSIC nice
    # renice" # A2-1619) and skip variable references; otherwise nice/renice
    # were dropped and misattributed to the release overlay.
    for m in re.finditer(r'^%s="([^"]*)"' % re.escape(var), text,
                         re.MULTILINE):
        for tok in m.group(1).split():
            if not tok.startswith('$'):
                out.add(tok)
    return out


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def read_toolchain(root):
    stamp = root / 'build' / '.llvm-mos-compiler.stamp'
    parts = []
    if stamp.is_file():
        for line in stamp.read_text().splitlines():
            fields = line.split()
            if len(fields) == 2:
                parts.append('%s=%s' % (fields[1], fields[0]))
    toolchain = 'llvm-mos-repaired'
    if parts:
        toolchain += ' (' + ' '.join(sorted(parts)) + ')'
    return toolchain


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--image', required=True)
    ap.add_argument('--manifest', required=True)
    ap.add_argument('--root', default=str(Path(__file__).resolve().parent.parent))
    ap.add_argument('--a2minix', default='')
    ap.add_argument('--git-sha', default='')
    ap.add_argument('--native-tools', nargs='+', default=[])
    args = ap.parse_args()

    root = Path(args.root).resolve()
    image = Path(args.image).resolve()
    out = Path(args.manifest)
    a2minix = (Path(args.a2minix) if args.a2minix
               else root / 'build' / 'tools' / 'a2minix')
    if not a2minix.is_file():
        sys.exit('write-bin-manifest: missing %s' % a2minix)
    if not image.is_file():
        sys.exit('write-bin-manifest: missing image %s' % image)

    try:
        card = (root / 'scripts' / 'build-playground-card.sh').read_text()
        work = (root / 'scripts' / 'build-direct-workstation-image.sh').read_text()
    except OSError as e:
        sys.exit('write-bin-manifest: %s' % e)
    tools = extract_list(card, 'TOOLS')
    classic = extract_list(work, 'CLASSIC')
    sbase = extract_list(work, 'SBASE_PORTS')
    patch_dir = root / 'ports' / 'sbase' / 'patches'
    patches = []
    for p in sorted(patch_dir.glob('*.patch')):
        b = p.read_bytes()
        patches.append({
            'path': 'ports/sbase/patches/' + p.name,
            'bytes': len(b),
            'sha256': hashlib.sha256(b).hexdigest(),
        })
    patch_series = hashlib.sha256(
        ''.join('%s %s\n' % (p['sha256'], p['path'])
                for p in patches).encode('ascii')).hexdigest()
    llvm_toolchain = read_toolchain(root)

    r = subprocess.run([str(a2minix), 'ls', str(image), '/bin'],
                       capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit('write-bin-manifest: a2minix ls failed: %s'
                 % r.stderr.strip())
    # cmd/a2minix: plain ls emits one name per line, appending / to
    # directories; unlike ls -l it has no mode/size columns.
    names = sorted(n.strip() for n in r.stdout.splitlines()
                   if n.strip() and not n.strip().endswith('/'))
    if not names:
        sys.exit('write-bin-manifest: empty /bin listing')
    if not set(args.native_tools) <= set(names):
        sys.exit('write-bin-manifest: native tool missing from /bin')

    image_sha = sha256_file(image)
    entries = {}
    bin_map = {}
    for name in names:
        p = subprocess.run([str(a2minix), 'cat', str(image), '/bin/' + name],
                           capture_output=True)
        if p.returncode != 0:
            sys.exit('write-bin-manifest: cannot read /bin/%s: %s'
                     % (name, p.stderr.decode('latin-1', 'replace').strip()))
        data = p.stdout
        digest = hashlib.sha256(data).hexdigest()
        entry = {
            'name': name,
            'hash': 'sha256:' + digest,
            'sha256': digest,
            'size': len(data),
        }
        bin_entry = {'sha256': digest, 'size': len(data)}
        if name in args.native_tools:
            built = (root / 'third_party' / 'src' / 'maux-patched' /
                     'build' / (name + '.bin'))
            try:
                built_data = built.read_bytes()
            except OSError:
                sys.exit('write-bin-manifest: /bin/%s differs from %s'
                         % (name, built))
            if data != built_data:
                sys.exit('write-bin-manifest: /bin/%s differs from %s'
                         % (name, built))
            source = 'third_party/src/maux-patched/src/bin/%s.s' % name
            if name == 'tsort':
                source = ('third_party/src/maux-patched/src/bin/'
                          'tsort.s (+tsortp.s)')
            version = {'grep': 'maux patch 0045 (A2-3474)',
                       'tsort': 'maux patch 0047 (A2-3617)'}.get(
                           name, 'maux patch 0044')
            entry.update({
                'source': source,
                'version': version,
                'build': 'Merlin32 (os/maux/build.sh patched)',
                'toolchain': 'merlin32',
            })
            bin_entry.update({
                'source': entry['source'],
                'version': entry['version'],
                'toolchain': entry['toolchain'],
            })
        elif name in sbase:
            src = 'third_party/src/sbase/%s.c' % name
            src_path = root / src
            entry.update({
                'source': src,
                'version': 'sbase %s' % SBASE_PIN,
                'build': ('-Oz -ffunction-sections -fdata-sections '
                          '(build/bin/ports/%s.bin)' % name),
                'toolchain': llvm_toolchain,
                'flags': '-Oz -ffunction-sections -fdata-sections',
                'source_sha256': sha256_file(src_path)
                                 if src_path.is_file() else None,
                'patches': patches,
                'patch_series_sha256': patch_series,
            })
        elif name in KERNEL_TREE:
            entry.update({
                'source': 'os/maux/direct kernel tree',
                'version': 'wozix@%s' % (args.git_sha or 'worktree'),
                'build': 'direct kernel boot/bye/shutdown hard link',
                'toolchain': 'maux 65C02 direct kernel',
            })
        elif name in SOURCE_ALIAS:
            src = SOURCE_ALIAS[name]
            entry.update({
                'source': 'apps/maux/%s.c (as /bin/%s)' % (src, name),
                'version': 'wozix@%s' % (args.git_sha or 'worktree'),
                'build': 'llvm-mos-repaired maux-llvm app (Makefile alias)',
                'toolchain': llvm_toolchain,
            })
        elif name == 'msh.real':
            entry.update({
                'source': 'apps/maux/msh.c (staged as /bin/msh.real)',
                'version': 'wozix@%s' % (args.git_sha or 'worktree'),
                'build': 'llvm-mos-repaired maux-llvm app (A2-1494)',
                'toolchain': llvm_toolchain,
            })
        elif name in tools or name in classic:
            rel = 'apps/maux/%s.c' % name
            if not (root / rel).is_file():
                rel = 'apps/maux/%s (maux-llvm build rule)' % name
            entry.update({
                'source': rel,
                'version': 'wozix@%s' % (args.git_sha or 'worktree'),
                'build': 'llvm-mos-repaired maux-llvm app',
                'toolchain': llvm_toolchain,
            })
        elif name in ('sort', 'uniq'):
            # A2-3119: patched native-asm maux tools, not plain release overlay.
            entry.update({
                'source': 'third_party/src/maux-patched (patch 0043)',
                'version': 'a6cc1a2bc86aa0fae728cc4eeeb2b55efbed5912 + 43 lab patches',
                'build': 'Merlin32 (os/maux/build.sh patched)',
                'toolchain': 'Merlin32 (maux-patched build)',
            })
        elif name in RELEASE_BINS:
            entry.update({
                'source': 'maux 1.0 release (third_party/src/maux-patched play.po)',
                'version': 'maux-1.0',
                'build': 'release /bin overlay from play.po',
                'toolchain': 'maux 1.0 65C02 release',
            })
        else:
            sys.exit('write-bin-manifest: unrecognised /bin/%s not in '
                     'sbase/tools/classic/kernel/alias/msh.real/'
                     'RELEASE_BINS' % name)
        entries[name] = entry
        bin_map[name] = bin_entry

    doc = {
        'schema': 'wozix-bin-manifest-v1',
        'git_sha': args.git_sha or None,
        'image_sha256': image_sha,
        'image_bytes': image.stat().st_size,
        'bin_count': len(entries),
        'sbase_pin': SBASE_PIN,
        'sbase_patch_series_sha256': patch_series,
        'sbase_patch_count': len(patches),
        'entries': entries,
        'bin': bin_map,
    }
    out.write_text(json.dumps(doc, indent=1, sort_keys=True) + '\n')
    cat = entries.get('cat')
    tail = entries.get('tail')
    print('bin-manifest: %s entries=%d sha256=%s'
          % (out, len(entries), image_sha))
    for label, e in (('cat', cat), ('tail', tail)):
        if e:
            print('bin-manifest: /bin/%s %d B %s flags=%s'
                  % (label, e['size'], e['sha256'], e.get('flags', '-')))
    print('write-bin-manifest: %d entries -> %s' % (len(entries), out))
    return 0


if __name__ == '__main__':
    sys.exit(main())
