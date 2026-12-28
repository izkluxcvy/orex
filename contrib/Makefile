BASEDIR := ..
include ../user.mk

O      := $(OBJDIR)/contrib
CFLAGS := $(filter-out -std=c23,$(COMPAT_CFLAGS)) -std=gnu17 -w -Ilibz

PORTS        := sed grep find xargs diff patch ed sort pax dd pr compress \
				awk m4 yacc ctags dc bc make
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
awk_SRCS     := lex.c b.c main.c parse.c tran.c lib.c run.c
awk_GEN      := awkgram.tab.c proctab.c
awk_CFLAGS   := -DHAS_ISBLANK -DNDEBUG
m4_SRCS      := eval.c expr.c look.c main.c misc.c gnum4.c trace.c
m4_GEN       := tokenizer.c parser.c
m4_CFLAGS    := -DEXTENDED
yacc_SRCS    := closure.c error.c lalr.c lr0.c main.c mkpar.c output.c reader.c skeleton.c \
                symtab.c verbose.c warshall.c
compress_SRCS := main.c zopen.c gzopen.c zipopen.c nullopen.c
compress_LIBS  = $(LIBZ)
ctags_SRCS   := C.c ctags.c fortran.c lisp.c print.c tree.c yacc.c
dc_SRCS      := main.c dc.c bcode.c inout.c mem.c stack.c
bc_SRCS      := tty.c
bc_GEN       := bc.c scan.c
bc_LIBS       = $(patsubst %,$(O)/dc/%.o,dc bcode inout mem stack) # dc's, run within
BC_LIBRARY   := $(ROOT)/usr/share/misc/bc.library
make_SRCS    := arch.c buf.c cmd_exec.c compat.c cond.c dir.c direxpand.c dump.c engine.c \
                enginechoice.c error.c expandchildren.c for.c init.c job.c lowparse.c main.c \
                make.c memory.c parse.c parsevar.c str.c stats.c suff.c targ.c targequiv.c \
                timestamp.c var.c varmodifiers.c varname.c \
                $(addprefix lst.lib/,lstAddNew.c lstAppend.c lstConcat.c lstConcatDestroy.c \
                lstDeQueue.c lstDestroy.c lstDupl.c lstFindFrom.c lstForEachFrom.c lstInsert.c \
                lstMember.c lstRemove.c lstSucc.c)
make_GEN     := varhashconsts.h condhashconsts.h nodehashconsts.h
make_GEN_C   :=
make_CFLAGS  := -Imake/lst.lib -DMAKE_BSIZE=256 -DDEFMAXJOBS=4
LINKS        := egrep:grep fgrep:grep tar:pax cpio:pax uncompress:compress zcat:compress \
                gzip:compress gunzip:compress gzcat:compress
BINS         := $(PORTS:%=$(ROOT)/bin/%)
HOSTYACC     := $(BUILD)/host/yacc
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

$(HOSTYACC): $(yacc_SRCS:%=yacc/%)
	mkdir -p $(dir $@)
	cc -O2 -w -D'pledge(a,b)=0' -D'__dead=__attribute__((noreturn))' -o $@ $^
$(O)/awk/awkgram.tab.c: awk/awkgram.y $(HOSTYACC)
	mkdir -p $(dir $@)
	$(HOSTYACC) -o $@ -d $< 2>/dev/null
$(O)/awk/maketab: awk/maketab.c $(O)/awk/awkgram.tab.c
	cc -w -I$(O)/awk -Iawk -DHAS_ISBLANK -o $@ $<
$(O)/awk/proctab.c: $(O)/awk/maketab
	$< $(O)/awk/awkgram.tab.h > $@
$(O)/m4/parser.c: m4/parser.y $(HOSTYACC)
	mkdir -p $(dir $@)
	$(HOSTYACC) -d -o $@ $<
$(O)/m4/tokenizer.c: m4/tokenizer.l $(O)/m4/parser.c
	flex -o $@ $<
$(BUILD)/host/make-generate: $(addprefix make/,generate.c stats.c memory.c) ../compat/src/ohash.c \
                              ../compat/src/strtonum.c ../compat/host.h
	mkdir -p $(BUILD)/host/ohash
	cp ../compat/include/ohash.h $(BUILD)/host/ohash/
	cc -w -include ../compat/host.h -Imake -I$(BUILD)/host/ohash -DMAKE_BSIZE=256 -DDEFMAXJOBS=4 \
		-o $@ $(filter %.c,$^)
$(O)/make/varhashconsts.h: $(BUILD)/host/make-generate
	mkdir -p $(dir $@)
	$< 1 36 > $@
$(O)/make/condhashconsts.h: $(BUILD)/host/make-generate
	mkdir -p $(dir $@)
	$< 2 65 > $@
$(O)/make/nodehashconsts.h: $(BUILD)/host/make-generate
	mkdir -p $(dir $@)
	$< 3 0 > $@
$(O)/bc/bc.c: bc/bc.y $(HOSTYACC)
	mkdir -p $(dir $@)
	$(HOSTYACC) -o $@ -d $<
$(O)/bc/scan.c: bc/scan.l $(O)/bc/bc.c
	flex -o $@ $<
$(BC_LIBRARY): bc/bc.library
	mkdir -p $(dir $@)
	cp $< $@
all: $(BC_LIBRARY)

links: $(BINS)
	for l in $(LINKS); do ln -f $(ROOT)/bin/$${l#*:} $(ROOT)/bin/$${l%:*}; done

-include $(OBJS:.o=.d)
