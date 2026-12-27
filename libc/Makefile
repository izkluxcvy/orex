BASEDIR := ..
include ../user.mk

O := $(OBJDIR)/libc
CFLAGS := $(BASE_CFLAGS) $(LIBC_INC) -Isrc/internal -ffreestanding $(SSP)
CFLAGS += -ffp-model=strict
SRCS := $(shell find src -name '*.c')
OBJS := $(SRCS:%.c=$(O)/%.o)

.PHONY: all

all: $(LIBC) $(CRT1)

$(O)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

$(LIBC): $(OBJS)
	rm -f $@
	$(AR) rcs $@ $^

-include $(OBJS:.o=.d) $(CRT1:.o=.d)
