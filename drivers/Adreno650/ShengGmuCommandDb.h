/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* ShengGmuCommandDb.h — the command-DB half of the SM8550 GMU kit, as this board reads that table.
 *
 * NativeAdrenoService.cpp includes this header unconditionally (line 29), so it has to exist for the driver's GPU
 * half to compile here at all. It is a thin face over ShengGmu.h: the reader, the status vocabulary and the vote
 * inputs all live there, because on an a630 the command DB is not a separate implementation — it is the same
 * Sdm845CmdDb walk that package/Sdm845CmdDb.c performs, reached through the board's own reader.
 *
 * What is deliberately NOT here: a SHENG_GMU_COMMAND_DB_BASE/SIZE pair. The SM8550 kit can name a fixed window
 * because its command DB sits at a documented address; this board's cannot. The live FDT's
 * /soc/qcom,cmd-db@861e0000 declares reg = <0xc3f000c 0x8> — one address and eight bytes, far too small for the
 * 144-byte header — and the address the node is named after (0x861e0000) lies inside the board's removed_region
 * carve-out. The table is supplied by the firmware, so its base and size are a caller's input (see
 * package/Sdm845CmdDb.h and Sdm845CmdDbAttach). A header that invented a constant here would hand the driver a
 * window that is either too small or points at memory the payload must not touch. */
#ifndef SHENG_GMU_COMMAND_DB_H
#define SHENG_GMU_COMMAND_DB_H
#include "ShengGmu.h"
#endif
