# apple2-lab -- cross-development environment for an enhanced Apple IIe.
#
# `make help` lists targets and marks which work today vs. which need
# physical hardware or are future work. Everything writes under build/.

SHELL := /bin/bash
.DEFAULT_GOAL := help
ROOT := $(abspath .)
TC := $(ROOT)/toolchains/.install
BUILD := $(ROOT)/build
# 2026-01-01T00:00:00Z: fixed timestamps (disk images, clang __DATE__)
export SOURCE_DATE_EPOCH ?= 1767225600

CL65 := $(TC)/cc65/bin/cl65
SIM65 := $(TC)/cc65/bin/sim65
# LLVM-MOS: the pinned SDK's compiler with the integration-qualified
# CmpZero repair (docs/integration/llvm-mos-flag-repair.md). Build it with
# scripts/build-llvm-mos-repaired.sh; the original stays in $(TC)/llvm-mos
# as the negative control for tests/compiler.
LLVM := $(TC)/llvm-mos-repaired/bin
ifeq ($(wildcard $(LLVM)/clang),)
$(warning $(LLVM)/clang missing: run scripts/build-llvm-mos-repaired.sh (LLVM-MOS builds will fail))
endif
# LLVM-MOS compiler stamp (A2-431): content hash of the active compiler
# binaries. LLVM-MOS outputs depend on it transitively via libmaux.a, the
# crt0 objects and sbase libutil.a, so swapping or rebuilding the installed
# toolchain invalidates stale artifacts. The stamp file's mtime moves only
# when its digest content changes (see scripts/llvm-compiler-stamp.sh), so
# normal and dry-run makes stay strictly no-op. Missing toolchain entries
# simply drop out of the wildcard: the stamp recipe then fails closed.
LLVM_MOS_BINS := $(LLVM)/mos-common-clang $(LLVM)/ld.lld
LLVM_STAMP := $(BUILD)/.llvm-mos-compiler.stamp
LLVM_STAMP_DEPS := $(wildcard $(LLVM_MOS_BINS) $(LLVM))
$(LLVM_STAMP): $(LLVM_STAMP_DEPS)
	@mkdir -p $(@D)
	@scripts/llvm-compiler-stamp.sh $(LLVM) $@
MOSSIM := $(LLVM)/mos-sim
ACX := $(TC)/bin/acx
GO ?= go

BIN := $(BUILD)/bin
DISKS := $(BUILD)/disks
REPORTS := $(BUILD)/reports
TOOLS := $(BUILD)/tools

CC65_OPT := -Oirs
LLVM_OPT := -Os -mcpu=mos65c02
BENCH_SRC := apps/bench/main.c apps/bench/kernels.c
BENCH_INC := -Iapps/bench -Iapps/bench/platform
BENCH_DEPS := $(wildcard apps/bench/*.[ch] apps/bench/platform/*.[ch] apps/bench/asm/*.s) $(BUILD)/cfg/apple2enh-system-a256.cfg $(BUILD)/cfg/sim65c02-a256.cfg

# Stock cc65 configs with BSS page-aligned (benchmark buffers, backlog E10);
# derived from the pinned cc65 so they track it. Fails if the edit misses.
$(BUILD)/cfg/%-a256.cfg: $(TC)/cc65/share/cc65/cfg/%.cfg
	@mkdir -p $(@D)
	sed -E 's/^([[:space:]]*BSS:[[:space:]]+load = [A-Z]+,[[:space:]]+type = bss,[[:space:]]+define[[:space:]]+= yes);/\1, align = $$100;/' $< > $@
	grep -q 'align = $$100' $@

ASM_PROGS := hello text80 hgr dhgr bankprobe ramtest
ASM_SRC_hello := apps/hello/hello.s
ASM_SRC_text80 := apps/video/text80.s
ASM_SRC_hgr := apps/video/hgr.s
ASM_SRC_dhgr := apps/video/dhgr.s
ASM_SRC_bankprobe := apps/ramworks/bankprobe.s
ASM_SRC_ramtest := apps/ramworks/ramtest.s
ASM_INC := $(wildcard apps/common/*.inc apps/common/*.cfg)

##@ Setup
.PHONY: help roms doctor
help: ## Show targets ([HW] needs hardware, [FUTURE] not yet implemented)
	@awk 'BEGIN{FS=":.*## "} /^##@/{printf "\n%s\n", substr($$0,5)} /^[a-z][a-zA-Z0-9_-]*:.*## /{printf "  %-16s %s\n", $$1, $$2}' $(MAKEFILE_LIST)



.PHONY: third-party
third-party: ## Fetch pinned third-party disk images (ProDOS 2.4.3, maux 1.0, A2osX 0.95)
	scripts/fetch-third-party.sh

roms: $(TOOLS)/a2rom ## Fetch + verify MAME ROMs into roms/ (git-ignored)
	$(TOOLS)/a2rom install

doctor: tools ## Check every prerequisite; JSON report in build/reports/doctor.json
	scripts/doctor.sh

##@ Build
.PHONY: build tools asm cc65 llvm host sims
build: asm cc65 llvm host sims firmware tools ## Build all programs (Apple II + simulator + host oracle)

tools: $(TOOLS)/a2reloc $(TOOLS)/a2rom $(TOOLS)/a2disk $(TOOLS)/a2test $(TOOLS)/a2romdump $(TOOLS)/a2mon $(TOOLS)/a2upload $(TOOLS)/a2watch $(TOOLS)/a2screen $(TOOLS)/a2prof $(TOOLS)/a2pcap $(TOOLS)/a2netgw $(TOOLS)/a2pkg $(TOOLS)/a2hs $(TOOLS)/a2zbench $(TOOLS)/a2cc

# a2pcap runs inside the container (emu-run -U): static, whatever its glibc
$(TOOLS)/a2pcap: cmd/a2pcap/main.go
	@mkdir -p $(TOOLS)
	CGO_ENABLED=0 $(GO) build -o $@ ./cmd/a2pcap
$(TOOLS)/%: $(shell find cmd internal -name '*.go') go.mod
	@mkdir -p $(TOOLS)
	$(GO) build -o $@ ./cmd/$*

asm: $(foreach p,$(ASM_PROGS),$(BIN)/asm/$(p).sys)
$(BIN)/asm/%.sys: $(ASM_INC) apps/hello/hello.s apps/video/*.s apps/ramworks/*.s
	@mkdir -p $(@D)
	$(CL65) -t none --cpu 65SC02 -g -C apps/common/sys.cfg -o $@ -m $(@:.sys=.map) -Ln $(@:.sys=.lbl) -Wl --dbgfile,$(@:.sys=.dbg) $(ASM_SRC_$*)

# profiler validation program: fixed placement (see apps/proftest/cycles.s)
asm: $(BIN)/asm/proftest.sys
$(BIN)/asm/proftest.sys: apps/proftest/cycles.s apps/proftest/proftest.cfg $(ASM_INC)
	@mkdir -p $(@D)
	$(CL65) -t none --cpu 65SC02 -g -C apps/proftest/proftest.cfg -o $@ -m $(@:.sys=.map) -Ln $(@:.sys=.lbl) -Wl --dbgfile,$(@:.sys=.dbg) $<

cc65: $(BIN)/cc65/hello.as $(BIN)/cc65/bench.as $(BIN)/cc65/bench-c.as
$(BIN)/cc65/hello.as: apps/hello/hello.c
	@mkdir -p $(@D) $(BUILD)/asm/cc65
	$(CL65) -t apple2enh -C apple2enh-system.cfg $(CC65_OPT) -g -o $@ -m $(@:.as=.map) -Ln $(@:.as=.lbl) -Wl --dbgfile,$(@:.as=.dbg) $<
	$(TC)/cc65/bin/cc65 -t apple2enh $(CC65_OPT) -o $(BUILD)/asm/cc65/hello.s $<
$(BIN)/cc65/bench.as: $(BENCH_DEPS)
	@mkdir -p $(@D) $(BUILD)/asm/cc65
	$(CL65) -t apple2enh -C $(BUILD)/cfg/apple2enh-system-a256.cfg $(CC65_OPT) -g -DHAVE_ASM_KERNELS $(BENCH_INC) -o $@ -m $(@:.as=.map) -Ln $(@:.as=.lbl) -Wl --dbgfile,$(@:.as=.dbg) \
	  $(BENCH_SRC) apps/bench/platform/platform_apple2.c apps/bench/platform/cpu_probe.c apps/bench/asm/kernels65.s apps/bench/asm/benchbuf.s
	$(TC)/cc65/bin/cc65 -t apple2enh $(CC65_OPT) $(BENCH_INC) -o $(BUILD)/asm/cc65/kernels.s apps/bench/kernels.c
$(BIN)/cc65/bench-c.as: $(BENCH_DEPS)   # C-only build, for size comparison with LLVM-MOS
	@mkdir -p $(@D)
	$(CL65) -t apple2enh -C $(BUILD)/cfg/apple2enh-system-a256.cfg $(CC65_OPT) $(BENCH_INC) -o $@ -m $(@:.as=.map) \
	  $(BENCH_SRC) apps/bench/platform/platform_apple2.c apps/bench/platform/cpu_probe.c apps/bench/asm/benchbuf.s

llvm: $(BIN)/llvm/hello.sys $(BIN)/llvm/bench.sys
$(BIN)/llvm/hello.sys: apps/hello/hello.c $(LLVM_STAMP)
	@mkdir -p $(@D) $(BUILD)/asm/llvm
	$(LLVM)/mos-apple2-clang $(LLVM_OPT) -o $@ -Wl,-Map=$(@:.sys=.map) $<
	$(LLVM)/llvm-objdump -d --no-show-raw-insn $@.elf > $(BUILD)/asm/llvm/hello.dis
$(BIN)/llvm/bench.sys: $(BENCH_DEPS) $(LLVM_STAMP)
	@mkdir -p $(@D) $(BUILD)/asm/llvm
	$(LLVM)/mos-apple2-clang $(LLVM_OPT) $(BENCH_INC) -o $@ -Wl,-Map=$(@:.sys=.map) \
	  $(BENCH_SRC) apps/bench/platform/platform_apple2.c apps/bench/platform/cpu_probe.c
	$(LLVM)/llvm-objdump -d --no-show-raw-insn $@.elf > $(BUILD)/asm/llvm/bench.dis

sims: $(BIN)/sim/bench-cc65.sim $(BIN)/sim/bench-llvm.sim
$(BIN)/sim/bench-cc65.sim: $(BENCH_DEPS)
	@mkdir -p $(@D)
	$(CL65) -t sim65c02 -C $(BUILD)/cfg/sim65c02-a256.cfg $(CC65_OPT) -DHAVE_ASM_KERNELS $(BENCH_INC) -o $@ -m $(@:.sim=.map) \
	  $(BENCH_SRC) apps/bench/platform/platform_sim65.c apps/bench/platform/cpu_probe.c apps/bench/asm/kernels65.s apps/bench/asm/benchbuf.s
$(BIN)/sim/bench-llvm.sim: $(BENCH_DEPS) $(LLVM_STAMP)
	@mkdir -p $(@D)
	$(LLVM)/mos-sim-clang $(LLVM_OPT) $(BENCH_INC) -o $@ $(BENCH_SRC) apps/bench/platform/platform_mossim.c apps/bench/platform/cpu_probe.c

host: $(BIN)/host/bench
$(BIN)/host/bench: $(BENCH_DEPS)
	@mkdir -p $(@D)
	$(CC) -O2 -Wall -Wextra -Wno-int-to-pointer-cast $(BENCH_INC) -o $@ $(BENCH_SRC) apps/bench/platform/platform_host.c

# maux cross SDK (sdk/maux): cc65 maux.lib (stock none.lib + maux runtime)
# and LLVM-MOS crt0.o + libmaux.a, both from the same C sources and the
# same POSIX overlay headers (sdk/maux/include). Drivers: sdk/maux/bin.
MAUX_SDK := $(BUILD)/sdk/maux
MAUX_HDRS := $(shell find sdk/maux/include -name '*.h')
MAUX_SDK_SRC := $(wildcard sdk/maux/cc65/*.s sdk/maux/common/*.c sdk/maux/common/*.h) sdk/maux/cc65/maux.cfg $(MAUX_HDRS)
MAUX_SDK_C := fileio osmaperrno fdstat fdops envinit getenv env proc spawn_alloc pid dir stat fs posixproc ptime tty getopt str strerror getline bankmem net net_raw net_txbuf regex fmemopen fnmatch libgen kstat poll pollfd nonblock fileno fcntl posixextra at net_udp net_listen net_ping net_resolve ksock tui stub_link stub_symlink stub_readlink stub_chown stub_sync stub_utime pwd grp pwd_parse vfs_sys slab pty resolve route mount cogs_async cogs_lease hwcap random prio wpu_offload wpu_svc wpu_slot1_stream wpu_rt offload tz
# A2-1384: modules that need inline asm with operands (the CoGS port layer's
# absolute DATA/STATUS accesses and its interrupt mask), so LLVM-MOS only --
# cc65 would not compile them. cogsctl is LLVM-only for the same reason.
# A2-1397 adds the shared session opener and the resolver's CoGS backend;
# random.c is dual (its card half is #ifdef __clang__, software half cc65).
MAUX_LLVM_ONLY_C := cogs_port cogs_open resolve_cogs cogs_sha pthread
MAUX_CC65_INC := -I sdk/maux/include
MAUX_LLVM_INC := -I sdk/maux/include/llvm -I sdk/maux/include
$(MAUX_SDK)/maux.lib: $(MAUX_SDK_SRC) Makefile
	@mkdir -p $(MAUX_SDK)/obj
	# clean rebuild of maux.lib if headers changed
	cp $(TC)/cc65/share/cc65/lib/none.lib $@.tmp
	# modules the SDK replaces (fs.c, posixproc.c, str.c, posixextra.c); one exporter each
	$(TC)/cc65/bin/ar65 d $@.tmp chdir.o getcwd.o mkdir.o rmdir.o rename.o unlink.o signal.o raise.o strerror.o system.o creat.o
	for s in crt0 mainargs maux; do \
	  $(TC)/cc65/bin/ca65 -g --cpu 65SC02 -I $(TC)/cc65/share/cc65/asminc -o $(MAUX_SDK)/obj/$$s.o sdk/maux/cc65/$$s.s || exit 1; done
	# A2-3850: dir.c carries the $DC reader; cc65 -Oi inlining pushed the
	# tight cposix2 image 2072 B over MAIN. Compile dir.c with -O only;
	# all other SDK modules keep the existing -Oirs flags.
	for c in $(MAUX_SDK_C); do \
	  opt="-Oirs"; [ "$$c" = dir ] && opt="-O"; \
	  $(TC)/cc65/bin/cc65 -t none --cpu 65SC02 $$opt $(MAUX_CC65_INC) -o $(MAUX_SDK)/obj/$$c.s sdk/maux/common/$$c.c || exit 1; \
	  $(TC)/cc65/bin/ca65 -g --cpu 65SC02 -o $(MAUX_SDK)/obj/$$c.o $(MAUX_SDK)/obj/$$c.s || exit 1; done
	cd $(MAUX_SDK)/obj && $(TC)/cc65/bin/ar65 r $@.tmp crt0.o mainargs.o maux.o $(addsuffix .o,$(MAUX_SDK_C))
	mv $@.tmp $@
MAUX_LLVM_CFLAGS := -mcpu=mos65c02 -Os $(MAUX_LLVM_INC)
$(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o $(MAUX_SDK)/crt0-lc.o &: $(MAUX_SDK_SRC) sdk/maux/llvm-mos/crt0.S sdk/maux/llvm-mos/crt0-lc.S sdk/maux/llvm-mos/rw.c sdk/maux/llvm-mos/ministdio.c sdk/maux/llvm-mos/crc16.s $(LLVM_STAMP)
	@mkdir -p $(MAUX_SDK)/llvm
	$(LLVM)/mos-common-clang $(MAUX_LLVM_CFLAGS) -c -o $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/crt0.S
	$(LLVM)/mos-common-clang $(MAUX_LLVM_CFLAGS) -c -o $(MAUX_SDK)/crt0-lc.o sdk/maux/llvm-mos/crt0-lc.S
	rm -f $(MAUX_SDK)/libmaux.a.tmp
	# A2-3718: wpu_slot1_stream's lease/liveness code stays -Oz so
	# sha256sum keeps its soft-stack/heap room. A2-4141: cogs_port and
	# cogs_async join the -Oz set for the same flat $BF00 stack room gate.
	for c in $(MAUX_SDK_C) $(MAUX_LLVM_ONLY_C); do \
	  opt=""; { [ "$$c" = regex ] || [ "$$c" = tui ] || [ "$$c" = tz ] || [ "$$c" = wpu_slot1_stream ] || [ "$$c" = wpu_rt ] || [ "$$c" = cogs_port ] || [ "$$c" = cogs_async ]; } && opt="-Oz"; \
	  $(LLVM)/mos-common-clang $(MAUX_LLVM_CFLAGS) $$opt -ffunction-sections -fdata-sections -c -o $(MAUX_SDK)/llvm/$$c.o sdk/maux/common/$$c.c || exit 1; done
	$(LLVM)/mos-common-clang $(MAUX_LLVM_CFLAGS) -Oz -ffunction-sections -fdata-sections -c -o $(MAUX_SDK)/llvm/rw.o sdk/maux/llvm-mos/rw.c
	$(LLVM)/mos-common-clang $(MAUX_LLVM_CFLAGS) -Oz -ffunction-sections -fdata-sections -c -o $(MAUX_SDK)/llvm/ministdio.o sdk/maux/llvm-mos/ministdio.c
	$(LLVM)/mos-common-clang $(MAUX_LLVM_CFLAGS) -Oz -ffunction-sections -fdata-sections -DOUT_BUF_SIZE=64u -c -o $(MAUX_SDK)/llvm/ministdio64.o sdk/maux/llvm-mos/ministdio.c
	$(LLVM)/mos-common-clang $(MAUX_LLVM_CFLAGS) -c -o $(MAUX_SDK)/llvm/crc16.o sdk/maux/llvm-mos/crc16.s
	$(LLVM)/mos-common-clang $(MAUX_LLVM_CFLAGS) -c -o $(MAUX_SDK)/llvm/pthread_switch.o sdk/maux/common/pthread_switch.s
	$(LLVM)/llvm-ar rcsD $(MAUX_SDK)/libmaux.a.tmp $(MAUX_SDK)/llvm/rw.o $(MAUX_SDK)/llvm/ministdio.o $(MAUX_SDK)/llvm/crc16.o $(MAUX_SDK)/llvm/pthread_switch.o $(addprefix $(MAUX_SDK)/llvm/,$(addsuffix .o,$(MAUX_SDK_C) $(MAUX_LLVM_ONLY_C)))
	mv $(MAUX_SDK)/libmaux.a.tmp $(MAUX_SDK)/libmaux.a

# A2-4082/A2-4090 (GH #75): opt-in fiber waits live outside libmaux.a so its
# members (and every __maux_lc_build_id hashed from them) stay unchanged.
# Link $(MAUX_SDK)/libmaux_wait.a explicitly, before the implicit libmaux.a;
# it carries pthread_wait.o plus a pthread.o variant exporting _pthread_nlive.
$(MAUX_SDK)/libmaux_wait.a: sdk/maux/common/pthread_wait.c sdk/maux/common/pthread.c sdk/maux/include/pthread_wait.h $(MAUX_SDK)/libmaux.a
	@mkdir -p $(MAUX_SDK)/llvm-wait
	$(LLVM)/mos-common-clang $(MAUX_LLVM_CFLAGS) -ffunction-sections -fdata-sections -c -o $(MAUX_SDK)/llvm-wait/pthread_wait.o sdk/maux/common/pthread_wait.c
	$(LLVM)/mos-common-clang $(MAUX_LLVM_CFLAGS) -DPTHREAD_WAIT_NLIVE -ffunction-sections -fdata-sections -c -o $(MAUX_SDK)/llvm-wait/pthread.o sdk/maux/common/pthread.c
	rm -f $@.tmp
	$(LLVM)/llvm-ar rcsD $@.tmp $(MAUX_SDK)/llvm-wait/pthread_wait.o $(MAUX_SDK)/llvm-wait/pthread.o
	mv $@.tmp $@

.PHONY: maux-sdk maux-apps maux-unix shabench difftest compat packages
maux-sdk: $(MAUX_SDK)/maux.lib $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0-lc.o ## maux SDK runtime libraries (cc65 + LLVM-MOS)
MAUX_LLVM := sdk/maux/bin/mos-maux-clang

# A2-648: the app rules below list no header prerequisite, so editing a shared
# header (obs_core.h, sysmon_common.h, ...) left every dependent .bin "up to
# date" and could ship a stale tool (A2-646 found a stale utime.bin this way).
MAUX_APP_HDRS := $(wildcard apps/maux/*.h)
# A2-663: the IP-over-Serial tools (netd/ifconfig/route/nslookup/a2dump) share
# headers under os/maux/netd/, so a change there must rebuild them too.
MAUX_NETD_HDRS := $(wildcard os/maux/netd/*.h)
MAUX_CL65 := sdk/maux/bin/maux-cl65
MAUX_LC_BID = python3 scripts/lc-build-id.py --source $< --crt0 sdk/maux/llvm-mos/crt0-lc.S --ldscript sdk/maux/llvm-mos/link-lc.ld --lib $(MAUX_SDK)/libmaux.a --compiler $(LLVM)/mos-common-clang --linker $(LLVM)/ld.lld --driver $(MAUX_LLVM)
$(BIN)/maux-llvm/msh.bin: apps/maux/msh.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0-lc.o sdk/maux/llvm-mos/link-lc.ld $(MAUX_LLVM) scripts/lc-build-id.py
	@mkdir -p $(@D)
	bid=$$($(MAUX_LC_BID) --flags "MAUX_NOSTDIO=1 MAUX_LC=1 -mcpu=mos65c02 -Oz -fno-builtin -DMSH_USE_LC -Wl,-O2"); \
	MAUX_NOSTDIO=1 MAUX_LC=1 $(MAUX_LLVM) -Oz -fno-builtin -DMSH_USE_LC -Wl,-O2 -Wl,--defsym=__maux_lc_build_id=0x$$bid -Wl,-Map=$(@:.bin=.map) -o $@ $<
$(BIN)/maux-llvm/awk.bin: apps/maux/awk.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0-lc.o sdk/maux/llvm-mos/link-lc.ld $(MAUX_LLVM) scripts/lc-build-id.py
	@mkdir -p $(@D)
	bid=$$($(MAUX_LC_BID) --flags "MAUX_NOSTDIO=1 MAUX_LC=1 -mcpu=mos65c02 -Oz -DAWK_USE_LC"); \
	MAUX_NOSTDIO=1 MAUX_LC=1 $(MAUX_LLVM) -Oz -DAWK_USE_LC -Wl,--defsym=__maux_lc_build_id=0x$$bid -Wl,-Map=$(@:.bin=.map) -o $@ $<
# A2-1075: httpd's /status and /guestbook pages need more code than the flat
# RAM region holds (it was ~1.3 KiB from full), so httpd joins msh/awk in the
# Language Card overlay: the new pages live in .lc.text at $D000+ and the
# flat layout keeps its old size.  -DHTTPD_USE_LC selects the LC_CODE
# attribute in httpd.c/httpd_core.h.
$(BIN)/maux-llvm/httpd.bin: apps/maux/httpd.c apps/maux/httpd_core.h $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0-lc.o sdk/maux/llvm-mos/link-lc.ld $(MAUX_LLVM) scripts/lc-build-id.py
	@mkdir -p $(@D)
	bid=$$($(MAUX_LC_BID) --flags "MAUX_NOSTDIO=1 MAUX_LC=1 -mcpu=mos65c02 -Oz -fno-inline -DHTTPD_USE_LC"); \
	MAUX_NOSTDIO=1 MAUX_LC=1 $(MAUX_LLVM) -Oz -fno-inline -DHTTPD_USE_LC -Wl,--defsym=__maux_lc_build_id=0x$$bid -Wl,-Map=$(@:.bin=.map) -o $@ $<
$(BIN)/maux-llvm/rgrep.bin: apps/maux/rgrep.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<
$(BIN)/maux-llvm/pthreadtest.bin: tests/guest/pthread_test.c $(MAUX_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<
$(BIN)/maux-llvm/pthreadconsumer.bin: tests/guest/pthread_consumer.c $(MAUX_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<
$(BIN)/maux-llvm/pthreadconsumersm.bin: tests/guest/pthread_consumer.c $(MAUX_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -DPT_STATE_MACHINE -Wl,-Map=$(@:.bin=.map) -o $@ $<
$(BIN)/maux-llvm/pthreadwaittest.bin: tests/guest/pthread_wait_test.c $(MAUX_HDRS) $(MAUX_SDK)/libmaux_wait.a $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $< $(MAUX_SDK)/libmaux_wait.a
$(BIN)/maux-llvm/pthreadirqtest.bin: tests/guest/pthread_irq_test.c $(MAUX_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<
NETD_SRC := apps/maux/netd
NETD_BUILD := $(BUILD)/netd
NETD_CORE := firmware/net/packet-adapter.s firmware/net/ipv4.inc firmware/net/tcp.inc firmware/net/tcp-replay.inc
$(NETD_BUILD)/core-service.o: $(NETD_CORE) firmware/net/service-client.inc
	@mkdir -p $(@D)
	$(TC)/cc65/bin/ca65 -D NET_SERVICE=1 -o $@ $<
$(NETD_BUILD)/core-peer.o: $(NETD_CORE) firmware/net/stream-bench.inc
	@mkdir -p $(@D)
	$(TC)/cc65/bin/ca65 -o $@ $<
$(NETD_BUILD)/protocol.o: $(NETD_SRC)/protocol.c $(NETD_SRC)/protocol.h $(MAUX_CL65) $(MAUX_HDRS)
	@mkdir -p $(@D)
	$(MAUX_CL65) -Oirs -c -o $@ $<
$(NETD_BUILD)/packet-cc65.o: $(NETD_SRC)/packet-cc65.s
	@mkdir -p $(@D)
	$(TC)/cc65/bin/ca65 -o $@ $<
$(NETD_BUILD)/netd.bin: $(NETD_SRC)/service.c $(NETD_SRC)/device-pipe.c $(NETD_SRC)/device.h $(NETD_SRC)/protocol.h $(NETD_SRC)/bench-mark.h $(NETD_BUILD)/core-service.o $(NETD_BUILD)/protocol.o $(NETD_BUILD)/packet-cc65.o $(MAUX_SDK)/maux.lib
	$(MAUX_CL65) -Oirs --obj-path $(@D) -m $(@:.bin=.map) -Ln $(@:.bin=.lbl) -o $@ $(filter %.c %.o,$^)
$(NETD_BUILD)/netpeer.bin: $(NETD_SRC)/peer.c $(NETD_SRC)/protocol.h $(NETD_SRC)/bench-mark.h $(NETD_BUILD)/core-peer.o $(NETD_BUILD)/protocol.o $(NETD_BUILD)/packet-cc65.o $(MAUX_SDK)/maux.lib
	$(MAUX_CL65) -Oirs --obj-path $(@D) -m $(@:.bin=.map) -o $@ $(filter %.c %.o,$^)
$(NETD_BUILD)/netprobe.bin: $(NETD_SRC)/probe.c $(NETD_SRC)/protocol.h $(NETD_BUILD)/protocol.o $(MAUX_SDK)/maux.lib
	$(MAUX_CL65) -Oirs --obj-path $(@D) -m $(@:.bin=.map) -Ln $(@:.bin=.lbl) -o $@ $(filter %.c %.o,$^)

NETD_APPS := netd netpeer netprobe
$(DISKS)/maux-netd.po: $(DISKS)/maux-patched.po $(addprefix $(NETD_BUILD)/,$(addsuffix .bin,$(NETD_APPS))) $(TOOLS)/a2disk
	cp $< $@.tmp
	for a in $(NETD_APPS); do \
	  $(TC)/bin/acx import -d $@.tmp --raw -t BIN -a 0x0800 --dir=BIN -n $$a $(NETD_BUILD)/$$a.bin >/dev/null || exit 1; done
	$(TOOLS)/a2disk normalize $@.tmp
	mv $@.tmp $@
.PHONY: maux-netd-test
maux-netd-test: $(DISKS)/maux-netd.po $(TOOLS)/a2test ## maux SDK client, TCP service and packet peer in MAME
	$(TOOLS)/a2test emu -only maux-netd,maux-netd-mixed -report $(REPORTS)/maux-netd.json
emulator-test: $(DISKS)/maux-netd.po

NETD_BENCH := $(BUILD)/netd-transport
NETD_BENCH_DISKS := $(DISKS)/maux-netd-transport.po $(DISKS)/maux-netd-transport-poll.po
NETD_PROFILE_MAUX ?= $(DISKS)/maux-patched.po

$(NETD_BENCH)/netd-poll.bin: POLL_FLAG := -DNETD_BENCH_POLL
$(NETD_BENCH)/netd.bin $(NETD_BENCH)/netd-poll.bin: $(NETD_SRC)/service.c $(NETD_SRC)/device-pipe.c $(NETD_SRC)/device.h $(NETD_SRC)/protocol.h $(NETD_SRC)/bench-mark.h $(NETD_BUILD)/core-service.o $(NETD_BUILD)/protocol.o $(NETD_BUILD)/packet-cc65.o $(MAUX_SDK)/maux.lib
	@mkdir -p $@.obj
	$(MAUX_CL65) -Oirs -g -DNETD_BENCH_TRACE $(POLL_FLAG) --obj-path $@.obj -Ln $(@:.bin=.lbl) -Wl --dbgfile,$(@:.bin=.dbg) -o $@ $(filter %.c %.o,$^)

$(NETD_BENCH)/netpeer.bin: $(NETD_SRC)/peer.c $(NETD_SRC)/protocol.h $(NETD_SRC)/bench-mark.h $(NETD_BUILD)/core-peer.o $(NETD_BUILD)/protocol.o $(NETD_BUILD)/packet-cc65.o $(MAUX_SDK)/maux.lib
	@mkdir -p $@.obj
	$(MAUX_CL65) -Oirs -g -DNETD_BENCH_TRACE --obj-path $@.obj -Wl --dbgfile,$(@:.bin=.dbg) -o $@ $(filter %.c %.o,$^)

$(NETD_BENCH)/netmeasure.bin: $(NETD_SRC)/measure.c $(NETD_SRC)/protocol.h $(NETD_SRC)/bench-mark.h $(NETD_BUILD)/protocol.o $(MAUX_SDK)/maux.lib
	@mkdir -p $@.obj
	$(MAUX_CL65) -Oirs -g -DNETD_BENCH_TRACE --obj-path $@.obj -Wl --dbgfile,$(@:.bin=.dbg) -o $@ $(filter %.c %.o,$^)

$(DISKS)/maux-netd-transport.po: BENCH_NETD := netd
$(DISKS)/maux-netd-transport-poll.po: BENCH_NETD := netd-poll
$(NETD_BENCH_DISKS): $(NETD_PROFILE_MAUX) $(addprefix $(NETD_BENCH)/,netd.bin netd-poll.bin netpeer.bin netmeasure.bin) $(TOOLS)/a2disk
	cp $< $@.tmp
	$(TC)/bin/acx import -d $@.tmp --raw -t BIN -a 0x0800 --dir=BIN -n netd $(NETD_BENCH)/$(BENCH_NETD).bin >/dev/null
	for a in netpeer netmeasure; do \
	  $(TC)/bin/acx import -d $@.tmp --raw -t BIN -a 0x0800 --dir=BIN -n $$a $(NETD_BENCH)/$$a.bin >/dev/null || exit 1; done
	$(TOOLS)/a2disk normalize $@.tmp
	mv $@.tmp $@

.PHONY: netd-transport-images
netd-transport-images: $(NETD_BENCH_DISKS) $(TOOLS)/a2prof ## Build opt-in netd timing and SYS_POLL probe images

$(BIN)/maux-llvm/cc.bin: apps/maux/cc.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<
$(BIN)/maux-llvm/evi.bin: apps/maux/evi.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<
# A2-1000: ed, the native serial/SSH-friendly line editor (evi recipe).
$(BIN)/maux-llvm/ed.bin: apps/maux/ed.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<
# Preserve the measured source-local seq variant's app-local optimization.
$(BIN)/maux-llvm/seq.bin: apps/maux/seq.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<

# A2-173 app-local -Oz candidates (per-app, no global option change)
$(BIN)/maux-llvm/tar.bin: apps/maux/tar.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<

# A2-1643: inetd -Oz. The Drive-4 fold (A2-1531 relisten/child_terminate +
# A2-1616 telnet utmp/LOGIN_REQUIRED) put -Os inetd at __heap_start $BBF6:
# 778 B of room under main's 548 B frame + 256 B headroom (check-tool-stack
# FAIL). -Oz is 1490 B smaller ($B624, 1468 B spare).
$(BIN)/maux-llvm/inetd.bin: apps/maux/inetd.c $(MAUX_APP_HDRS) $(MAUX_NETD_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	$(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<

# A2-310 app-local -Oz candidates (A2-309 advisory; no MAUX_NOSTDIO for byte-exactness)
$(BIN)/maux-llvm/hexdump.bin: apps/maux/hexdump.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	$(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<
# A2-1839: native file-comparison ports (raw maux I/O, MAUX_NOSTDIO)
$(BIN)/maux-llvm/cmp.bin: apps/maux/cmp.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<
$(BIN)/maux-llvm/comm.bin: apps/maux/comm.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<
# A2-3132: tr joins comm/cmp at -Oz (65C02 Port & Command Promotion bar 1:
# -Oz plus function/data sections via the LLVM-MOS driver defaults). tr
# keeps stdio (usage/perror), so no MAUX_NOSTDIO here.
$(BIN)/maux-llvm/tr.bin: apps/maux/tr.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	$(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<
$(BIN)/maux-llvm/bsort.bin: apps/maux/bsort.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	$(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<
# A2-878: Direct Minix Boot, Phase A. Freestanding NMOS 6502 (stage 2 must be
# able to say "needs a 65C02"). scripts/build-a2boot-image.sh makes a volume.
A2BOOT := $(BUILD)/a2boot
A2BOOT_SRC := os/maux/a2boot
A2BOOT_CC := $(LLVM)/mos-common-clang -mcpu=mos6502 -Oz -ffreestanding -nostdlib -Wall -Wextra
$(A2BOOT)/stage1.bin: $(A2BOOT_SRC)/stage1.S $(A2BOOT_SRC)/stage1.ld $(LLVM_STAMP)
	@mkdir -p $(@D)
	$(A2BOOT_CC) -T $(A2BOOT_SRC)/stage1.ld -o $@ $<
$(A2BOOT)/stage2.bin: $(addprefix $(A2BOOT_SRC)/,stage2.S main.c core.c core.h a2boot.h stage2.ld) $(LLVM_STAMP)
	@mkdir -p $(@D)
	$(A2BOOT_CC) -T $(A2BOOT_SRC)/stage2.ld -Wl,--gc-sections -Wl,-Map=$(@:.bin=.map) -o $@ \
	    $(addprefix $(A2BOOT_SRC)/,stage2.S main.c core.c) -lcrt
$(A2BOOT)/stub.bin: $(A2BOOT_SRC)/stub.S $(A2BOOT_SRC)/stub.ld $(LLVM_STAMP)
	@mkdir -p $(@D)
	$(A2BOOT_CC) -T $(A2BOOT_SRC)/stub.ld -o $@ $<
$(A2BOOT)/stub-old.bin: $(A2BOOT_SRC)/stub.S $(A2BOOT_SRC)/stub.ld $(LLVM_STAMP)
	@mkdir -p $(@D)
	$(A2BOOT_CC) -DOLD -T $(A2BOOT_SRC)/stub.ld -o $@ $<
$(A2BOOT)/stub-woz.bin: $(A2BOOT_SRC)/stub.S $(A2BOOT_SRC)/stub.ld $(LLVM_STAMP)
	@mkdir -p $(@D)
	$(A2BOOT_CC) -DWOZ128 -T $(A2BOOT_SRC)/stub.ld -o $@ $<
.PHONY: a2boot
a2boot: $(A2BOOT)/stage1.bin $(A2BOOT)/stage2.bin $(A2BOOT)/stub.bin $(A2BOOT)/stub-old.bin $(A2BOOT)/stub-woz.bin ## Direct Minix Boot loader, Phase A (A2-878)
$(BIN)/maux-llvm/lsslot.bin: apps/maux/lsslot.c apps/maux/lsslot_rom.S sdk/maux/include/tinyfmt.h $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	$(MAUX_LLVM) -Os -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/lsslot.c apps/maux/lsslot_rom.S
# A2-935: the A2PXE network boot loader. It takes the place of a2boot's stage 2 (stage 1 is
# unchanged) on a 140 KiB ProDOS-order volume: scripts/build-a2pxe-image.sh.
A2PXE := $(BUILD)/a2pxe
A2PXE_SRC := os/maux/a2pxe
$(A2PXE)/a2pxe.bin: $(addprefix $(A2PXE_SRC)/,crt.S main.c a2pxe.h a2pxe.ld) $(A2BOOT_SRC)/a2boot.h $(LLVM_STAMP)
	@mkdir -p $(@D)
	$(A2BOOT_CC) -I $(A2PXE_SRC) -I $(A2BOOT_SRC) -T $(A2PXE_SRC)/a2pxe.ld -Wl,--gc-sections \
	    -Wl,-Map=$(@:.bin=.map) -o $@ $(addprefix $(A2PXE_SRC)/,crt.S main.c) -lcrt
# A2-938: a2nbd, a payload for a2pxe: 512-byte blocks of a disk image over UDP, and a2boot's
# stage 2 from them. Linked at $4000 (a2pxed's default load address).
$(A2PXE)/a2nbd.bin: $(addprefix $(A2PXE_SRC)/,nbd_crt.S nbd.c a2pxe.h a2nbd.h nbd.ld) $(A2BOOT_SRC)/a2boot.h $(LLVM_STAMP)
	@mkdir -p $(@D)
	$(A2BOOT_CC) -I $(A2PXE_SRC) -I $(A2BOOT_SRC) -T $(A2PXE_SRC)/nbd.ld -Wl,--gc-sections \
	    -Wl,-Map=$(@:.bin=.map) -o $@ $(addprefix $(A2PXE_SRC)/,nbd_crt.S nbd.c) -lcrt
# A2-944: a2bench, the lights-out resident control payload: the resident part linked at BN_BASE,
# and a stub at $4000 (a2pxe's entry, a2pxed's default load address) that copies it there.
$(A2PXE)/a2bench.res: $(addprefix $(A2PXE_SRC)/,bench_crt.S bench.c a2pxe.h a2bench.h bench.ld) $(A2BOOT_SRC)/a2boot.h $(LLVM_STAMP)
	@mkdir -p $(@D)
	$(A2BOOT_CC) -I $(A2PXE_SRC) -I $(A2BOOT_SRC) -T $(A2PXE_SRC)/bench.ld -Wl,--gc-sections \
	    -Wl,-Map=$(@:.res=.map) -o $@ $(addprefix $(A2PXE_SRC)/,bench_crt.S bench.c) -lcrt
$(A2PXE)/a2bench.bin: $(A2PXE_SRC)/bench_stub.S $(A2PXE_SRC)/bench_stub.ld $(A2PXE_SRC)/a2bench.h $(A2PXE)/a2bench.res $(LLVM_STAMP)
	@mkdir -p $(@D)
	$(A2BOOT_CC) -I $(A2PXE_SRC) -DRESIDENT='"$(A2PXE)/a2bench.res"' -T $(A2PXE_SRC)/bench_stub.ld -o $@ $(A2PXE_SRC)/bench_stub.S
# A2-2368: cogs6, the loadable A2CoGS Slot-6 payload (cogs6.c shim + cogs6_payload.c): the
# A2BENCH resident window has no room for the data path, so it links at $4000 like a2nbd and
# is entered by BC_CHAIN kind 2. bench.c carries only the read-only probe that reports CAP_COGS.
$(A2PXE)/cogs6.bin: $(addprefix $(A2PXE_SRC)/,cogs6_crt.S cogs6.c cogs6_payload.c cogs6.h a2pxe.h a2bench.h cogs6.ld) $(LLVM_STAMP)
	@mkdir -p $(@D)
	$(A2BOOT_CC) -I $(A2PXE_SRC) -I $(A2BOOT_SRC) -T $(A2PXE_SRC)/cogs6.ld -Wl,--gc-sections \
	    -Wl,-Map=$(@:.bin=.map) -o $@ $(addprefix $(A2PXE_SRC)/,cogs6_crt.S cogs6.c cogs6_payload.c) -lcrt
.PHONY: a2pxe
a2pxe: $(A2PXE)/a2pxe.bin $(A2PXE)/a2nbd.bin $(A2PXE)/a2bench.bin $(A2PXE)/cogs6.bin $(A2BOOT)/stage1.bin ## A2PXE network boot loader and its payloads, a2nbd and a2bench (A2-935, A2-938, A2-944)
# A2-876: mem's access stub is assembly. peek and poke are the same program
# under another name (it looks at argv[0]).
$(BIN)/maux-llvm/mem.bin: apps/maux/mem.c apps/maux/mem_asm.S $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/mem.c apps/maux/mem_asm.S
$(BIN)/maux-llvm/peek.bin $(BIN)/maux-llvm/poke.bin: $(BIN)/maux-llvm/mem.bin
	cp $< $@
# A2-1604: the cold CLI/session paths (usage, ls, kill, session records,
# env setup, client relay) live in the Language Card overlay (.lc.text,
# $D000+) like msh/awk/httpd/top/a2xterm, so the flat $0800-$BDFF image and
# its $BE00 margin keep room for the server relay loop.  Host builds test
# the same code with A2MUX_HOST, where the section attribute is inert.
$(BIN)/maux-llvm/a2mux.bin: apps/maux/a2mux.c apps/maux/a2mux_core.h apps/maux/a2mux_session.h $(MAUX_APP_HDRS) \
    $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0-lc.o sdk/maux/llvm-mos/link-lc.ld $(MAUX_LLVM) scripts/lc-build-id.py
	@mkdir -p $(@D)
	bid=$$($(MAUX_LC_BID) --flags "MAUX_NOSTDIO=1 MAUX_LC=1 -mcpu=mos65c02 -Oz -DA2MUX_USE_LC"); \
	MAUX_NOSTDIO=1 MAUX_LC=1 $(MAUX_LLVM) -Oz -DA2MUX_USE_LC -Wl,--defsym=__maux_lc_build_id=0x$$bid -Wl,-Map=$(@:.bin=.map) -o $@ $<
# A2-1947/A2-1968: find has no apps/maux/find.c -- it is the upstream maux
# asm tool delivered by the local patch stack (0036 ABSROOT).  The card
# builders stage this path as /bin/find, so give it a first-class target;
# stage_make_tools() otherwise aborts the whole named-tool make on it.
$(BIN)/maux-llvm/find.bin: third_party/src/maux-patched/build/find.bin
	@mkdir -p $(@D)
	cp $< $@
$(BIN)/maux-llvm/stty.bin $(BIN)/maux-llvm/getty.bin $(BIN)/maux-llvm/who.bin $(BIN)/maux-llvm/w.bin $(BIN)/maux-llvm/login.bin $(BIN)/maux-llvm/su.bin $(BIN)/maux-llvm/passwd.bin $(BIN)/maux-llvm/chpasswd.bin $(BIN)/maux-llvm/credtest.bin $(BIN)/maux-llvm/sesstest.bin $(BIN)/maux-llvm/settime.bin $(BIN)/maux-llvm/resvtest.bin $(BIN)/maux-llvm/lattest.bin $(BIN)/maux-llvm/write.bin $(BIN)/maux-llvm/wall.bin $(BIN)/maux-llvm/mesg.bin: $(BIN)/maux-llvm/%.bin: apps/maux/%.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<
.PHONY: classic-tools
classic-tools: $(addprefix $(BIN)/maux-llvm/,$(addsuffix .bin,stty mem peek poke getty a2mux who w login su passwd chpasswd credtest sesstest settime resvtest lattest write wall mesg)) ## Classic //e tools (A2-876)

# A2-4083: spinning 3D cube demo (gh#93 Lane B), strictly apps/maux Slice 1.
# A2-4106: WozGL facade (wozgl.h) + Slot-1 wpu_rt geometry client; the
# verified 0xA2C3 module image is generated into wozgl_geom_img.h and the
# CPU/WPU geometry ABI header is read (not modified) from wpu-runtime.
# A2-4229: baseline flat image had only 18 B spare under $BE00
# (check-tool-stack); the Slot-4 FPGA backend (probe/clip/MMIO submit) is
# cold relative to the render loop, so it links as .lc.text ($D000 overlay)
# via WOZ_FPGA_LC, keeping the flat image generously below $BE00.
$(BIN)/maux-llvm/wozcube.bin: apps/maux/wozcube.c apps/maux/wozcube_core.h apps/maux/wozcube_geom.h apps/maux/wozcube_ascii.h apps/maux/wozcube_lores.h apps/maux/wozcube_dlores.h apps/maux/woz_fpga.h apps/maux/wozcube_fpga.h apps/maux/wozgl.h apps/maux/wozgl_wpu.h apps/maux/wozgl_geom_img.h firmware/wpu-runtime/include/wpu_geom_ref.h $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0-lc.o sdk/maux/llvm-mos/link-lc.ld $(MAUX_LLVM) scripts/lc-build-id.py
	@mkdir -p $(@D)
	bid=$$($(MAUX_LC_BID) --flags "MAUX_NOSTDIO=1 MAUX_LC=1 -mcpu=mos65c02 -Oz -DWOZCUBE_USE_LC"); \
	MAUX_NOSTDIO=1 MAUX_LC=1 $(MAUX_LLVM) -Oz -DWOZCUBE_USE_LC -Ifirmware/wpu-runtime/include -Wl,-O2 -Wl,--defsym=__maux_lc_build_id=0x$$bid -Wl,-Map=$(@:.bin=.map) -o $@ $<

# A2-666: the remote-display apps link libx11-lite directly (it is not in the SDK).
X11_SRC := os/maux/x11/x11_proto.c os/maux/x11/x11_client.c
$(BIN)/maux-llvm/xhello.bin: apps/maux/xhello.c $(MAUX_APP_HDRS) os/maux/x11/x11_proto.h os/maux/x11/x11_client.h $(X11_SRC) \
    $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	$(MAUX_LLVM) -Os -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/xhello.c $(X11_SRC)
$(BIN)/maux-llvm/xsysmon.bin: apps/maux/xsysmon.c apps/maux/xsysmon_pad.h $(MAUX_APP_HDRS) os/maux/x11/x11_proto.h os/maux/x11/x11_client.h $(X11_SRC) \
    $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	$(MAUX_LLVM) -Os -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/xsysmon.c $(X11_SRC)
$(BIN)/maux-llvm/a2xterm.bin: apps/maux/a2xterm.c apps/maux/a2xterm_core.h apps/maux/pty_relay_core.h $(MAUX_APP_HDRS) os/maux/x11/x11_proto.h os/maux/x11/x11_client.h $(X11_SRC) \
    $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0-lc.o sdk/maux/llvm-mos/link-lc.ld $(MAUX_LLVM) scripts/lc-build-id.py
	@mkdir -p $(@D)
# A2-1488: the 8-color SGR parser and renderer live in the Language Card
# overlay (.lc.text, $D000+) like msh/awk/httpd. A2-1470's flat build grew
# main +3.9 KiB and left a2xterm's frame in 628 B of room; the overlay keeps
# the flat $0800-$BDFF image at its A2-1470 size while the per-cell attrs
# (+480 B of BSS) stay below the check-tool-stack ceiling. Host builds test
# the same code with A2XTERM_HOST, where the section attribute is inert.
# A2-1626: X11_NO_PRINTF drops the libc print core from this link (x11_client
# builds its error text without snprintf) so the chip resolver fits the overlay.
	bid=$$($(MAUX_LC_BID) --flags "MAUX_LC=1 -mcpu=mos65c02 -Oz -DA2XTERM_USE_LC -DX11_NO_PRINTF"); \
	MAUX_LC=1 $(MAUX_LLVM) -Oz -DA2XTERM_USE_LC -DX11_NO_PRINTF -Wl,--defsym=__maux_lc_build_id=0x$$bid -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/a2xterm.c $(X11_SRC)
# A2-663: netd links Batch A's cores directly (they are not in the SDK).
$(BIN)/maux-llvm/netd.bin: apps/maux/netd.c $(MAUX_APP_HDRS) $(MAUX_NETD_HDRS) \
    os/maux/netd/slip_crc.c os/maux/netd/vjhc.c os/maux/netd/ipv4_core.c os/maux/netd/checksum65.s \
    $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
# NETD_NO_TCP keeps the SLIP request layout. Use -Oz to preserve
# software-stack headroom with the SSC burst buffer.
	$(MAUX_LLVM) -Oz -DA2_CHECKSUM_ASM -DNETD_NO_TCP -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/netd.c \
	    os/maux/netd/slip_crc.c os/maux/netd/vjhc.c os/maux/netd/ipv4_core.c os/maux/netd/checksum65.s
# A2-715: native PPP+TCP file-IPC daemon (PPP core + TCP core + IPv4 + VJHC;
# no slip_crc). Same single-bank link as netd.bin above. Slim 65C02 build
# (A2-720): -Oz with TCP_MAX_CONNS=1/-DTCP_TX_FLIGHT=64/-DTCP_RX_RING=128,
# PPPNETD_NO_VJHC (no VJHC either direction), TCP_CLIENT_ONLY (no passive
# open/SYN_RCVD/TIME_WAIT/persist/stray-RST) and PPP_SLIM (no LCP echo
# replies, no TermReq acks, no DNS/VJHC/ACCM options); all guards are
# default-off so host suites stay full-featured. Linked demand 44,119 B
# (.text 35,574 + .rodata 710 + .bss 7,739 + misc) vs the 46,592 B bank
# (2,473 B spare at A2-720). The HOST_SIM e2e compiles the same defines.
$(BIN)/maux-llvm/pppnetd.bin: apps/maux/pppnetd.c $(MAUX_APP_HDRS) $(MAUX_NETD_HDRS) \
    os/maux/netd/ppp_core.c os/maux/netd/tcp_core.c os/maux/netd/ipv4_core.c \
    os/maux/netd/vjhc.c os/maux/netd/checksum65.s \
    $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	$(MAUX_LLVM) -Oz -DA2_CHECKSUM_ASM -DTCP_MAX_CONNS=1 -DTCP_TX_FLIGHT=64 -DTCP_RX_RING=128 -DPPPNETD_NO_VJHC -DTCP_CLIENT_ONLY -DPPP_SLIM -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/pppnetd.c \
	    os/maux/netd/ppp_core.c os/maux/netd/tcp_core.c os/maux/netd/ipv4_core.c \
	    os/maux/netd/vjhc.c os/maux/netd/checksum65.s
# A2-677: the live link dashboard formats through tinyfmt.h only, so it links
# with MAUX_NOSTDIO=1 and no printf; -Oz keeps it well under the $0800-$BE00
# user window.
$(BIN)/maux-llvm/linkmon.bin: apps/maux/linkmon.c apps/maux/linkmon_core.h \
    $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o \
    sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<
# A2-697: the M7+ Minix userland pack (chmod/chown/ln/readlink/sync/df) is
# tinyfmt-only stdout/stderr output, so it links MAUX_NOSTDIO=1 -Oz like
# linkmon and stays well under the $0800-$BE00 user window. 0 kernel bytes.
$(BIN)/maux-llvm/chmod.bin: apps/maux/chmod.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/chmod.c
$(BIN)/maux-llvm/chown.bin: apps/maux/chown.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/chown.c
$(BIN)/maux-llvm/ln.bin: apps/maux/ln.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/ln.c
$(BIN)/maux-llvm/readlink.bin: apps/maux/readlink.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/readlink.c
$(BIN)/maux-llvm/sync.bin: apps/maux/sync.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/sync.c
$(BIN)/maux-llvm/df.bin: apps/maux/df.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/df.c
# A2-1391: mount/umount drive the Bank-59 mount table; both include the
# bank-side mount_core.h (dev grammar + fixed points). tinyfmt output.
$(BIN)/maux-llvm/mount.bin: apps/maux/mount.c apps/maux/mount_tool.h os/maux/direct/mount_core.h $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -I os/maux/direct -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/mount.c
$(BIN)/maux-llvm/umount.bin: apps/maux/umount.c apps/maux/mount_tool.h os/maux/direct/mount_core.h $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -I os/maux/direct -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/umount.c
# A2-1930: these link the 64 B ministdio (MAUX_STDIO_BUF=64), not the 255 B default.
# ping and fsck have no soft-stack room for +191 B (10 B / 137 B spare at RC4).
# netd never writes stdout; its +191 B .bss shift moves the SSC burst phase
# enough that check-direct-ssc-burst drops 8 frames (jumper-off slip 9600/176).
# Make does not track the env: rm the .bin to relink after changing this list.
$(BIN)/maux-llvm/ping.bin $(BIN)/maux-llvm/fsck.bin $(BIN)/maux-llvm/netd.bin $(BIN)/maux-llvm/inetd.bin: export MAUX_STDIO_BUF := 64
# A2-699: pack 2 (read-only fsck + du + touch), same tinyfmt -Oz recipe.
$(BIN)/maux-llvm/fsck.bin: apps/maux/fsck.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/fsck.c
$(BIN)/maux-llvm/du.bin: apps/maux/du.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/du.c
$(BIN)/maux-llvm/touch.bin: apps/maux/touch.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/touch.c
# A2-704: lsx (POSIX-style ls; named lsx so it never shadows native ls).
# A2-1860: Language Card link (multi-column cells + timezone -l overflow flat).
$(BIN)/maux-llvm/lsx.bin: apps/maux/lsx.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0-lc.o sdk/maux/llvm-mos/link-lc.ld $(MAUX_LLVM) scripts/lc-build-id.py
	@mkdir -p $(@D)
	bid=$$($(MAUX_LC_BID) --flags "MAUX_NOSTDIO=1 MAUX_LC=1 -mcpu=mos65c02 -Oz -DLSX_USE_LC"); \
	MAUX_NOSTDIO=1 MAUX_LC=1 $(MAUX_LLVM) -Oz -DLSX_USE_LC -Wl,--defsym=__maux_lc_build_id=0x$$bid -Wl,-Map=$(@:.bin=.map) -o $@ $<
# A2-1637: timezone tools.  date and tzset are tinyfmt-only (no stdio) so
# they stay near the native date's 2.3 KiB instead of pulling mini-stdio in.
$(BIN)/maux-llvm/date.bin $(BIN)/maux-llvm/tzset.bin: $(BIN)/maux-llvm/%.bin: apps/maux/%.c apps/maux/date_core.h $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<

# A2-1637: the same C ls (timezone-aware -l) under its usual name for the
# direct-boot workstation image; lsx.c is the one source, ls.c the name.
$(BIN)/maux-llvm/ls.bin: apps/maux/ls.c apps/maux/lsx.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0-lc.o sdk/maux/llvm-mos/link-lc.ld $(MAUX_LLVM) scripts/lc-build-id.py
	@mkdir -p $(@D)
	bid=$$($(MAUX_LC_BID) --flags "MAUX_NOSTDIO=1 MAUX_LC=1 -mcpu=mos65c02 -Oz -DLSX_USE_LC"); \
	MAUX_NOSTDIO=1 MAUX_LC=1 $(MAUX_LLVM) -Oz -DLSX_USE_LC -Wl,--defsym=__maux_lc_build_id=0x$$bid -Wl,-Map=$(@:.bin=.map) -o $@ $<
# A2-705: identity tools (id/whoami/groups over the SDK pwd/grp database).
$(BIN)/maux-llvm/id.bin: apps/maux/id.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/id.c
$(BIN)/maux-llvm/whoami.bin: apps/maux/whoami.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/whoami.c
$(BIN)/maux-llvm/groups.bin: apps/maux/groups.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/groups.c
# A2-1070: compact Unix daily-driver QoL pack (tinyfmt only, no stdio).
QOL_TOOLS := doas adduser deluser pgrep pkill which watch tree unzx02
QOL_BINS := $(foreach a,$(QOL_TOOLS),$(BIN)/maux-llvm/$(a).bin)
$(QOL_BINS): $(BIN)/maux-llvm/%.bin: apps/maux/%.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<

# A2-1468: P2-CRT-SCREENSAVER -- the console idle blanker / MouseText
# screensaver (0 kernel bytes).  The pure core (apps/maux/crtblank_core.h) is
# host-tested by apps/maux/crtblank_host_test.c.
$(BIN)/maux-llvm/crtblank.bin: apps/maux/crtblank.c apps/maux/crtblank_core.h $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<

# A2-1567: /bin/wpuctl -- WPU RP2350 slot-peripheral client (probe/ping/
# load/exec/unload/status) over the 3edc5edd wire ABI (0 kernel bytes).
# The pure wire core is apps/maux/wpuctl_core.h; HOST loopback against
# wpu_rp2350_bridge lives in firmware/wpu-rp2350/tests/test_wpuctl_loopback.c
# (scripts/test-wpuctl-host.sh).
# A2-1590: -Oz (not -Os) so the trace CLI fits the $BE00 userland budget;
# app-local opt flag, no global option change (A2-173 precedent).
$(BIN)/maux-llvm/wpuctl.bin: apps/maux/wpuctl.c apps/maux/wpuctl_core.h apps/maux/wpuctl_slot.h $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	$(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<

.PHONY: wpuctl
wpuctl: $(BIN)/maux-llvm/wpuctl.bin ## WPU slot-peripheral client (A2-1567)
	@n=$$(stat -c%s $<); printf 'wpuctl %6d B   $$BE00 margin %6d B\n' $$n $$((0xBE00-(0x0800+n)))

# A2-1619: P2-PROCESS-NICE -- /bin/nice and /bin/renice over SYS_CRED ops 7/8
# (tinyfmt only, no stdio). The argument grammar is apps/maux/nice_core.h,
# host-tested by apps/maux/nice_host_test.c (scripts/test-unix-qol.sh).
NICE_TOOLS := nice renice
NICE_BINS := $(foreach a,$(NICE_TOOLS),$(BIN)/maux-llvm/$(a).bin)
$(NICE_BINS): $(BIN)/maux-llvm/%.bin: apps/maux/%.c apps/maux/nice_core.h $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<

# A2-1494: P2-CRT-AUTO-BLANK -- the local-console /bin/msh wrapper.  Ships
# as /bin/msh on the workstation image (real msh lands at /bin/msh.real):
# any argument, a non-console fd, or a disabled timeout passes through
# to the real shell; at the bare local console it relays to the real
# msh over a PTY and runs /bin/crtblank after CRTBLANK_TIMEOUT idle
# seconds at a clean prompt.  The pure core is apps/maux/crtidle_core.h,
# host-tested by apps/maux/crtidle_host_test.c.  (An in-msh hook was
# measured at ~1.6 KB against msh's 383 B $BE00 headroom and rejected.)
$(BIN)/maux-llvm/mshwrap.bin: apps/maux/mshwrap.c apps/maux/crtidle_core.h apps/maux/pty_relay_core.h $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<

# A2-1153: read-only ProDOS and FAT16/FAT32 copy tools (stdio, static
# buffers; 0 kernel bytes). Built by the generic %.bin rule above.
FSCP_TOOLS := prodoscp fatcp
FSCP_BINS := $(foreach a,$(FSCP_TOOLS),$(BIN)/maux-llvm/$(a).bin)
.PHONY: fscp-tools
fscp-tools: $(FSCP_BINS) ## ProDOS/FAT read-only copy tools (A2-1153)
	@for f in $(FSCP_BINS); do n=$$(stat -c%s $$f); \
	  printf 'fscp %-9s %6d B   $$BE00 margin %6d B\n' \
	    $$(basename $$f .bin) $$n $$((0xBE00-(0x0800+n))); done
# A2-1156: nfscp, the stateless RFC 1094 NFSv2 client. It needs the chip's
# UDP sockets (the serial gateway has no reply-bearing UDP), so it is built
# with -Oz and no stdio. Measured 2026-12-15 after A2-1182 (READDIR eof
# decoding + pagination): 17,290 B (31,350 B below the $BE00 ceiling).
$(BIN)/maux-llvm/nfscp.bin: apps/maux/nfscp.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<

# A2-1076: pkg grew remote-repo support (HTTP fetch, repo config, tracked
# installs). The cold paths carry PKG_LC (.lc.text) into the Language Card
# overlay like msh/awk; main-RAM text alone exceeds the $BE00 budget.
$(BIN)/maux-llvm/pkg.bin: apps/maux/pkg.c $(MAUX_APP_HDRS) $(MAUX_NETD_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0-lc.o sdk/maux/llvm-mos/link-lc.ld $(MAUX_LLVM) scripts/lc-build-id.py
	@mkdir -p $(@D)
	bid=$$($(MAUX_LC_BID) --flags "MAUX_LC=1 -mcpu=mos65c02 -Oz -DPKG_USE_LC"); \
	MAUX_LC=1 $(MAUX_LLVM) -Oz -DPKG_USE_LC -Wl,--defsym=__maux_lc_build_id=0x$$bid -Wl,-Map=$(@:.bin=.map) -o $@ $<

# A2-1374: the shared resolver's chip path adds the /etc/hosts matcher, the
# resolv.conf parser and the DNS codec to every client whose table names a
# chip target. nc is a ksockcli consumer, so a name now goes through the
# resolver; -Oz keeps it under $BE00 while the generic recipe (and every
# other tool) stays at -Os.
KSOCKCLI_BINS := $(BIN)/maux-llvm/nc.bin
$(KSOCKCLI_BINS): $(BIN)/maux-llvm/%.bin: apps/maux/%.c $(MAUX_APP_HDRS) $(MAUX_NETD_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	$(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<

# A2-1397: httpget's https:// path drives the owned CoGS async service, whose
# engine is ~4.5 KiB -- more than httpget's flat slack (check-tool-stack).
# The engine is linked as LC copies (.lc.text at $D000) instead, and the flat
# libmaux.a members are never pulled, so the process keeps its $BE00
# headroom. Only callers that cannot afford the flat engine use these.
COGS_LC_OBJS := $(MAUX_SDK)/lc/cogs_async.o $(MAUX_SDK)/lc/cogs_port.o $(MAUX_SDK)/lc/cogs_open.o $(MAUX_SDK)/lc/cogs_lease.o
$(COGS_LC_OBJS) &: sdk/maux/common/cogs_async.c sdk/maux/common/cogs_port.c sdk/maux/common/cogs_open.c sdk/maux/common/cogs_lease.c sdk/maux/include/cogs.h sdk/maux/include/cogs_port.h $(LLVM_STAMP)
	@mkdir -p $(@D)
	for c in cogs_async cogs_port cogs_open cogs_lease; do \
	  $(LLVM)/mos-common-clang $(MAUX_LLVM_CFLAGS) -Oz -DCOGS_LC -ffunction-sections -fdata-sections -c -o $(MAUX_SDK)/lc/$$c.o sdk/maux/common/$$c.c || exit 1; done

# A2-1429: the workstation image's /bin/sha256sum is the sbase port (with the
# CoGS HASH offer); expose it under the maux-llvm name the image tool list uses.
$(BIN)/maux-llvm/sha256sum.bin: $(BIN)/ports/sha256sum.bin
	@mkdir -p $(@D)
	cp $< $@

$(BIN)/maux-llvm/httpget.bin: apps/maux/httpget.c apps/maux/httpget_fmt.h apps/maux/httpget_sha.h apps/maux/cogsfetch_core.h $(MAUX_APP_HDRS) $(MAUX_NETD_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0-lc.o $(COGS_LC_OBJS) sdk/maux/llvm-mos/link-lc.ld $(MAUX_LLVM) scripts/lc-build-id.py
	@mkdir -p $(@D)
	bid=$$($(MAUX_LC_BID) --flags "MAUX_LC=1 -mcpu=mos65c02 -Oz -DHTTPGET_USE_LC"); \
	MAUX_LC=1 $(MAUX_LLVM) -Oz -DHTTPGET_USE_LC -Wl,--defsym=__maux_lc_build_id=0x$$bid -Wl,-Map=$(@:.bin=.map) -o $@ $< $(COGS_LC_OBJS)

# A2-1469: top -c drives the same owned CoGS engine as httpget, so it uses the
# same Language Card overlay. The engine plus its lease/VFS pull-ins are ~7.3
# KiB of .lc.text at $D000; keeping them off the flat image is what leaves the
# soft stack its room (check-tool-stack: main 2,999 B in room 9,166 B).
$(BIN)/maux-llvm/top.bin: apps/maux/top.c $(MAUX_APP_HDRS) $(MAUX_NETD_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0-lc.o $(COGS_LC_OBJS) sdk/maux/llvm-mos/link-lc.ld $(MAUX_LLVM) scripts/lc-build-id.py
	@mkdir -p $(@D)
	bid=$$($(MAUX_LC_BID) --flags "MAUX_LC=1 -mcpu=mos65c02 -Oz -DTOP_USE_LC"); \
	MAUX_LC=1 $(MAUX_LLVM) -Oz -DTOP_USE_LC -Wl,--defsym=__maux_lc_build_id=0x$$bid -Wl,-Map=$(@:.bin=.map) -o $@ $< $(COGS_LC_OBJS)

# A2-1670: /bin/wpupred links the portable wpu_e2e_client from
# firmware/wpu-e2e, so the demand/fallback code the host suite covers
# is the same source the 65C02 runs. Window is slot 5 $C0D0 (override
# with -DWPUPRED_WINDOW=...).
WPU_E2E_DIR := firmware/wpu-e2e
$(BIN)/maux-llvm/wpupred.bin: apps/maux/wpupred.c apps/maux/wpupred_core.h $(WPU_E2E_DIR)/src/wpu_e2e_client.c $(WPU_E2E_DIR)/include/wpu_e2e_client.h $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	$(MAUX_LLVM) -Os -I $(WPU_E2E_DIR)/include -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/wpupred.c $(WPU_E2E_DIR)/src/wpu_e2e_client.c

$(BIN)/maux-llvm/%.bin: apps/maux/%.c $(MAUX_APP_HDRS) $(MAUX_NETD_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	$(MAUX_LLVM) -Os -Wl,-Map=$(@:.bin=.map) -o $@ $<

# A2-1674: /bin/fpgabench -- native A2FPGA bulk-I/O + streaming-reducer
# benchmark.  Links the portable A2-1660 SDK source (firmware/wpu-fpga)
# into userland; the SDK's software fallback reaches the card only through
# the tool's direct slot-4 transport, so there are 0 kernel bytes.  The
# shared core (apps/maux/fpgabench_core.h) is host-tested by
# firmware/wpu-fpga/test/fpgabench_host_test.c.
A2FPGA_SDK_SRC := firmware/wpu-fpga/src/a2fpga_sdk.c
A2FPGA_MAUX_SRC := firmware/wpu-fpga/src/a2fpga_maux.c
A2FPGA_SDK_HDRS := firmware/wpu-fpga/include/a2fpga_sdk.h \
                   firmware/wpu-fpga/include/a2fpga_bulkio.h \
                   firmware/wpu-fpga/include/a2fpga_reducer.h \
                   firmware/wpu-fpga/include/a2fpga_maux.h
$(BIN)/maux-llvm/fpgabench.bin: apps/maux/fpgabench.c apps/maux/fpgabench_core.h \
    $(A2FPGA_SDK_SRC) $(A2FPGA_MAUX_SRC) $(A2FPGA_SDK_HDRS) $(MAUX_APP_HDRS) \
    $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	$(MAUX_LLVM) -Oz -Ifirmware/wpu-fpga/include \
	    -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/fpgabench.c $(A2FPGA_SDK_SRC) \
	    $(A2FPGA_MAUX_SRC)

# A2-1868: /bin/a2proactive -- probe/arm/publish/snapshot through the
# proactive SDK with the fail-closed 65C02 software fallback.
$(BIN)/maux-llvm/a2proactive.bin: apps/maux/a2proactive.c \
    firmware/wpu-fpga/src/a2fpga_proactive_sdk.c \
    $(A2FPGA_SDK_SRC) $(A2FPGA_MAUX_SRC) $(A2FPGA_SDK_HDRS) \
    firmware/wpu-fpga/include/a2fpga_proactive_sdk.h \
    firmware/wpu-fpga/include/a2fpga_proactive.h $(MAUX_APP_HDRS) \
    $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	$(MAUX_LLVM) -Oz -DA2FPGA_SDK_DIRECT_MMIO -Ifirmware/wpu-fpga/include \
	    -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/a2proactive.c \
	    firmware/wpu-fpga/src/a2fpga_proactive_sdk.c \
	    $(A2FPGA_SDK_SRC) $(A2FPGA_MAUX_SRC)

# A2-1679: /bin/crc32 -- the standard IEEE CRC-32 over files/stdin, offloaded
# to the A2FPGA streaming reducer (chunked + crc32_combine) with the SDK's
# automatic 65C02 software fallback.  0 kernel bytes.
$(BIN)/maux-llvm/crc32.bin: apps/maux/crc32.c apps/maux/crc32_core.h \
    $(A2FPGA_SDK_SRC) $(A2FPGA_MAUX_SRC) $(A2FPGA_SDK_HDRS) $(MAUX_APP_HDRS) \
    $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	$(MAUX_LLVM) -Oz -Ifirmware/wpu-fpga/include \
	    -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/crc32.c $(A2FPGA_SDK_SRC) \
	    $(A2FPGA_MAUX_SRC)

# A2-1362: the A2CoGS FIFO + network throughput benchmark (0 kernel bytes).
# The pure core (apps/maux/cogsbench_core.h) is driven on the host by
# apps/maux/cogsbench_host_test.c and scripts/test-cogsbench.py.
.PHONY: cogsbench
cogsbench: $(BIN)/maux-llvm/cogsbench.bin ## A2CoGS throughput benchmark (A2-1362)
	@n=$$(stat -c%s $<); printf 'cogsbench %6d B   $$BE00 margin %6d B\n' $$n $$((0xBE00-(0x0800+n)))

# A2-1390 Phase C: HTTPS fetch through the owned async CoGS service
# (apps/maux/cogsfetch_core.h is driven on the host by
# apps/maux/cogsfetch_host_test.c and scripts/test-cogsfetch.py).
.PHONY: cogsfetch
cogsfetch: $(BIN)/maux-llvm/cogsfetch.bin ## HTTPS fetch via the owned CoGS async service (A2-1390)
	@n=$$(stat -c%s $<); printf 'cogsfetch %6d B   $$BE00 margin %6d B\n' $$n $$((0xBE00-(0x0800+n)))

# A2-1469: the process monitor, with -c's coprocessor/expansion panel
# (apps/maux/top_core.h is driven on the host by
# apps/maux/top_core_host_test.c and scripts/test-top-coproc.py).
.PHONY: top
top: $(BIN)/maux-llvm/top.bin ## Process monitor; -c adds coprocessor telemetry (A2-1469)
	@n=$$(stat -c%s $<); printf 'top %6d B   $$BE00 margin %6d B\n' $$n $$((0xBE00-(0x0800+n)))

# A2-1413 Step B Caller (3): /bin/rand -- the userland RANDOM ($31) entry.
# maux_random_bytes()/maux_random_seed() are the SDK halves; this tool is
# what scripts and /etc/rc seed from. The card transaction itself lives in
# cogs_aq_random_once() (cogs_async.c) and is driven on the host by
# cogs_callers_host_test.c.
.PHONY: rand
rand: $(BIN)/maux-llvm/rand.bin ## random bytes via CoGS RANDOM ($31) with a 65C02 fallback (A2-1413)
	@n=$$(stat -c%s $<); printf 'rand %6d B   $$BE00 margin %6d B\n' $$n $$((0xBE00-(0x0800+n)))

# N19 concurrent-writer pipe atomicity guest test: built by BOTH toolchains so
# a kernel PIPE_BUF change is exercised from the cc65 and LLVM-MOS SDKs.
.PHONY: cpipeatom
cpipeatom: $(BIN)/maux/cpipeatom.bin $(BIN)/maux-llvm/cpipeatom.bin ## N19 pipe-atomicity guest test (cc65 + LLVM-MOS)
	@for t in maux maux-llvm; do f=$(BIN)/$$t/cpipeatom.bin; \
	  n=$$(stat -c%s $$f); printf 'cpipeatom %-9s %6d B   $$BE00 margin %6d B\n' $$t $$n $$((0xBE00-(0x0800+n))); done

MAUX_APPS := chello cfile cproc cposix cposix2 ed
# programs needing the locally patched kernel (SYS_POOL): maux-pool.po
MAUX_POOL_APPS := cbank bsort nget rgrep anc ctcp ntperf
maux-apps: $(foreach a,$(MAUX_APPS),$(BIN)/maux/$(a).bin $(BIN)/maux-llvm/$(a).bin) $(DISKS)/maux-sdk.po
# maux 1.0 release image + cc65-built programs in /BIN (needs make third-party)
$(DISKS)/maux-sdk.po: third_party/cache/maux-1.0.po $(foreach a,$(MAUX_APPS),$(BIN)/maux/$(a).bin $(BIN)/maux-llvm/$(a).bin) $(TOOLS)/a2disk
	@mkdir -p $(@D)
	cp $< $@.tmp
	# A2-1000: the release image already has BIN/ED (upstream asm ed); ours replaces it.
	$(TC)/bin/acx delete -d $@.tmp BIN/ED >/dev/null 2>&1 || true
	for a in $(MAUX_APPS); do A=$$(echo $$a | tr a-z A-Z); \
	  $(TC)/bin/acx import -d $@.tmp --raw -t BIN -a 0x0800 --dir=BIN -n $$A $(BIN)/maux/$$a.bin >/dev/null || exit 1; \
	  $(TC)/bin/acx import -d $@.tmp --raw -t BIN -a 0x0800 --dir=BIN -n L$$A $(BIN)/maux-llvm/$$a.bin >/dev/null || exit 1; done
	$(TOOLS)/a2disk normalize $@.tmp
	mv $@.tmp $@
# A2-2217: PTY / SYS_POLL / poll() contract matrix guest test. Tight fit:
# -Oz leaves room for the test's buffers/strings and the soft stack.
$(BIN)/maux-llvm/ptycontract.bin: apps/maux/ptycontract.c $(MAUX_APP_HDRS) $(MAUX_NETD_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	$(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<

# A2-2217: measurement-only idle session/load probe (injected into a card
# copy by scripts/measure-a2-2217-idle.py; never staged in the workstation).
$(BIN)/maux-llvm/idleload.bin: apps/maux/idleload.c $(MAUX_APP_HDRS) $(MAUX_NETD_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	$(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<

# Use the same poll probes on an unmodified release kernel and patch 0010.
MAUX_POLL_APPS := $(BIN)/maux/cpoll.bin $(BIN)/maux-llvm/cpoll.bin
$(DISKS)/maux-poll-stock.po: POLL_BASE := third_party/cache/maux-1.0.po
$(DISKS)/maux-poll-stock.po: third_party/cache/maux-1.0.po
$(DISKS)/maux-poll-patched.po: POLL_BASE := $(DISKS)/maux-patched.po
$(DISKS)/maux-poll-patched.po: $(DISKS)/maux-patched.po
$(DISKS)/maux-poll-stock.po $(DISKS)/maux-poll-patched.po: $(MAUX_POLL_APPS) $(TOOLS)/a2disk
	@mkdir -p $(@D)
	cp $(POLL_BASE) $@.tmp
	$(ACX) import -d $@.tmp --raw -t BIN -a 0x0800 --dir=BIN -n CPOLL $(BIN)/maux/cpoll.bin >/dev/null
	$(ACX) import -d $@.tmp --raw -t BIN -a 0x0800 --dir=BIN -n LCPOLL $(BIN)/maux-llvm/cpoll.bin >/dev/null
	$(TOOLS)/a2disk normalize $@.tmp
	mv $@.tmp $@
.PHONY: maux-poll-images
maux-poll-images: $(DISKS)/maux-poll-stock.po $(DISKS)/maux-poll-patched.po
emulator-test: maux-poll-images
# locally patched maux (third_party/patches/maux, incl. SYS_POOL) + pool programs
$(DISKS)/maux-pool.po: $(DISKS)/maux-patched.po $(foreach a,$(MAUX_POOL_APPS),$(BIN)/maux/$(a).bin $(BIN)/maux-llvm/$(a).bin) benchmarks/fixtures/words1k.txt benchmarks/fixtures/rand4k.bin $(TOOLS)/a2disk
	cp $< $@.tmp
	$(TC)/bin/acx import -d $@.tmp --raw -t TXT --dir=TMP -n W1 benchmarks/fixtures/words1k.txt >/dev/null
	head -c 768 benchmarks/fixtures/rand4k.bin > $@.netin
	$(TC)/bin/acx import -d $@.tmp --raw -t BIN --dir=TMP -n NETIN $@.netin >/dev/null
	rm -f $@.netin
	dd if=/dev/zero bs=1024 count=128 status=none | tr '\000' 'X' > $@.perfin
	$(TC)/bin/acx import -d $@.tmp --raw -t BIN --dir=TMP -n PERFIN $@.perfin >/dev/null
	rm -f $@.perfin
	for a in $(MAUX_POOL_APPS); do \
	  $(TC)/bin/acx import -d $@.tmp --raw -t BIN -a 0x0800 --dir=BIN -n $$a $(BIN)/maux/$$a.bin >/dev/null || exit 1; \
	  $(TC)/bin/acx import -d $@.tmp --raw -t BIN -a 0x0800 --dir=BIN -n l$$a $(BIN)/maux-llvm/$$a.bin >/dev/null || exit 1; done
	$(TOOLS)/a2disk normalize $@.tmp
	mv $@.tmp $@
# A2-2801: cposix2 (cc65) outgrew the 2 KiB default stack's heap: BSS
# ended 88 B below the stack, so opendir's 600-B DIR and setenv failed
# ENOMEM. A2-3519's fail-closed ids added ~420 B of code and did it again
# (645 B of heap). Measured stack high-water is 353 B: 768 B leaves 901 B heap.
# A2-3753: the typed unlink/rmdir (A2-3705) and spawn split (A2-3525) each
# passed alone but left 188 B together, so opendir failed ENOMEM again.
# 512 B of stack leaves 444 B of heap (363 B passed MAME on A2-3525 alone).
$(BIN)/maux/cposix2.bin: CC65_OPT += -Wl -D,__STACKSIZE__=0x200
$(BIN)/maux/%.bin: apps/maux/%.c $(MAUX_SDK)/maux.lib $(MAUX_CL65)
	@mkdir -p $(@D)
	$(MAUX_CL65) $(CC65_OPT) -g -o $@ -m $(@:.bin=.map) -Wl --dbgfile,$(@:.bin=.dbg) $<

# Ports: upstream C utilities built unmodified as native maux commands
# (ports/*/README.md has provenance). Sources: scripts/fetch-ports.sh.
SBASE := third_party/src/sbase
PORTS_SBASE := sha256sum sha1sum md5sum sha512sum yes rev sponge printenv which mktemp cols test unlink grep sort wc cut paste tail
SBASE_LIBUTIL := crypt eprintf fshut md5 sha1 sha256 sha512 ealloc strlcpy strlcat reallocarray concat getlines linecmp parseoffset strsep strtonum unescape writeall strcasestr eregcomp memmem
SBASE_LIBUTF := fgetrune fputrune rune utf utftorunestr runetype
PORTS := $(BUILD)/ports
SBASE_PATCHES := $(sort $(wildcard ports/sbase/patches/*.patch))
SBASE_SRC := $(PORTS)/sbase/src
$(PORTS)/sbase.pinned: scripts/fetch-ports.sh
	@mkdir -p $(@D)
	scripts/fetch-ports.sh
	touch $@
# pristine upstream + ports/sbase/patches, in a build copy
$(SBASE_SRC)/.patched: $(PORTS)/sbase.pinned $(SBASE_PATCHES)
	rm -rf $(SBASE_SRC) && mkdir -p $(SBASE_SRC)
	cd $(SBASE) && git archive HEAD | tar -x -C $(SBASE_SRC)
	for p in $(SBASE_PATCHES); do patch -s -p1 -d $(SBASE_SRC) < $$p || exit 1; done
	touch $@
$(PORTS)/sbase/libutil.a: $(SBASE_SRC)/.patched $(MAUX_SDK)/libmaux.a $(LLVM_STAMP)
	@mkdir -p $(@D)/obj
	for f in $(SBASE_LIBUTIL); do \
	  $(MAUX_LLVM) -Os -ffunction-sections -fdata-sections -c -o $(@D)/obj/$$f.o $(SBASE_SRC)/libutil/$$f.c || exit 1; done
	for f in $(SBASE_LIBUTF); do \
	  $(MAUX_LLVM) -Os -ffunction-sections -fdata-sections -c -o $(@D)/obj/utf_$$f.o $(SBASE_SRC)/libutf/$$f.c || exit 1; done
	rm -f $@ && $(LLVM)/llvm-ar rcs $@ $(addprefix $(@D)/obj/,$(addsuffix .o,$(SBASE_LIBUTIL))) $(addprefix $(@D)/obj/utf_,$(addsuffix .o,$(SBASE_LIBUTF)))
# A2-3092/A2-3093: separate -Oz libutil/libutf archive for the promoted
# 65C02 tools (wc/cut/paste/tail) so the other sbase ports stay byte-identical.
$(PORTS)/sbase/libutil-oz.a: $(SBASE_SRC)/.patched $(MAUX_SDK)/libmaux.a $(LLVM_STAMP)
	@mkdir -p $(@D)/obj-oz
	for f in $(SBASE_LIBUTIL); do \
	  $(MAUX_LLVM) -Oz -ffunction-sections -fdata-sections -c -o $(@D)/obj-oz/$$f.o $(SBASE_SRC)/libutil/$$f.c || exit 1; done
	for f in $(SBASE_LIBUTF); do \
	  $(MAUX_LLVM) -Oz -ffunction-sections -fdata-sections -c -o $(@D)/obj-oz/utf_$$f.o $(SBASE_SRC)/libutf/$$f.c || exit 1; done
	rm -f $@ && $(LLVM)/llvm-ar rcs $@ $(addprefix $(@D)/obj-oz/,$(addsuffix .o,$(SBASE_LIBUTIL))) $(addprefix $(@D)/obj-oz/utf_,$(addsuffix .o,$(SBASE_LIBUTF)))
# A2-3706: sha256sum joins its checksum siblings at -Oz so the Slot-1
# lease/liveness and explicit fd-kind gate keep comfortable soft-stack/heap
# room on the workstation image (crypt/sha256 libutil stays -Os).
$(BIN)/ports/sha256sum.bin: $(SBASE_SRC)/.patched $(PORTS)/sbase/libutil.a $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o
	@mkdir -p $(@D)
	$(MAUX_LLVM) -Oz -ffunction-sections -fdata-sections -Wl,-Map=$(@:.bin=.map) -o $@ $(SBASE_SRC)/sha256sum.c $(PORTS)/sbase/libutil.a
$(BIN)/ports/sha1sum.bin: $(SBASE_SRC)/.patched $(PORTS)/sbase/libutil.a $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o
	@mkdir -p $(@D)
	$(MAUX_LLVM) -Oz -ffunction-sections -fdata-sections -Wl,-Map=$(@:.bin=.map) -o $@ $(SBASE_SRC)/sha1sum.c $(PORTS)/sbase/libutil.a
$(BIN)/ports/md5sum.bin: $(SBASE_SRC)/.patched $(PORTS)/sbase/libutil.a $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o
	@mkdir -p $(@D)
	$(MAUX_LLVM) -Oz -ffunction-sections -fdata-sections -Wl,-Map=$(@:.bin=.map) -o $@ $(SBASE_SRC)/md5sum.c $(PORTS)/sbase/libutil.a
$(BIN)/ports/sha512sum.bin: $(SBASE_SRC)/.patched $(PORTS)/sbase/libutil.a $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o
	@mkdir -p $(@D)
	$(MAUX_LLVM) -Oz -ffunction-sections -fdata-sections -Wl,-Map=$(@:.bin=.map) -o $@ $(SBASE_SRC)/sha512sum.c $(PORTS)/sbase/libutil.a

# A2-3092/A2-3093: promoted 65C02 sbase ports (wc/cut/paste/tail) use
# -Oz plus function/data sections and the separate -Oz libutil archive;
# other sbase ports stay -Os and byte-identical (patch 0011 touches only
# tail.c; native release /bin/cat is kept unchanged for the workstation).
$(BIN)/ports/%.bin: $(SBASE_SRC)/.patched $(PORTS)/sbase/libutil.a $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o
	@mkdir -p $(@D)
	$(MAUX_LLVM) -Os -ffunction-sections -fdata-sections -Wl,-Map=$(@:.bin=.map) -o $@ $(SBASE_SRC)/$*.c $(PORTS)/sbase/libutil.a
SBASE_PROMOTED := wc cut paste tail
$(addprefix $(BIN)/ports/,$(addsuffix .bin,$(SBASE_PROMOTED))): $(BIN)/ports/%.bin: $(SBASE_SRC)/.patched $(PORTS)/sbase/libutil-oz.a $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o
	@mkdir -p $(@D)
	$(MAUX_LLVM) -Oz -ffunction-sections -fdata-sections -Wl,-Map=$(@:.bin=.map) -o $@ $(SBASE_SRC)/$*.c $(PORTS)/sbase/libutil-oz.a
PORT_BINS := $(foreach a,$(PORTS_SBASE),$(BIN)/ports/$(a).bin)
.PHONY: ports
ports: $(DISKS)/maux-ports.po ## Native maux commands ported from upstream C (ports/), on a maux image
$(DISKS)/maux-ports.po: $(DISKS)/maux-sdk.po $(PORT_BINS) benchmarks/fixtures/rand4k.bin $(TOOLS)/a2disk
	cp $< $@.tmp
	# A2-2316: the maux 1.0 release image already ships BIN/grep and BIN/sort;
	# the sbase ports replace them (same -f overwrite as maux-unix.po).
	for a in $(PORTS_SBASE); do \
	  $(TC)/bin/acx import -f -d $@.tmp --raw -t BIN -a 0x0800 --dir=BIN -n $$a $(BIN)/ports/$$a.bin >/dev/null || exit 1; done
	$(TC)/bin/acx import -d $@.tmp --raw -t BIN --dir=TMP -n RAND4K benchmarks/fixtures/rand4k.bin >/dev/null
	$(TOOLS)/a2disk normalize $@.tmp
	mv $@.tmp $@

# Unified Unix usability image: patched maux kernel + sbase ports + msh + native Unix utilities
MAUX_UNIX_APPS := msh bsort rgrep awk tar seq hexdump base64 tac stat less uptime free ups top vmstat iostat netstat cc evi ed wc a2proactive
# A2-1816 (ported from A2-1757/A2-1771 native text-pipeline line)
MAUX_UNIX_APPS += tr cut paste
# A2-1839 (ported from A2-1759/A2-1782)
MAUX_UNIX_APPS += cmp comm
MAUX_UNIX_BINS := $(foreach a,$(MAUX_UNIX_APPS),$(BIN)/maux-llvm/$(a).bin)
MAUX_UNIX_PORTS := $(filter-out sort,$(PORTS_SBASE))
maux-unix: $(DISKS)/maux-unix.po ## Unified maux Unix image (patched kernel + msh + ports + native utilities)
$(DISKS)/maux-unix.po: $(DISKS)/maux-patched.po $(PORT_BINS) $(MAUX_UNIX_BINS) $(TOOLS)/a2disk
	cp $< $@.tmp
	# A2-1000: the patched play image already has BIN/ED; ours replaces it.
	$(TC)/bin/acx delete -d $@.tmp BIN/ED >/dev/null 2>&1 || true
	# A2-2801: keep the image's native sort (4 KB, ~44 KB heap). The sbase
	# port holds every line in a ~9 KB heap and fails 2000 lines with
	# "reallocarray: out of memory" (integ-demo CNT 2000); it ships on
	# maux-ports.po, where the coreutils difftest exercises it.
	for a in $(MAUX_UNIX_PORTS); do \
	  $(TC)/bin/acx import -f -d $@.tmp --raw -t BIN -a 0x0800 --dir=BIN -n $$a $(BIN)/ports/$$a.bin >/dev/null || exit 1; done
	for a in $(MAUX_UNIX_APPS); do \
	  $(TC)/bin/acx import -f -d $@.tmp --raw -t BIN -a 0x0800 --dir=BIN -n $$a $(BIN)/maux-llvm/$$a.bin >/dev/null || exit 1; done
	$(TOOLS)/a2disk normalize $@.tmp
	mv $@.tmp $@

# Integrated system image (docs/integration/status.md): Agent 3's Unix image
# plus the networking programs and fixtures from maux-pool.po and the
# integration benchmarks. cc65 builds keep their plain names where the Unix
# image has none; LLVM-MOS builds use the l prefix, as on maux-pool.po.
MAUX_SYSTEM_EXTRA := ipcbench filestress polltest pollstress
.PHONY: maux-system
maux-system: $(DISKS)/maux-system.po ## Integrated maux image (Unix userland + networking + integration benchmarks)
$(DISKS)/maux-system.po: $(DISKS)/maux-unix.po $(foreach a,$(MAUX_POOL_APPS),$(BIN)/maux/$(a).bin $(BIN)/maux-llvm/$(a).bin) $(foreach a,$(MAUX_SYSTEM_EXTRA),$(BIN)/maux-llvm/$(a).bin) benchmarks/fixtures/words1k.txt benchmarks/fixtures/rand4k.bin $(TOOLS)/a2disk
	cp $< $@.tmp
	$(TC)/bin/acx import -d $@.tmp --raw -t TXT --dir=TMP -n W1 benchmarks/fixtures/words1k.txt >/dev/null
	head -c 768 benchmarks/fixtures/rand4k.bin > $@.netin
	$(TC)/bin/acx import -d $@.tmp --raw -t BIN --dir=TMP -n NETIN $@.netin >/dev/null
	rm -f $@.netin
	dd if=/dev/zero bs=1024 count=128 status=none | tr '\000' 'X' > $@.perfin
	$(TC)/bin/acx import -d $@.tmp --raw -t BIN --dir=TMP -n PERFIN $@.perfin >/dev/null
	rm -f $@.perfin
	for a in $(MAUX_POOL_APPS); do \
	  case " $(MAUX_UNIX_APPS) " in *" $$a "*) ;; *) \
	    $(TC)/bin/acx import -d $@.tmp --raw -t BIN -a 0x0800 --dir=BIN -n $$a $(BIN)/maux/$$a.bin >/dev/null || exit 1;; esac; \
	  $(TC)/bin/acx import -d $@.tmp --raw -t BIN -a 0x0800 --dir=BIN -n l$$a $(BIN)/maux-llvm/$$a.bin >/dev/null || exit 1; done
	for a in $(MAUX_SYSTEM_EXTRA); do \
	  $(TC)/bin/acx import -d $@.tmp --raw -t BIN -a 0x0800 --dir=BIN -n $$a $(BIN)/maux-llvm/$$a.bin >/dev/null || exit 1; done
	$(TOOLS)/a2disk normalize $@.tmp
	mv $@.tmp $@

# Standalone physical commissioning diagnostics images (docs/hardware/physical-commissioning-runbook.md).
# Kept completely separate from core RC system images (maux-unix.po / maux-system.po).
#   - hwprobe.po (140K, pure NMOS 6502): runs safely on BOTH stock unenhanced IIe (128K)
#     and enhanced 65C02 IIe without touching peripheral I/O registers.
#   - maux-commish.po (4M, 65C02 + RAMWorks): bootable RC3 patched maux image carrying
#     all native diagnostics (cdiag, cpipeleak, cbank, cmemstress, filestress, polltest,
#     pollstress, netprobe, ctrunc, free, uptime, ups, stat, netstat, msh), ProDOS-level
#     pre-flight tools (HWPROBE.SYS, BANKPROBE.SYS, RAMTEST.SYS, ROMDUMP.SYS), and the
#     non-destructive /ETC/COMMISH.SH runner.
$(BIN)/asm/hwprobe.sys: apps/ramworks/hwprobe.s $(ASM_INC)
	@mkdir -p $(@D)
	$(CL65) -t none --cpu 6502 -C apps/common/sys.cfg -o $@ -m $(@:.sys=.map) $<
$(DISKS)/hwprobe.po: $(BIN)/asm/hwprobe.sys $(TOOLS)/a2disk
	$(MKDISK) -o $@ -n HWPROBE -s 140K sys:$<:HWPROBE.SYSTEM
$(BIN)/maux-llvm/cdiag.bin: apps/maux/cdiag.c $(MAUX_APP_HDRS) apps/maux/cdiag_asm.S $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	$(MAUX_LLVM) -Os -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/cdiag.c apps/maux/cdiag_asm.S

$(BIN)/maux-llvm/pdcp.bin: apps/maux/pdcp.c $(MAUX_APP_HDRS) os/maux/vfs/prodos_ro.c $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	$(MAUX_LLVM) $(MAUX_LLVM_CFLAGS) -Ios/maux/vfs -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/pdcp.c os/maux/vfs/prodos_ro.c

MAUX_COMMISH_LLVM_APPS := cdiag cpipeleak cmemstress filestress polltest pollstress ctrunc free uptime ups stat netstat msh ipcbench
.PHONY: commish-disks
commish-disks: $(DISKS)/hwprobe.po $(DISKS)/maux-commish.po ## Standalone physical commissioning diagnostics images (NMOS hwprobe + native maux-commish)
$(DISKS)/maux-commish.po: $(DISKS)/maux-patched.po \
	$(BIN)/asm/hwprobe.sys $(BIN)/asm/bankprobe.sys $(BIN)/asm/ramtest.sys $(BIN)/firmware/romdump.sys \
	$(foreach a,$(MAUX_COMMISH_LLVM_APPS),$(BIN)/maux-llvm/$(a).bin) \
	$(BIN)/maux/cbank.bin $(BIN)/maux-llvm/cbank.bin $(BIN)/maux/ctrunc.bin \
	$(BIN)/maux-llvm/ctcp.bin \
	$(NETD_BUILD)/netprobe.bin scripts/commish.msh $(TOOLS)/a2disk
	cp $< $@.tmp
	$(TC)/bin/acx import -d $@.tmp --raw -t SYS -a 0x2000 -n HWPROBE.SYS $(BIN)/asm/hwprobe.sys >/dev/null
	$(TC)/bin/acx import -d $@.tmp --raw -t SYS -a 0x2000 -n BANKPROBE.SYS $(BIN)/asm/bankprobe.sys >/dev/null
	$(TC)/bin/acx import -d $@.tmp --raw -t SYS -a 0x2000 -n RAMTEST.SYS $(BIN)/asm/ramtest.sys >/dev/null
	$(TC)/bin/acx import -d $@.tmp --raw -t SYS -a 0x2000 -n ROMDUMP.SYS $(BIN)/firmware/romdump.sys >/dev/null
	for a in $(MAUX_COMMISH_LLVM_APPS); do \
	  $(TC)/bin/acx import -d $@.tmp --raw -t BIN -a 0x0800 --dir=BIN -n $$a $(BIN)/maux-llvm/$$a.bin >/dev/null || exit 1; done
	$(TC)/bin/acx import -d $@.tmp --raw -t BIN -a 0x0800 --dir=BIN -n cbank $(BIN)/maux/cbank.bin >/dev/null
	$(TC)/bin/acx import -d $@.tmp --raw -t BIN -a 0x0800 --dir=BIN -n lcbank $(BIN)/maux-llvm/cbank.bin >/dev/null
	$(TC)/bin/acx import -d $@.tmp --raw -t BIN -a 0x0800 --dir=BIN -n cctrunc $(BIN)/maux/ctrunc.bin >/dev/null
	$(TC)/bin/acx import -d $@.tmp --raw -t BIN -a 0x0800 --dir=BIN -n lctcp $(BIN)/maux-llvm/ctcp.bin >/dev/null
	$(TC)/bin/acx import -d $@.tmp --raw -t BIN -a 0x0800 --dir=BIN -n netprobe $(NETD_BUILD)/netprobe.bin >/dev/null
	$(TC)/bin/acx import -d $@.tmp --raw -t TXT --dir=ETC -n COMMISH.SH scripts/commish.msh >/dev/null
	$(TOOLS)/a2disk normalize $@.tmp
	mv $@.tmp $@

##@ Firmware
.PHONY: firmware
SSC_SLOT ?= 3
# A2-411: optionally infer SSC_SLOT from a machines/<name>.json profile when the
# caller did not pass SSC_SLOT explicitly (default unchanged when unset).
ifneq ($(MACHINE_PROFILE),)
ifeq ($(origin SSC_SLOT),file)
SSC_SLOT := $(or $(shell python3 scripts/machine-ssc-slot.py machines/$(MACHINE_PROFILE).json 2>/dev/null),3)
endif
endif
firmware: $(BIN)/firmware/a2mon-tcp-s$(SSC_SLOT).bin $(BIN)/firmware/a2mon-ipv4-s$(SSC_SLOT).bin $(BIN)/firmware/a2mon-top-buffered-s$(SSC_SLOT).bin $(BIN)/firmware/romcopy-stock-s$(SSC_SLOT).bin $(BIN)/firmware/a2mon-top-baud-s$(SSC_SLOT).bin $(BIN)/firmware/a2mon-top-stream-s$(SSC_SLOT).bin $(BIN)/firmware/a2mon-top-s$(SSC_SLOT).bin $(BIN)/firmware/a2mon-nmos-s$(SSC_SLOT).bin $(BIN)/firmware/romdump.sys $(BIN)/firmware/romdump-0800.bin $(BIN)/firmware/a2mon.sys $(BIN)/firmware/a2monr.bin ## Build ROM dumpers and diskless, ProDOS and resident A2MON
$(BIN)/firmware/romdump.sys: firmware/romdump/romdump.s apps/common/sys.cfg
	@mkdir -p $(@D)
	$(CL65) -t none --cpu 65SC02 -C apps/common/sys.cfg -o $@ -m $(@:.sys=.map) $<
$(BIN)/firmware/a2mon.sys: firmware/a2mon/a2mon.s apps/common/sys.cfg
	@mkdir -p $(@D)
	$(CL65) -t none --cpu 65SC02 -C apps/common/sys.cfg -o $@ -m $(@:.sys=.map) -Ln $(@:.sys=.lbl) -Wl --dbgfile,$(@:.sys=.dbg) $<
$(BIN)/firmware/a2mon-nmos-s%.bin: firmware/a2mon/a2mon.s firmware/a2mon/diskless.cfg
	@mkdir -p $(@D)
	$(CL65) -t none --cpu 6502 --asm-define DISKLESS --asm-define SLOT=$* -C firmware/a2mon/diskless.cfg -o $@ -m $(@:.bin=.map) $<
$(BIN)/firmware/a2mon-top-s%.bin: firmware/a2mon/a2mon.s firmware/a2mon/a2top.inc firmware/a2mon/diskless.cfg Makefile
	@mkdir -p $(@D)
	$(CL65) -t none --cpu 6502 --asm-define DISKLESS --asm-define DASHBOARD --asm-define STREAMCRC --asm-define SLOT=$* -C firmware/a2mon/diskless.cfg -Wl -D,__MONBASE__=0x7000 -o $@ -m $(@:.bin=.map) -Ln $(@:.bin=.lbl) $<
$(BIN)/firmware/a2mon-top-buffered-s%.bin: firmware/a2mon/a2mon.s firmware/a2mon/a2top.inc firmware/a2mon/diskless.cfg
	@mkdir -p $(@D)
	$(CL65) -t none --cpu 6502 --asm-define DISKLESS --asm-define DASHBOARD --asm-define SLOT=$* -C firmware/a2mon/diskless.cfg -Wl -D,__MONBASE__=0x9000 -o $@ $<
$(BIN)/firmware/a2mon-top-stream-s%.bin: firmware/a2mon/a2mon.s firmware/a2mon/a2top.inc firmware/a2mon/diskless.cfg
	@mkdir -p $(@D)
	$(CL65) -t none --cpu 6502 --asm-define DISKLESS --asm-define DASHBOARD --asm-define STREAMCRC --asm-define SLOT=$* -C firmware/a2mon/diskless.cfg -Wl -D,__MONBASE__=0x9000 -o $@ -m $(@:.bin=.map) $<
$(BIN)/firmware/a2mon-top-baud-s%.bin: firmware/a2mon/a2mon.s firmware/a2mon/a2top.inc firmware/a2mon/baud.inc firmware/a2mon/diskless.cfg
	@mkdir -p $(@D)
	$(CL65) -t none --cpu 6502 --asm-define DISKLESS --asm-define DASHBOARD --asm-define STREAMCRC --asm-define BAUD_SWITCH --asm-define SLOT=$* -C firmware/a2mon/diskless.cfg -Wl -D,__MONBASE__=0x9000 -o $@ -m $(@:.bin=.map) -Ln $(@:.bin=.lbl) $<
$(BIN)/firmware/a2mon-ipv4-s%.bin: firmware/a2mon/a2mon.s firmware/a2mon/a2top.inc firmware/a2mon/baud.inc firmware/a2mon/net.inc firmware/net/ipv4.inc firmware/a2mon/diskless.cfg
	@mkdir -p $(@D)
	$(CL65) -t none --cpu 6502 --asm-define DISKLESS --asm-define DASHBOARD --asm-define STREAMCRC --asm-define BAUD_SWITCH --asm-define NATIVE_IPV4 --asm-define SLOT=$* -C firmware/a2mon/diskless.cfg -Wl -D,__MONBASE__=0x9000 -o $@ -m $(@:.bin=.map) -Ln $(@:.bin=.lbl) $<
TCP_SOURCES = firmware/a2mon/a2mon.s firmware/a2mon/a2top.inc firmware/a2mon/baud.inc firmware/a2mon/net.inc firmware/a2mon/http.inc firmware/a2mon/datagram.inc firmware/net/ipv4.inc firmware/net/tcp.inc firmware/net/tcp-replay.inc firmware/a2mon/diskless.cfg
TCP_FLAGS = -t none --cpu 6502 --asm-define DISKLESS --asm-define DASHBOARD --asm-define STREAMCRC --asm-define BAUD_SWITCH --asm-define NATIVE_IPV4 --asm-define NATIVE_TCP --asm-define SLOT=$* -C firmware/a2mon/diskless.cfg
TCP_LAYOUT = -Wl -D,__MONBASE__=0x8400,-D,__MONSIZE__=0x3000
$(BIN)/firmware/a2mon-tcp-s%.bin: $(TCP_SOURCES) Makefile
	@mkdir -p $(@D)
	$(CL65) $(TCP_FLAGS) $(TCP_LAYOUT) --asm-define FAST_INET_SUM -o $@ -m $(@:.bin=.map) -Ln $(@:.bin=.lbl) $<
$(BIN)/firmware/a2mon-tcp-reference-s%.bin: $(TCP_SOURCES) Makefile
	@mkdir -p $(@D)
	$(CL65) $(TCP_FLAGS) $(TCP_LAYOUT) -o $@ -m $(@:.bin=.map) -Ln $(@:.bin=.lbl) $<
SSC_NET_IMAGE := $(BIN)/firmware/a2mon-ssc-net-s$(SSC_SLOT).bin
$(BIN)/firmware/a2mon-ssc-net-s%.bin: $(TCP_SOURCES) firmware/a2mon/hs.inc firmware/zcodec/zx02b.s Makefile
	@mkdir -p $(@D)
	$(CL65) $(TCP_FLAGS) -Wl -D,__MONBASE__=0x8100,-D,__MONSIZE__=0x3E00 --asm-define FAST_INET_SUM --asm-define HIGHSPEED -o $@ -m $(@:.bin=.map) -Ln $(@:.bin=.lbl) $<
firmware: $(SSC_NET_IMAGE)
SSC_STREAM_IMAGE := $(BIN)/firmware/a2mon-ssc-streams-s$(SSC_SLOT).bin
$(BIN)/firmware/a2mon-ssc-streams-s%.bin: $(TCP_SOURCES) firmware/a2mon/hs.inc firmware/net/stream-bench.inc Makefile
	@mkdir -p $(@D)
	$(CL65) $(TCP_FLAGS) -Wl -D,__MONBASE__=0x8100,-D,__MONSIZE__=0x3E00 --asm-define FAST_INET_SUM --asm-define HIGHSPEED --asm-define TCP_STREAM -o $@ -m $(@:.bin=.map) -Ln $(@:.bin=.lbl) $<
.PHONY: stream-firmware packet-adapter-test
stream-firmware: $(SSC_STREAM_IMAGE) ## Build and check the isolated native TCP stream benchmark monitor
	python3 scripts/check-ssc-native-layout.py $(SSC_STREAM_IMAGE)
# A2-446: the stream firmware is part of the standard 11-image *-s2.bin set
# checked by scripts/test-physical-slot-guards.sh. A separate prerequisite
# line keeps the shared firmware and emulator-test rules untouched, and
# stream-firmware remains standalone.
firmware: $(SSC_STREAM_IMAGE)
emulator-test: $(BIN)/firmware/a2mon-ssc-streams-s3.bin
$(BIN)/firmware/packet-adapter-test: firmware/net/packet-adapter-test.s firmware/net/packet-adapter.s firmware/net/ipv4.inc firmware/net/tcp.inc firmware/net/tcp-replay.inc firmware/net/stream-bench.inc
	@mkdir -p $(@D)
	$(CL65) --obj-path $(@D) -t sim6502 --cpu 6502 -o $@ -m $@.map $(word 1,$^) $(word 2,$^)
packet-adapter-test: $(BIN)/firmware/packet-adapter-test ## Verify the standalone raw IP and TCP adapter in sim65
	$(SIM65) $<
.PHONY: ssc-net-layout
ssc-net-layout: $(SSC_NET_IMAGE) ## Verify the combined physical RAM and zero-page ownership map
	python3 scripts/check-ssc-native-layout.py $(SSC_NET_IMAGE)
emulator-test: ssc-net-layout
# A2MONR is relocated by whole pages at install: link at $9300 and $9400,
# derive the table (cmd/a2reloc), then link the final image with it.
A2MONR_CL = $(CL65) -t none --cpu 65SC02 --asm-define RESIDENT -C firmware/a2mon/res.cfg --asm-include-dir $(BIN)/firmware
$(BIN)/firmware/a2monr.bin: firmware/a2mon/a2mon.s firmware/a2mon/res.cfg $(TOOLS)/a2reloc
	@mkdir -p $(@D)
	$(TOOLS)/a2reloc -max 256 -empty -o $(BIN)/firmware/a2monr-reloc.inc
	$(A2MONR_CL) -o $(@:.bin=-a.bin) $<
	$(A2MONR_CL) -Wl -D,__RESBASE__=0x9400 -o $(@:.bin=-b.bin) $<
	$(TOOLS)/a2reloc -max 256 -a $(@:.bin=-a.bin) -b $(@:.bin=-b.bin) -o $(BIN)/firmware/a2monr-reloc.inc
	$(A2MONR_CL) -o $@ -m $(@:.bin=.map) $<
$(BIN)/firmware/romcopy-stock-s%.bin: firmware/romdump/stock.s firmware/a2mon/diskless.cfg
	@mkdir -p $(@D)
	$(CL65) -t none --cpu 6502 --asm-define SLOT=$* -C firmware/a2mon/diskless.cfg -Wl -D,__MONBASE__=0x5A00 -o $@ $<
$(BIN)/firmware/romdump-0800.bin: firmware/romdump/romdump.s firmware/romdump/mon.cfg
	@mkdir -p $(@D)
	$(CL65) -t none --cpu 65SC02 -C firmware/romdump/mon.cfg -o $@ -m $(@:.bin=.map) $<
# EXPERIMENTAL high-speed SSC monitor (docs/research/ssc-115200.md): the
# baud-capable $9000 build plus hs.inc. Separate prerequisite lines keep
# the shared firmware and emulator-test rules untouched.
HS_IMAGE := $(BIN)/firmware/a2mon-top-hs-s$(SSC_SLOT).bin
$(BIN)/firmware/a2mon-top-hs-s%.bin: firmware/a2mon/a2mon.s firmware/a2mon/a2top.inc firmware/a2mon/baud.inc firmware/a2mon/hs.inc firmware/a2mon/diskless.cfg
	@mkdir -p $(@D)
	$(CL65) -t none --cpu 6502 --asm-define DISKLESS --asm-define DASHBOARD --asm-define STREAMCRC --asm-define BAUD_SWITCH --asm-define HIGHSPEED --asm-define SLOT=$* -C firmware/a2mon/diskless.cfg -Wl -D,__MONBASE__=0x9000 -Wl -D,__MONSIZE__=0x2200 -o $@ -m $(@:.bin=.map) -Ln $(@:.bin=.lbl) $<
firmware: $(HS_IMAGE)
emulator-test: $(BIN)/firmware/a2mon-top-hs-s3.bin $(TOOLS)/a2hs
.PHONY: hs-guard hs-profile
hs-guard: $(BIN)/firmware/a2mon-nmos-s3.bin $(BIN)/firmware/a2mon-top-s3.bin $(BIN)/firmware/a2mon-top-baud-s3.bin ## Check the recovery, dashboard and 19200 images are byte-identical to their qualified builds
	cd $(BIN)/firmware && sha256sum -c $(ROOT)/firmware/a2mon/qualified-s3.sha256
hs-profile: $(BIN)/firmware/a2mon-top-hs-s3.bin $(TOOLS)/a2prof ## Cycle-profile the experimental high-speed engine in NMOS MAME
	scripts/profile-hs.sh

##@ Graphics (ii-pix)
.PHONY: iipix-demo
IIPIX_PY := $(TC)/iipix-venv/bin/python
IIPIX_SRC := $(ROOT)/toolchains/.src/ii-pix
iipix-demo: $(DISKS)/dhrview.po ## Convert a generated test image with ii-pix and package a DHGR viewer
$(BUILD)/iipix/gradient.png:
	@mkdir -p $(@D)
	$(IIPIX_PY) -I scripts/gen-test-image.py $@
$(BUILD)/iipix/IMAGE.DHR: $(BUILD)/iipix/gradient.png
	@test -f $(IIPIX_SRC)/data/rgb24_to_cam16ucs.npy || (cd $(IIPIX_SRC) && $(IIPIX_PY) precompute_conversion.py)
	cd $(IIPIX_SRC) && $(IIPIX_PY) convert.py dhr --no-show-output $< $(@D)/gradient.dhr
	cp $(@D)/gradient.dhr $@
$(BIN)/asm/dhrview.sys: apps/video/dhrview.s $(BUILD)/iipix/IMAGE.DHR $(ASM_INC)
	@mkdir -p $(@D)
	$(CL65) -t none --cpu 65SC02 -C apps/common/sys.cfg --bin-include-dir $(BUILD)/iipix -o $@ -m $(@:.sys=.map) $<
$(DISKS)/dhrview.po: $(BIN)/asm/dhrview.sys $(TOOLS)/a2disk ; $(MKDISK) -o $@ -n DHRVIEW -s 140K sys:$<:DHRVIEW.SYSTEM

##@ Disk images
.PHONY: disk disks
TEST_DISKS := hello-asm hello-cc65 hello-llvm bench-cc65 bench-llvm text80 hgr dhgr romdump a2mon a2monr a2monr-reloc bankprobe ramtest proftest
disk: disks ## Build bootable ProDOS test images (one autostart program each) + DEV image
disks: $(foreach d,$(TEST_DISKS),$(DISKS)/$(d).po) $(DISKS)/dev.po $(DISKS)/a2osx.po $(DISKS)/maux-ports.po $(DISKS)/maux-pool.po
MKDISK := scripts/mkdisk.sh
$(DISKS)/hello-asm.po: $(BIN)/asm/hello.sys $(TOOLS)/a2disk ; $(MKDISK) -o $@ -n HELLO.ASM -s 140K sys:$<:HELLO.SYSTEM
$(DISKS)/text80.po: $(BIN)/asm/text80.sys $(TOOLS)/a2disk ; $(MKDISK) -o $@ -n TEXT80 -s 140K sys:$<:TEXT80.SYSTEM
$(DISKS)/hgr.po: $(BIN)/asm/hgr.sys $(TOOLS)/a2disk ; $(MKDISK) -o $@ -n HGR -s 140K sys:$<:HGR.SYSTEM
$(DISKS)/bankprobe.po: $(BIN)/asm/bankprobe.sys $(TOOLS)/a2disk ; $(MKDISK) -o $@ -n BANKPROBE -s 140K sys:$<:PROBE.SYSTEM
$(DISKS)/ramtest.po: $(BIN)/asm/ramtest.sys $(TOOLS)/a2disk ; $(MKDISK) -o $@ -n RAMTEST -s 140K sys:$<:RAMTEST.SYSTEM
$(DISKS)/proftest.po: $(BIN)/asm/proftest.sys $(TOOLS)/a2disk ; $(MKDISK) -o $@ -n PROFTEST -s 140K sys:$<:PROFTEST.SYSTEM
$(DISKS)/dhgr.po: $(BIN)/asm/dhgr.sys $(TOOLS)/a2disk ; $(MKDISK) -o $@ -n DHGR -s 140K sys:$<:DHGR.SYSTEM
$(DISKS)/a2mon.po: $(BIN)/firmware/a2mon.sys $(TOOLS)/a2disk ; $(MKDISK) -o $@ -n A2MON -s 140K sys:$<:A2MON.SYSTEM
# Resident monitor demo: BASIC.SYSTEM boots STARTUP, which BRUNs A2MONR and
# then loops; the host inspects and steers it over the serial link.
$(DISKS)/a2monr.po: $(BIN)/firmware/a2monr.bin apps/a2mon/startup.bas $(TOOLS)/a2disk
	$(MKDISK) -o $@ -n A2MONR -s 140K --basic bin:$<:A2MONR:0x4000 bas:apps/a2mon/startup.bas:STARTUP
$(DISKS)/a2monr-reloc.po: $(BIN)/firmware/a2monr.bin apps/a2mon/startup-reloc.bas $(TOOLS)/a2disk
	$(MKDISK) -o $@ -n A2MONR -s 140K --basic bin:$<:A2MONR:0x4000 bas:apps/a2mon/startup-reloc.bas:STARTUP
$(DISKS)/romdump.po: $(BIN)/firmware/romdump.sys $(TOOLS)/a2disk ; $(MKDISK) -o $@ -n ROMDUMP -s 140K sys:$<:ROMDUMP.SYSTEM
$(DISKS)/hello-cc65.po: $(BIN)/cc65/hello.as $(TOOLS)/a2disk ; $(MKDISK) -o $@ -n HELLO.CC65 -s 140K as:$<:HELLO.SYSTEM
$(DISKS)/bench-cc65.po: $(BIN)/cc65/bench.as $(TOOLS)/a2disk ; $(MKDISK) -o $@ -n BENCH.CC65 -s 140K as:$<:BENCH.SYSTEM
$(DISKS)/hello-llvm.po: $(BIN)/llvm/hello.sys $(TOOLS)/a2disk ; $(MKDISK) -o $@ -n HELLO.LLVM -s 140K sys:$<:HELLO.SYSTEM
$(DISKS)/bench-llvm.po: $(BIN)/llvm/bench.sys $(TOOLS)/a2disk ; $(MKDISK) -o $@ -n BENCH.LLVM -s 140K sys:$<:BENCH.SYSTEM
# Third-party OS images padded from 65,535 to 65,536 blocks (MAME a2sd rejects 65,535).
$(DISKS)/a2osx.po: third_party/cache/A2osX-STABLE.32MB.po
	@mkdir -p $(@D)
	cp $< $@ && head -c 512 /dev/zero >> $@
# DEV: 4 MiB volume with every program, BASIC.SYSTEM first so it boots to
# the Applesoft prompt (run with -NAME).
$(DISKS)/dev.po: asm cc65 llvm $(TOOLS)/a2disk
	$(MKDISK) -o $@ -n A2LAB.DEV -s 4M --basic \
	  sys:$(BIN)/asm/hello.sys:HELLO.ASM sys:$(BIN)/asm/text80.sys:TEXT80 \
	  sys:$(BIN)/asm/hgr.sys:HGR sys:$(BIN)/asm/dhgr.sys:DHGR \
	  as:$(BIN)/cc65/hello.as:HELLO.CC65 as:$(BIN)/cc65/bench.as:BENCH.CC65 \
	  sys:$(BIN)/llvm/hello.sys:HELLO.LLVM sys:$(BIN)/llvm/bench.sys:BENCH.LLVM

##@ Test
.PHONY: test test-go test-sim emulator emulator-test bench-report
test: test-go test-sim packet-adapter-test ## Unit + simulator tests (no ROMs, no hardware)
test-go: ## Go unit tests
	$(GO) test ./...
test-sim: sims host $(TOOLS)/a2test ## Run benchmarks in sim65/mos-sim, check vs host oracle
	$(TOOLS)/a2test sim -report $(REPORTS)/sim.json

emulator: disks ## Boot the DEV image in MAME headless; screenshot in build/emu/dev/
	scripts/emu-run.sh -i $(DISKS)/dev.po -o $(BUILD)/emu/dev -f 240
	@sed '/^ *$$/d' $(BUILD)/emu/dev/screen.txt

.PHONY: a2top-profile
a2top-profile: $(BIN)/firmware/a2mon-top-s3.bin $(TOOLS)/a2prof ## Profile the stock NMOS dashboard in MAME
	scripts/profile-a2top.sh


.PHONY: a2top-profile-baud
a2top-profile-baud: $(BIN)/firmware/a2mon-top-baud-s3.bin $(TOOLS)/a2prof ## Profile the optional 19200-capable screen renderer in NMOS MAME
	scripts/profile-a2top.sh baud

.PHONY: ipv4-profile
ipv4-profile: $(BIN)/firmware/a2mon-ipv4-s3.bin $(TOOLS)/a2prof ## Profile native IPv4 processing and dashboard in NMOS MAME
	scripts/profile-ipv4.sh
	scripts/profile-a2top.sh ipv4

.PHONY: native-wire-profile
native-wire-profile: $(BIN)/firmware/a2mon-ipv4-s3.bin $(BIN)/firmware/a2mon-tcp-s3.bin $(BIN)/firmware/a2mon-tcp-reference-s3.bin $(TOOLS)/a2prof ## Measure native packet and serial paths in NMOS MAME
	scripts/profile-native-wire.sh ipv4
	scripts/profile-native-wire.sh tcp-reference
	scripts/profile-native-wire.sh tcp
	scripts/profile-ipv4.sh tcp-reference
	scripts/profile-ipv4.sh tcp
	scripts/profile-tcp-core.sh tcp-reference
	scripts/profile-tcp-core.sh tcp
	scripts/profile-a2top.sh tcp

emulator-test: disks $(BIN)/firmware/a2mon-tcp-s3.bin $(BIN)/firmware/a2mon-ipv4-s3.bin $(BIN)/firmware/romcopy-stock-s3.bin $(BIN)/firmware/a2mon-top-baud-s3.bin $(BIN)/firmware/a2mon-top-stream-s3.bin $(BIN)/firmware/a2mon-top-s3.bin $(BIN)/firmware/a2mon-nmos-s3.bin $(TOOLS)/a2test $(TOOLS)/a2romdump $(TOOLS)/a2mon $(TOOLS)/a2pcap $(TOOLS)/a2netgw ## Boot every test image in MAME, check mailbox/screen (needs ROMs)
	$(TOOLS)/a2test emu -report $(REPORTS)/emulator.json

.PHONY: netbench-check
netbench-check: $(DISKS)/maux-pool.po $(TOOLS)/a2test ## Check the one-credit TCP and scheduler performance baseline in MAME
	$(TOOLS)/a2test netbench -report $(REPORTS)/netbench.json
	$(TOOLS)/a2test netbench-check -json $(REPORTS)/netbench.json

bench-report: test-sim emulator-test ## Combined size/cycles/stack report -> build/reports/bench.md
	$(TOOLS)/a2test report -out $(REPORTS)/bench.md

##@ Profiling (MAME debugger trace -> emulated-cycle profiles; docs/profiling.md)
.PHONY: profile coverage benchmark benchmark-check benchmark-baseline profile-diff
PROG ?= proftest
PROFILE_FLAGS = -only $(PROG) $(if $(START),-start $(START)) $(if $(STOP),-stop $(STOP)) $(if $(MEM),-mem $(MEM))
profile: disks $(TOOLS)/a2test ## Profile one program: PROG=name [START=boot|entry|mark|mark:N] [STOP=done|end|mark:N] [MEM=io|zp|all]; ZP ranking: MEM=io + a2prof -folded + scripts/a2zp-advisor.py --profile (docs/profiling.md)
	$(TOOLS)/a2test profile $(PROFILE_FLAGS)

coverage: disks $(TOOLS)/a2test ## Code coverage of one program (PROG=name), from its profile
	$(TOOLS)/a2test profile -coverage $(PROFILE_FLAGS)

benchmark: disks host $(TOOLS)/a2test ## asm vs cc65 vs LLVM-MOS: cycles/insns/stack/size/correctness -> build/reports/benchmark.{json,md}
	$(TOOLS)/a2test benchmark

packages: ports maux-unix $(DISKS)/maux-pool.po $(TOOLS)/a2pkg ## Package manifests + index for native programs (packages.json -> build/pkg)
	$(TOOLS)/a2pkg build
compat: ports maux-unix $(TOOLS)/a2test ## Regenerate docs/compat-matrix.md from the maux image and the difftest reports
	$(TOOLS)/a2test compat
difftest: ports maux-unix $(TOOLS)/a2test ## Native maux commands vs Linux, every tests/diff/*.json suite (docs/difftest.md)
	@rc=0; for s in tests/diff/*.json; do $(TOOLS)/a2test difftest -spec $$s || rc=1; done; exit $$rc
.PHONY: unix-accept
unix-accept: maux-unix $(TOOLS)/a2test ## End-to-end native Unix acceptance suite in MAME (tests/unix/acceptance.json)
	$(TOOLS)/a2test unix-accept -spec tests/unix/acceptance.json -shell msh -image build/disks/maux-unix.po
shabench: ## SHA-256 compression: cycles/block for each variant x compiler (apps/bench/sha)
	scripts/shabench.sh
benchmark-check: benchmark ## CI gate: compare with benchmarks/baseline.json under benchmarks/thresholds.json (+ shabench)
	$(TOOLS)/a2test bench-diff
	scripts/shabench.sh --check

benchmark-baseline: benchmark ## Accept the current results as benchmarks/baseline.json
	cp $(REPORTS)/benchmark.json benchmarks/baseline.json

profile-diff: $(TOOLS)/a2prof ## Compare two profile summaries: BASE=a/summary.json NEW=b/summary.json [THRESHOLDS=t.json]
	$(TOOLS)/a2prof diff -base $(BASE) -new $(NEW) $(if $(THRESHOLDS),-thresholds $(THRESHOLDS))

##@ Network storage
.PHONY: tnfs-start tnfs-stop tnfs-test publish
tnfs-start: ## Start tnfsd (read-only, 127.0.0.1:16384 by default) serving build/tnfs-root
	scripts/tnfs.sh start
tnfs-stop: ## Stop tnfsd
	scripts/tnfs.sh stop
tnfs-test: $(TOOLS)/a2test ## Serve a test image over TNFS and fetch it back with a Go TNFS client
	scripts/tnfs.sh test
publish: disks $(TOOLS)/a2test ## Publish immutable, checksummed images into build/tnfs-root
	$(TOOLS)/a2test publish -root $(BUILD)/tnfs-root $(DISKS)/*.po

##@ Hardware / future
.PHONY: deploy deploy-dry hardware-test
DEPLOY_IMAGE ?= $(DISKS)/dev.po
# A2-491: derive the deploy slot defaults from machines/<name>.json when
# MACHINE_PROFILE is set (same enum as the firmware SSC_SLOT inference);
# explicit -hostslot/-deviceslot still win. Unset keeps the built-in defaults.
DEPLOY_PROFILE ?= $(if $(MACHINE_PROFILE),-profile machines/$(MACHINE_PROFILE).json,)
deploy: disks $(TOOLS)/a2deploy ## [HW] Publish + TNFS pre-flight + mount on a FujiNet (FUJINET_URL, TNFS_BIND required)
	@test -n "$(FUJINET_URL)" -a -n "$(TNFS_BIND)" || { echo "deploy: set FUJINET_URL=http://<fujinet> and TNFS_BIND=<this host's LAN ip>, then make tnfs-start" >&2; exit 2; }
	$(TOOLS)/a2deploy -fujinet $(FUJINET_URL) -tnfs $(TNFS_BIND):$${TNFS_PORT:-16384} -root $(BUILD)/tnfs-root $(DEPLOY_PROFILE) $(DEPLOY_IMAGE)
deploy-dry: disks $(TOOLS)/a2deploy ## Publish + TNFS pre-flight against the local tnfsd (no FujiNet contacted)
	$(TOOLS)/a2deploy -dry-run -tnfs $${TNFS_BIND:-127.0.0.1}:$${TNFS_PORT:-16384} -root $(BUILD)/tnfs-root $(DEPLOY_PROFILE) $(DEPLOY_IMAGE)
hardware-test: ## [HW][FUTURE] Run the test images on the physical IIe
	@echo "hardware-test: requires the physical IIe + SSC/FujiNet; see docs/hardware/" >&2; exit 2

##@ MCP
.PHONY: mcp
mcp: $(TOOLS)/apple2-mcp ## Build the apple2-mcp server (stdio)
	@echo "built $(TOOLS)/apple2-mcp -- see mcp/README.md for client configuration"


# A2-4285: native 280x192 dual-page HGR presentation layer (woz_hgr.h),
# deterministic verification pattern and CPU-reference WozGL wireframe.
# Additive userland-only target: no wozcube.c / wozcube_fpga.h / firmware /
# kernel edits (keeps PR #210/#211 and Option-C PR2/PR3 conflict-free).
$(BIN)/maux-llvm/hgrtest.bin: apps/maux/hgrtest.c apps/maux/woz_hgr.h apps/maux/wozcube_geom.h apps/maux/wozgl.h firmware/wpu-runtime/include/wpu_geom_ref.h $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -ffunction-sections -fdata-sections -Ifirmware/wpu-runtime/include -Wl,-Map=$(@:.bin=.map) -o $@ $<

# A2-4331: single-page 560x192 mono / 140x192 16-colour native DHGR reference
# layer (woz_dhgr.h) and rotating cube/torus32 harness (dhgrdemo.c).
$(BIN)/maux-llvm/dhgrdemo.bin: apps/maux/dhgrdemo.c apps/maux/woz_dhgr.h firmware/wpu-runtime/include/wpu_geom_ref.h $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)
	@mkdir -p $(@D)
	MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz -ffunction-sections -fdata-sections -Wl,-Map=$(@:.bin=.map) -o $@ $<

##@ Housekeeping
.PHONY: clean distclean
clean: ## Remove build outputs
	rm -rf $(BUILD)
distclean: clean ## Also remove installed toolchains and caches (not roms/)
	rm -rf toolchains/.install toolchains/.cache toolchains/.src third_party/cache
