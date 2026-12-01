/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host-only definitions for the driver's C++ tests.
 *
 * The driver calls two kernel timebase services that no host C library provides.
 * They are answered here from a counter that advances one tick per read, which is
 * enough for the bounded waits the tests exercise.
 *
 * Everything with a real implementation in the driver is compiled from the driver,
 * not re-implemented here: a host copy of a driver function is a test that agrees
 * with itself. `NativeAdrenoPreempt.cpp` is compiled too -- its one AArch64 barrier
 * is guarded so the file builds on any host -- which keeps the record writers under
 * test the same functions the tablet runs. */
#include <cstdint>

extern "C" uint64_t mach_absolute_time(void)
{
    static uint64_t ticks=1000;
    return ++ticks;
}

extern "C" void nanoseconds_to_absolutetime(uint64_t nanoseconds,uint64_t *result)
{
    /* One tick per 41 ns keeps native_adreno_spin_us()'s ticks-per-microsecond
     * computation from multiplying zero into an infinite loop. */
    if(result) *result=nanoseconds?nanoseconds/41u+1u:0u;
}
