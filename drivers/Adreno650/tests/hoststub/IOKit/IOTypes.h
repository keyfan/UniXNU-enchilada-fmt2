/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Minimal host stand-in for the IOKit types header the driver sources include.
 *
 * The driver is a kernel extension and cannot be compiled on a developer machine
 * against the real IOKit. The host tests run over fake register files, so all they
 * need from this header is the handful of scalar types and the return codes those
 * fakes compare. Every code here is opaque to the driver -- it only compares one
 * call's answer against another's -- but the test binary compares a value produced
 * by a driver translation unit with a constant from a fixture translation unit, so
 * the two must agree or the comparison is a coin toss.
 *
 * The fixture (tests/XnuMemoryFixture.h) defines the same names for the tests that
 * include it, so everything here is behind that guard. */
#ifndef HOST_STUB_IOKIT_IOTYPES_H
#define HOST_STUB_IOKIT_IOTYPES_H
#if !defined(NATIVE_ADRENO_XNU_MEMORY_FIXTURE_H)
#include <cstddef>
#include <cstdint>
typedef int IOReturn;
typedef unsigned int IOOptionBits;
typedef size_t IOByteCount;
typedef unsigned long long addr64_t;
enum { kIOReturnSuccess = 0, kIOReturnBadArgument = 1, kIOReturnBusy = 2,
       kIOReturnNoResources = 3, kIOReturnNoMemory = 4, kIOReturnUnsupported = 5,
       kIOReturnNotReady = 6, kIOReturnIOError = 7, kIOReturnTimeout = 8,
       kIOReturnNotPermitted = 9, kIOReturnInternalError = 10, kIOReturnError = 11 };
#endif
#endif
