#ifndef VOICE_TEST_CLOCK_H
#define VOICE_TEST_CLOCK_H
#include <stdint.h>
void clock_get_uptime(uint64_t *value);
void absolutetime_to_nanoseconds(uint64_t value, uint64_t *nanoseconds);
#endif
