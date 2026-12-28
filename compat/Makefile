BASEDIR := ..
include ../user.mk

O := $(OBJDIR)/compat
CFLAGS := $(filter-out -std=c23,$(UTIL_CFLAGS)) -std=gnu17 -w
SRCS := $(shell find src -name '*.c')
OBJS := $(SRCS:%.c=$(O)/%.o)

.PHONY: all

all: $(COMPAT)

$(filter $(O)/src/db/%,$(OBJS)): CFLAGS := -Isrc/db/hidden $(CFLAGS)
$(O)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

$(COMPAT): $(OBJS)
	rm -f $@
	$(AR) rcs $@ $^

-include $(OBJS:.o=.d)
