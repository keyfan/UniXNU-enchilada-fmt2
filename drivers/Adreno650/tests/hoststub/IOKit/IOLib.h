/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host stand-in for IOLib.h: the allocation entry points the driver's headers name.
 * Nothing here touches IOKit; the host tests pass their own buffers. */
#ifndef HOST_STUB_IOKIT_IOLIB_H
#define HOST_STUB_IOKIT_IOLIB_H
#include <IOKit/IOTypes.h>
#include <cstdio>
#include <cstdlib>
#define IOLog(...) ((void)0)
#if !defined(NATIVE_ADRENO_XNU_MEMORY_FIXTURE_H)
inline void *IOMalloc(size_t n){return std::malloc(n);}
inline void *IOMallocZero(size_t n){return std::calloc(1,n);}
inline void IOFree(void *p,size_t){std::free(p);}
/* The fixture declares these two macros itself; a second definition here is a
 * -Werror,-Wmacro-redefined failure for every test that includes it first. */
#define IONewData(type,count) static_cast<type *>(std::calloc(static_cast<size_t>(count),sizeof(type)))
#define IODeleteData(ptr,type,count) std::free(ptr)
#endif
#endif
