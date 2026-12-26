BASEDIR := ..
include ../common.mk

CC := clang
LD := ld.lld
AR := llvm-ar

BASE_CFLAGS := -target $(ARCH)-elf -std=c23 -masm=intel -Wall -Wextra -O2
BASE_CFLAGS += -fPIE -MMD -MP

CFLAGS := $(BASE_CFLAGS) -ffreestanding -fno-stack-protector -mgeneral-regs-only

LIBC_INC := -nostdlibinc -isystem libc/include
SSP := -fstack-protector-strong
LIBC_CFLAGS := $(BASE_CFLAGS) $(LIBC_INC) -Ilibc/src/internal -ffreestanding
LIBC_CFLAGS += $(SSP)
APP_CFLAGS := $(BASE_CFLAGS) $(LIBC_INC) $(SSP)

LDFLAGS := -T user.ld -static -nostdlib

ROOT := $(BINDIR)/root
TARGET := $(BINDIR)/initramfs.cpio

DISKROOT := $(BINDIR)/diskroot
ROOTFS := $(BINDIR)/rootfs.ext2
MKFS := /usr/sbin/mkfs.ext2
DEBUGFS := /usr/sbin/debugfs
ROOTFS_SIZE = 32M
ROOTFS_BLOCK = 1024

LIB_OBJS := lib/crt0.o lib/ulib.o
PROGS :=
LIBC_PROGS := hello thr uni tac pf num std when tick lim walk sel pat lk users pw wio conv msg fp mt sf sysi odd
LIBC_PROGS += run rnd bsd
LIBC_PROGS += sh init reboot getty login who logname passwd su newgrp runas cat id tee mkdir rmdir sync \
			  link mkfifo ln readlink basename dirname pathchk touch ls cp mv rm chmod chown du df \
			  wc head tail cut paste fold expand nl tr uniq comm join tsort cmp csplit expr \
			  od strings sum cksum asa uuencode uudecode
SETUID_BINS := newgrp passwd su
SH_LINKS := test [ printf echo true false pwd cd read umask wait getopts type command fc hash jobs fg bg alias unalias ulimit
PROG_LINKS := halt:reboot poweroff:reboot shutdown:reboot unlink:link realpath:readlink \
			  unexpand:expand

COMPAT := compat/libcompat.a
COMPAT_OBJS := $(patsubst %.c,%.o,$(shell find compat/src -name '*.c'))
COMPAT_INC := -isystem compat/include
UTIL_CFLAGS := $(BASE_CFLAGS) -nostdlibinc $(COMPAT_INC) -isystem libc/include $(SSP)

LIBC := libc/libc.a
CRT1 := libc/crt/crt1.o
LIBC_SRCS := $(shell find libc/src -name '*.c')
LIBC_OBJS := $(patsubst %.c,%.o,$(filter-out libc/src/ldso/dynlink.c,$(LIBC_SRCS)))

ULIB_BINS := $(PROGS:%=$(ROOT)/bin/%)
LIBC_BINS := $(LIBC_PROGS:%=$(ROOT)/bin/%)
BINS := $(ULIB_BINS) $(LIBC_BINS)

STATIC := $(shell find root -type f)
OBJS := $(LIB_OBJS) $(PROGS:%=bin/%.o) $(LIBC_PROGS:%=bin/%.o)
OBJS += $(CRT1) $(LIBC_OBJS)
OBJS += bin/shedit.o
OBJS += $(COMPAT_OBJS)

.PHONY: all

all: $(TARGET) $(ROOTFS)

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

$(ULIB_BINS): $(ROOT)/bin/%: bin/%.o $(LIB_OBJS) user.ld
	mkdir -p $(dir $@)
	$(LD) $(LDFLAGS) -o $@ $< $($*_EXTRA) $(LIB_OBJS)

sh_EXTRA := bin/shedit.o
$(ROOT)/bin/sh: $(sh_EXTRA)
bin/shedit.o: CFLAGS := $(APP_CFLAGS)

$(LIBC_OBJS) $(CRT1): CFLAGS := $(LIBC_CFLAGS)
$(LIBC_PROGS:%=bin/%.o): CFLAGS := $(UTIL_CFLAGS)
$(COMPAT_OBJS): CFLAGS := $(filter-out -std=c23,$(UTIL_CFLAGS)) -std=gnu17 -w

$(LIBC): $(LIBC_OBJS)
	rm -f $@
	$(AR) rcs $@ $^

$(COMPAT): $(COMPAT_OBJS)
	rm -f $@
	$(AR) rcs $@ $^

$(LIBC_BINS): $(ROOT)/bin/%: bin/%.o $(CRT1) $(COMPAT) $(LIBC) user.ld
	mkdir -p $(dir $@)
	$(LD) $(LDFLAGS) -o $@ $(CRT1) $< $($*_EXTRA) $(COMPAT) $(LIBC)

$(TARGET): owners tools/mkcpio.py $(BINS) $(STATIC)
	mkdir -p $(ROOT)
	cp -r root/. $(ROOT)
	for l in $(SH_LINKS); do ln -f $(ROOT)/bin/sh "$(ROOT)/bin/$$l"; done
	for l in $(PROG_LINKS) $(PORT_LINKS); do ln -f $(ROOT)/bin/$${l#*:} $(ROOT)/bin/$${l%:*}; done
	mkdir -p $(ROOT)/dev $(ROOT)/mnt $(ROOT)/run $(ROOT)/tmp $(ROOT)/root $(ROOT)/home/user $(ROOT)/var/empty
	rm -rf $(ROOT)/var/run && ln -s ../run $(ROOT)/var/run
	find $(ROOT) -type d -exec chmod 0755 {} +
	find $(ROOT) -type f -exec chmod 0644 {} +
	chmod 0755 $(BINS)
	cd $(ROOT)/bin && chmod 4755 $(SETUID_BINS)
	chmod 0600 $(ROOT)/etc/shadow
	chmod 1777 $(ROOT)/tmp
	chmod 0700 $(ROOT)/root
	python3 tools/mkcpio.py $(ROOT) owners $(TARGET)

$(ROOTFS): $(TARGET)
	rm -rf $(DISKROOT)
	cp -a $(ROOT) $(DISKROOT)
	echo ext2 > $(DISKROOT)/etc/rootfs
	chmod 0644 $(DISKROOT)/etc/rootfs
	$(MKFS) -q -F -b $(ROOTFS_BLOCK) -d $(DISKROOT) $@ $(ROOTFS_SIZE)
	cd $(DISKROOT) && find . -mindepth 1 | sed 's|^\.||' | \
		awk '{printf "sif %s uid 0\nsif %s gid 0\n", $$0, $$0}' > ../rootfs.chown
	grep -v '^#' owners | awk 'NF == 3 {printf "sif /%s uid %s\nsif /%s gid %s\n", $$1, $$2, $$1, $$3}' >> $(BINDIR)/rootfs.chown
	$(DEBUGFS) -w -f $(BINDIR)/rootfs.chown $@ > /dev/null 2>&1

-include $(OBJS:.o=.d)

.SECONDARY: $(OBJS)
.DELETE_ON_ERROR:
