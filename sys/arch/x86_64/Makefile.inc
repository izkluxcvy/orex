ARCH_CFLAGS := -masm=intel -mno-red-zone -mcmodel=kernel

ARCH_SRCS := arch/x86_64/entry.c arch/x86_64/init.c arch/x86_64/serial.c \
		arch/x86_64/mem_.c arch/x86_64/gdt.c arch/x86_64/idt.c \
		arch/x86_64/trap.c arch/x86_64/pmap.c arch/x86_64/irq.c \
		arch/x86_64/apic.c arch/x86_64/switch.c arch/x86_64/rtc.c \
		arch/x86_64/copy.c arch/x86_64/user.c arch/x86_64/ioapic.c \
		arch/x86_64/pci_md.c arch/x86_64/power.c
ARCH_SRCS += dev/ps2kbd.c
