/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host stand-in for the kernel's boot-argument reader. Nothing here boots;
 * PE_parse_boot_argn answers 0, i.e. "the argument was not supplied".
 *
 * The declaration carries `extern "C"` because the kernel's own header does. The
 * driver calls it from C++ translation units, and a C++-mangled declaration links
 * against nothing: this was a real link failure in the GPU host build --
 * `ld.lld: undefined symbol: PE_parse_boot_argn(char const*, void*, int)`. */
#ifndef HOST_STUB_PEXPERT_H
#define HOST_STUB_PEXPERT_H
#include <stdint.h>
#ifndef HOST_STUB_BOOLEAN_T
#define HOST_STUB_BOOLEAN_T
typedef int boolean_t;
#endif
#ifdef __cplusplus
extern "C" {
#endif
boolean_t PE_parse_boot_argn(const char *name, void *value, int size);
#ifdef __cplusplus
}
#endif
#endif
