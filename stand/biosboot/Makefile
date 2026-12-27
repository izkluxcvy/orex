BASEDIR := ../..
include ../../common.mk

MBR := $(BINDIR)/bootmbr.bin
STAGE2 := $(BINDIR)/bootbios.bin

CC := clang
LD := ld.lld

CFLAGS := -target $(ARCH)-elf -std=c23 -Wall -Wextra -Os -masm=intel
CFLAGS += -ffreestanding -fno-stack-protector -fno-pic -fno-pie -mno-red-zone -mgeneral-regs-only
CFLAGS += -mcmodel=small -fno-builtin
CFLAGS += -MMD -MP
INCLUDE := -I../include

O := $(OBJDIR)/stand/biosboot
OBJS := $(O)/entry.o $(O)/main.o $(O)/elf.o $(O)/printf.o $(O)/paging.o
vpath %.c ../lib ../arch/$(ARCH)

.PHONY: all

all: $(MBR) $(STAGE2)

$(O)/%.o: %.S
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(INCLUDE) -c -o $@ $<

$(O)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(INCLUDE) -c -o $@ $<

$(MBR): $(O)/mbr.o mbr.ld
	$(LD) -T mbr.ld -o $@ $(O)/mbr.o
	# test $$(stat -c %s $@) -le 440

$(STAGE2): $(OBJS) stage2.ld
	$(LD) -T stage2.ld -o $@ $(OBJS)

-include $(OBJS:.o=.d) $(O)/mbr.d
