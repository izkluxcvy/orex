# Each .c here is a program that tries something out, installed in /bin.
BASEDIR := ..
include ../user.mk

O := $(OBJDIR)/examples
CFLAGS := $(UTIL_CFLAGS)
PROGS := $(basename $(wildcard *.c))
LIBC_PROGS := $(filter-out bsd,$(PROGS))

OBJS := $(PROGS:%=$(O)/%.o)
BINS := $(PROGS:%=$(ROOT)/bin/%)

.PHONY: all

all: $(BINS)

$(O)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

$(LIBC_PROGS:%=$(ROOT)/bin/%): $(ROOT)/bin/%: $(O)/%.o $(CRT1) $(LIBC) ../user.ld
	@mkdir -p $(dir $@)
	$(LD) $(LDFLAGS) -o $@ $(CRT1) $< $(COMPAT) $(LIBC)

$(O)/bsd.o: CFLAGS := $(COMPAT_CFLAGS)
$(ROOT)/bin/bsd: $(O)/bsd.o $(CRT1) $(COMPAT) $(LIBC) ../user.ld
	mkdir -p $(dir $@)
	$(LD) $(LDFLAGS) -o $@ $(CRT1) $< $(COMPAT) $(LIBC)

-include $(OBJS:.o=.d)
