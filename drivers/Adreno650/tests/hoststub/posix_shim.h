/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host build shim: posix_memalign is missing from the MinGW CRT, and the memory
 * fixture only needs a 4 KiB-aligned block. On a POSIX host the real function is
 * used and nothing here is defined, so the same command line builds on both. */
#ifndef HOST_STUB_POSIX_SHIM_H
#define HOST_STUB_POSIX_SHIM_H
#if defined(_WIN32)
#include <cstddef>
#include <cstdint>
#include <cstdlib>
inline int posix_memalign(void **out, size_t alignment, size_t bytes)
{
    void *block = std::malloc(bytes + alignment);
    if (!block) return 12;
    *out = reinterpret_cast<void *>((reinterpret_cast<uintptr_t>(block) + alignment - 1) &
                                    ~(uintptr_t)(alignment - 1));
    return 0;
}
#endif
#endif
