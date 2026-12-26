UNAME := $(shell uname)
CFLAGS ?= -O2
override CFLAGS += -std=gnu11 -Wall -Wextra -Wno-unknown-pragmas -fPIC -fvisibility=hidden
B := build

ifeq ($(UNAME),Darwin)
# One architecture per file: Double Commander does not accept universal ones as plugins.
ARCH ?= $(shell uname -m)
override CFLAGS += -arch $(ARCH) -mmacosx-version-min=10.13
SHARED := -dynamiclib
FRAMEWORKS := -framework CoreFoundation -framework NetFS
else
override CFLAGS += -D_GNU_SOURCE
SHARED := -shared -lpthread
endif

SRC := src/smbfast.c src/dirlist.c src/mount.c
HDR := src/wfx.h src/dirlist.h src/mount.h

all: $(B)/smbfast.wfx $(B)/smbbench

$(B)/smbfast.wfx: $(SRC) $(HDR)
	@mkdir -p $(B)
	$(CC) $(CFLAGS) $(SHARED) -o $@ $(SRC) $(FRAMEWORKS)

$(B)/smbbench: tools/smbbench.c src/dirlist.c $(HDR)
	@mkdir -p $(B)
	$(CC) $(CFLAGS) -Isrc -o $@ tools/smbbench.c src/dirlist.c $(FRAMEWORKS)

# The plugin with fake mounts, and a small host which loads it.
$(B)/smbfast_test.wfx: $(SRC) $(HDR)
	@mkdir -p $(B)
	$(CC) $(CFLAGS) -g -DWFX_TESTING $(SHARED) -o $@ $(SRC) $(FRAMEWORKS)

$(B)/test_plugin: tests/test_plugin.c src/wfx.h
	@mkdir -p $(B)
	$(CC) $(CFLAGS) -g -Isrc -o $@ tests/test_plugin.c -ldl

test: $(B)/smbfast_test.wfx $(B)/test_plugin
	$(B)/test_plugin $(B)/smbfast_test.wfx

clean:
	rm -rf $(B)

.PHONY: all test clean
