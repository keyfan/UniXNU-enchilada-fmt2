/** @file
  Put XNU's early panic message on the panel.

  XNU keeps its panic log at the physical range board.toml's
  [kernel] panic_log names (0xac300000, 1 MiB) and its DT carries that range as
  the pram node, so pe_init.c's check_for_panic_log() would map it and the
  panic path would write the message there.  That never happens on this board:
  the kernel panics inside arm_vm_init(), before PE_create_console() calls
  check_for_panic_log() and before debug_log_init() gives debug_putc a buffer
  (osfmk/kern/debug.c: debug_buf_size starts at 0).  At that point gPanicBase is
  still NULL, so the text has nowhere to go.

  The panic screen hook (scripts/xnu-panic-screen.c) is the one thing that does
  run, and it can reach this range through the bootstrap V=P mapping, which is
  still installed until arm_vm_init() reaches pmap_bootstrap().  So the record
  is written by the hook, and this driver reads it on the next boot.

  Two jobs:

    * a record is present -> print it and spin.  Nothing after this driver
      (BDS, DarwinBoot's banner) runs, so the panel keeps the text and the
      phone can be photographed.
    * no record, no marker -> write a marker and let the boot continue.  If the
      next boot finds that marker, then a PSCI SYSTEM_RESET leaves DRAM contents
      alone and the whole channel works; if it does not, the reset clears DRAM
      and the record has to be read without a reset (a different experiment).
    * no record, marker present -> print it and spin.  The marker surviving is
      itself the answer, and the panel is the only place it can be read.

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

#define PANIC_BASE      0xac300000ULL
#define PANIC_SIZE      0x100000ULL
#define PANIC_MAGIC     0x52504e58554e4958ULL   /* "XUNXPNR": a message the kernel left */
#define MARK_MAGIC      0x4b524d58554e4958ULL   /* "XUNXMRK": this driver's survival marker */
#define PANIC_TEXT_MAX  0xF0000ULL              /* the 1 MiB less the header */
#define PANIC_HEADER    16ULL

typedef struct {
  UINT64  Magic;
  UINT32  Length;
  UINT32  Generation;
  CHAR8   Text[1];
} PANIC_RECORD;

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
  AsciiPrint ("XNU PANIC RECORD: %u bytes\r\n", Record->Length);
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

  MapRange ("panic record", PANIC_BASE, PANIC_BASE + PANIC_SIZE);

  Record = (volatile PANIC_RECORD *)(UINTN)PANIC_BASE;
  if ((Record->Magic == PANIC_MAGIC) &&
      (Record->Length > 0) &&
      (Record->Length < PANIC_TEXT_MAX))
  {
    DEBUG ((DEBUG_ERROR, "PANICRELAY: record present, %u bytes, generation %u\n", Record->Length, Record->Generation));
    PrintRecord ((CONST PANIC_RECORD *)Record);
    CpuDeadLoop ();
  }

  /* A marker from an earlier boot: the kernel ran, reset the phone without
   * leaving a record, and DRAM still holds what this driver wrote.  Print that
   * and spin -- it is the answer to the question the marker exists for, and a
   * photograph is the only way to read it. */
  if (Record->Magic == MARK_MAGIC) {
    AsciiPrint ("DRAM SURVIVED %u: no panic record, the range still holds the marker\r\n", Record->Generation);
    DEBUG ((DEBUG_ERROR, "PANICRELAY: marker survived, generation %u\n", Record->Generation));
    CpuDeadLoop ();
  }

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
