/** @file
  Put XNU's early panic message on the panel.

  XNU keeps its panic log at the physical range board.toml's
  [payload.adt] panic_log names and its DT carries that range as the pram node,
  so pe_init.c's check_for_panic_log() would map it and the panic path would
  write the message there.  That never happens on this board:
  the kernel panics inside arm_vm_init(), before PE_create_console() calls
  check_for_panic_log() and before debug_log_init() gives debug_putc a buffer
  (osfmk/kern/debug.c: debug_buf_size starts at 0).  At that point gPanicBase is
  still NULL, so the text has nowhere to go.

  The panic screen hook (scripts/xnu-panic-screen.c) is the one thing that does
  run.  It writes the record into a page of the kernel's own writable data
  (PANIC_SLOT, the page holding _panic_text_len), because the physical range it
  would otherwise use is not reachable from where the panic happens.  This
  driver does not know that page's physical address, so it finds the record by
  walking the GCD descriptors and reading the pages that are write-back memory,
  looking for the magic.  Measured on 2026-12-04 the kernel is loaded at
  0xac404000, so that page is around 0xacf50000.

  Two jobs:

    * a record is present -> print it, hold the panel, boot on.
    * no record, marker present -> print that, hold the panel, boot on.  The
      marker surviving is itself the answer to whether a PSCI SYSTEM_RESET
      leaves DRAM alone.
    * neither -> say what is there, hold the panel, then write the marker and
      boot on.  The line is the experiment: if it never appears on the panel,
      this driver is not being dispatched, and no record can be read however
      well the kernel writes it.

  Every branch holds the panel with gBS->Stall() and then returns: a dead loop
  would leave the phone hanging in firmware on every boot, and the phone has to
  keep falling back to the other slot on its own.

  The marker file has no hardware address hard-coded beyond the range the
  board already declares for this purpose.
**/

#include <PiDxe.h>
#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/GraphicsOutput.h>

#define PANIC_BASE      0xb0800000ULL
#define PANIC_SIZE      0x100000ULL
/* The kernel writes the record into a page of its own writable data, so its
 * physical address is the kernel's load address plus a fixed offset -- which
 * the driver cannot know before the kernel is loaded.  It scans DRAM for the
 * magic instead.  The kernel is loaded low on this board (0xac4a4000 on the
 * 2026-12-04 hand-off), so the window below is where the record lands. */
#define KERNEL_WINDOW_START 0xac000000ULL
#define KERNEL_WINDOW_END   0xb0000000ULL
#define REC_SCAN_STEP       0x1000ULL
/* Where the record should land: the kernel loads at 0xac400000 (read off the
 * loader's hand-off line) and PANIC_SLOT sits 0xb4c000 into the image. */
#define RECORD_PAGE         0xacff0000ULL
#define MACHO_MAGIC         0xFEEDFACFu
#define PANIC_SLOT_OFFSET   0xb4c000ULL
#define PANIC_MAGIC     0x52504e58554e4958ULL   /* "XUNXPNR": a message the kernel left */
#define MARK_MAGIC      0x4b524d58554e4958ULL   /* "XUNXMRK": this driver's survival marker */
#define PANIC_TEXT_MAX  0xF0000ULL              /* the 1 MiB less the header */
#define PANIC_HEADER    16ULL
#define HOLD_US         8000000ULL  /* how long the answer stays on the panel */

/* The console is still the serial port when this driver is dispatched: ConSplitter and
 * GraphicsConsole start later, so AsciiPrint goes to a wire nobody can see on a phone --
 * and a blocked serial write there hangs the boot with nothing on the panel.
 * DEBUG(), by contrast, reaches the panel (the driver's own lines appear in the DXE log
 * photographed on 2026-12-05), so every sentence this driver says goes through DEBUG.
 * The colour fill stays as a second answer for a reader who cannot read small text. */
#define PANEL_RED       0x00C00000U  /* nothing at all: this driver's first run, or DRAM cleared */
#define PANEL_BLUE      0x000000C0U  /* the marker survived: DRAM outlives PSCI SYSTEM_RESET */
#define PANEL_GREEN     0x0000C000U  /* a panic record is there and can be read */

typedef struct {
  UINT64  Magic;
  UINT32  Length;
  UINT32  Generation;
  CHAR8   Text[1];
} PANIC_RECORD;

/* The colour fill paints over whatever the log already holds, so the sweep's
 * own lines have to be written after the panel is cleared.  Everything the
 * sweep wants to say is collected here and flushed once, after FillPanel(). */
STATIC CHAR8  mReport[1536];
STATIC UINTN  mReportLen;

STATIC
VOID
Report (
  IN CONST CHAR8  *Fmt,
  ...
  )
{
  VA_LIST  Marker;

  if (mReportLen >= sizeof (mReport) - 1) {
    return;
  }
  VA_START (Marker, Fmt);
  mReportLen += AsciiVSPrint (mReport + mReportLen, sizeof (mReport) - mReportLen, Fmt, Marker);
  VA_END (Marker);
  if (mReportLen > sizeof (mReport) - 1) {
    mReportLen = sizeof (mReport) - 1;
  }
  mReport[mReportLen] = 0;
}

STATIC
VOID
FlushReport (
  VOID
  )
{
  UINTN  At;
  UINTN  End;
  CHAR8  Hold;

  /* DebugPrint expands its format into a fixed buffer, so a long report is
   * handed over in pieces instead of being truncated. */
  for (At = 0; At < mReportLen; At = End) {
    End = At + 400;
    if (End > mReportLen) {
      End = mReportLen;
    }
    Hold = mReport[End];
    mReport[End] = 0;
    DEBUG ((DEBUG_ERROR, "%a", mReport + At));
    mReport[End] = Hold;
  }
  mReport[0] = 0;
  mReportLen = 0;
}

STATIC
VOID
MapRange (
  IN CONST CHAR8  *What,
  IN UINT64       Start,
  IN UINT64       End
  )
{
  EFI_STATUS                       Status;
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Descriptor;
  EFI_PHYSICAL_ADDRESS             Base;
  EFI_PHYSICAL_ADDRESS             Limit;
  EFI_PHYSICAL_ADDRESS             PieceEnd;
  EFI_PHYSICAL_ADDRESS             Address;

  Base  = Start & ~(UINT64)EFI_PAGE_MASK;
  Limit = ALIGN_VALUE (End, EFI_PAGE_SIZE);
  while (Base < Limit) {
    Status = gDS->GetMemorySpaceDescriptor (Base, &Descriptor);
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "PANICRELAY: no GCD descriptor for 0x%lx %r\n", Base, Status));
      return;
    }

    PieceEnd = MIN (Limit, Descriptor.BaseAddress + Descriptor.Length);
    if (Descriptor.GcdMemoryType == EfiGcdMemoryTypeNonExistent) {
      Status = gDS->AddMemorySpace (EfiGcdMemoryTypeReserved, Base, PieceEnd - Base, EFI_MEMORY_WB);
      if (!EFI_ERROR (Status)) {
        Status = gDS->SetMemorySpaceAttributes (Base, PieceEnd - Base, EFI_MEMORY_WB);
      }
    } else if (Descriptor.GcdMemoryType == EfiGcdMemoryTypeSystemMemory) {
      Address = Base;
      Status  = gBS->AllocatePages (
                       AllocateAddress,
                       EfiBootServicesData,
                       EFI_SIZE_TO_PAGES (PieceEnd - Base),
                       &Address
                       );
    } else {
      Status = EFI_SUCCESS;
    }

    DEBUG ((
      DEBUG_ERROR,
      "PANICRELAY: %a 0x%lx-0x%lx type %u %r\n",
      What,
      Base,
      PieceEnd - 1,
      (UINT32)Descriptor.GcdMemoryType,
      Status
      ));
    Base = PieceEnd;
  }
}

STATIC
VOID
HoldPanel (
  VOID
  )
{
  /* The panel is the only output this board has, and a photograph is the
   * reader, so the line has to stay up long enough to be filmed. */
  gBS->Stall ((UINTN)HOLD_US);
}

STATIC
VOID
PrintRecord (
  IN CONST PANIC_RECORD  *Record
  )
{
  CHAR16  Text[1024];
  UINTN   Length;
  UINTN   Index;
  UINTN   Out;

  if ((gST == NULL) || (gST->ConOut == NULL)) {
    return;
  }

  Length = Record->Length;
  if (Length > PANIC_TEXT_MAX) {
    Length = PANIC_TEXT_MAX;
  }

  gST->ConOut->OutputString (gST->ConOut, L"\r\n");
  DEBUG ((DEBUG_ERROR, "XNU PANIC RECORD: %u bytes\n", Record->Length));
  gST->ConOut->OutputString (gST->ConOut, L"----------------------------------------\r\n");

  /* One line at a time, widened to CHAR16: OutputString takes UTF-16 and the
   * record is ASCII.  Text is not necessarily NUL terminated when the kernel
   * filled the range, so the length is the authority. */
  for (Index = 0, Out = 0; Index < Length; Index++) {
    if (Record->Text[Index] == '\n' || Out == ARRAY_SIZE (Text) - 2) {
      Text[Out++] = L'\r';
      Text[Out++] = L'\n';
      Text[Out]   = L'\0';
      gST->ConOut->OutputString (gST->ConOut, Text);
      Out = 0;
      if (Record->Text[Index] == '\n') {
        continue;
      }
    }
    if ((Record->Text[Index] >= 0x20) && (Record->Text[Index] < 0x7f)) {
      Text[Out++] = (CHAR16)Record->Text[Index];
    }
  }
  if (Out != 0) {
    Text[Out] = L'\0';
    gST->ConOut->OutputString (gST->ConOut, Text);
  }
  gST->ConOut->OutputString (gST->ConOut, L"\r\n");
}

STATIC
volatile PANIC_RECORD *
FindRecord (
  VOID
  )
{
  EFI_STATUS                       Status;
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Descriptor;
  UINT64                           Address;
  UINT32                           Pages;
  UINT32                           NonZero;
  UINT64                           FirstNonZero;
  UINT64                           KernelBase;
  UINT64                           Page;
  UINTN                            Probe;
  volatile PANIC_RECORD           *Candidate;
  STATIC CONST UINT64              Probes[] = { 0xac400000ULL, 0xac4a4000ULL, 0xacf4c000ULL, 0xacff0000ULL, 0xb0800000ULL };

  /* The GCD is not a map of DRAM on this board: on 2026-12-05 it reported the
   * whole 0xa0000000-0xb07fffff span as type 0 (NonExistent), even though the
   * kernel was loaded into it.  Following descriptors therefore skipped exactly
   * the memory the record lands in.  What does work is MapRange(): it tells the
   * firmware a range exists and asks for write-back, the page tables get built,
   * and a read then succeeds (that is how the marker at 0xb0800000 is read).
   *
   * So: claim the window the kernel image occupies, then read every page in it.
   * The loader put the kernel at 0xac4a4000 with its image ending near
   * 0xad6f0000; 0xac000000..0xae000000 covers it with room on both sides, and
   * a page of the kernel's own data anywhere in there is what is being looked
   * for.  Only 8 MiB is touched, so a wrong guess costs a second, not a boot. */
  MapRange ("kernel window", KERNEL_WINDOW_START, KERNEL_WINDOW_END);

  Pages = 0;
  NonZero = 0;
  FirstNonZero = 0;
  KernelBase = 0;
  for (Address = KERNEL_WINDOW_START; Address < KERNEL_WINDOW_END; Address += REC_SCAN_STEP) {
    Candidate = (volatile PANIC_RECORD *)(UINTN)Address;
    Pages++;
    if ((KernelBase == 0) && ((UINT32)Candidate->Magic == MACHO_MAGIC)) {
      KernelBase = Address;
      Report ("PANICRELAY: kernel image at 0x%lx\n", Address);
    }
    if (Candidate->Magic == PANIC_MAGIC) {
      Report (
        "PANICRELAY: found 0x%lx after %u pages\n",
        Address,
        Pages
        );
      return Candidate;
    }
    if ((Candidate->Magic != 0) && (FirstNonZero == 0)) {
      FirstNonZero = Address;
    }
    if (Candidate->Magic != 0) {
      NonZero++;
    }
  }

  Report (
    "PANICRELAY: scanned %u pages in 0x%lx-0x%lx, %u non-zero, no record\n",
    Pages,
    (UINT64)KERNEL_WINDOW_START,
    (UINT64)KERNEL_WINDOW_END - 1,
    NonZero
    );
  if (FirstNonZero != 0) {
    Report ("PANICRELAY: first non-zero page was 0x%lx\n", FirstNonZero);
  }

  for (Probe = 0; Probe < ARRAY_SIZE (Probes); Probe++) {
    Status = gDS->GetMemorySpaceDescriptor (Probes[Probe], &Descriptor);
    if (EFI_ERROR (Status)) {
      Report ("PANICRELAY: probe 0x%lx: %r\n", Probes[Probe], Status);
      continue;
    }
    Report (
      "PANICRELAY: probe 0x%lx type %u attr 0x%lx len 0x%lx\n",
      Probes[Probe],
      (UINT32)Descriptor.GcdMemoryType,
      Descriptor.Attributes,
      Descriptor.Length
      );
  }

  /* Four words of the page the record should be on: zeros mean the hook never
   * wrote, anything else means it did and the address above is where to look
   * next time. */
  Page = KernelBase ? (KernelBase + PANIC_SLOT_OFFSET) : (UINT64)RECORD_PAGE;
  if ((Page >= KERNEL_WINDOW_START) && (Page < KERNEL_WINDOW_END)) {
    volatile UINT64  *Words = (volatile UINT64 *)(UINTN)Page;
    Report (
      "PANICRELAY: page 0x%lx words %016lx %016lx %016lx %016lx\n",
      Page,
      Words[0],
      Words[1],
      Words[2],
      Words[3]
      );
  } else {
    Report ("PANICRELAY: record page 0x%lx is outside the window\n", Page);
  }

  return NULL;
}

STATIC
VOID
FillPanel (
  IN UINT32  Colour
  )
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL  *Gop;
  UINT32                        *Pixels;
  UINTN                         Width;
  UINTN                         Height;
  UINTN                         Stride;
  UINTN                         X;
  UINTN                         Y;

  if (EFI_ERROR (gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&Gop))) {
    return;
  }
  if ((Gop->Mode == NULL) || (Gop->Mode->Info == NULL) || (Gop->Mode->FrameBufferBase == 0)) {
    return;
  }

  Width  = Gop->Mode->Info->HorizontalResolution;
  Height = Gop->Mode->Info->VerticalResolution;
  Stride = Gop->Mode->Info->PixelsPerScanLine;
  Pixels = (UINT32 *)(UINTN)Gop->Mode->FrameBufferBase;

  for (Y = 0; Y < Height; Y++) {
    for (X = 0; X < Width; X++) {
      Pixels[Y * Stride + X] = Colour;
    }
  }
}

EFI_STATUS
EFIAPI
EnchiladaPanicRelayDxeEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  volatile PANIC_RECORD  *Record;
  UINT32                 Generation;
  CHAR8                  Marker[32];
  UINT32                 MarkerLength;
  UINTN                  i;
  CHAR8                  c;

  MapRange ("panic record", PANIC_BASE, PANIC_BASE + PANIC_SIZE);
  DEBUG ((DEBUG_ERROR, "PANICRELAY: scan start\n"));

  /* The record is in the kernel's own data, wherever the kernel was loaded;
   * find it by its magic before falling back to the marker range. */
  Record = FindRecord ();
  DEBUG ((DEBUG_ERROR, "PANICRELAY: scan done, record 0x%lx\n", (UINT64)(UINTN)Record));
  if (Record == NULL) {
    Record = (volatile PANIC_RECORD *)(UINTN)PANIC_BASE;
  }

  /* Say what is there before deciding anything.  Whether this driver runs at all
   * is one of the unknowns, and one line on the panel settles it: if the line
   * never appears, the driver is not being dispatched and no record can be read
   * however well the kernel writes it. */
  DEBUG ((
    DEBUG_ERROR,
    "PANICRELAY: at 0x%lx magic 0x%lx length %u\n",
    (UINT64)(UINTN)Record,
    (UINT64)Record->Magic,
    (UINT32)Record->Length
    ));

  if ((Record->Magic == PANIC_MAGIC) &&
      (Record->Length > 0) &&
      (Record->Length < PANIC_TEXT_MAX))
  {
    /*
      The text has to be on the panel, not on the serial line: panic() writes the file
      and the line into the first two hundred bytes, and a photograph of those two
      hundred bytes is worth more than any later retry.
    */
    FillPanel (PANEL_GREEN);
    FlushReport ();
    DEBUG ((DEBUG_ERROR, "PANICRELAY: RECORD, %u bytes\n", (UINT32)Record->Length));
    for (i = 0; (i < Record->Length) && (i < 2000); i++) {
      c = Record->Text[i];
      if (c == '\n') {
        AsciiPrint ("\r\n");
      } else if ((c >= 0x20) && (c < 0x7f)) {
        AsciiPrint ("%c", c);
      } else if (c == '\t') {
        AsciiPrint ("  ");
      }
    }
    AsciiPrint ("\r\nPANICRELAY: end of record\r\n");
    PrintRecord ((CONST PANIC_RECORD *)Record);
    /*
      A record is the one answer worth stopping for: hold it on the panel for good, so
      it can be read whenever somebody looks, and let the power button start the phone
      again.  Nothing is gained by rebooting here -- the kernel has already panicked.
    */
    CpuDeadLoop ();
    return EFI_SUCCESS;
  }

  /* A marker from an earlier boot: the kernel ran, reset the phone without
   * leaving a record, and DRAM still holds what this driver wrote.  Print that
   * and spin -- it is the answer to the question the marker exists for, and a
   * photograph is the only way to read it. */
  if (Record->Magic == MARK_MAGIC) {
    FillPanel (PANEL_BLUE);
    FlushReport ();
    DEBUG ((DEBUG_ERROR, "DRAM SURVIVED %u: no panic record, the range still holds the marker\n", (UINT32)Record->Generation));
    DEBUG ((DEBUG_ERROR, "PANICRELAY: marker survived, generation %u\n", Record->Generation));
    HoldPanel ();
    return EFI_SUCCESS;
  }

  /* Nothing at all.  The line above is the experiment -- it answers whether
   * this driver is dispatched -- so hold it on the panel long enough to film,
   * then let the boot continue: the kernel needs its run, and the marker below
   * needs its chance to survive the reset. */
  FillPanel (PANEL_RED);
  FlushReport ();
  DEBUG ((DEBUG_ERROR, "PANICRELAY: nothing at 0x%lx, holding the panel %u s\n", (UINT64)PANIC_BASE, (UINT32)(HOLD_US / 1000000)));
  HoldPanel ();

  /* No message and no marker: first boot of this driver.  Write the marker so
   * the next boot can answer whether a PSCI SYSTEM_RESET keeps DRAM. */
  Generation = 1;
  MarkerLength = AsciiSPrint (
                   Marker,
                   sizeof (Marker),
                   "DRAM SURVIVED %u",
                   Generation
                   );
  if (MarkerLength >= sizeof (Marker)) {
    MarkerLength = sizeof (Marker) - 1;
  }
  Record->Length     = 0;
  CopyMem ((VOID *)(UINTN)Record->Text, Marker, MarkerLength);
  Record->Generation = Generation;
  Record->Length     = MarkerLength;
  Record->Magic      = MARK_MAGIC;

  DEBUG ((DEBUG_ERROR, "PANICRELAY: no record, marker written, generation %u\n", Generation));
  return EFI_SUCCESS;
}
