#pragma once

#include <stdint.h>

void apic_init();
void apic_send_eoi();
uint32_t apic_get_id();
void apic_init_timer(uint32_t hz);
uint32_t apic_get_timer_hz();

// the CPU's cycle counter's rate, measured with the timer's
extern uint64_t tsc_hz;
