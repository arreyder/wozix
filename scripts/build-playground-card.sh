#!/bin/bash
# build-playground-card.sh -- assemble build/disks/maux-playground-card.hdv,
# the combined interactive playground card (A2-635).
#
#   scripts/build-playground-card.sh [--stage-only] [--label TEXT]
#
# One a2sd card, 128 MiB, the same shape as maux-minix-card.hdv:
#
#   unit 1 (card block 0)      the patched maux play volume: MAUX.SYSTEM, the
#                              M6 tool set + service + utime + iotop in BIN/,
#                              ETC/RC.CONF + ETC/RC.BSD + ETC/HOSTS, VBOOT, VRES, B59VFS
#   unit 2 (card block 65536)  a Minix v2 volume with a small demo tree
#
# Everything is built from the merged branch: the kernel from
# third_party/patches/maux (0001..), the Bank-59 image from the VFS lineage
# with the complete b59-patches series (see B59WT below), VRES/VBOOT from the tree, and
# the tools with the maux-llvm pattern rule. HOST only: it never runs MAME.
#
# The card is byte-reproducible: the only large payload (unit 2's
# indirect.bin) is a fixed 0..255 repeating pattern, and every other input
# is pinned (kernel/Bank-59/VRES/VBOOT shas, tool binaries, fixed ProDOS
# dates from acx, zeroed Minix mtimes). Rebuilding from clean checkouts
# must produce the same sha (A2-645 proves it with two fresh checkouts).
#
# Re-run it after folding in a newer b59 patch: that is why it is a script.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1

STAGE=0
LABEL="83 tools (A2-723 set + pppnetd); A2-728: httpget streams oversized headers, gopher/ask truncation notes, ENABLE_NETD=NO (gateway default)"
while [ $# -gt 0 ]; do
    case "$1" in
    --stage-only) STAGE=1 ;;
    --label) LABEL="${2:?--label needs a value}"; shift ;;
    *) echo "usage: build-playground-card.sh [--stage-only] [--label TEXT]" >&2; exit 2 ;;
    esac
    shift
done

ACX="$ROOT/toolchains/.install/bin/acx"
A2MINIX="$ROOT/build/tools/a2minix"
A2DISK="$ROOT/build/tools/a2disk"
O="$ROOT/build/playground"
CARD="$ROOT/build/disks/maux-playground-card.hdv"
MANIFEST="$ROOT/build/disks/maux-playground-card.txt"
UNIT2="$O/unit2.po"
LOG="$ROOT/build/reports/playground.log"
mkdir -p "$O" "$ROOT/build/disks" "$ROOT/build/reports"
say() { echo "$@" | tee -a "$LOG"; }
: > "$LOG"

# --- the tool set ----------------------------------------------------------
# Every tool the M6 stage runners build, plus the service manager and the two
# observability utilities. Absent sources are reported, not invented.
# Every maux user tool the merged tree can build, minus the test harnesses and
# conformance programs (which are not things to run from a playground prompt).
# The build loop is tolerant: a tool that will not build is recorded as excluded
# rather than failing the card (A2-641 item 1).
TOOLS="anc awk base64 bsort cksum cbank cc cdiag dmesg evi free hexdump httpget inetd iostat iotop less logger motd msh netstat nget pdcp ping pkg rgrep seq service stat sysmon tac tar telnet timesync top ups uptime utime viaprobe vidmode vmstat host hostname lsslot lsblk nc sscstat ramtest blkbench mktemp tuidemo jq bc netd ifconfig route nslookup a2dump crond crontab clear xhello xsysmon linkmon httpd banner fortune rand gopher gopherd ask chmod chown ln readlink sync df fsck du mount umount touch lsx id whoami groups pppnetd ed doas adduser deluser pgrep pkill which watch tree unzx02 chime nfscp spflash crtblank time date ls tzset cut paste tr cmp comm wc find wpupred fpgabench crc32 a2proactive"
EXCLUDE="bankbench cattest cfile chello cmemstress cpipeleak cpipeatom cpoll cposix cposix2 cproc cstdio ctcp ctrunc"

say "== 1. patched kernel (third_party/patches/maux) =="
if [ ! -f "$ROOT/build/disks/maux-patched.po" ]; then
    ( cd "$ROOT" && bash os/maux/build.sh patched ) >>"$LOG" 2>&1
fi
NPATCH=$(ls "$ROOT"/third_party/patches/maux/*.patch | wc -l)
say "  play volume: $ROOT/build/disks/maux-patched.po ($NPATCH local patches)"

say "== 2. Bank-59 image (VFS lineage + b59-patches) =="
# The b59 patches apply to the VFS tree at f16211d6, not to the kernel line's
# copy of os/maux/vfs, so the image comes from a scratch worktree at the b59
# tip. B59WT may point at an existing one; otherwise create one *inside this
# checkout* (build/b59wt), derived from the repository -- A2-659: never a
# sibling agent-scratch path like ../a2-635-vfs, which a fresh checkout does
# not have.
if [ -z "${B59WT:-}" ]; then
    B59WT="$ROOT/build/b59wt"
    if [ ! -d "$B59WT/os/maux/vfs" ]; then
        B59_TIP="${B59_TIP:-f867e9c}"    # f16211d6 + b59 0001..0008 (A2-625)
        git -C "$ROOT" worktree add --detach "$B59WT" "$B59_TIP" >/dev/null 2>&1 ||
            { say "  cannot create the VFS scratch at $B59_TIP"; exit 1; }
    fi
fi
# A2-643 NIT 1 (fixed A2-645): a pre-set B59WT must be a VFS checkout, or
# every later git step dies with bare "not a git repository" fatals.
if [ ! -d "$B59WT/os/maux/vfs" ]; then
    say "  B59WT=$B59WT is not a VFS checkout (no os/maux/vfs inside)"
    exit 1
fi
# a scratch worktree has no toolchains/.install (gitignored): link it (idempotent)
stage_preflight_link_toolchain "$B59WT" || exit 1
# ... and no build/tools: its stages and the e2e stage shell out to a2disk.
stage_preflight_build_tools "$B59WT" tools/a2disk || exit 1
# ... and no third_party/cache: mkdisk.sh needs the pinned ProDOS master image.
# THIRD_PARTY_SRC defaults to the nearest provisioned lab checkout
# (stage_preflight_find_lab_root), else this checkout itself.
THIRD_PARTY_SRC="${THIRD_PARTY_SRC:-$(stage_preflight_find_lab_root "$ROOT" 2>/dev/null || echo "$ROOT")}"
export THIRD_PARTY_SRC
stage_preflight_seed_cache "$THIRD_PARTY_SRC" "$B59WT" \
    || exit 1
stage_preflight_seed_cache "$THIRD_PARTY_SRC" "$ROOT" \
    || exit 1
# The scratch must be f16211d6 + every b59 patch on this branch. Re-apply
# them whenever this branch's series differs from what the scratch has,
# keyed on the hash of the patch files themselves (A2-643 NIT 2, fixed
# A2-645: the old single-message grep would have kept shipping 0009 after
# a future 0010 landed). Tolerates a previous interrupted `git am`.
B59_WANT="$(cat "$ROOT"/os/maux/vfs/b59-patches/*.patch | sha256sum | cut -d' ' -f1)"
B59_HAVE=""
[ -f "$B59WT/.b59-series-sha" ] && B59_HAVE="$(cat "$B59WT/.b59-series-sha")"
if [ "$B59_HAVE" != "$B59_WANT" ] || [ ! -f "$B59WT/build/m7e2e/bank59_vfs.bin" ]; then
    git -C "$B59WT" am --abort >/dev/null 2>&1 || true
    git -C "$B59WT" checkout -q --detach "${B59_BASE:-f16211d6}" ||
        { say "  cannot reset the VFS scratch $B59WT to ${B59_BASE:-f16211d6}"; exit 1; }
    git -C "$B59WT" am -q "$ROOT"/os/maux/vfs/b59-patches/*.patch ||
        { say "  cannot apply the b59 patch series in $B59WT"; exit 1; }
    rm -f "$B59WT/build/m7e2e/bank59_vfs.bin"   # force a rebuild
    echo "$B59_WANT" > "$B59WT/.b59-series-sha"
    say "  scratch patched to: $(git -C "$B59WT" log --oneline -1)"
else
    say "  scratch already at this branch's b59 series ($(git -C "$B59WT" log --oneline -1))"
fi
if [ ! -f "$B59WT/build/m7e2e/bank59_vfs.bin" ]; then
    stage_build_b59 "$B59WT" "$ROOT/os/maux/vfs/b59-patches/bank59_vfs.sha256" "$LOG"
fi
B59_IMAGE="${B59_IMAGE:-$B59WT/build/m7e2e/bank59_vfs.bin}"
[ -f "$B59_IMAGE" ] || { say "  no Bank-59 image at $B59_IMAGE"; exit 1; }
export B59_IMAGE
export B59_SHA="$(sha256sum "$B59_IMAGE" | cut -d' ' -f1)"
export B59WT
say "  bank59: $B59_IMAGE $(stat -c %s "$B59_IMAGE") B sha256 $B59_SHA"

say "== 3. unit 2: a Minix v2 demo tree (a2minix) =="
# Always rebuild: a host tool left over from an earlier source revision would
# otherwise be used for the unit-2 checks (A2-634 F1's class).
( cd "$ROOT" && go build -o "$A2MINIX" ./cmd/a2minix ) >>"$LOG" 2>&1
[ -x "$A2DISK" ] || stage_make tools/a2disk >>"$LOG" 2>&1
rm -f "$UNIT2" "$O/demo.txt" "$O/hello.txt"
printf 'playground demo tree: rebuilt by scripts/build-playground-card.sh\n' > "$O/demo.txt"
printf 'hello from the playground card\n' > "$O/hello.txt"
# 8 MiB / 512 inodes: room to cp, mkdir and rm interactively, and to hold a
# 20 KiB file (20 blocks -> the single-indirect) as well as small ones.
"$A2MINIX" mkfs -2 -n 30 -i 512 -z 8192 "$UNIT2" >>"$LOG" 2>&1
"$A2MINIX" mkdir "$UNIT2" /demo >>"$LOG" 2>&1
"$A2MINIX" mkdir "$UNIT2" /bin >>"$LOG" 2>&1
# A2-684: netd's state directory. The ProDOS play volume is mounted through
# the read-only ProDOS filesystem, so open(O_CREAT) fails there and netd's
# conf/stat/req/tap can only live on this writable Minix volume, which the
# kernel mounts at /mnt/MINIX. mkdir is a ProDOS MLI call and cannot make a
# Minix directory, so the image has to carry it.
"$A2MINIX" mkdir "$UNIT2" /var >>"$LOG" 2>&1
"$A2MINIX" mkdir "$UNIT2" /var/run >>"$LOG" 2>&1
# A2-706: /etc/passwd + /etc/group on the Minix tree too (the SDK pwd/grp
# readers open /etc/passwd; on unit 2 that is /etc/passwd here).
"$A2MINIX" mkdir "$UNIT2" /etc >>"$LOG" 2>&1
"$A2MINIX" put "$UNIT2" "$ROOT/etc/passwd" /etc/passwd --mode 0644 >>"$LOG" 2>&1
"$A2MINIX" put "$UNIT2" "$ROOT/etc/group" /etc/group --mode 0644 >>"$LOG" 2>&1
"$A2MINIX" put "$UNIT2" "$O/demo.txt" /demo/README --mode 0644 >>"$LOG" 2>&1
"$A2MINIX" put "$UNIT2" "$O/hello.txt" /HELLO --mode 0644 >>"$LOG" 2>&1
# A2-645: deterministic 20 KiB payload (bytes 0..255 repeating) instead
# of /dev/urandom, so rebuilds produce the same card sha. It still spans
# 20 blocks and exercises the single-indirect path like before.
python3 -c 'import sys; sys.stdout.buffer.write(bytes(range(256)) * 80)' > "$O/indirect.bin"
"$A2MINIX" put "$UNIT2" "$O/indirect.bin" /bin/indirect.bin --mode 0644 >>"$LOG" 2>&1
"$A2MINIX" put "$UNIT2" "$O/demo.txt" /bin/notes.txt --mode 0644 >>"$LOG" 2>&1
"$A2MINIX" put "$UNIT2" "$O/hello.txt" /bin/hello.txt --mode 0644 >>"$LOG" 2>&1
"$A2MINIX" fsck "$UNIT2" >>"$LOG" 2>&1
say "  unit 2: $UNIT2 $(stat -c %s "$UNIT2") B sha256 $(sha256sum "$UNIT2" | cut -d' ' -f1)"

say "== 4. unit 1: VRES/VBOOT/VBOOT + play volume =="
# A2-659: hand build-maux-vfs.sh the Minix image this script just built (step 3)
# instead of letting it default to a sibling scratch path.
( cd "$ROOT" && MINIX_IMAGE="$UNIT2" bash scripts/build-maux-vfs.sh ) >>"$LOG" 2>&1
UNIT1="$ROOT/build/maux-vfs/unit1.po"
[ -f "$UNIT1" ] || { say "  no unit1.po from build-maux-vfs.sh"; exit 1; }
say "  unit1: $UNIT1 $(stat -c %s "$UNIT1") B"

say "== 5. tools + etc into unit 1 BIN/ =="
MISSING=""
PRESENT=""
FINDSTAGED=""
for t in $TOOLS; do
    if [ "$t" = find ] && [ -f "$ROOT/third_party/src/maux-patched/build/find.bin" ]; then
        # A2-1947: find has no apps/maux/find.c -- it is the upstream
        # maux asm tool delivered by the patch stack (0036 ABSROOT).
        FINDSTAGED=1
    elif [ -f "$ROOT/apps/maux/$t.c" ]; then PRESENT="$PRESENT $t"
    else MISSING="$MISSING $t"; fi
done
# A2-872: compile in parallel; the imports below stay serial (one image).
stage_make_tools $PRESENT >>"$LOG" 2>&1
for t in $PRESENT; do
    BIN="$ROOT/build/bin/maux-llvm/$t.bin"
    "$ACX" import -f -d "$UNIT1" --raw -t BIN -a 0x0800 --dir=BIN -n "$(echo "$t" | tr a-z A-Z)" "$BIN" >/dev/null
    say "  BIN/$(echo "$t" | tr a-z A-Z): $(stat -c %s "$BIN") B sha256 $(sha256sum "$BIN" | cut -d' ' -f1)"
done
[ -z "$MISSING" ] || say "  (no source for:$MISSING -- not staged)"
if [ -n "$FINDSTAGED" ]; then
    FBIN="$ROOT/third_party/src/maux-patched/build/find.bin"
    "$ACX" import -f -d "$UNIT1" --raw -t BIN -a 0x0800 --dir=BIN -n FIND "$FBIN" >/dev/null
    say "  BIN/FIND: $(stat -c %s "$FBIN") B sha256 $(sha256sum "$FBIN" | cut -d' ' -f1) (patched maux-patched find.bin)"
fi
"$ACX" import -f -d "$UNIT1" --raw -t BIN -a 0x1000 --dir=ETC -n RC.CONF "$ROOT/etc/rc.conf" >/dev/null
"$ACX" import -f -d "$UNIT1" --raw -t BIN -a 0x1000 --dir=ETC -n RC.BSD "$ROOT/etc/rc.bsd" >/dev/null
"$ACX" import -f -d "$UNIT1" --raw -t BIN -a 0x1000 --dir=ETC -n HOSTS "$ROOT/etc/hosts" >/dev/null
"$ACX" import -f -d "$UNIT1" --raw -t BIN -a 0x1000 --dir=ETC -n PASSWD "$ROOT/etc/passwd" >/dev/null
"$ACX" import -f -d "$UNIT1" --raw -t BIN -a 0x1000 --dir=ETC -n GROUP "$ROOT/etc/group" >/dev/null
"$ACX" import -f -d "$UNIT1" --raw -t BIN -a 0x1000 --dir=ETC -n ROUTE.CONF "$ROOT/etc/route.conf" >/dev/null
"$ACX" import -f -d "$UNIT1" --raw -t BIN -a 0x1000 --dir=ETC -n RESOLV.CONF "$ROOT/etc/resolv.conf" >/dev/null
say "  ETC/RC.CONF + ETC/RC.BSD + ETC/HOSTS + ETC/PASSWD + ETC/GROUP + ETC/ROUTE.CONF + ETC/RESOLV.CONF staged"

say "== 5b. on-card README (corrected what-to-try) =="
cat > "$O/README" <<'TXT'
MAUX PLAYGROUND CARD  (A2-678)

unit 1  the patched maux play volume: the M6 tools in BIN/, the BSD service
        manager in BIN/SERVICE with ETC/RC.CONF + ETC/RC.BSD, utime/iotop,
        the diagnostics pack, the /etc/hosts sample in ETC/HOSTS, and the
        Native IP-over-Serial set (BIN/NETD + IFCONFIG/ROUTE/NSLOOKUP/A2DUMP).
        Plus the Minix userland pack (BIN/CHMOD..GROUPS) and ETC/PASSWD +
        ETC/GROUP identity files (also /etc on unit 2).
unit 2  a Minix v2 volume, mounted read-write at /mnt/MINIX (Phase 3a):
        /HELLO, /demo/README, /bin/{indirect.bin (>7 blocks), notes.txt, hello.txt}

WHAT TO TRY
  telnet <host> [port]        connect to a host through the lab gateway
  ping <host>                 per-probe + a summary
  httpget <url>               fetch over the gateway
  timesync <host>             set the clock from a time server
  vidmode 80 | vidmode 40     switch the display
  motd                        the message of the day
  sysmon -n 3                 three live frames
  logger -t demo hello        syslog, then: dmesg
  service list                list the services (this build spells it `list`,
                              not `--list`)
  service inetd start         start the inetd daemon from ETC/RC.CONF
  service inetd status        stopped (3) / running (0)
  service inetd stop          stop it
  utime ls /bin               real/user/sys/idle + syscall, switch, disk and
                              pipe deltas for the child
  iotop                       live system row + per-process table
  iotop -b -n 3               scrolling lines, three samples
  iotop -p -d 2               hide the process table, two-second interval
        The first frame is a real sample now (A2-640): it reports since-boot
        totals for the system row and the per-process table, and every later
        frame is a one-interval delta.
  ls /mnt/MINIX               the Minix tree
  cat /mnt/MINIX/HELLO
  ls -l /mnt/MINIX/bin
  mkdir /mnt/MINIX/new
  cp /bin/echo /mnt/MINIX/echo2      write into the Minix volume
  rm /mnt/MINIX/echo2
  sync                        flush it; then check it on the host with a2minix

  hostname                    print /etc/hostname (falls back to apple2e)
  host apple2e                resolve a name: /etc/hosts (ETC/HOSTS) first,
                              the gateway only on a miss
  lsslot                      scan slots 1..7 and identify the cards
  lsblk                       list block devices and volume headers
  lsblk /mnt/MINIX/HELLO      classify one file (devices are /dev/sNdM)
  nc -z <host> 80             reachability probe; `nc` with no args prints usage
  sscstat                     decode the SSC 6551 control/command registers
                              and the gateway serial counters. PASSIVE: it
                              never reads the receive register, and it reads
                              the status register only with --raw-status,
                              which also needs --force (a status read clears
                              the IRQ flag on a live link). sscstat -s 2 is
                              the default slot.
  ramtest -p 3                three passes over a 16 KiB userland buffer
                              (march AA/55, checkerboard, address uniqueness);
                              a fault prints the offset and both bytes
  blkbench /tmp/x             write then read 16 KiB in 512-byte blocks
  blkbench -s 64 -b 1024 /mnt/MINIX/x     the same against the Minix volume,
                              so the two rates compare directly
  mktemp                      print a fresh /tmp/tmp.XXXXXX path
  mktemp -d                   ... a directory instead
  mktemp -p /mnt/MINIX        ... a fresh name on the Minix volume
  tuidemo -n                  draw a libtui box and exit (drop -n to wait for
                              a key first)

  jq -c . <file>              pretty/compact JSON: `jq . ETC/HOSTS` fails, so
                              try `echo '{"a":1}' | jq .` or point it at a JSON
                              file you wrote; `-c` compacts, `.a.b` selects
  echo '{"a":[1,2,3]}' | jq -c '.a[1]'
  bc                          a small calculator: `2^10`, `scale=4; 1/3`,
                              `obase=16; 255` (= ff); reads stdin, one expression per line

  netd -d /dev/ttya0 -t      the IP-over-serial daemon (normally started by
                              the host: play-maux.sh playground --slip)
  pppnetd -b 9600 -t          the PPP/native-TCP daemon (peer: a2slipd -ppp);
                              with it running, httpget/nc/ping use the
                              native TCP path (NETD_REQ_TCP) instead of the
                              gateway; daytime/echo/http/RST live-proven
  ifconfig                    show sl0: address, counters, VJHC ratio
  ifconfig sl0 10.77.0.2 netmask 255.255.255.0 mtu 576
  route                       the on-link subnet and the default gateway
  route add default gw 10.77.0.1
  ping 10.77.0.1              the peer answers echo (find ping in BIN)
  nslookup example.com        an A query; the host bridge resolves it
  a2dump -c 10                the last captured datagrams, one line each
                              (needs `netd -t` to capture)

  httpd -p 8080               a tiny HTTP/1.0 server (+ /metrics, a
                              Prometheus text scrape); runs under inetd too
  banner "APPLE IIE"         a 5x7 ASCII banner (banner -w 40 HELLO)
  fortune                     a saying from the built-in table
  gopher <host>               browse a Gopher menu (RFC 1436); `gopher -1`
                              dumps the raw response, a number follows an item
  gopherd -p 70               serve a Gopher menu (/status, /fortunes, and
                              static files under $GOPHER_ROOT)
  ask "hello from 1983"       ask an Ollama model (OLLAMA_HOST or -H
                              host:port, -m model; default llama3.2)
  linkmon                     a 1 Hz link dashboard: state, ip/mtu/gw/dns,
                              RX/TX B/s + pkt/s, VJHC ratio, CRC/oversize,
                              6551 IRQ/overrun/drop (linkmon -b prints once)

MINIX USERLAND PACK (BIN/)
  lsx -l /mnt/MINIX           POSIX-style ls: -a -i -n -d -R -1 too; long
                              lines show perms/sizes, owner names from
                              ETC/PASSWD, and mtime. stat() limits apply:
                              uid/gid/nlink are placeholders today (see
                              LIMITS), inode numbers print as ?, and
                              Minix dates print as dashes until the VFS
                              carries them.
  lsx -l /etc                 ETC/PASSWD + ETC/GROUP are staged here too
  id                          uid/gid/groups (names via ETC/PASSWD)
  id -u / id -g / id -G       one piece; add -n for names
  id user                     identity of a named account
  whoami                      the effective user name
  groups                      groups of self (or: groups user)
  chmod 755 /mnt/MINIX/bin    octal or symbolic (u+x, go-w, a=r) modes
  chown user /mnt/MINIX/HELLO owner[:group] by name or number
  ln /mnt/MINIX/HELLO /mnt/MINIX/HL    hard link        (-s: symbolic)
  readlink /mnt/MINIX/HL      print a link target        (-f: canonicalise)
  sync                        flush filesystem buffers
  df                          Minix zone + inode usage of an image
                              (point it at the image file; mounted
                              paths are reported from the superblock)
  df -h /path/to/image.minix  human sizes
  fsck                        read-only Minix check of an image
                              (fsck <image>; exits non-zero on findings)
  du -s /mnt/MINIX            disk usage in 1K blocks
  touch /mnt/MINIX/newfile    create if missing (touch -c: never create)

LIMITS (honest, until Phase 3b)
  ln/readlink/chown/touch-times print "operation not supported": the SDK
  carries ENOSYS stubs for link/symlink/readlink/chown/utime until the
  VFS gains link/setattr/set-times ops. chmod on ProDOS maps only the
  read/write bits; full modes apply on the Minix volume. Owners are
  display data only (single-user kernel; getuid() returns 0).
TXT
"$ACX" import -f -d "$UNIT1" --raw -t BIN -a 0x1000 -n README "$O/README" >/dev/null
say "  README staged on unit 1 ($(stat -c %s "$O/README") B)"

say "== 6. assemble the card =="
"$A2DISK" normalize "$UNIT1" >/dev/null 2>&1
cp "$UNIT1" "$CARD"
truncate -s $((65536 * 512)) "$CARD"
dd if="$UNIT2" of="$CARD" bs=512 seek=65536 conv=notrunc status=none
truncate -s $((131072 * 512)) "$CARD"
say "  card: $CARD $(stat -c %s "$CARD") B sha256 $(sha256sum "$CARD" | cut -d' ' -f1)"

say "== 7. HOST verification =="
FAILED=0
for t in $TOOLS; do
    [ -f "$ROOT/apps/maux/$t.c" ] || continue
    NAME=$(echo "$t" | tr a-z A-Z)
    "$ACX" export --raw -d "$UNIT1" -o "$O/$NAME.bin" "BIN/$NAME" >/dev/null 2>&1 ||
        { say "  FAIL: cannot export BIN/$NAME"; FAILED=1; continue; }
    if cmp -s "$O/$NAME.bin" "$ROOT/build/bin/maux-llvm/$t.bin"; then
        say "  BIN/$NAME byte-identical to build/bin/maux-llvm/$t.bin"
    else
        say "  FAIL: BIN/$NAME differs from the built binary"; FAILED=1
    fi
done
if [ -n "$FINDSTAGED" ]; then
    "$ACX" export --raw -d "$UNIT1" -o "$O/FIND.bin" "BIN/FIND" >/dev/null 2>&1 ||
        { say "  FAIL: cannot export BIN/FIND"; FAILED=1; }
    if cmp -s "$O/FIND.bin" "$ROOT/third_party/src/maux-patched/build/find.bin"; then
        say "  BIN/FIND byte-identical to third_party/src/maux-patched/build/find.bin"
    else
        say "  FAIL: BIN/FIND differs from the patched find.bin"; FAILED=1
    fi
fi
"$A2MINIX" export "$UNIT2" "$O/unit2-out" --manifest "$O/unit2-manifest.txt" >>"$LOG" 2>&1
"$A2MINIX" diff "$UNIT2" "$O/unit2-manifest.txt" >>"$LOG" 2>&1 || {
    say "  FAIL: unit 2 does not round-trip through its manifest"; FAILED=1; }
[ "$FAILED" = 0 ] && say "  unit 2: export/import round trip clean (see $LOG)"

say "== 8. manifest =="
{
    echo "# maux-playground-card.hdv -- built by scripts/build-playground-card.sh"
    echo "# branch: $(git -C "$ROOT" rev-parse --abbrev-ref HEAD) @ $(git -C "$ROOT" rev-parse --short HEAD)"
    echo "# label: ${LABEL:-unlabelled}"
    echo "# card:  $(stat -c %s "$CARD") B sha256 $(sha256sum "$CARD" | cut -d' ' -f1)"
    echo "# unit 1: ProDOS play volume (block 0); unit 2: Minix v2 (block 65536)"
    echo "#"
    printf '# %-18s %10s  %-64s  %s\n' FILE SIZE SHA256 SOURCE
    for t in $TOOLS; do
        [ -f "$ROOT/apps/maux/$t.c" ] || continue
        NAME=$(echo "$t" | tr a-z A-Z)
        BIN="$ROOT/build/bin/maux-llvm/$t.bin"
        printf 'BIN/%-14s %10d  %s  %s\n' "$NAME" "$(stat -c %s "$BIN")" \
            "$(sha256sum "$BIN" | cut -d' ' -f1)" "$(git -C "$ROOT" log -1 --format=%h -- "apps/maux/$t.c")"
    done
    for f in "ETC/RC.CONF:$ROOT/etc/rc.conf" "ETC/RC.BSD:$ROOT/etc/rc.bsd" \
             "ETC/HOSTS:$ROOT/etc/hosts" "ETC/PASSWD:$ROOT/etc/passwd" \
             "ETC/GROUP:$ROOT/etc/group" \
             "ETC/ROUTE.CONF:$ROOT/etc/route.conf" "ETC/RESOLV.CONF:$ROOT/etc/resolv.conf" \
             "B59VFS:$B59_IMAGE" "VRES:$ROOT/build/maux-vfs/VRES" "VBOOT:$ROOT/build/maux-vfs/VBOOT"; do
        n=${f%%:*}; p=${f#*:}
        printf '%-18s %10d  %s  %s\n' "$n" "$(stat -c %s "$p")" "$(sha256sum "$p" | cut -d' ' -f1)" "$(basename "$p")"
    done
    printf '%-18s %10d  %s  a2minix mkfs+put (unit 2)\n' "MINIX-UNIT2" "$(stat -c %s "$UNIT2")" "$(sha256sum "$UNIT2" | cut -d' ' -f1)"
    if [ -n "$FINDSTAGED" ]; then
        FBIN="$ROOT/third_party/src/maux-patched/build/find.bin"
        printf '%-18s %10d  %s  %s\n' "BIN/FIND" "$(stat -c %s "$FBIN")" "$(sha256sum "$FBIN" | cut -d' ' -f1)" "$(git -C "$ROOT" log -1 --format=%h -- third_party/patches/maux/0036-A2-1946-find-absroot-relative-start.patch)"
    fi
} > "$MANIFEST"
say "  manifest: $MANIFEST"
say "== kernel/bank59 budget =="
( cd "$ROOT" && python3 scripts/check-kernel-budget.py 2>&1 | tail -2 ) | tee -a "$LOG"

if [ "$STAGE" = 1 ]; then
    say "build-playground-card: --stage-only PASS (0 MAME invocations; the owner boots the card)"
else
    say "build-playground-card: PASS (0 MAME invocations)"
    say "  boot:  $ROOT/../play-maux.sh playground   (or scripts/emu-run.sh -i $CARD -p target)"
fi
[ "$FAILED" = 0 ] || exit 1
