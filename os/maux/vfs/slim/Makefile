# Slim Minix v2 VFS prototype builds (A2-1113). Opt-in only: nothing in
# the default b59/ws.hdv build references this directory.
#
#   make -C os/maux/vfs/slim ro      # RO-only, LLVM-MOS -Oz (default)
#   make -C os/maux/vfs/slim rw      # RO+RW, LLVM-MOS -Oz
#   make -C os/maux/vfs/slim ro OPT=Os
#   make -C os/maux/vfs/slim size    # RO+RW Oz sizes vs the 13,081 B budget
#
# Requires toolchains/.install (repo-root symlink or real install) with
# llvm-mos-repaired. MX_CACHE_SLOTS=1: one cached 1 KiB zone.
ROOT := ../../../..
LLVM := $(ROOT)/toolchains/.install/llvm-mos-repaired/bin
CLIB := $(ROOT)/toolchains/.install/llvm-mos-repaired/mos-platform/common/lib
CC := $(LLVM)/mos-common-clang
SIZE := $(LLVM)/llvm-size
OPT ?= Oz
OUT := build
CFLAGS := -mcpu=mos65c02 -$(OPT) -nostartfiles -ffunction-sections -fdata-sections \
	-DMX_CACHE_SLOTS=1 -I.. -I. -T slim.ld -L $(CLIB) -Wl,--gc-sections
CORE_RO := main.c slim_vfs.c slim_ro.c
CORE_RW := $(CORE_RO) slim_rw.c

all: ro rw

$(OUT):
	mkdir -p $(OUT)

ro: $(OUT)/slim-ro-$(OPT).elf
rw: $(OUT)/slim-rw-$(OPT).elf

$(OUT)/slim-ro-$(OPT).elf: $(CORE_RO) slim_vfs.h slim.ld | $(OUT)
	$(CC) $(CFLAGS) -DSLIM_RO_ONLY -o $@ $(CORE_RO) -lc

$(OUT)/slim-rw-$(OPT).elf: $(CORE_RW) slim_vfs.h slim.ld | $(OUT)
	$(CC) $(CFLAGS) -o $@ $(CORE_RW) -lc

size: ro rw
	@$(SIZE) -A $(OUT)/slim-ro-$(OPT).elf $(OUT)/slim-rw-$(OPT).elf | awk \
	  '/\.text/{t+=$$2} /\.rodata/{r+=$$2} /\.bss/{b+=$$2} /\.data/{d+=$$2} /\.noinit/{n+=$$2} \
	   /slim-(ro|rw)/{if(name!="")printf "%s text=%d rodata=%d data=%d bss=%d noinit=%d sum=%d\n",name,t,r,d,b,n,t+r+d+b+n; name=$$1; t=r=d=b=n=0} \
	   END{printf "%s text=%d rodata=%d data=%d bss=%d noinit=%d sum=%d\n",name,t,r,d,b,n,t+r+d+b+n}'

clean:
	rm -rf $(OUT)

.PHONY: all ro rw size clean
