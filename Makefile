BASEDIR := .
include common.mk

SUBDIRS := stand sys libc compat contrib bin examples distrib

DISK := $(BINDIR)/disk.img
MKDISK := python3 stand/tools/mkdisk.py

.PHONY: all disk run clean $(SUBDIRS)

all: $(SUBDIRS)

$(SUBDIRS):
	mkdir -p $(BINDIR)
	$(MAKE) -C $@

bin examples: libc compat
contrib: libc compat
bin: libc compat contrib
distrib: bin examples contrib

disk: all $(BINDIR)/cmdline.txt $(DISK)
	# test -f $(BINDIR)/cmdline.txt || echo "console=console" > $(BINDIR)/cmdline.txt
	test -f $(BINDIR)/cmdline.txt || echo "console=ttyS0" > $(BINDIR)/cmdline.txt
	$(MKDISK) $(DISK) --mbr $(BINDIR)/bootmbr.bin --stage2 $(BINDIR)/bootbios.bin \
		KERNEL.ELF=$(BINDIR)/kernel.elf CMDLINE.TXT=$(BINDIR)/cmdline.txt \
		INITRD.IMG=$(BINDIR)/initramfs.cpio

run: disk
	qemu-system-$(ARCH) -m 1G -drive format=raw,file=$(DISK) -serial stdio \
		-drive if=none,id=root,format=raw,file=$(BINDIR)/rootfs.ext2 \
		-device virtio-blk-pci,drive=root,disable-legacy=on \
		-device virtio-rng-pci,disable-legacy=on -cpu max

clean:
	rm -rf $(BUILD)
