# tools/Makefile -- HOST build + self-test for the lab dev tools staged here
# (see README.md).  Nothing in this directory is compiled into the guest:
# these are HOST utilities.
#
#   make            build a2emu65 (default)
#   make test       build, then run tools/test-local-tools.py (full self-test)
#   make clean      remove built binaries and objects
#
# The build is deterministic: no debug info, a fixed random seed, duplicate
# warnings off, the absolute source directory mapped to the relative prefix
# `tools`, and a fixed locale in all self-test invocations.  `make test`
# asserts that two clean builds from different directories are byte-identical.

CC      ?= cc
CFLAGS  ?= -O2 -g0 -std=gnu99 -Wall -Wextra \
           -frandom-seed=a2emu65 \
           -ffile-prefix-map=$(CURDIR)=tools
LDLIBS  ?= -lz

# vrEmu6502.c at -O2 trips GCC's -Wmaybe-uninitialized on the vendored
# vr6502->flags field (GCC 15.2 false positive).  Keep the vendor source
# byte-identical to upstream and scope the suppression to that object only;
# a2emu65.c itself is held to -Wall -Wextra with zero warnings.
VENDOR_FLAGS := -Wno-maybe-uninitialized

ALL := a2emu65
OBJ := a2emu65.o vrEmu6502.o

all: $(ALL)

a2emu65: $(OBJ)
	$(CC) $(CFLAGS) -o $@ $(OBJ) $(LDLIBS)

a2emu65.o: a2emu65.c vendor/vrEmu6502/src/vrEmu6502.h
	$(CC) $(CFLAGS) -c -o $@ a2emu65.c

vrEmu6502.o: vendor/vrEmu6502/src/vrEmu6502.c vendor/vrEmu6502/src/vrEmu6502.h
	$(CC) $(CFLAGS) $(VENDOR_FLAGS) -c -o $@ vendor/vrEmu6502/src/vrEmu6502.c

test: a2emu65
	python3 test-local-tools.py
	python3 test-a2stack.py
	python3 test-a2tnfs.py
	python3 test-a2forth.py
	python3 test-a2flash-w5500-regressions.py

clean:
	rm -f $(ALL) $(OBJ)

.PHONY: all test clean
