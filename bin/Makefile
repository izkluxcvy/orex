# Each .c here is a command, except those in PARTS.
BASEDIR := ..
include ../user.mk

O := $(OBJDIR)/bin
CFLAGS := $(UTIL_CFLAGS)

PARTS := shedit
PROGS := $(filter-out $(PARTS),$(basename $(wildcard *.c)))
sh_EXTRA := $(O)/shedit.o
CURSES_PROGS := tput tabs
LIBC_PROGS := $(filter-out $(CURSES_PROGS),$(PROGS))

SH_LINKS := test [ printf echo true false pwd cd read umask wait getopts type command \
			fc hash jobs fg bg alias unalias ulimit
PROG_LINKS := halt:reboot poweroff:reboot shutdown:reboot unlink:link realpath:readlink \
			  unexpand:expand chgrp:chown

OBJS := $(PROGS:%=$(O)/%.o) $(PARTS:%=$(O)/%.o)
BINS := $(PROGS:%=$(ROOT)/bin/%)

.PHONY: all links

all: $(BINS) links

$(O)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

$(sh_EXTRA): CFLAGS := $(APP_CFLAGS)
$(ROOT)/bin/sh: $(sh_EXTRA)

$(BINS): $(ROOT)/bin/%: $(O)/%.o $(CRT1) $(COMPAT) $(LIBC) ../user.ld
	@mkdir -p $(dir $@)
	$(LD) $(LDFLAGS) -o $@ $(CRT1) $< $($*_EXTRA) $(COMPAT) $(LIBC)

$(CURSES_PROGS:%=$(O)/%.o): CFLAGS := $(UTIL_CFLAGS) $(CURSES_INC)
$(CURSES_PROGS:%=$(ROOT)/bin/%): $(ROOT)/bin/%: $(O)/%.o $(CRT1) $(CURSES) $(COMPAT) $(LIBC) ../user.ld
	mkdir -p $(dir $@)
	$(LD) $(LDFLAGS) -o $@ $(CRT1) $< $(CURSES) $(COMPAT) $(LIBC)

links: $(BINS)
	for l in $(SH_LINKS); do ln -f $(ROOT)/bin/sh "$(ROOT)/bin/$$l"; done
	for l in $(PROG_LINKS); do ln -f $(ROOT)/bin/$${l#*:} $(ROOT)/bin/$${l%:*}; done

-include $(OBJS:.o=.d)
