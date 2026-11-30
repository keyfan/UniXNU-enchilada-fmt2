/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * One cold boot, both compositions.
 *
 * The GPU path and the display path each have their own composition test, and
 * each of those tests gives its own copy of the board: separate GCC windows,
 * separate clocks. A kernel does not do that. On a cold boot both paths run
 * against one GCC block, and they disagree about nothing except that they both
 * read-modify-write the same GPLL0 register:
 *
 *   gcc 0x52004 bit 15  gpu_gpll0_clk_src     (Sdm845Gcc.c)
 *   gcc 0x52004 bit 16  gpu_gpll0_div_clk_src (Sdm845Gcc.c)
 *   gcc 0x52004 bit 18  disp_gpll0_clk_src    (Sdm845Dispcc.c)
 *   gcc 0x52004 bit 19  disp_gpll0_div_clk_src(Sdm845Dispcc.c)
 *
 * The format-1 history has a bug of exactly this shape: a stage reused the
 * snapshot its probe had taken and cleared the neighbour's vote. Both modules
 * now re-read the register before every write, but nothing has run them one
 * after the other on the same register to prove it. That is what this file is
 * for, in both orders, plus the case where one path fails and the other must
 * still be able to come up.
 *
 * The fake board is the union of the two composition tests' fakes: one GCC
 * window sized to the largest offset either path writes, plus the GPUCC,
 * DISPCC, PHY, DSI, panel, GMU and SMMU windows. Links, blobs and the panel
 * descriptor are synthetic on purpose -- the byte-exact blobs and the measured
 * timings are pinned by test_sdm845dsipanel.c, test_sdm845dsilink.c and
 * test_sdm845panelpower.c, and repeating them here would only make this file
 * brittle.
 */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>

#include "Sdm845DisplayBringUp.h"
#include "Sdm845Dispcc.h"
#include "Sdm845DsiLink.h"
#include "Sdm845DsiPanel.h"
#include "Sdm845Gcc.h"
#include "Sdm845Gmu.h"
#include "Sdm845GmuBoardConfig.h"
#include "Sdm845GmuPlatform.h"
#include "Sdm845GmuSmmu.h"
#include "Sdm845GpuBringUp.h"
#include "Sdm845GpuProbe.h"
#include "Sdm845Gpucc.h"
#include "Sdm845PanelPower.h"

#include "Sdm845GmuFirmware.h"
#include "test_sdm845gmu_hfi.h"

static unsigned g_checks;
static unsigned g_failures;

#define CHECK(cond)                                                            \
  do {                                                                         \
    ++g_checks;                                                                \
    if (!(cond)) {                                                             \
      ++g_failures;                                                            \
      printf("%s:%d: %s\n", __FILE__, __LINE__, #cond);                         \
    }                                                                          \
  } while (0)

/* The a630 offsets the GMU fake models, in dwords from the core window. */
enum {
  CM3_ITCM_START = 0x0c00,
  CM3_DTCM_START = 0x1c00,
  GMU_CM3_SYSRESET = 0x5000,
  GMU_CM3_FW_INIT_RESULT = 0x501c,
  GMU_GX_SPTPRAC_POWER_CONTROL = 0x81,
  GMU_BOOT_SLUMBER_OPTION = 0x23f8,
  GMU_GX_VOTE_IDX = 0x23f9,
  GMU_MX_VOTE_IDX = 0x23fa,
  GMU_SPTPRAC_PWR_CLK_STATUS = 0x50d0,
  GMU_CX_FAL_INTF = 0x50f0,
  GMU_CX_FALNEXT_INTF = 0x50f1,
  GMU_HFI_CTRL_STATUS = 0x5180,
  GMU_HFI_CTRL_INIT = 0x5186,
  GMU_GMU2HOST_INTR_CLR = 0x5191,
  GMU_GMU2HOST_INTR_INFO = 0x5192,
  GMU_GMU2HOST_INTR_MASK = 0x5193,
  GMU_HOST2GMU_INTR_SET = 0x5194,
  GMU_AO_HOST_INTERRUPT_CLR = 0x9304,
  GMU_AO_HOST_INTERRUPT_STATUS = 0x9305,
  GMU_RSCC_CONTROL_REQ = 0x9307,
  GMU_RSCC_CONTROL_ACK = 0x9308,
  RSCC_RSC_STATUS0_DRV0 = 0x004,
  RSCC_SEQ_BUSY_DRV0 = 0x101,
  RSCC_SEQ_MEM_0_DRV0 = 0x180
};

#define AO_FATAL_MASK 0x29u
#define CM3_FATAL_BIT (1u << 23)
#define GX_OFF_BITS 0xc0u
#define SPTPRAC_READY 0x28u
#define SPTPRAC_POWER_ON 0x00778000u
#define OOB_GPU_SET_REQUEST_LEGACY 16u
#define OOB_GPU_SET_ACK_LEGACY 24u
#define OOB_GPU_SET_REQUEST 30u
#define OOB_BOOT_SLUMBER_REQUEST 22u
#define OOB_BOOT_SLUMBER_ACK 30u

#define SMMU_ID1 0x20008005u
#define TTBR0 0xa8301000ull
#define SID 4u

/* The one register both paths fight over, and what a full boot leaves in it. */
#define GPLL0_REG 0x52004u
#define GPLL0_GPU_MAIN 0x00008000u
#define GPLL0_GPU_DIV 0x00010000u
#define GPLL0_DSP_MAIN 0x00040000u
#define GPLL0_DSP_DIV 0x00080000u
#define GPLL0_ALL_BOOTED (GPLL0_GPU_MAIN | GPLL0_GPU_DIV | GPLL0_DSP_MAIN | GPLL0_DSP_DIV)

enum {
  GccWords = 0x1f0000u / 4u,
  GpuccWords = 0x9000u / 4u,
  DispccWords = 0x500cu / 4u,
  SmmuWords = 0x10000u / 4u,
  PhyWords = 0x7c0u / 4u,
  DsiWords = 0x400u / 4u
};

static struct {
  uint32_t gcc[GccWords];
  uint32_t gpucc[GpuccWords];
  uint32_t dispcc[DispccWords];
  uint32_t smmu[SmmuWords];
  uint32_t phy[PhyWords];
  uint32_t dsi[DsiWords];
  uint32_t core[SDM845_GMU_CORE_BYTES / 4u];
  uint32_t rscc[SDM845_GMU_RSCC_BYTES / 4u];
  uint32_t pdc[SDM845_GMU_PDC_BYTES / 4u];
  uint32_t pdcseq[SDM845_GMU_PDC_SEQ_BYTES / 4u];
  uint32_t level[32];
  int rail_on;
  unsigned rail_uv;
  unsigned gcc_reads, gcc_writes;
  unsigned gpucc_writes, dispcc_writes, smmu_writes, gmu_writes;
  unsigned dsi_triggers;
  unsigned panel_delays;
  uint64_t panel_elapsed_ms;
  size_t stuck; /* a gate that never clears, for the failure case */
} B;

static uint64_t g_now_us;

static int in_window(size_t off, size_t bytes) {
  return (off % 4u) == 0u && off + 4u <= bytes;
}

/* --- the shared GCC window ------------------------------------------- */

static int gcc_read(void *cookie, size_t off, uint32_t *value) {
  (void)cookie;
  if (!value || !in_window(off, sizeof B.gcc)) return -1;
  *value = B.gcc[off / 4u];
  ++B.gcc_reads;
  return 0;
}

static int gcc_write(void *cookie, size_t off, uint32_t value) {
  (void)cookie;
  if (!in_window(off, sizeof B.gcc)) return -1;
  ++B.gcc_writes;
  B.gcc[off / 4u] = value;
  /*
   * The gate lifts when the branch is voted, which is what the hardware does:
   * the voted CBCR reads back with CLK_OFF clear. The one exception is the
   * offset the caller marked as stuck, so a scenario can hold a gate down and
   * watch the module time out instead of trusting the fake blindly.
   */
  if ((value & SDM845_GCC_CBCR_ENABLE) && off != B.stuck)
    B.gcc[off / 4u] &= ~SDM845_GCC_CBCR_CLK_OFF;
  return 0;
}

static int clock_barrier(void *cookie) {
  (void)cookie;
  return 0;
}

static int clock_wait(void *cookie, unsigned microseconds) {
  (void)cookie;
  g_now_us += microseconds;
  return 0;
}

static int gmu_now(void *cookie, uint64_t *microseconds) {
  (void)cookie;
  if (!microseconds) return -1;
  *microseconds = g_now_us;
  return 0;
}

static int gmu_wait(void *cookie, unsigned microseconds) {
  (void)cookie;
  g_now_us += microseconds;
  return 0;
}

/* --- the GPUCC window ------------------------------------------------ */

static int gpucc_read(void *cookie, size_t off, uint32_t *value) {
  (void)cookie;
  if (!value || !in_window(off, sizeof B.gpucc)) return -1;
  if (off == Sdm845GpuccCxStatus) {
    *value = (B.gpucc[Sdm845GpuccCxGdscr / 4u] & SDM845_GPUCC_CX_SW_COLLAPSE)
                 ? 0u
                 : SDM845_GPUCC_GDSC_PWR_ON;
    return 0;
  }
  *value = B.gpucc[off / 4u];
  return 0;
}

static int gpucc_write(void *cookie, size_t off, uint32_t value) {
  (void)cookie;
  if (!in_window(off, sizeof B.gpucc)) return -1;
  ++B.gpucc_writes;
  if (off == Sdm845GpuccCxGdscr && !(value & SDM845_GPUCC_CX_SW_COLLAPSE))
    value |= SDM845_GPUCC_GDSC_PWR_ON;
  if (off == Sdm845GpuccGmuRcgCmd) value &= ~SDM845_GPUCC_RCG_CMD_UPDATE;
  B.gpucc[off / 4u] = value;
  return 0;
}

/* --- the DISPCC window ----------------------------------------------- */

static int dispcc_read(void *cookie, size_t off, uint32_t *value) {
  (void)cookie;
  if (!value || !in_window(off, sizeof B.dispcc)) return -1;
  *value = B.dispcc[off / 4u];
  return 0;
}

static int dispcc_write(void *cookie, size_t off, uint32_t value) {
  (void)cookie;
  if (!in_window(off, sizeof B.dispcc)) return -1;
  ++B.dispcc_writes;
  B.dispcc[off / 4u] = value;
  if ((value & SDM845_DISPCC_CBCR_ENABLE) && off != B.stuck)
    B.dispcc[off / 4u] &= ~SDM845_DISPCC_CBCR_CLK_OFF;
  if (off == Sdm845DispccMdpRcgCmd) B.dispcc[off / 4u] &= ~SDM845_DISPCC_RCG_CMD_UPDATE;
  return 0;
}

/* --- the SMMU window ------------------------------------------------- */

static int smmu_read(void *cookie, size_t off, uint32_t *value) {
  (void)cookie;
  if (!value || !in_window(off, sizeof B.smmu)) return -1;
  if (off == Sdm845SmmuGr0Tlbgstatus) {
    *value = 0u; /* the sync lands immediately */
    return 0;
  }
  *value = B.smmu[off / 4u];
  return 0;
}

static int smmu_write(void *cookie, size_t off, uint32_t value) {
  (void)cookie;
  if (!in_window(off, sizeof B.smmu)) return -1;
  ++B.smmu_writes;
  B.smmu[off / 4u] = value;
  return 0;
}

/* --- the GMU, its RSCC and its PDC ----------------------------------- */

static uint32_t *gmu_cell(unsigned window, size_t off, size_t *limit) {
  switch (window) {
    case Sdm845GmuCore:
      *limit = sizeof B.core;
      return (off < *limit) ? &B.core[off / 4u] : NULL;
    case Sdm845GmuRscc:
      *limit = sizeof B.rscc;
      return (off < *limit) ? &B.rscc[off / 4u] : NULL;
    case Sdm845GmuPdc:
      *limit = sizeof B.pdc;
      return (off < *limit) ? &B.pdc[off / 4u] : NULL;
    case Sdm845GmuPdcSeq:
      *limit = sizeof B.pdcseq;
      return (off < *limit) ? &B.pdcseq[off / 4u] : NULL;
    default:
      return NULL;
  }
}

static int gmu_read(void *cookie, unsigned window, size_t off, uint32_t *value) {
  size_t limit = 0;
  uint32_t *cell;
  (void)cookie;
  if (!value || (off % 4u) != 0u) return -1;
  cell = gmu_cell(window, off, &limit);
  if (!cell) return -1;

  if (window == Sdm845GmuRscc && off == RSCC_SEQ_BUSY_DRV0 * 4u) {
    *value = 0u; /* the sequencer finishes at once */
    return 0;
  }
  *value = *cell;

  if (window == Sdm845GmuCore) {
    if (off == GMU_RSCC_CONTROL_ACK * 4u) *value = B.core[GMU_RSCC_CONTROL_REQ];
    if (off == RSCC_RSC_STATUS0_DRV0 * 4u) {
      /* The RSC reports back what the driver asked for in the request word. */
      *value = *cell;
      if (B.core[GMU_RSCC_CONTROL_REQ] & 1u) *value |= (1u << 16);
    }
  }
  return 0;
}

static int gmu_write(void *cookie, unsigned window, size_t off, uint32_t value) {
  size_t limit = 0;
  uint32_t *cell;
  (void)cookie;
  if ((off % 4u) != 0u) return -1;
  cell = gmu_cell(window, off, &limit);
  if (!cell) return -1;
  ++B.gmu_writes;

  if (window == Sdm845GmuCore) {
    if (off == GMU_CM3_SYSRESET * 4u && value == 0u) {
      /* The CM3 came out of reset: post the value this image asks for. */
      uint32_t version = B.core[CM3_DTCM_START + 0xff8];
      B.core[GMU_CM3_FW_INIT_RESULT] =
          (version <= 0x20010004u) ? 0xbabefaceu : 0x100u;
    }
    if (off == GMU_HFI_CTRL_INIT * 4u)
      B.core[GMU_HFI_CTRL_STATUS] |= (value & 1u);
    if (off == GMU_GMU2HOST_INTR_CLR * 4u)
      B.core[GMU_GMU2HOST_INTR_INFO] &= ~value;
    if (off == GMU_AO_HOST_INTERRUPT_CLR * 4u)
      B.core[GMU_AO_HOST_INTERRUPT_STATUS] &= ~value;
    if (off == GMU_HOST2GMU_INTR_SET * 4u) {
      if (value & (1u << OOB_GPU_SET_REQUEST_LEGACY)) {
        B.core[GMU_GMU2HOST_INTR_INFO] |= (1u << OOB_GPU_SET_ACK_LEGACY);
        B.core[GMU_SPTPRAC_PWR_CLK_STATUS] &= ~GX_OFF_BITS;
      }
      if (value & (1u << OOB_BOOT_SLUMBER_REQUEST))
        B.core[GMU_GMU2HOST_INTR_INFO] |= (1u << OOB_BOOT_SLUMBER_ACK);
      if (value & (1u << OOB_GPU_SET_REQUEST)) {
        B.core[GMU_GMU2HOST_INTR_INFO] |= (1u << 31);
        B.core[GMU_SPTPRAC_PWR_CLK_STATUS] &= ~GX_OFF_BITS;
      }
    }
    if (off == GMU_GX_SPTPRAC_POWER_CONTROL * 4u && value == SPTPRAC_POWER_ON)
      B.core[GMU_SPTPRAC_PWR_CLK_STATUS] |= SPTPRAC_READY;
  }
  *cell = value;
  return 0;
}

/* --- the DSI PHY, the DSI controller and the panel ------------------- */

static int phy_read(void *cookie, size_t off, uint32_t *value) {
  (void)cookie;
  if (!value || !in_window(off, sizeof B.phy)) return -1;
  if (off == 0xecu) { /* CMN_PHY_STATUS: the reference generator is up */
    *value = 1u;
    return 0;
  }
  if (off == 0x7a0u) { /* the PLL's COMMON_STATUS_ONE: it locked */
    *value = 1u;
    return 0;
  }
  *value = B.phy[off / 4u];
  return 0;
}

static int phy_write(void *cookie, size_t off, uint32_t value) {
  (void)cookie;
  if (!in_window(off, sizeof B.phy)) return -1;
  B.phy[off / 4u] = value;
  return 0;
}

static int dsi_read(void *cookie, size_t off, uint32_t *value) {
  (void)cookie;
  if (!value || !in_window(off, sizeof B.dsi)) return -1;
  if (off == 0x4u) { /* STATUS0: the DMA engine is never busy here */
    *value = 0u;
    return 0;
  }
  *value = B.dsi[off / 4u];
  return 0;
}

static int dsi_write(void *cookie, size_t off, uint32_t value) {
  (void)cookie;
  if (!in_window(off, sizeof B.dsi)) return -1;
  if (off == 0x8cu && value == 1u) ++B.dsi_triggers;
  B.dsi[off / 4u] = value;
  return 0;
}

static int panel_gpio_write(void *cookie, unsigned gpio, unsigned level) {
  (void)cookie;
  if (gpio >= 32u) return -1;
  B.level[gpio] = level;
  return 0;
}

static int panel_gpio_read(void *cookie, unsigned gpio, unsigned *level) {
  (void)cookie;
  if (gpio >= 32u || !level) return -1;
  *level = B.level[gpio];
  return 0;
}

static int panel_delay(void *cookie, unsigned milliseconds) {
  (void)cookie;
  ++B.panel_delays;
  B.panel_elapsed_ms += milliseconds;
  return 0;
}

static int panel_rail(void *cookie, unsigned microvolts, int on) {
  (void)cookie;
  B.rail_on = on ? 1 : 0;
  B.rail_uv = microvolts;
  return 0;
}

/* --- the board ------------------------------------------------------- */

static const Sdm845PanelPowerStep kReset[] = {{1u, 5u}, {0u, 2u}, {1u, 12u}};

static const Sdm845PanelPowerConfig kPanelConfig = {
    kReset, 3u, SDM845_PANEL_VDDIO_UV, SDM845_PANEL_RESET_GPIO,
    SDM845_PANEL_POC_GPIO, SDM845_PANEL_VCI_GPIO};

static const Sdm845DsiLinkMode kMode = {1080u, 2280u, 112u, 36u, 16u,
                                        36u,   12u,   8u,    60u, 24u,
                                        4u};

/* A sleep-out and a display-on, and the same pair back out. */
static const uint8_t kOn[] = {0x05, 0x01, 0x00, 0x00, 10u, 0x00, 0x02, 0x29u, 0x00,
                              0x15, 0x01, 0x00, 0x00, 0x00, 0x00, 0x02, 0x35u, 0x00};
static const uint8_t kOff[] = {0x05, 0x01, 0x00, 0x00, 40u, 0x00, 0x02, 0x28u, 0x00,
                               0x05, 0x01, 0x00, 0x00, 160u, 0x00, 0x02, 0x10u, 0x00};

static _Alignas(4096) uint8_t g_arena[0x1c000];
static uint8_t g_dma[SDM845_DSI_PANEL_DMA_MAX];
static Sdm845DsiPanelCommand g_commands[8];

static const uint8_t kGfx[] = {0x00, 0x00, 0x40, 0x00, 0x80, 0x00, 0xc0, 0x00,
                               0x00, 0x01, 0x40, 0x01, 0x80, 0x01, 0xa0, 0x01};
static const uint8_t kMx[] = {0x00, 0x00, 0x40, 0x00};
static const uint8_t kCx[] = {0x00, 0x00, 0x30, 0x00};

static void bind_windows(void);

static void reset_board(void) {
  static const size_t gates[] = {
      0x71004u, 0x71018u, 0x7100cu, 0x44038u, /* the six GPU branches */
      0xb00cu,  0xb024u,                        /* the two display bus gates */
  };
  size_t i;

  memset(&B, 0, sizeof B);
  for (i = 0; i < sizeof gates / sizeof gates[0]; ++i)
    B.gcc[gates[i] / 4u] = SDM845_GCC_CBCR_CLK_OFF;
  B.dispcc[Sdm845DispccAhbCbcr / 4u] = SDM845_DISPCC_CBCR_CLK_OFF;
  B.dispcc[Sdm845DispccAxiCbcr / 4u] = SDM845_DISPCC_CBCR_CLK_OFF;
  B.dispcc[Sdm845DispccMdpCbcr / 4u] = SDM845_DISPCC_CBCR_CLK_OFF;
  B.dispcc[Sdm845DispccMdpLutCbcr / 4u] = SDM845_DISPCC_CBCR_CLK_OFF;
  B.dispcc[Sdm845DispccRotCbcr / 4u] = SDM845_DISPCC_CBCR_CLK_OFF;
  B.dispcc[Sdm845DispccVsyncCbcr / 4u] = SDM845_DISPCC_CBCR_CLK_OFF;

  B.gpucc[Sdm845GpuccCxGdscr / 4u] = SDM845_GPUCC_CX_SW_COLLAPSE;
  B.smmu[1] = SMMU_ID1; /* ID1 at 0x004: the geometry the SMMU reports */

  B.core[GMU_CM3_SYSRESET] = 1u;
  B.core[GMU_SPTPRAC_PWR_CLK_STATUS] = GX_OFF_BITS;

  g_now_us = 0;
  bind_windows();
  TestHfiReset();
}

static const Sdm845GccIo kGccTable = {NULL, gcc_read,     gcc_write,
                                      clock_barrier, clock_wait};

static Sdm845GccIo g_gcc;    /* the GCC window, addressable so a plan can point at it */
static Sdm845GccIo g_dispcc; /* the DISPCC window */
static Sdm845GccIo g_phy;    /* the DSI PHY window */
static Sdm845GccIo g_dsi;    /* the DSI controller window */

/* Every window is the same shape, so they differ only in which callback answers. */
static void bind_windows(void) {
  g_gcc = kGccTable;
  g_dispcc = kGccTable;
  g_dispcc.read32 = dispcc_read;
  g_dispcc.write32 = dispcc_write;
  g_phy = kGccTable;
  g_phy.read32 = phy_read;
  g_phy.write32 = phy_write;
  g_dsi = kGccTable;
  g_dsi.read32 = dsi_read;
  g_dsi.write32 = dsi_write;
}

static Sdm845GccIo gcc_io(void) { return g_gcc; }

static Sdm845GmuSmmuIo smmu_io(void) {
  Sdm845GmuSmmuIo io = {NULL, smmu_read, smmu_write, clock_barrier, clock_wait};
  return io;
}

static Sdm845GpuccIo gpucc_io(void) {
  Sdm845GpuccIo io = {NULL, gpucc_read, gpucc_write, clock_barrier, clock_wait};
  return io;
}

static Sdm845PanelPowerIo panel_io(void) {
  Sdm845PanelPowerIo io = {NULL, panel_gpio_write, panel_gpio_read, panel_delay,
                           panel_rail};
  return io;
}

static Sdm845GmuIo gmu_io(void) {
  Sdm845GmuIo io;
  memset(&io, 0, sizeof io);
  io.cookie = NULL;
  io.bytes[Sdm845GmuCore] = sizeof B.core;
  io.bytes[Sdm845GmuRscc] = sizeof B.rscc;
  io.bytes[Sdm845GmuPdc] = sizeof B.pdc;
  io.bytes[Sdm845GmuPdcSeq] = sizeof B.pdcseq;
  io.read32 = gmu_read;
  io.write32 = gmu_write;
  io.barrier = clock_barrier;
  return io;
}

static Sdm845GmuServices gmu_services(void) {
  Sdm845GmuServices services = {NULL, gmu_now, gmu_wait};
  return services;
}

/* One GPU bring-up, exactly the way a caller wires it. */
static Sdm845GpuProbeStatus run_gpu(Sdm845GpuProbeResult *result) {
  AdrenoHfiStartupConfig startup;
  Sdm845GmuStartupLimits limits = {4u, 100u, 1000u, 10000u};
  Sdm845GmuIo io = gmu_io();
  Sdm845GmuServices services = gmu_services();
  Sdm845GccIo gcc = gcc_io();
  Sdm845GpuccIo gpucc = gpucc_io();
  Sdm845GmuSmmuIo smmu = smmu_io();
  Sdm845GpuProbePlan plan;

  memset(result, 0, sizeof *result);
  if (Sdm845GmuBuildStartup(kGfx, sizeof kGfx, kMx, sizeof kMx, kCx, sizeof kCx,
                            &startup) != AdrenoHfiStartupSuccess)
    return Sdm845GpuProbeArgument;

  memset(&plan, 0, sizeof plan);
  plan.gcc = &gcc;
  plan.gpucc = &gpucc;
  plan.gmu_io = &io;
  plan.gmu_services = &services;
  plan.smmu_io = &smmu;
  plan.firmware = Sdm845GmuFirmwareImage;
  plan.firmware_bytes = Sdm845GmuFirmwareImageSize;
  plan.arena = g_arena;
  plan.arena_bytes = sizeof g_arena;
  plan.poll_budget = 512u;
  plan.smmu_sid = SID;
  plan.smmu_cbndx = 0u;
  plan.ttbr0 = TTBR0;
  plan.startup = &startup;
  plan.limits = &limits;
  return Sdm845GpuProbe(&plan, NULL, result);
}

/* One display bring-up, the same way. */
static Sdm845DisplayStatus run_display(Sdm845DisplayResult *result) {
  Sdm845DispccIo dispcc = {&g_gcc, &g_dispcc};
  Sdm845DsiLinkIo link = {&g_phy};
  Sdm845PanelPowerIo panel = panel_io();
  Sdm845DisplayPlan plan;

  memset(result, 0, sizeof *result);
  memset(&plan, 0, sizeof plan);
  plan.dispcc = &dispcc;
  plan.link = &link;
  plan.mode = &kMode;
  plan.panel = &panel;
  plan.panel_config = &kPanelConfig;
  plan.dsi = &g_dsi;
  plan.dma_buffer = g_dma;
  plan.dma_capacity = sizeof g_dma;
  plan.dma_address = 0x8c000000u;
  plan.on_commands = kOn;
  plan.on_bytes = sizeof kOn;
  plan.off_commands = kOff;
  plan.off_bytes = sizeof kOff;
  plan.command_buffer = g_commands;
  plan.command_capacity = 8u;
  return Sdm845DisplayBringUp(&plan, result);
}

static uint32_t gpll0(void) { return B.gcc[GPLL0_REG / 4u]; }

static void expect_gpu_state(const Sdm845GpuProbeResult *gpu) {
  CHECK(gpu->status == Sdm845GpuProbeSuccess);
  CHECK(gpu->bringup.stage == Sdm845GpuBringUpStageCount);
  CHECK(gpu->bringup.completed == 0xfu);
  CHECK((gpu->bringup.gpucc.rcg_cfg_after & SDM845_GPUCC_RCG_CFG_WRITE_MASK) ==
        SDM845_GPUCC_GMU_CFG_200MHZ);
  CHECK(gpu->bringup.gmu.load.phase == 8u);
  CHECK(gpu->bringup.gmu.load.firmware_init_result == 0xbabefaceu);
  CHECK(B.core[GMU_HFI_CTRL_STATUS] & 1u);
  CHECK((B.core[GMU_GMU2HOST_INTR_INFO] & CM3_FATAL_BIT) == 0u);
  CHECK((B.core[GMU_GMU2HOST_INTR_MASK] & CM3_FATAL_BIT) == 0u);
  CHECK((B.core[GMU_AO_HOST_INTERRUPT_STATUS] & AO_FATAL_MASK) == 0u);
  /* HFI v1 is the chip's sequence: INIT, FW_VERSION, the performance table, the bandwidth table
     and TEST -- none of the CORE_FW_START/START pair a newer GMU is sent. */
  CHECK(TestHfiIdCount == 5u);
  CHECK(TestHfiIds[0] == 0u && TestHfiIds[1] == 1u && TestHfiIds[2] == 4u &&
        TestHfiIds[3] == 3u && TestHfiIds[4] == 5u);
}

static void expect_display_state(const Sdm845DisplayResult *display) {
  CHECK(display->status == Sdm845DisplaySuccess);
  CHECK(display->stage == Sdm845DisplayStageCount);
  CHECK(display->completed == 0xfu);
  CHECK(display->dispcc.all_on);
  CHECK((display->dispcc.rcg_cfg_after & SDM845_DISPCC_RCG_CFG_WRITE_MASK) ==
        0x00000405u);
  CHECK(display->link.pll_locked);
  CHECK(display->link.global_clk_on);
  CHECK(display->link.plan.pclk_hz == 174359040u);
  CHECK(display->panel.on);
  CHECK(B.panel_elapsed_ms == 19u);
  CHECK(B.rail_on == 1 && B.rail_uv == SDM845_PANEL_VDDIO_UV);
  CHECK(B.level[SDM845_PANEL_RESET_GPIO] == 1u);
  CHECK(B.level[SDM845_PANEL_POC_GPIO] == 1u);
  CHECK(B.level[SDM845_PANEL_VCI_GPIO] == 1u);
  CHECK(display->commands.commands_sent == 2u);
  CHECK(B.dsi_triggers == 2u);
}

static void expect_backbone(void) {
  /* Every GPU branch kept its vote, and every display branch kept its own. */
  CHECK(B.gcc[0x71004u / 4u] & SDM845_GCC_CBCR_ENABLE);
  CHECK(B.gcc[0x71018u / 4u] & SDM845_GCC_CBCR_ENABLE);
  CHECK(B.gcc[0x7100cu / 4u] & SDM845_GCC_CBCR_ENABLE);
  CHECK(B.gcc[0x44038u / 4u] & SDM845_GCC_CBCR_ENABLE);
  CHECK(B.gcc[0xb00cu / 4u] & SDM845_DISPCC_CBCR_ENABLE);
  CHECK(B.gcc[0xb024u / 4u] & SDM845_DISPCC_CBCR_ENABLE);
  CHECK((B.gcc[0xb00cu / 4u] & SDM845_GCC_CBCR_CLK_OFF) == 0u);
  CHECK((B.gcc[0xb024u / 4u] & SDM845_GCC_CBCR_CLK_OFF) == 0u);
  CHECK((B.gcc[0x71004u / 4u] & SDM845_GCC_CBCR_CLK_OFF) == 0u);
  /* The one register both paths write carries all four votes and nothing else. */
  CHECK(gpll0() == GPLL0_ALL_BOOTED);
}

/* --- the scenarios --------------------------------------------------- */

static void expect_gpu_then_display(void) {
  Sdm845GpuProbeResult gpu;
  Sdm845DisplayResult display;

  reset_board();
  CHECK(run_gpu(&gpu) == Sdm845GpuProbeSuccess);
  expect_gpu_state(&gpu);
  CHECK(gpll0() == (GPLL0_GPU_MAIN | GPLL0_GPU_DIV));

  CHECK(run_display(&display) == Sdm845DisplaySuccess);
  expect_display_state(&display);
  expect_backbone();

  /* The GPU's own state is still what it was before the display ran. */
  CHECK((B.gpucc[Sdm845GpuccGmuRcgCfg / 4u] & SDM845_GPUCC_RCG_CFG_WRITE_MASK) ==
        SDM845_GPUCC_GMU_CFG_200MHZ);
  CHECK(B.core[GMU_HFI_CTRL_STATUS] & 1u);
  /* A legacy cold start leaves the a650 family's two CX FAL interfaces alone. */
  CHECK(B.core[GMU_CX_FALNEXT_INTF] == 0u);
  CHECK(B.core[GMU_CX_FAL_INTF] == 0u);
}

static void expect_display_then_gpu(void) {
  Sdm845GpuProbeResult gpu;
  Sdm845DisplayResult display;

  reset_board();
  CHECK(run_display(&display) == Sdm845DisplaySuccess);
  expect_display_state(&display);
  CHECK(gpll0() == (GPLL0_DSP_MAIN | GPLL0_DSP_DIV));

  CHECK(run_gpu(&gpu) == Sdm845GpuProbeSuccess);
  expect_gpu_state(&gpu);
  expect_backbone();

  /* The display's own state is still what it was before the GPU ran. */
  CHECK((B.dispcc[Sdm845DispccMdpRcgCfg / 4u] & SDM845_DISPCC_RCG_CFG_WRITE_MASK) ==
        0x00000405u);
  CHECK(B.panel_elapsed_ms == 19u);
  CHECK(B.level[SDM845_PANEL_VCI_GPIO] == 1u);
}

static void expect_display_fails_gpu_stands(void) {
  Sdm845GpuProbeResult gpu;
  Sdm845DisplayResult display;

  reset_board();
  B.stuck = 0xb024u; /* the display's AXI gate never lifts */

  CHECK(run_display(&display) == Sdm845DisplayDispccError);
  CHECK(display.stage == Sdm845DisplayStageDispcc);
  CHECK(display.completed == 0x0u);
  CHECK(display.dispcc_status == Sdm845DispccTimeout);
  /* It stopped where it stopped: the panel was never powered, the link never ran. */
  CHECK(B.rail_on == 0);
  CHECK(B.level[SDM845_PANEL_RESET_GPIO] == 0u);
  CHECK(B.phy[0x24u / 4u] == 0u);
  CHECK(B.dsi_triggers == 0u);
  /* The votes it had already cast are still there. */
  CHECK(gpll0() == (GPLL0_DSP_MAIN | GPLL0_DSP_DIV));

  /* The GPU comes up anyway, on the same board, one register later. */
  CHECK(run_gpu(&gpu) == Sdm845GpuProbeSuccess);
  expect_gpu_state(&gpu);
  CHECK(gpll0() == GPLL0_ALL_BOOTED);
  CHECK(B.gcc[0xb024u / 4u] & SDM845_DISPCC_CBCR_ENABLE);
}

static void expect_refusals(void) {
  Sdm845DisplayResult display;
  Sdm845DisplayPlan plan = {0};

  reset_board();
  CHECK(Sdm845DisplayBringUp(&plan, &display) == Sdm845DisplayArgument);
  CHECK(Sdm845DisplayBringUp(NULL, &display) == Sdm845DisplayArgument);
  CHECK(Sdm845DisplayBringUp(&plan, NULL) == Sdm845DisplayArgument);
  /* Nothing was touched by any of that. */
  CHECK(B.gcc_writes == 0u);
  CHECK(B.dispcc_writes == 0u);
  CHECK(B.gmu_writes == 0u);
}

static void expect_stage_names(void) {
  CHECK(strcmp(Sdm845DisplayStageName(Sdm845DisplayStageDispcc), "dispcc") == 0);
  CHECK(strcmp(Sdm845DisplayStageName(Sdm845DisplayStageLink), "link") == 0);
  CHECK(strcmp(Sdm845DisplayStageName(Sdm845DisplayStagePanel), "panel") == 0);
  CHECK(strcmp(Sdm845DisplayStageName(Sdm845DisplayStageCommands), "commands") == 0);
  CHECK(strcmp(Sdm845DisplayStageName(Sdm845DisplayStageCount), "complete") == 0);
}

int main(void) {
  expect_gpu_then_display();
  expect_display_then_gpu();
  expect_display_fails_gpu_stands();
  expect_refusals();
  expect_stage_names();

  printf("sdm845-boot-path: %u checks, %u failures\n", g_checks, g_failures);
  if (g_failures == 0u)
    printf("sdm845-boot-path: the GPU path and the display path shared one GPLL0 "
           "register in both orders, kept every vote, and a display that failed "
           "still left the GPU able to come up\n");
  return g_failures == 0u ? 0 : 1;
}