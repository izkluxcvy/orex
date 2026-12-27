# Each .c here is a program that tries something out, installed in /bin.
BASEDIR := ..
include ../user.mk

O := $(OBJDIR)/examples
CFLAGS := $(UTIL_CFLAGS)
PROGS := $(basename $(wildcard *.c))

OBJS := $(PROGS:%=$(O)/%.o)
BINS := $(PROGS:%=$(ROOT)/bin/%)

.PHONY: all

all: $(BINS)

$(O)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BINS): $(ROOT)/bin/%: $(O)/%.o $(CRT1) $(COMPAT) $(LIBC) ../user.ld
	@mkdir -p $(dir $@)
	$(LD) $(LDFLAGS) -o $@ $(CRT1) $< $(COMPAT) $(LIBC)

-include $(OBJS:.o=.d)
