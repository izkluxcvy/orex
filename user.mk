include $(BASEDIR)/common.mk

CC := clang
LD := ld.lld
AR := llvm-ar

BASE_CFLAGS := -target $(ARCH)-elf -std=c23 -masm=intel -Wall -Wextra -O2
BASE_CFLAGS += -fPIE -MMD -MP

LIBC_HDRS := -isystem $(BASEDIR)/libc/arch/$(ARCH)/include -isystem $(BASEDIR)/libc/include
LIBC_INC := -nostdlibinc $(LIBC_HDRS)
COMPAT_INC := -nostdlibinc -isystem $(BASEDIR)/compat/include $(LIBC_HDRS)
COMPAT_CFLAGS := $(BASE_CFLAGS) -nostdlibinc $(COMPAT_INC) -isystem $(LIBC_ARCH)/include \
                 -isystem $(BASEDIR)/libc/include $(SSP)
SSP := -fstack-protector-strong
APP_CFLAGS := $(BASE_CFLAGS) $(LIBC_INC) $(SSP)
UTIL_CFLAGS := $(BASE_CFLAGS) $(COMPAT_INC) $(SSP)

CURSES_INC := -isystem $(BASEDIR)/contrib/libcurses

LDFLAGS := -T $(BASEDIR)/user.ld -static -nostdlib

CRT1 := $(OBJDIR)/libc/crt/crt1.o
LIBC := $(OBJDIR)/libc/libc.a
COMPAT := $(OBJDIR)/compat/libcompat.a
LIBZ := $(OBJDIR)/contrib/libz/libz.a
CURSES := $(OBJDIR)/contrib/libcurses/libcurses.a

ROOT := $(BUILD)/root

.DELETE_ON_ERROR:
