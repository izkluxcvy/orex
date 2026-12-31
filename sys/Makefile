BASEDIR := ..
include ../common.mk

TARGET := $(BINDIR)/kernel.elf

CC := clang
LD := ld.lld

# ARCH_CFLAGS, ARCH_SRCS
include arch/$(ARCH)/Makefile.inc

CFLAGS := -target $(ARCH)-elf -std=c23 -Wall -Wextra -O2
CFLAGS += -ffreestanding -fno-stack-protector -fno-pie \
		  -mgeneral-regs-only $(ARCH_CFLAGS)
CFLAGS += -MMD -MP

INCLUDE := -I../stand/include -Iinclude -Iarch/$(ARCH)

LDFLAGS := -T kernel.ld -z norelro --image-base=0x100000 --static

SRCS := kern/main.c kern/cpu.c kern/panic.c kern/spinlock.c kern/thread.c \
		kern/sched.c kern/waitq.c kern/mutex.c kern/time.c kern/syscall.c \
		kern/vfs.c kern/vm.c kern/proc.c kern/exec.c kern/fd.c kern/pipe.c \
		kern/signal.c kern/tty.c kern/cred.c kern/blk.c kern/vobj.c \
		kern/mount.c kern/cmdline.c kern/futex.c kern/poll.c kern/lock.c \
		kern/random.c kern/uaccess.c kern/pty.c kern/ipc.c kern/mqueue.c \
		kern/host.c
SRCS += net/socket.c
SRCS += $(ARCH_SRCS)
SRCS += mm/init.c mm/pmm.c mm/kmalloc.c
SRCS += dev/console.c dev/acpi.c dev/pci.c dev/virtio.c dev/virtio_blk.c \
		dev/virtio_rng.c
SRCS += fs/ramfs.c fs/devfs.c fs/ext2.c fs/tmpfs.c fs/procfs.c
SRCS += lib/printf.c lib/kstring.c lib/memcmp.c lib/crypto.c
OBJS := $(SRCS:%.c=$(OBJDIR)/sys/%.o)

.PHONY: all

all: $(TARGET)

$(OBJDIR)/sys/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(INCLUDE) -c -o $@ $<

$(TARGET): $(OBJS) kernel.ld
	$(LD) $(LDFLAGS) -o $@ $(OBJS)

-include $(OBJS:.o=.d)
