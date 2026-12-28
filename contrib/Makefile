BASEDIR := ..
include ../user.mk

O      := $(OBJDIR)/contrib
CFLAGS := $(filter-out -std=c23,$(COMPAT_CFLAGS)) -std=gnu17 -w -Ilibz

PORTS        := sed grep find xargs diff patch ed sort pax dd pr compress
sed_SRCS     := compile.c main.c misc.c process.c
grep_SRCS    := binary.c file.c grep.c mmfile.c queue.c util.c
grep_LIBS     = $(LIBZ)
find_SRCS    := find.c function.c ls.c main.c misc.c operator.c option.c
xargs_SRCS   := xargs.c strnsubst.c
diff_SRCS    := diff.c diffdir.c diffreg.c xmalloc.c
patch_SRCS   := patch.c pch.c inp.c util.c backupfile.c mkpath.c ed.c
ed_SRCS      := buf.c glbl.c io.c main.c re.c sub.c undo.c
sort_SRCS    := bwstring.c coll.c file.c mem.c radixsort.c sort.c vsort.c
pax_SRCS     := ar_io.c ar_subs.c buf_subs.c cpio.c file_subs.c ftree.c gen_subs.c getoldopt.c \
                options.c pat_rep.c pax.c sel_subs.c tables.c tar.c tty_subs.c
dd_SRCS      := args.c conv.c conv_tab.c dd.c misc.c position.c
pr_SRCS      := pr.c egetopt.c
compress_SRCS := main.c zopen.c gzopen.c zipopen.c nullopen.c
compress_LIBS  = $(LIBZ)
LINKS        := egrep:grep fgrep:grep tar:pax cpio:pax uncompress:compress zcat:compress \
                gzip:compress gunzip:compress gzcat:compress
BINS         := $(PORTS:%=$(ROOT)/bin/%)
LIBZ_OBJS    := $(patsubst %.c,$(O)/%.o,$(wildcard libz/*.c))

.PHONY: all links

all: $(BINS) links

$(O)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -o $@ -c $<

$(LIBZ_OBJS): CFLAGS := $(filter-out -fPIE,$(CFLAGS)) -fPIC # the sysroot's too, for shared objects
$(LIBZ): $(LIBZ_OBJS)
	rm -f $@
	$(AR) rcs $@ $^

define port
$(1)_OBJS := $($(1)_SRCS:%.c=$(O)/$(1)/%.o) $(patsubst %.c,$(O)/$(1)/%.o,$(filter %.c,$($(1)_GEN)))
$$($(1)_OBJS): CFLAGS := $(CFLAGS) -iquote $(1) -iquote $(O)/$(1) $($(1)_CFLAGS)
$($(1)_SRCS:%.c=$(O)/$(1)/%.o): | $($(1)_GEN:%=$(O)/$(1)/%)
$(O)/$(1)/%.o: $(O)/$(1)/%.c
	$$(CC) $$(CFLAGS) -o $$@ -c $$<
$(ROOT)/bin/$(1): $$($(1)_OBJS) $($(1)_LIBS) $(CRT1) $(COMPAT) $(LIBC) ../user.ld
	mkdir -p $$(dir $$@)
	$(LD) $(LDFLAGS) -o $$@ $(CRT1) $$($(1)_OBJS) $$($(1)_LIBS) $(COMPAT) $(LIBC)
endef
$(foreach p,$(PORTS),$(eval $(call port,$(p))))
OBJS := $(foreach p,$(PORTS),$($(p)_OBJS)) $(LIBZ_OBJS)

links: $(BINS)
	for l in $(LINKS); do ln -f $(ROOT)/bin/$${l#*:} $(ROOT)/bin/$${l%:*}; done

-include $(OBJS:.o=.d)
