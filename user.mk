include $(BASEDIR)/common.mk

CC := clang
LD := ld.lld
AR := llvm-ar

BASE_CFLAGS := -target $(ARCH)-elf -std=c23 -masm=intel -Wall -Wextra -O2
BASE_CFLAGS += -fPIE -MMD -MP

LIBC_INC := -nostdlibinc -isystem $(BASEDIR)/libc/include
COMPAT_INC := -nostdlibinc -isystem $(BASEDIR)/compat/include -isystem $(BASEDIR)/libc/include
SSP := -fstack-protector-strong
APP_CFLAGS := $(BASE_CFLAGS) $(LIBC_INC) $(SSP)
UTIL_CFLAGS := $(BASE_CFLAGS) $(COMPAT_INC) $(SSP)

LDFLAGS := -T $(BASEDIR)/user.ld -static -nostdlib

CRT1 := $(OBJDIR)/libc/crt/crt1.o
LIBC := $(OBJDIR)/libc/libc.a
COMPAT := $(OBJDIR)/compat/libcompat.a

ROOT := $(BUILD)/root

.DELETE_ON_ERROR:
