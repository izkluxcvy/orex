BASEDIR := ..
include ../user.mk

TARGET := $(BINDIR)/initramfs.cpio

DISKROOT := $(BUILD)/diskroot
ROOTFS := $(BINDIR)/rootfs.ext2
CHOWN := $(OBJDIR)/rootfs.chown
MKFS := /usr/sbin/mkfs.ext2
DEBUGFS := /usr/sbin/debugfs
ROOTFS_SIZE = 32M
ROOTFS_BLOCK = 1024

STATIC := $(shell find ../etc ../share -type f)
BUILT := $(shell find $(ROOT)/bin -type f)
SETGID_BINS := write
SETUID_BINS := newgrp passwd su

.PHONY: all

all: $(TARGET) $(ROOTFS)

$(TARGET): Makefile owners mkcpio.py $(STATIC) $(BUILT)
	cp -r ../etc $(ROOT)
	mkdir -p $(ROOT)/usr && cp -r ../share $(ROOT)/usr/
	mkdir -p $(ROOT)/dev $(ROOT)/mnt $(ROOT)/proc $(ROOT)/run $(ROOT)/tmp $(ROOT)/root $(ROOT)/home/user $(ROOT)/var/empty
	for d in bin sbin libexec; do mkdir -p $(ROOT)/usr && ln -sfn ../bin $(ROOT)/usr/$$d; done
	rm -rf $(ROOT)/var/run && ln -s ../run $(ROOT)/var/run
	find $(ROOT) -type d -exec chmod 0755 {} +
	find $(ROOT) -type f -exec chmod 0644 {} +
	chmod 0755 $(ROOT)/bin/*
	cd $(ROOT)/bin && chmod 4755 $(SETUID_BINS) && chmod 2755 $(SETGID_BINS)
	chmod 0600 $(ROOT)/etc/shadow
	chmod 1777 $(ROOT)/tmp
	chmod 0700 $(ROOT)/root
	python3 mkcpio.py $(ROOT) owners $(TARGET)

$(ROOTFS): $(TARGET)
	rm -rf $(DISKROOT)
	cp -a $(ROOT) $(DISKROOT)
	echo ext2 > $(DISKROOT)/etc/rootfs
	chmod 0644 $(DISKROOT)/etc/rootfs
	$(MKFS) -q -F -b $(ROOTFS_BLOCK) -d $(DISKROOT) $@ $(ROOTFS_SIZE)
	cd $(DISKROOT) && find . -mindepth 1 | sed 's|^\.||' | \
		awk '{printf "sif %s uid 0\nsif %s gid 0\n", $$0, $$0}' > $(abspath $(CHOWN))
	grep -v '^#' owners | awk 'NF == 3 {printf "sif /%s uid %s\nsif /%s gid %s\n", $$1, $$2, $$1, $$3}' >> $(CHOWN)
	$(DEBUGFS) -w -f $(CHOWN) $@ > /dev/null 2>&1
