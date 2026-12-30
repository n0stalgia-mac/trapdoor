# Trapdoor — host tests and Retro68 68k / PowerPC builds.

RETRO68 ?= /Users/tycho/opt/Retro68-build/toolchain
NILLIB ?= /Users/tycho/work/nillib
HOST_CC ?= cc
HOST_CFLAGS ?= -std=c99 -Wall -Wextra -O2 -Isrc -I$(NILLIB)/include -D_DARWIN_C_SOURCE

.PHONY: all test 68k ppc clean

all: test 68k ppc

test: tests/test_host
	./tests/test_host
	python3 host/trapdoor_client.py --self-test
	python3 host/trapdoor_mcp.py --self-test

tests/test_host: tests/test_host.c src/td_session.c src/td_keys.c src/td_session.h src/td_keys.h \
		$(NILLIB)/src/td1/td1.c $(NILLIB)/src/packbits/packbits.c \
		$(NILLIB)/src/samp/nl_samp.c $(NILLIB)/src/mbin/nl_mbin.c \
		$(NILLIB)/src/text/nl_match.c $(NILLIB)/src/rsrcfork/nl_rmap.c \
		$(NILLIB)/include/nillib/td1.h $(NILLIB)/include/nillib/packbits.h \
		$(NILLIB)/include/nillib/nl_samp.h $(NILLIB)/include/nillib/nl_mbin.h \
		$(NILLIB)/include/nillib/nl_match.h $(NILLIB)/include/nillib/nl_rmap.h
	$(HOST_CC) $(HOST_CFLAGS) -o $@ tests/test_host.c src/td_session.c src/td_keys.c \
		$(NILLIB)/src/td1/td1.c $(NILLIB)/src/packbits/packbits.c \
		$(NILLIB)/src/samp/nl_samp.c $(NILLIB)/src/mbin/nl_mbin.c \
		$(NILLIB)/src/text/nl_match.c $(NILLIB)/src/rsrcfork/nl_rmap.c

68k:
	cmake -S . -B build-68k -DNILLIB="$(NILLIB)" -DCMAKE_TOOLCHAIN_FILE=$(RETRO68)/m68k-apple-macos/cmake/retro68.toolchain.cmake
	cmake --build build-68k
	mkdir -p dist
	cp build-68k/Trapdoor.bin dist/Trapdoor-68k.bin
	cp build-68k/Trapdoor.dsk dist/Trapdoor-68k.dsk

ppc:
	cmake -S . -B build-ppc -DNILLIB="$(NILLIB)" -DCMAKE_TOOLCHAIN_FILE=$(RETRO68)/powerpc-apple-macos/cmake/retroppc.toolchain.cmake
	cmake --build build-ppc
	mkdir -p dist
	cp build-ppc/Trapdoor.bin dist/Trapdoor-PPC.bin
	cp build-ppc/Trapdoor.dsk dist/Trapdoor-PPC.dsk

clean:
	rm -rf build-68k build-ppc dist tests/test_host
