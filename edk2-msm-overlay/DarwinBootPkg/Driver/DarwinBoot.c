// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Uefi.h>
#include <Guid/FileInfo.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiLib.h>
#include <Guid/HobList.h>
#include <Protocol/UniXNULoader.h>
#include <Protocol/BlockIo.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/SimpleFileSystem.h>
#include "BootArgs.h"
#include "BootVideo.h"
#include "PackedRamdisk.h"
#include "WindowSize.h"
#include "MemoryWindow.h"
#include "LoaderInputs.h"

#define WINDOW_SIZE  SIZE_256MB
#define BLOCK_SIZE   SIZE_2MB
// The largest kernel file read: the default window. A macOS kernel collection is about 137 MiB; the window check
// below still bounds the kernel with everything placed after it.
#define KERNEL_LIMIT SIZE_256MB

//
// From MdeModulePkg/Library/LzmaCustomDecompressLib/LzmaDecompressLibInternal.h.
// The declarations are module-private there, so a consumer that is not that library
// declares them itself rather than including a private header.
//
// THESE PROTOTYPES WERE WRONG ONCE AND IT COST A FLASH CYCLE. The real ones
// (tianocore/edk2, LzmaDecompressLibInternal.h) are:
//
//   LzmaUefiDecompressGetInfo (Source, SourceSize, UINT32 *DestinationSize,
//                              UINT32 *ScratchSize);
//   LzmaUefiDecompress        (Source, UINTN SourceSize, Destination, Scratch);
//
// Two details matter:
//   - DestinationSize is a UINT32, not a UINT64: a UINT64* here leaves the top
//     half of the caller's variable uninitialised.
//   - LzmaUefiDecompress takes FOUR arguments. It has no size parameter; it trusts
//     the "original size" field inside the stream. A fifth (DestinationSize)
//     argument shifts everything right: the library receives the declared size as
//     its Scratch pointer and writes into it. That is exactly what the phone
//     reported on 2026-11-26 -- FAR 0x10B00F0 = 17,498,352 = the uncompressed
//     size, "Translation fault, third level", before AllocateWindow() was reached.
//
RETURN_STATUS
EFIAPI
LzmaUefiDecompressGetInfo (
  IN  CONST VOID  *Source,
  IN  UINT32      SourceSize,
  OUT UINT32      *DestinationSize,
  OUT UINT32      *ScratchSize
  );

RETURN_STATUS
EFIAPI
LzmaUefiDecompress (
  IN CONST VOID  *Source,
  IN UINTN       SourceSize,
  IN OUT VOID    *Destination,
  IN OUT VOID    *Scratch
  );
#define MAX_SEGMENTS 64

typedef struct {
  UINT64  Address;
  UINT64  Size;
  UINT64  FileOffset;
  UINT64  FileSize;
  UINT32  Protection;
} SEGMENT;

typedef struct {
  SEGMENT  Segments[MAX_SEGMENTS];
  UINTN    Count;
  UINT64   Base;
  UINT64   End;
  UINT64   Entry;
} KERNEL;

// Where the parts of the loaded image go, and the bytes they take from the start of the window.
typedef struct {
  UINT64  Args;
  UINT64  Tree;
  UINT64  Ramdisk;
  UINT64  TrustCache;
  UINT64  Addon;
  UINT64  Policy;
  UINT64  Used;
} LAYOUT;

STATIC EFI_HANDLE  mImage;
UINT64 EFIAPI DarwinCurrentEl (VOID);
VOID EFIAPI DarwinEnter (UINT64 Args, UINT64 Entry, UINT64 Memory, UINT64 Size, UINT64 VideoBase, UINT64 VideoBytes);
VOID EFIAPI DarwinFlush (UINT64 Memory, UINT64 Size);

#define READ_SYSREG(Name)  ({ UINT64 Value_; __asm__ volatile ("mrs %0, " #Name : "=r" (Value_)); Value_; })

STATIC UINT32 U32 (CONST VOID *P) { return ReadUnaligned32 ((CONST UINT32 *)P); }
STATIC UINT64 U64 (CONST VOID *P) { return ReadUnaligned64 ((CONST UINT64 *)P); }

STATIC
EFI_STATUS
ReadBootVideo (UINT64 Video[6])
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL           *Gop;
  EFI_STATUS                            Status;

  ZeroMem (Video, 6 * sizeof (*Video));
  Status = gBS->HandleProtocol (gST->ConsoleOutHandle, &gEfiGraphicsOutputProtocolGuid, (VOID **)&Gop);
  if (EFI_ERROR (Status)) {
    Status = gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&Gop);
  }
  if (Status == EFI_NOT_FOUND) { return EFI_SUCCESS; }
  if (EFI_ERROR (Status)) { return Status; }
  return DarwinBootVideoFromGop (Gop, Video);
}

STATIC
EFI_STATUS
ReadFile (
  EFI_FILE_PROTOCOL *Root,
  CONST CHAR16      *Path,
  UINTN             Limit,
  VOID              **Data,
  UINTN             *Size
  )
{
  EFI_STATUS         Status;
  EFI_FILE_PROTOCOL  *File;
  EFI_FILE_INFO      *Info;
  UINTN              InfoSize;
  UINTN              Actual;

  *Data = NULL;
  *Size = 0;
  Status = Root->Open (Root, &File, (CHAR16 *)Path, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status)) { return Status; }
  Info = NULL;
  InfoSize = 0;
  Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, NULL);
  if (Status != EFI_BUFFER_TOO_SMALL) { goto Done; }
  Info = AllocatePool (InfoSize);
  if (Info == NULL) { Status = EFI_OUT_OF_RESOURCES; goto Done; }
  Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, Info);
  if (EFI_ERROR (Status)) { goto Done; }
  if ((Info->Attribute & EFI_FILE_DIRECTORY) || (Info->FileSize == 0) || (Info->FileSize > Limit)) {
    Print (L"DARWINBOOT: %s attr %lx size %lu limit %lu\n", Path, (UINT64)Info->Attribute, (UINT64)Info->FileSize, (UINT64)Limit);
    Status = EFI_BAD_BUFFER_SIZE;
    goto Done;
  }
  *Size = (UINTN)Info->FileSize;
  *Data = AllocatePool (*Size);
  if (*Data == NULL) { Status = EFI_OUT_OF_RESOURCES; goto Done; }
  Actual = *Size;
  Status = File->Read (File, &Actual, *Data);
  if (!EFI_ERROR (Status) && (Actual != *Size)) { Status = EFI_DEVICE_ERROR; }
Done:
  if (Info != NULL) { FreePool (Info); }
  File->Close (File);
  if (EFI_ERROR (Status) && (*Data != NULL)) { FreePool (*Data); *Data = NULL; }
  return Status;
}

STATIC
EFI_STATUS
ParseKernelHeader (CONST UINT8 *Data, UINTN Size, UINTN Header, KERNEL *Kernel)
{
  UINTN    Offset;
  UINTN    End;
  UINTN    Index;
  UINTN    Other;
  UINT32   Count;
  UINT32   Command;
  UINT32   Length;
  SEGMENT  *Segment;
  BOOLEAN  HasEntry;
  BOOLEAN  Executable;

  if ((Header > Size) || (Size - Header < 32) ||
      (U32 (Data + Header) != 0xfeedfacf) || (U32 (Data + Header + 4) != 0x100000c) ||
      (((U32 (Data + Header + 8) & 0x00ffffff) != 0) &&
       ((U32 (Data + Header + 8) & 0x00ffffff) != 2)) ||
      ((U32 (Data + Header + 12) != 2) &&
       ((Header != 0) || (U32 (Data + Header + 12) != 12)))) {
    return EFI_UNSUPPORTED;
  }
  if (U32 (Data + Header + 20) > Size - Header - 32) { return EFI_LOAD_ERROR; }
  ZeroMem (Kernel, sizeof (*Kernel));
  Count = U32 (Data + Header + 16);
  End = Header + 32 + U32 (Data + Header + 20);
  Offset = Header + 32;
  HasEntry = FALSE;
  for (Index = 0; Index < Count; Index++) {
    if (End - Offset < 8) { return EFI_LOAD_ERROR; }
    Command = U32 (Data + Offset);
    Length = U32 (Data + Offset + 4);
    if ((Length < 8) || (Length & 7) || (Length > End - Offset)) { return EFI_LOAD_ERROR; }
    if (Command == 0x19) {
      if ((Length < 72) || (U32 (Data + Offset + 64) > (Length - 72) / 80) ||
          (Kernel->Count == MAX_SEGMENTS)) { return EFI_LOAD_ERROR; }
      if (U64 (Data + Offset + 32) != 0) {
        Segment = &Kernel->Segments[Kernel->Count++];
        Segment->Address = U64 (Data + Offset + 24);
        Segment->Size = U64 (Data + Offset + 32);
        Segment->FileOffset = U64 (Data + Offset + 40);
        Segment->FileSize = U64 (Data + Offset + 48);
        Segment->Protection = U32 (Data + Offset + 60);
        if ((Segment->Size > WINDOW_SIZE) || (Segment->Address > MAX_UINT64 - Segment->Size) ||
            (Segment->FileSize > Segment->Size) || (Segment->FileOffset > Size) ||
            (Segment->FileSize > Size - Segment->FileOffset)) { return EFI_LOAD_ERROR; }
      }
    } else if (Command == 5) {
      if (HasEntry || (Length != 288) || (U32 (Data + Offset + 8) != 6) ||
          (U32 (Data + Offset + 12) != 68)) { return EFI_LOAD_ERROR; }
      Kernel->Entry = U64 (Data + Offset + 272);
      HasEntry = TRUE;
    }
    Offset += Length;
  }
  if ((Offset != End) || !HasEntry || (Kernel->Count == 0)) { return EFI_LOAD_ERROR; }
  Kernel->Base = MAX_UINT64;
  Executable = FALSE;
  for (Index = 0; Index < Kernel->Count; Index++) {
    Segment = &Kernel->Segments[Index];
    Kernel->Base = MIN (Kernel->Base, Segment->Address);
    Kernel->End = MAX (Kernel->End, Segment->Address + Segment->Size);
    if ((Kernel->Entry >= Segment->Address) && (Kernel->Entry - Segment->Address < Segment->FileSize) &&
        ((Segment->Protection & 4) != 0)) { Executable = TRUE; }
    for (Other = 0; Other < Index; Other++) {
      if ((Segment->Address < Kernel->Segments[Other].Address + Kernel->Segments[Other].Size) &&
          (Kernel->Segments[Other].Address < Segment->Address + Segment->Size)) { return EFI_LOAD_ERROR; }
    }
  }
  if (!Executable || (Kernel->Entry & 3) || (Kernel->Base & EFI_PAGE_MASK) ||
      (Kernel->Base > MAX_UINT64 - WINDOW_SIZE) ||
      (Kernel->End - Kernel->Base > WINDOW_SIZE - SIZE_2MB)) { return EFI_LOAD_ERROR; }
  return EFI_SUCCESS;
}

// Fileset segment offsets are absolute in the collection. XNU rebases and
// signs its own fixup chains after entry; firmware only copies root mappings.
STATIC
EFI_STATUS
ParseKernel (CONST UINT8 *Data, UINTN Size, KERNEL *Kernel)
{
  EFI_STATUS Status;
  KERNEL     Member;
  UINTN      Offset;
  UINTN      End;
  UINTN      Header;
  UINTN      Name;
  UINTN      Index;
  UINTN      Other;
  UINT32     Length;
  BOOLEAN    Found;
  BOOLEAN    Covered;
  SEGMENT    *Child;
  SEGMENT    *Parent;

  Status = ParseKernelHeader (Data, Size, 0, Kernel);
  if (EFI_ERROR (Status) || (U32 (Data + 12) != 12)) { return Status; }
  Offset = 32;
  End = 32 + U32 (Data + 20);
  Found = FALSE;
  while (Offset < End) {
    Length = U32 (Data + Offset + 4);
    if (U32 (Data + Offset) == 0x80000035) {
      if (Length < 40) { return EFI_LOAD_ERROR; }
      Name = U32 (Data + Offset + 24);
      if ((Name < 32) || (Name >= Length)) { return EFI_LOAD_ERROR; }
      for (Index = Name; (Index < Length) && (Data[Offset + Index] != 0); Index++) {}
      if (Index == Length) { return EFI_LOAD_ERROR; }
      Header = U64 (Data + Offset + 16);
      if ((Header > Size) || (Size - Header < 32) || (Header & 7)) { return EFI_LOAD_ERROR; }
      // Every indexed header must actually be loaded at its advertised VA.
      Covered = FALSE;
      for (Other = 0; Other < Kernel->Count; Other++) {
        Parent = &Kernel->Segments[Other];
        if ((Header >= Parent->FileOffset) &&
            (Header - Parent->FileOffset <= Parent->FileSize) &&
            (32 <= Parent->FileSize - (Header - Parent->FileOffset)) &&
            (U64 (Data + Offset + 8) == Parent->Address + Header - Parent->FileOffset)) {
          Covered = TRUE;
        }
      }
      if (!Covered) { return EFI_LOAD_ERROR; }
      if ((Index - Name == sizeof ("com.apple.kernel") - 1) &&
          (CompareMem (Data + Offset + Name, "com.apple.kernel", sizeof ("com.apple.kernel")) == 0)) {
        if (Found || (U32 (Data + Header + 12) != 2) ||
            (U32 (Data + Header + 8) != U32 (Data + 8)) ||
            ((U32 (Data + Header + 24) & 0x80000000) == 0)) { return EFI_LOAD_ERROR; }
        Found = TRUE;
        Status = ParseKernelHeader (Data, Size, Header, &Member);
        if (EFI_ERROR (Status) || (Member.Entry != Kernel->Entry)) { return EFI_LOAD_ERROR; }
        for (Index = 0; Index < Member.Count; Index++) {
          Child = &Member.Segments[Index];
          Covered = FALSE;
          for (Other = 0; Other < Kernel->Count; Other++) {
            Parent = &Kernel->Segments[Other];
            if ((Child->Address >= Parent->Address) &&
                (Child->Address - Parent->Address <= Parent->Size) &&
                (Child->Size <= Parent->Size - (Child->Address - Parent->Address)) &&
                ((Child->Protection & ~Parent->Protection) == 0) &&
                ((Child->FileSize == 0) ||
                 ((Child->Address - Parent->Address <= Parent->FileSize) &&
                  (Child->FileSize <= Parent->FileSize - (Child->Address - Parent->Address)) &&
                  (Child->FileOffset == Parent->FileOffset + Child->Address - Parent->Address)))) {
              Covered = TRUE;
            }
          }
          if (!Covered) { return EFI_LOAD_ERROR; }
        }
      }
    }
    Offset += Length;
  }
  return Found ? EFI_SUCCESS : EFI_LOAD_ERROR;
}

STATIC
BOOLEAN
AdtNode (CONST UINT8 *Data, UINTN Size, UINTN *Offset, UINTN Depth, UINTN ParentPath, UINTN *RamdiskOffset, UINTN *TrustCacheOffset, UINTN *AddonOffset, UINTN *PolicyOffset, UINT64 *WindowSize, BOOLEAN *KeepPacked, UINTN *ExcludedOffset, UINTN *ExcludedCapacity, UINTN *InputsOffset)
{
  UINT32 Properties;
  UINT32 Children;
  UINT32 Length;
  UINTN  Index;
  UINTN  Path;
  UINTN  Candidate;
  UINTN  TrustCandidate;
  UINTN  AddonCandidate;
  UINTN  PolicyCandidate;
  UINTN  MemoryCandidate;
  UINTN  ExcludedCandidate;
  UINTN  ExcludedLength;
  UINTN  InputsCandidate;
  CONST UINT8 *Name;
  UINTN  NameLength;

  Name = NULL;
  NameLength = 0;
  Candidate = MAX_UINTN;
  TrustCandidate = MAX_UINTN;
  AddonCandidate = MAX_UINTN;
  PolicyCandidate = MAX_UINTN;
  MemoryCandidate = MAX_UINTN;
  ExcludedCandidate = MAX_UINTN;
  ExcludedLength = 0;
  InputsCandidate = MAX_UINTN;
  if ((Depth > 64) || (Size - *Offset < 8)) { return FALSE; }
  Properties = U32 (Data + *Offset);
  Children = U32 (Data + *Offset + 4);
  *Offset += 8;
  if (Properties > (Size - *Offset) / 36) { return FALSE; }
  for (Index = 0; Index < Properties; Index++) {
    if (Size - *Offset < 36) { return FALSE; }
    if (ScanMem8 (Data + *Offset, 32, 0) == NULL) { return FALSE; }
    Length = U32 (Data + *Offset + 32);
    *Offset += 36;
    if (Length > Size - *Offset) { return FALSE; }
    if (AsciiStrCmp ((CONST CHAR8 *)(Data + *Offset - 36), "name") == 0) {
      if (Name != NULL) { return FALSE; }
      Name = Data + *Offset;
      NameLength = Length;
    }
    if ((AsciiStrCmp ((CONST CHAR8 *)(Data + *Offset - 36), "RAMDisk") == 0) ||
        (AsciiStrCmp ((CONST CHAR8 *)(Data + *Offset - 36), "PackedRAMDisk") == 0)) {
      if (AsciiStrCmp ((CONST CHAR8 *)(Data + *Offset - 36), "PackedRAMDisk") == 0) {
        if (*KeepPacked) { return FALSE; }
        *KeepPacked = TRUE;
      }
      if ((Candidate != MAX_UINTN) || (Length != 16)) { return FALSE; }
      Candidate = *Offset;
    }
    if (AsciiStrCmp ((CONST CHAR8 *)(Data + *Offset - 36), "TrustCache") == 0) {
      if ((TrustCandidate != MAX_UINTN) || (Length != 16)) { return FALSE; }
      TrustCandidate = *Offset;
    }
    if (AsciiStrCmp ((CONST CHAR8 *)(Data + *Offset - 36), "GpuAddon") == 0) {
      if ((AddonCandidate != MAX_UINTN) || (Length != 16)) { return FALSE; }
      AddonCandidate = *Offset;
    }
    if (AsciiStrCmp ((CONST CHAR8 *)(Data + *Offset - 36), "RootPolicies") == 0) {
      if ((PolicyCandidate != MAX_UINTN) || (Length != 16)) { return FALSE; }
      PolicyCandidate = *Offset;
    }
    if (AsciiStrCmp ((CONST CHAR8 *)(Data + *Offset - 36), "darwinboot-memory-size") == 0) {
      if ((MemoryCandidate != MAX_UINTN) || (Length != 8)) { return FALSE; }
      MemoryCandidate = *Offset;
    }
    // The table the loader fills with the ranges of the window XNU must not use (MemoryWindow.h): empty pairs.
    if (AsciiStrCmp ((CONST CHAR8 *)(Data + *Offset - 36), "darwinboot-memory-excluded") == 0) {
      if ((ExcludedCandidate != MAX_UINTN) || (Length < 16) || (Length & 15) ||
          !IsZeroBuffer (Data + *Offset, Length)) { return FALSE; }
      ExcludedCandidate = *Offset;
      ExcludedLength = Length;
    }
    // The records the loader fills with the memory of its inputs (LoaderInputs.h): empty.
    if (AsciiStrCmp ((CONST CHAR8 *)(Data + *Offset - 36), "darwinboot-loader-inputs") == 0) {
      if ((InputsCandidate != MAX_UINTN) || (Length != DARWIN_INPUT_COUNT * DARWIN_INPUT_RECORD_SIZE) ||
          !IsZeroBuffer (Data + *Offset, Length)) { return FALSE; }
      InputsCandidate = *Offset;
    }
    *Offset += Length;
    if (ALIGN_VALUE (*Offset, 4) > Size) { return FALSE; }
    *Offset = ALIGN_VALUE (*Offset, 4);
  }
  Path = 3;
  if (Depth == 0) { Path = 0; }
  if ((Depth == 1) && (ParentPath == 0) && (NameLength == 7) && (CompareMem (Name, "chosen", 7) == 0)) { Path = 1; }
  if ((Depth == 2) && (ParentPath == 1) && (NameLength == 11) && (CompareMem (Name, "memory-map", 11) == 0)) { Path = 2; }
  if ((Path == 2) && (Candidate != MAX_UINTN)) {
    if (*RamdiskOffset != MAX_UINTN) { return FALSE; }
    *RamdiskOffset = Candidate;
  }
  if ((Path == 2) && (TrustCandidate != MAX_UINTN)) {
    if (*TrustCacheOffset != MAX_UINTN) { return FALSE; }
    *TrustCacheOffset = TrustCandidate;
  }
  if ((Path == 2) && (AddonCandidate != MAX_UINTN)) {
    if (*AddonOffset != MAX_UINTN) { return FALSE; }
    *AddonOffset = AddonCandidate;
  }
  if (PolicyCandidate != MAX_UINTN) {
    if ((Path != 2) || (*PolicyOffset != MAX_UINTN)) { return FALSE; }
    *PolicyOffset = PolicyCandidate;
  }
  if (MemoryCandidate != MAX_UINTN) {
    if ((Path != 1) || (*WindowSize != 0)) { return FALSE; }
    *WindowSize = U64 (Data + MemoryCandidate);
    if (!DarwinWindowSizeValid (*WindowSize)) { return FALSE; }
  }
  if (ExcludedCandidate != MAX_UINTN) {
    if ((Path != 1) || (*ExcludedOffset != MAX_UINTN)) { return FALSE; }
    *ExcludedOffset = ExcludedCandidate;
    *ExcludedCapacity = ExcludedLength / 16;
  }
  if (InputsCandidate != MAX_UINTN) {
    if ((Path != 1) || (*InputsOffset != MAX_UINTN)) { return FALSE; }
    *InputsOffset = InputsCandidate;
  }
  if (Children > (Size - *Offset) / 8) { return FALSE; }
  for (Index = 0; Index < Children; Index++) {
    if (!AdtNode (Data, Size, Offset, Depth + 1, Path, RamdiskOffset, TrustCacheOffset, AddonOffset, PolicyOffset, WindowSize, KeepPacked, ExcludedOffset, ExcludedCapacity, InputsOffset)) { return FALSE; }
  }
  return TRUE;
}

STATIC
BOOLEAN
ValidTrustCaches (CONST UINT8 *Data, UINTN Size)
{
  UINTN Count;
  UINTN Index;
  UINTN Start;
  UINTN End;
  UINTN Entries;
  UINTN Entry;

  if (Size < 8) { return FALSE; }
  Count = U32 (Data);
  if ((Count == 0) || (Count > 128) || (Count > (Size - 4) / 4)) { return FALSE; }
  for (Index = 0; Index < Count; Index++) {
    Start = U32 (Data + 4 + Index * 4);
    End = (Index + 1 < Count) ? U32 (Data + 8 + Index * 4) : Size;
    if ((Start < 4 + Count * 4) || (Start & 3) || (End > Size) ||
        (End < Start) || (End - Start < 24) || (U32 (Data + Start) != 2)) { return FALSE; }
    Entries = U32 (Data + Start + 20);
    if ((Entries > (End - Start - 24) / 24) || (End - Start != 24 + Entries * 24)) { return FALSE; }
    for (Entry = 0; Entry < Entries; Entry++) {
      CONST UINT8 *Hash = Data + Start + 24 + Entry * 24;
      if ((Hash[20] < 1) || (Hash[20] > 4) ||
          ((Entry != 0) && (CompareMem (Hash - 24, Hash, 20) >= 0))) { return FALSE; }
    }
  }
  return TRUE;
}

STATIC
EFI_STATUS
GetMap (EFI_MEMORY_DESCRIPTOR **Map, UINTN *Capacity, UINTN *Size, UINTN *Key, UINTN *Stride)
{
  EFI_STATUS Status;
  UINT32     Version;
  UINTN      Attempt;

  for (Attempt = 0; Attempt < 3; Attempt++) {
    *Size = *Capacity;
    Status = gBS->GetMemoryMap (Size, *Map, Key, Stride, &Version);
    if (Status != EFI_BUFFER_TOO_SMALL) { return Status; }
    if (*Map != NULL) { FreePool (*Map); }
    *Capacity = *Size + 32 * sizeof (EFI_MEMORY_DESCRIPTOR);
    *Map = AllocatePool (*Capacity);
    if (*Map == NULL) { return EFI_OUT_OF_RESOURCES; }
  }
  return EFI_OUT_OF_RESOURCES;
}

// End of the run of EfiConventionalMemory that begins at Start: the UEFI map often lists physically
// adjacent free ranges as separate descriptors, so extend over every descriptor that continues the run.
STATIC
UINT64
RunEnd (EFI_MEMORY_DESCRIPTOR *Map, UINTN Size, UINTN Stride, UINT64 Start, UINT64 End)
{
  EFI_MEMORY_DESCRIPTOR *Descriptor;
  UINTN                 Offset;
  BOOLEAN               Extended;

  do {
    Extended = FALSE;
    for (Offset = 0; Offset + Stride <= Size; Offset += Stride) {
      Descriptor = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Offset);
      if ((Descriptor->Type == EfiConventionalMemory) && (Descriptor->PhysicalStart == End) &&
          (Descriptor->NumberOfPages != 0) && (Descriptor->NumberOfPages < (MAX_UINT64 - End) / EFI_PAGE_SIZE)) {
        End += EFI_PAGES_TO_SIZE (Descriptor->NumberOfPages);
        Extended = TRUE;
      }
    }
  } while (Extended);
  (VOID)Start;
  return End;
}

// Large diagnostic text straight into the GOP framebuffer: the UEFI text console font is too small to
// photograph. 5x12 glyphs from DiagFont.h scaled 4x, white on a black box; wraps at the right edge.
#include "DiagFont.h"

//
// The loader-return stub, assembled in Entry.S. It is not called from here:
// it is memcpy'd into the loaded image so that a faulting kernel can branch to
// it by physical address. The three symbols bracket the body and the parameter
// word at its end.
//
extern UINT8  DarwinKernelReturnStubStart[];
extern UINT8  DarwinKernelReturnStubEnd[];
extern UINT8  DarwinKernelReturnStubParameters[];

//
// Filled by DarwinEnter before the MMU goes off, and by the return stub when the
// kernel hands control back. The layout is fixed by Entry.S.
//
// The callee-saved registers are part of this because DarwinEnter is an ordinary
// C call that happens never to return: if the stub resumes that frame without
// restoring x19..x29, the C code continues with whatever the kernel left in
// them. The first access through a stale x19 would fault, and the crash would
// look like a bug in the log printer.
//
typedef struct {
  UINT64  Stack;
  UINT64  Return;
  UINT64  Sctlr;
  UINT64  Ttbr0;
  UINT64  Ttbr1;
  UINT64  Tcr;
  UINT64  Mair;
  UINT64  X19;
  UINT64  X20;
  UINT64  X21;
  UINT64  X22;
  UINT64  X23;
  UINT64  X24;
  UINT64  X25;
  UINT64  X26;
  UINT64  X27;
  UINT64  X28;
  UINT64  X29;
  UINT64  LogAddress;
  UINT64  LogLength;
  UINT64  Returned;
  UINT64  Reason;
  //
  // x3..x7 exactly as the kernel left them when it jumped to the stub.
  //
  // The early-exception vector sets x3 = ESR_EL1, x4 = ELR_EL1, x5 = FAR_EL1,
  // x6 = LR, x7 = SP and branches here with x2 = 1. A checkpoint arrives with
  // x2 = 2 and x3 = its number, and an orderly loader_return() with x2 = 0 and
  // x3 = its code. So Reason decides how to read these, and the first three are
  // the whole diagnosis for a fault: exception class, faulting instruction,
  // address touched.
  //
  UINT64  FaultX3;
  UINT64  FaultX4;
  UINT64  FaultX5;
  UINT64  FaultX6;
  UINT64  FaultX7;
} DARWIN_SAVED_CONTEXT;

extern DARWIN_SAVED_CONTEXT  DarwinSavedContext;

//
// The exception handler's row stride, in bytes.
//
// DarwinTrap draws its barcodes straight into the framebuffer by physical
// address, so it has to know where one scanline ends. Video[2] is exactly that
// (width * 4), and it is written here while translation is still on because
// .data is reachable then and the handler is not guaranteed a working stack --
// or even a working mapping of this image -- if the kernel faults early.
//
extern UINT64  DarwinTrapStride;

//
// The four slot words, kept for the return path.
//
// Print sends them to the console, which is fine while the boot is running and
// useless by the time it matters: dozens of MZ15>> ReadBlocks lines follow and
// push them off the top. Storing them here lets DarwinShowKernelLog draw them
// once the kernel comes back, on a framebuffer nothing else will touch.
//
STATIC UINT64  mSlotDump[4];
//
// The slot's address, kept so the value words can be re-read after the kernel
// returns. mSlotDump is a copy taken before the branch; the kernel writes
// slot[2] again on its way out (see LOADER_TAIL_NEW), and that is the number
// worth showing.
//
STATIC UINT64 *mSlotPointer;

STATIC CONST UINT64 mDiagFont[] = GLYPH_FONT;

STATIC
VOID
DiagDraw (CONST CHAR16 *Text, UINTN Row)
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop;
  UINT64                       Video[6];
  UINTN                        Scale = 4, X = 0, Y, Index, Gx, Gy, Dx, Dy, Cell, Line;
  UINT32                       *Fb;
  UINT64                       Glyph, Data;
  CHAR16                       Ch;

  if (EFI_ERROR (gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&Gop)) ||
      EFI_ERROR (DarwinBootVideoFromGop (Gop, Video))) { return; }
  Cell = 6 * Scale;
  Line = 14 * Scale;
  Y = Video[4] / 4 + Row * Line;
  Fb = (UINT32 *)(UINTN)Video[0];
  for (Index = 0; Text[Index] != 0; Index++) {
    Ch = Text[Index];
    if ((Ch < 32) || (Ch > 126)) { continue; }
    if (X + Cell > Video[3]) { X = 0; Y += Line; }
    if (Y + Line > Video[4]) { return; }
    Glyph = mDiagFont[Ch - 32];
    for (Gy = 0; Gy < 14 * Scale; Gy++) {
      for (Gx = 0; Gx < Cell; Gx++) {
        Fb[(Y + Gy) * (Video[2] / 4) + X + Gx] = 0xFF000000;
      }
    }
    for (Gy = 0; Gy < 12; Gy++) {
      Data = (Gy < 6) ? ((Glyph >> 32) >> (Gy * 5)) : ((Glyph & 0xFFFFFFFFULL) >> ((Gy - 6) * 5));
      for (Gx = 0; Gx < 5; Gx++) {
        if ((Data >> Gx) & 1) {
          for (Dy = 0; Dy < Scale; Dy++) {
            for (Dx = 0; Dx < Scale; Dx++) {
              Fb[(Y + Gy * Scale + Dy) * (Video[2] / 4) + X + Gx * Scale + Dx] = 0xFFFFFFFF;
            }
          }
        }
      }
    }
    X += Cell;
  }
}

/**
  Draw text straight into the framebuffer, without any boot services.

  DiagDraw above asks the GOP for the display every time, which is fine while the
  firmware still owns the machine. After ExitBootServices it is not available,
  and the one moment a kernel log is worth reading is exactly then. So this takes
  the six video words DarwinEnter was given and writes pixels at their physical
  addresses: no protocol lookups, no allocation, nothing that can fail.

  Scale 3 keeps roughly 45 rows on a 1920-line panel, which is the useful part of
  a boot log.
**/
STATIC
VOID
DiagDrawRaw (
  IN CONST UINT64  *Video,
  IN CONST UINT8   *Text,
  IN UINTN         Limit,
  IN UINTN         Row
  )
{
  UINTN   Scale;
  UINTN   Cell;
  UINTN   Line;
  UINTN   X;
  UINT64  Y;
  UINTN   Index;
  UINTN   Gx;
  UINTN   Gy;
  UINTN   Dx;
  UINTN   Dy;
  UINT32  *Fb;
  UINT64  Glyph;
  UINT64  Data;
  UINT8   Ch;

  if ((Video[0] == 0) || (Video[2] == 0) || (Video[3] == 0) || (Video[4] == 0)) {
    return;
  }

  Scale = 3;
  Cell  = 6 * Scale;
  Line  = 14 * Scale;
  X     = 0;
  Y     = (UINT64)Row * Line;
  Fb    = (UINT32 *)(UINTN)Video[0];

  for (Index = 0; (Index < Limit) && (Text[Index] != 0); Index++) {
    Ch = Text[Index];
    if (Ch == '\n') {
      X = 0;
      Y += Line;
      continue;
    }
    if (Ch == '\r') {
      X = 0;
      continue;
    }
    if ((Ch < 32) || (Ch > 126)) {
      continue;
    }
    if (X + Cell > Video[3]) {
      X = 0;
      Y += Line;
    }
    if (Y + Line > Video[4]) {
      return;
    }

    Glyph = mDiagFont[Ch - 32];
    for (Gy = 0; Gy < Line; Gy++) {
      for (Gx = 0; Gx < Cell; Gx++) {
        Fb[(Y + Gy) * (Video[2] / 4) + X + Gx] = 0xFF000000;
      }
    }
    for (Gy = 0; Gy < 12; Gy++) {
      Data = (Gy < 6) ? ((Glyph >> 32) >> (Gy * 5)) : ((Glyph & 0xFFFFFFFFULL) >> ((Gy - 6) * 5));
      for (Gx = 0; Gx < 5; Gx++) {
        if ((Data >> Gx) & 1) {
          for (Dy = 0; Dy < Scale; Dy++) {
            for (Dx = 0; Dx < Scale; Dx++) {
              Fb[(Y + Gy * Scale + Dy) * (Video[2] / 4) + X + Gx * Scale + Dx] = 0xFFFFFFFF;
            }
          }
        }
      }
    }
    X += Cell;
  }
}

/**
  Print whatever the kernel left behind, if it came back.

  hakios-xnu's loader-return channel hands a log pointer and length to the stub;
  the stub parks them in DarwinSavedContext and restores this stack frame, so
  control arrives here with the kernel's own output buffered at a physical
  address. Nothing has been printed since ExitBootServices, so this is the first
  and only chance to put it on the panel.
**/
// 只在系统调用诊断返回后选择最近完整参数记录；逐字节有界读取。
STATIC
UINTN
DarwinUserLogStart (CONST UINT8 *Log, UINTN Length, UINTN Fallback, UINT64 Reason, UINT64 Checkpoint)
{
  CONST CHAR8 SyscallMarker[] = "user pid ";
  CONST CHAR8 ExceptionMarker[] = "user exception ";
  CONST CHAR8 RpmMarker[] = "rpm toc begin\n";
  CONST CHAR8 IndexMarker[] = "rpm idx begin\n";
  CONST CHAR8 *Marker;
  UINTN MarkerLength;
  UINTN Index;
  UINTN Match;
  UINTN Start;
  UINTN SearchStart;
  if ((Reason != 2) || (((Checkpoint < 536) || (Checkpoint > 539)) && (Checkpoint != 552) && (Checkpoint != 553) && (Checkpoint != 554) && (Checkpoint != 556) && (Checkpoint != 557))) {
    return Fallback;
  }
  Marker = (Checkpoint == 557) ? IndexMarker : ((Checkpoint == 556) ? RpmMarker : ((Checkpoint == 554) ? ExceptionMarker : SyscallMarker));
  MarkerLength = (Checkpoint == 557) ? sizeof (IndexMarker) - 1 : ((Checkpoint == 556) ? sizeof (RpmMarker) - 1 : ((Checkpoint == 554) ? sizeof (ExceptionMarker) - 1 : sizeof (SyscallMarker) - 1));
  Start = Fallback;
  // 556原始目录包约750字节，需回看旧448字节尾窗之前的包头；其余请求保留原范围。
  SearchStart = ((Checkpoint == 556) || (Checkpoint == 557)) ? ((Fallback > 1024) ? Fallback - 1024 : 0) : Fallback;
  for (Index = SearchStart; Index < Length; Index++) {
    if ((Index != 0) && (Log[Index - 1] != '\n')) { continue; }
    if (Length - Index < MarkerLength) { continue; }
    for (Match = 0; Match < MarkerLength; Match++) {
      if (Log[Index + Match] != (UINT8)Marker[Match]) { break; }
    }
    if (Match == MarkerLength) { Start = Index; }
  }
  return Start;
}

STATIC
VOID
DarwinShowKernelLog (
  IN CONST UINT64  *Video
  )
{
  CONST UINT8  *Log;
  UINTN        Length;
  UINTN        Start;
  UINTN        Index;
  CHAR8        Status[192];

  // Boot services have exited. Every draw below uses the saved framebuffer.
  // Keep the actual return code visible even if a later log read faults.
  if ((DarwinSavedContext.Returned != 0) &&
      ((DarwinSavedContext.Reason == 0) || (DarwinSavedContext.Reason == 2))) {
    AsciiSPrint (Status, sizeof (Status),
      "ret %lu reason %lu last cp %lu log %lx+%lx\r\n",
      DarwinSavedContext.Returned, DarwinSavedContext.Reason,
      DarwinSavedContext.FaultX3, DarwinSavedContext.LogAddress,
      DarwinSavedContext.LogLength);
  } else {
    AsciiSPrint (Status, sizeof (Status),
      "ret %lu reason %lu log %lx+%lx ctx %lx\r\n",
      DarwinSavedContext.Returned, DarwinSavedContext.Reason,
      DarwinSavedContext.LogAddress, DarwinSavedContext.LogLength,
      (UINT64)(UINTN)&DarwinSavedContext);
  }
  DiagDrawRaw (Video, (CONST UINT8 *)Status, sizeof (Status), 0);
  if (DarwinSavedContext.Returned == 0) {
    return;
  }

  AsciiSPrint (Status, sizeof (Status),
    "x3 %016lx x4 %016lx\r\nx5 %016lx x6 %016lx\r\nx7 %016lx\r\n",
    DarwinSavedContext.FaultX3, DarwinSavedContext.FaultX4,
    DarwinSavedContext.FaultX5, DarwinSavedContext.FaultX6,
    DarwinSavedContext.FaultX7);
  DiagDrawRaw (Video, (CONST UINT8 *)Status, sizeof (Status), 1);
  AsciiSPrint (Status, sizeof (Status),
    "slot magic %016lx stub %016lx\r\ncheckpoint %lu delta %016lx\r\n",
    mSlotDump[0], mSlotDump[1], mSlotDump[2], mSlotDump[3]);
  DiagDrawRaw (Video, (CONST UINT8 *)Status, sizeof (Status), 4);

  if ((DarwinSavedContext.LogAddress == 0) || (DarwinSavedContext.LogLength == 0)) {
    DiagDrawRaw (Video, (CONST UINT8 *)"(log empty)\r\n", 13, 6);
    return;
  }
  // The kernel log is at most 1.5 MiB. Reject corrupt lengths and overflow
  // before doing arithmetic on a pointer supplied by the return context.
  if ((DarwinSavedContext.LogLength > 2 * 1024 * 1024) ||
      (DarwinSavedContext.LogAddress > MAX_UINT64 - DarwinSavedContext.LogLength)) {
    DiagDrawRaw (Video, (CONST UINT8 *)"(invalid log range)\r\n", 21, 6);
    return;
  }
  Log = (CONST UINT8 *)(UINTN)DarwinSavedContext.LogAddress;
  Length = (UINTN)DarwinSavedContext.LogLength;
  Start = (Length > 448) ? Length - 448 : 0;
  // Prefer the last complete indexed snapshot, so an older embedded NUL in
  // the console tail cannot hide the ten words appended at checkpoint 412.
  for (Index = Start; Index + 4 <= Length; Index++) {
    if ((Log[Index] == 'r') && (Log[Index + 1] == 'w') &&
        (Log[Index + 2] == '0') && (Log[Index + 3] == ' ')) {
      Start = Index;
    }
  }
  Start = DarwinUserLogStart (Log, Length, Start, DarwinSavedContext.Reason, DarwinSavedContext.FaultX3);
  DiagDrawRaw (Video, Log + Start, Length - Start, 6);
}

//
// meizu15: the only memory this board has is DRAM, and it begins at 0x80000000
// (board.toml: bank0 0x80000000+0x80000000, bank1 0x100000000+0x4c7e0000, so the
// usable span ends at 0x14c7e0000). Everything below that is a hole even when the
// firmware memory map calls it EfiConventionalMemory, and a window taken from one
// of those holes faults on the first store -- which is what the phone reported:
//
//     Data abort: Translation fault, third level
//     FAR 0x000000001000BF0   ESR EC 0x25
//
// 0x1000BF0 has no mapping at all, so the window is allocated by the firmware's
// own allocator and then checked against the real DRAM span before the kernel is
// written into it.
//
#define MZ_DRAM_BASE 0x80000000ULL
#define MZ_DRAM_END  0x14C7E0000ULL

STATIC
EFI_STATUS
AllocateWindowInDram (UINT64 WindowSize, EFI_PHYSICAL_ADDRESS *Address)
{
  UINTN                 Pages;
  UINTN                 Try;
  UINT64                Bytes;
  EFI_PHYSICAL_ADDRESS  Candidate;
  EFI_STATUS            Status;

  Pages = EFI_SIZE_TO_PAGES (WindowSize);
  Bytes = EFI_PAGES_TO_SIZE (Pages);
  //
  // Highest first. AllocateAnyPages walks the map from the bottom, and on this
  // board the bottom is the region the firmware *describes* while the CPU has no
  // translation for it -- the 2026-11-26 panel showed the plain map walk handing
  // out 0x08000000 / 0x00D00000 / 0x000D0000. Asking for "at most DRAM_END - size"
  // makes the allocator come down from the top of real memory instead, which is
  // where the free runs are (that same panel printed RUN 0xADFA0000 @ 0xD00...,
  // a 2.9 GB run).
  //
  Candidate = MZ_DRAM_END - Bytes;
  Status = gBS->AllocatePages (AllocateMaxAddress, EfiLoaderData, Pages, &Candidate);
  if (!EFI_ERROR (Status)) {
    if ((UINT64)Candidate >= MZ_DRAM_BASE) {
      *Address = Candidate;
      return EFI_SUCCESS;
    }
    gBS->FreePages (Candidate, Pages);
  }
  for (Try = 0; Try < 16; Try++) {
    Candidate = 0;
    Status    = gBS->AllocatePages (AllocateAnyPages, EfiLoaderData, Pages, &Candidate);
    if (EFI_ERROR (Status)) {
      return Status;
    }
    if (((UINT64)Candidate >= MZ_DRAM_BASE) && (((UINT64)Candidate + Bytes) <= MZ_DRAM_END)) {
      *Address = Candidate;
      return EFI_SUCCESS;
    }
    //
    // Described but not backed: give it straight back and let the allocator pick
    // the next one instead of writing the kernel into a hole.
    //
    gBS->FreePages (Candidate, Pages);
  }
  return EFI_OUT_OF_RESOURCES;
}

STATIC
EFI_STATUS
AllocateWindow (KERNEL *Kernel, UINT64 WindowSize, EFI_PHYSICAL_ADDRESS *Address)
{
  EFI_MEMORY_DESCRIPTOR *Map;
  EFI_MEMORY_DESCRIPTOR *Descriptor;
  EFI_STATUS            Status;
  UINTN                 Capacity;
  UINTN                 Size;
  UINTN                 Key;
  UINTN                 Stride;
  UINTN                 Offset;
  UINT64                End;
  UINT64                Candidate;
  UINT64                BestStart;
  UINT64                BestBytes;
  UINT64                RunBytes;
  UINT64                Highest;
  UINTN                 Pass;

  *Address = 0;
  Map = NULL;
  Capacity = 0;
  BestStart = 0;
  BestBytes = 0;
  Status = GetMap (&Map, &Capacity, &Size, &Key, &Stride);
  if (EFI_ERROR (Status)) { if (Map != NULL) { FreePool (Map); } return Status; }
  Status = EFI_OUT_OF_RESOURCES;

  //
  // Take the highest address that fits, not the first one.
  //
  // This scan runs over the memory map in ascending order and used to stop at
  // the first descriptor large enough, which is always the lowest one. On this
  // board the low conventional memory is large enough on paper, so the kernel
  // window landed wherever the firmware happened to leave a gap:
  //
  //     0x08000000 on one boot, 0x00D00000 on the next, 0x000D0000 on another
  //
  // That is not harmless. XNU's arm64_start builds its page tables from
  // boot_args.physBase, and a base of 0xD0000 -- below any DRAM this SoC maps --
  // produces a translation regime that faults on the first instruction the
  // kernel tries to fetch. It also explains the behaviour that made this look
  // like a kernel bug: one build ran for fifteen seconds and returned through
  // the checkpoint timer, the next stopped before its first statement, with no
  // change to the kernel at all.
  //
  // So the highest fitting candidate is tried first, and the old first-fit scan
  // stays as a fallback for boards where the top of memory is not usable.
  //
  Highest = 0;
  for (Offset = 0; Offset + Stride <= Size; Offset += Stride) {
    Descriptor = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Offset);
    if ((Descriptor->Type != EfiConventionalMemory) || (Descriptor->NumberOfPages == 0)) { continue; }
    End = RunEnd (Map, Size, Stride, Descriptor->PhysicalStart,
                  Descriptor->PhysicalStart + EFI_PAGES_TO_SIZE (Descriptor->NumberOfPages));
    RunBytes = End - Descriptor->PhysicalStart;
    if (RunBytes > BestBytes) { BestBytes = RunBytes; BestStart = Descriptor->PhysicalStart; }
    Candidate = ALIGN_VALUE (Descriptor->PhysicalStart, BLOCK_SIZE) + (Kernel->Base & (BLOCK_SIZE - 1));
    if ((Candidate < Descriptor->PhysicalStart) || (End < Candidate) || (End - Candidate < WindowSize)) { continue; }
    if (Candidate > Highest) { Highest = Candidate; }
  }

  for (Pass = 0; Pass < 2; Pass++) {
    if (Pass == 0) {
      if (Highest == 0) { continue; }
      Candidate = Highest;
      Status = gBS->AllocatePages (AllocateAddress, EfiLoaderCode, EFI_SIZE_TO_PAGES (WindowSize), &Candidate);
      if (!EFI_ERROR (Status)) { *Address = Candidate; break; }
      continue;
    }

    for (Offset = 0; Offset + Stride <= Size; Offset += Stride) {
      Descriptor = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Offset);
      if ((Descriptor->Type != EfiConventionalMemory) || (Descriptor->NumberOfPages == 0)) { continue; }
      End = RunEnd (Map, Size, Stride, Descriptor->PhysicalStart,
                    Descriptor->PhysicalStart + EFI_PAGES_TO_SIZE (Descriptor->NumberOfPages));
      Candidate = ALIGN_VALUE (Descriptor->PhysicalStart, BLOCK_SIZE) + (Kernel->Base & (BLOCK_SIZE - 1));
      if ((Candidate < Descriptor->PhysicalStart) || (End < Candidate) || (End - Candidate < WindowSize)) { continue; }
      Status = gBS->AllocatePages (AllocateAddress, EfiLoaderCode, EFI_SIZE_TO_PAGES (WindowSize), &Candidate);
      if (!EFI_ERROR (Status)) { *Address = Candidate; break; }
    }
    if (!EFI_ERROR (Status)) { break; }
  }
  if (EFI_ERROR (Status)) {
    CHAR16 Line[96];
    UINTN  Row = 1;
    UnicodeSPrint (Line, sizeof (Line), L"NO WINDOW %lx BIG RUN %lx @ %lx", WindowSize, BestBytes, BestStart);
    DiagDraw (Line, 0);
    for (Offset = 0; Offset + Stride <= Size; Offset += Stride) {
      Descriptor = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Offset);
      if ((Descriptor->Type == EfiConventionalMemory) && (Descriptor->NumberOfPages >= 0x400) && (Row < 8)) {
        UnicodeSPrint (Line, sizeof (Line), L"FREE %lx + %lx", Descriptor->PhysicalStart, EFI_PAGES_TO_SIZE (Descriptor->NumberOfPages));
        DiagDraw (Line, Row++);
      }
    }

  }

  //
  // Show where the window landed and what else was on the table.
  //
  // 768 MiB needs 196,608 contiguous pages, which only exists in whichever
  // region the firmware has not carved up. Printing the largest run, the highest
  // base that would have fitted, and the base actually taken answers in one line
  // whether a low load address is a defect or simply the only place this map
  // allows. It goes on the framebuffer because the console copy scrolls away.
  //
  {
    CHAR16 Line[96];
    UnicodeSPrint (
      Line,
      sizeof (Line),
      L"WIN %lx HIGH %lx RUN %lx @ %lx",
      (UINT64)*Address,
      (UINT64)Highest,
      BestBytes,
      BestStart
      );
    DiagDraw (Line, 0);
  }
  FreePool (Map);
  return Status;
}

// The window of a kernel that accepts excluded ranges (MemoryWindow.h): the start with the most usable memory
// inside WindowSize bytes. Only the head is allocated. The rest of the window is whatever the final memory map
// leaves usable, so the firmware keeps the memory it needs until ExitBootServices.
STATIC
EFI_STATUS
AllocateSpan (KERNEL *Kernel, UINT64 WindowSize, UINT64 HeadSize, EFI_PHYSICAL_ADDRESS *Address)
{
  EFI_MEMORY_DESCRIPTOR *Map;
  EFI_STATUS            Status;
  UINTN                 Capacity;
  UINTN                 Size;
  UINTN                 Key;
  UINTN                 Stride;
  UINT64                Candidate;
  UINT64                Usable;
  UINT64                SkipUsable;
  UINT64                SkipAddress;
  CHAR16                Line[96];

  *Address = 0;
  Map = NULL;
  Capacity = 0;
  Status = GetMap (&Map, &Capacity, &Size, &Key, &Stride);
  if (EFI_ERROR (Status)) { if (Map != NULL) { FreePool (Map); } return Status; }
  SkipUsable = MAX_UINT64;
  SkipAddress = 0;
  for (;;) {
    Candidate = DarwinWindowStart (Map, Size, Stride, BLOCK_SIZE, Kernel->Base & (BLOCK_SIZE - 1), HeadSize, WindowSize,
                                   SkipUsable, SkipAddress, &Usable);
    if (Candidate == 0) { Status = EFI_OUT_OF_RESOURCES; break; }
    SkipUsable = Usable;
    SkipAddress = Candidate;
    Status = gBS->AllocatePages (AllocateAddress, EfiLoaderCode, EFI_SIZE_TO_PAGES (HeadSize), &Candidate);
    if (!EFI_ERROR (Status)) { *Address = Candidate; break; }
  }
  if (EFI_ERROR (Status)) {
    UnicodeSPrint (Line, sizeof (Line), L"NO WINDOW %lx HEAD %lx", WindowSize, HeadSize);
    DiagDraw (Line, 0);
  }
  FreePool (Map);
  return Status;
}

// The image behind the kernel: boot arguments, device tree, RAM disk, trust caches, GPU addon, root policies.
// Every boundary is aligned to at most 16 KiB, so the bytes used are the same at every address that has the
// kernel's offset inside a 2 MiB block.
STATIC
VOID
PlaceImage (
  UINT64        Address,
  CONST KERNEL  *Kernel,
  UINTN         TreeSize,
  UINTN         RamdiskBytes,
  UINTN         TrustCacheSize,
  UINTN         AddonSize,
  UINTN         PolicySize,
  LAYOUT        *Layout
  )
{
  Layout->Args = ALIGN_VALUE (Address + Kernel->End - Kernel->Base, SIZE_16KB);
  Layout->Tree = Layout->Args + EFI_PAGE_SIZE;
  Layout->Ramdisk = ALIGN_VALUE (Layout->Tree + TreeSize, EFI_PAGE_SIZE);
  Layout->TrustCache = Layout->Ramdisk + RamdiskBytes;
  Layout->Addon = ALIGN_VALUE (Layout->TrustCache + TrustCacheSize, SIZE_16KB);
  Layout->Policy = ALIGN_VALUE (Layout->Addon + AddonSize, SIZE_16KB);
  Layout->Used = ALIGN_VALUE (Layout->Policy + PolicySize, SIZE_16KB) - Address;
}

// The table for free memory outside the window (MemoryWindow.h DarwinOutsideRanges): the property
// darwinboot-memory-outside of the flattened tree, whose value is empty (base, size) pairs. A property record is a
// 32-byte name, a 32-bit length and the value. FALSE when the tree has none or its value is not such a table.
STATIC
BOOLEAN
FindOutsideTable (CONST UINT8 *Tree, UINTN TreeSize, UINTN *TableOffset, UINTN *Capacity)
{
  STATIC CONST CHAR8  Name[32] = "darwinboot-memory-outside";
  UINTN               Offset;
  UINT32              Length;

  for (Offset = 0; Offset + 36 <= TreeSize; Offset += 4) {
    if (CompareMem (Tree + Offset, Name, sizeof (Name)) != 0) { continue; }
    Length = ReadUnaligned32 ((CONST UINT32 *)(Tree + Offset + 32)) & 0x7fffffff;
    if ((Length < 16) || (Length & 15) || (Length > TreeSize - Offset - 36) ||
        !IsZeroBuffer (Tree + Offset + 36, Length)) { return FALSE; }
    *TableOffset = Offset + 36;
    *Capacity = Length / 16;
    return TRUE;
  }
  return FALSE;
}

// Fill the device tree's table from a memory map and report the usable bytes as the memory size. FALSE when the
// head is no longer whole, which the head allocation rules out.
STATIC
BOOLEAN
DescribeWindow (
  CONST VOID        *Map,
  UINTN             MapSize,
  UINTN             Stride,
  UINT64            Address,
  UINT64            WindowSize,
  UINT64            HeadSize,
  UINT8             *Table,
  UINTN             Capacity,
  DARWIN_BOOT_ARGS  *Args,
  UINTN             *Count
  )
{
  UINT64 Excluded;

  if (DarwinRunEnd (Map, MapSize, Stride, FALSE, Address, Address + HeadSize) != Address + HeadSize) { return FALSE; }
  *Count = DarwinWindowExclusions (Map, MapSize, Stride, Address, WindowSize, Table, Capacity, &Excluded);
  Args->MemorySizeActual = WindowSize - Excluded;
  return TRUE;
}

// The entry argument the firmware's SEC phase keeps from the first-stage boot loader: the address of that
// loader's device tree, as a 64-bit value in this GUID extension HOB.
STATIC CONST EFI_GUID mEntryArgumentHobGuid = {
  0xDAEE82E6, 0x8090, 0x4E72, { 0xBF, 0xB9, 0x78, 0xC1, 0x3C, 0xD4, 0xE3, 0x59 }
};

// Where the loader's inputs lie (LoaderInputs.h). The initrd is the caller's buffer. The payload RAM disk is
// the range the first-stage loader's device tree names, rounded up to whole sectors as the firmware's block
// device publishes it; it counts as verified when the boot volume's block device has exactly that size and
// reads its first and last sector from that memory, which is touched only once the size matches.
STATIC
VOID
LocateInputs (CONST UNIXNU_LOADER_BOOT_REQUEST *Request, DARWIN_LOADER_INPUT *Inputs)
{
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  VOID                   *Hob;
  UINTN                  HobSize;
  UINT64                 Tree;
  UINT64                 Start;
  UINT64                 End;
  UINT64                 Size;
  UINT8                  Sector[512];

  ZeroMem (Inputs, DARWIN_INPUT_COUNT * sizeof (*Inputs));
  if ((Request->Ramdisk != NULL) && (Request->RamdiskSize != 0)) {
    Inputs[DARWIN_INPUT_INITRD].Base = (UINT64)(UINTN)Request->Ramdisk;
    Inputs[DARWIN_INPUT_INITRD].Size = Request->RamdiskSize;
    Inputs[DARWIN_INPUT_INITRD].State = DARWIN_INPUT_LOCATED | DARWIN_INPUT_VERIFIED;
  }
  Hob = NULL;
  if (EFI_ERROR (EfiGetSystemConfigurationTable (&gEfiHobListGuid, &Hob)) || (Hob == NULL)) { return; }
  HobSize = DarwinHobListSize (Hob, (UINT64)(UINTN)Hob, SIZE_16MB);
  if ((HobSize == 0) || !DarwinHobValue (Hob, HobSize, (CONST UINT8 *)&mEntryArgumentHobGuid, &Tree) ||
      (Tree == 0) || (Tree & 3) || !DarwinFdtInitrd ((CONST UINT8 *)(UINTN)Tree, &Start, &End)) { return; }
  Size = End - Start;
  if ((Size > MAX_UINT64 - 511) || (ALIGN_VALUE (Size, 512) > MAX_UINT64 - Start)) { return; }
  Size = ALIGN_VALUE (Size, 512);
  Inputs[DARWIN_INPUT_PAYLOAD_DISK].Base = Start;
  Inputs[DARWIN_INPUT_PAYLOAD_DISK].Size = Size;
  Inputs[DARWIN_INPUT_PAYLOAD_DISK].State = DARWIN_INPUT_LOCATED;
  if (EFI_ERROR (gBS->HandleProtocol (Request->Volume, &gEfiBlockIoProtocolGuid, (VOID **)&BlockIo)) ||
      (BlockIo->Media == NULL) || BlockIo->Media->LogicalPartition || !BlockIo->Media->MediaPresent ||
      (BlockIo->Media->BlockSize != sizeof (Sector)) || (BlockIo->Media->LastBlock != Size / sizeof (Sector) - 1)) { return; }
  if (EFI_ERROR (BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId, 0, sizeof (Sector), Sector)) ||
      (CompareMem (Sector, (CONST VOID *)(UINTN)Start, sizeof (Sector)) != 0) ||
      EFI_ERROR (BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId, BlockIo->Media->LastBlock, sizeof (Sector), Sector)) ||
      (CompareMem (Sector, (CONST VOID *)(UINTN)(Start + Size - sizeof (Sector)), sizeof (Sector)) != 0)) { return; }
  Inputs[DARWIN_INPUT_PAYLOAD_DISK].State |= DARWIN_INPUT_VERIFIED;
}

STATIC
EFI_STATUS
EFIAPI
Boot (
  IN UNIXNU_LOADER_PROTOCOL    *This,
  IN CONST UNIXNU_LOADER_BOOT_REQUEST *Request
  )
{
  EFI_STATUS                      Status;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs;
  EFI_FILE_PROTOCOL               *Root;
  VOID                            *Image;
  VOID                            *Tree;
  VOID                            *TrustCaches;
  VOID                            *Addon;
  UINTN                           ImageSize;
  UINTN                           TreeSize;
  UINTN                           TrustCacheSize;
  UINTN                           AddonSize;
  CHAR16                          *TreePath;
  UINTN                           Length;
  UINTN                           Index;
  UINTN                           Offset;
  KERNEL                          Kernel;
  EFI_PHYSICAL_ADDRESS            Address;
  UINT64                          ArgsAddress;
  UINT64                          TreeAddress;
  UINT64                          Used;
  UINT64                          WindowSize;
  UINT64                          RamdiskAddress;
  UINTN                           RamdiskOffset;
  UINTN                           RamdiskBytes;
  UINTN                           RamdiskExpandedSize;
  BOOLEAN                         RamdiskPacked;
  BOOLEAN                         KeepPacked;
  UINTN                           TrustCacheOffset;
  UINT64                          TrustCacheAddress;
  UINTN                           AddonOffset;
  UINT64                          AddonAddress;
  VOID                            *Policies;
  UINTN                           PolicySize;
  UINTN                           PolicyOffset;
  UINT64                          PolicyAddress;
  DARWIN_BOOT_ARGS                *Args;
  EFI_MEMORY_DESCRIPTOR           *Map;
  UINTN                           Capacity;
  UINTN                           MapSize;
  UINTN                           Key;
  UINTN                           Stride;
  UINT32                          Version;
  UINTN                           Attempt;
  CHAR8                           CommandLine[1024];
  UINT64                          Video[6];
  LAYOUT                          Layout;
  UINTN                           ExcludedOffset;
  UINTN                           ExcludedCapacity;
  UINTN                           ExcludedCount;
  UINT8                           *Excluded;
  UINT64                          HeadSize;
  UINT64                          Allocated;
  UINT64                          Cursor;
  UINTN                           InputsOffset;
  UINTN                           OutsideOffset;
  UINTN                           OutsideCapacity;
  UINTN                           OutsideCount;
  UINT64                          OutsideBytes;
  DARWIN_LOADER_INPUT             Inputs[DARWIN_INPUT_COUNT];

  (VOID)This;
  if ((Request == NULL) || (Request->Volume == NULL) || (Request->KernelPath == NULL)) { return EFI_INVALID_PARAMETER; }
  if ((Request->KextCount != 0) || (Request->DeviceTree != NULL) || (Request->DeviceTreeSize != 0) ||
      (DarwinCurrentEl () != 4)) {
    Print (L"DARWINBOOT: unsupported inputs or exception level; firmware retained\n");
    return EFI_UNSUPPORTED;
  }
  if (!RamdiskLayout (Request->Ramdisk, Request->RamdiskSize, &RamdiskExpandedSize, &RamdiskPacked)) {
    Print (L"DARWINBOOT: ramdisk layout rejected, %lu bytes\n", (UINT64)Request->RamdiskSize);
    return EFI_BAD_BUFFER_SIZE;
  }
  ZeroMem (CommandLine, sizeof (CommandLine));
  if (Request->BootArgs != NULL) {
    for (Index = 0; Request->BootArgs[Index] != 0; Index++) {
      if ((Index >= sizeof (CommandLine) - 1) || (Request->BootArgs[Index] > 0x7f)) {
        Print (L"DARWINBOOT: boot args rejected at %lu\n", (UINT64)Index);
        return EFI_BAD_BUFFER_SIZE;
      }
      CommandLine[Index] = (CHAR8)Request->BootArgs[Index];
    }
  }
  Root = NULL;
  Image = NULL;
  Tree = NULL;
  TrustCaches = NULL;
  Addon = NULL;
  AddonSize = 0;
  Policies = NULL;
  PolicySize = 0;
  TreePath = NULL;
  Map = NULL;
  Address = 0;
  Allocated = 0;
  HeadSize = 0;
  Excluded = NULL;
  ExcludedCount = 0;
  Capacity = 0;
  Status = gBS->HandleProtocol (Request->Volume, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
  if (EFI_ERROR (Status)) { return Status; }
  Status = Fs->OpenVolume (Fs, &Root);
  if (EFI_ERROR (Status)) { return Status; }
  Status = ReadFile (Root, Request->KernelPath, KERNEL_LIMIT, &Image, &ImageSize);
  //
  // meizu15: the kernel may be stored LZMA-packed (5 props bytes + 8 size bytes + stream),
  // which is what lets a 17.5 MB kernel live in a <16 MiB payload volume. Anything that does
  // not start with the LZMA properties byte 0x5D is used exactly as before.
  //
  if (!EFI_ERROR (Status) && (ImageSize > 13) && (((UINT8 *)Image)[0] == 0x5D)) {
    UINT32  Expanded = 0;
    UINT32  Scratch  = 0;
    VOID   *Plain    = NULL;
    VOID   *Work     = NULL;
    if (!EFI_ERROR (LzmaUefiDecompressGetInfo (Image, (UINT32)ImageSize, &Expanded, &Scratch)) &&
        (Expanded > 0) && (Expanded <= KERNEL_LIMIT)) {
      //
      // The scratch buffer is not optional: LzmaUefiDecompress() ASSERTs it is not
      // NULL. GetInfo() normally returns a non-zero size, but fall back to 64 KiB
      // rather than hand the library a NULL it will trip over.
      //
      if (Scratch == 0) {
        Scratch = SIZE_64KB;
      }
      Plain = AllocatePool ((UINTN)Expanded);
      Work  = AllocatePool ((UINTN)Scratch);
      if ((Plain != NULL) && (Work != NULL) &&
          !EFI_ERROR (LzmaUefiDecompress (Image, (UINTN)ImageSize, Plain, Work))) {
        Print (L"DARWINBOOT: kernel LZMA %lu -> %lu bytes\n",
               (UINT64)ImageSize, (UINT64)Expanded);
        FreePool (Image);
        Image     = Plain;
        ImageSize = (UINTN)Expanded;
      } else {
        if (Plain != NULL) { FreePool (Plain); }
        Print (L"DARWINBOOT: kernel LZMA unpack failed\n");
        Status = EFI_COMPROMISED_DATA;
      }
      if (Work != NULL) { FreePool (Work); }
    }
  }
  if (EFI_ERROR (Status)) { goto Fail; }
  Status = ParseKernel (Image, ImageSize, &Kernel);
  if (EFI_ERROR (Status)) { goto Fail; }
  Length = StrSize (Request->KernelPath);
  TreePath = AllocatePool (Length + 11 * sizeof (CHAR16));
  if (TreePath == NULL) { Status = EFI_OUT_OF_RESOURCES; goto Fail; }
  CopyMem (TreePath, Request->KernelPath, Length);
  StrCatS (TreePath, Length / sizeof (CHAR16) + 11, L".adt");
  Status = ReadFile (Root, TreePath, SIZE_16MB, &Tree, &TreeSize);
  if (EFI_ERROR (Status)) { goto Fail; }
  Offset = 0;
  RamdiskOffset = MAX_UINTN;
  TrustCacheOffset = MAX_UINTN;
  AddonOffset = MAX_UINTN;
  PolicyOffset = MAX_UINTN;
  WindowSize = 0;
  KeepPacked = FALSE;
  ExcludedOffset = MAX_UINTN;
  ExcludedCapacity = 0;
  InputsOffset = MAX_UINTN;
  OutsideOffset = MAX_UINTN;
  OutsideCapacity = 0;
  if (!FindOutsideTable (Tree, TreeSize, &OutsideOffset, &OutsideCapacity)) { OutsideOffset = MAX_UINTN; }
  if (!AdtNode (Tree, TreeSize, &Offset, 0, 3, &RamdiskOffset, &TrustCacheOffset, &AddonOffset, &PolicyOffset, &WindowSize, &KeepPacked, &ExcludedOffset, &ExcludedCapacity, &InputsOffset) || (Offset != TreeSize)) { Status = EFI_COMPROMISED_DATA; goto Fail; }
  if (KeepPacked && (!RamdiskPacked || (RamdiskOffset == MAX_UINTN))) { Status = EFI_COMPROMISED_DATA; goto Fail; }
  if (WindowSize == 0) { WindowSize = WINDOW_SIZE; }
  if (Kernel.Base > MAX_UINT64 - WindowSize) { Status = EFI_LOAD_ERROR; goto Fail; }
  if (Request->Ramdisk != NULL) {
    if ((RamdiskOffset == MAX_UINTN) || (U64 ((UINT8 *)Tree + RamdiskOffset) != 0) ||
        (U64 ((UINT8 *)Tree + RamdiskOffset + 8) != 0)) { Status = EFI_COMPROMISED_DATA; goto Fail; }
  } else if (RamdiskOffset != MAX_UINTN) {
    Status = EFI_UNSUPPORTED;
    goto Fail;
  }
  CopyMem (TreePath, Request->KernelPath, Length);
  StrCatS (TreePath, Length / sizeof (CHAR16) + 11, L".trustcache");
  Status = ReadFile (Root, TreePath, SIZE_16MB, &TrustCaches, &TrustCacheSize);
  if (EFI_ERROR (Status) && (Status != EFI_NOT_FOUND)) { goto Fail; }
  if (TrustCaches != NULL) {
    if ((TrustCacheOffset == MAX_UINTN) || (U64 ((UINT8 *)Tree + TrustCacheOffset) != 0) ||
        (U64 ((UINT8 *)Tree + TrustCacheOffset + 8) != 0) || !ValidTrustCaches (TrustCaches, TrustCacheSize)) {
      Status = EFI_COMPROMISED_DATA;
      goto Fail;
    }
  } else if (TrustCacheOffset != MAX_UINTN) {
    Status = EFI_COMPROMISED_DATA;
    goto Fail;
  }
  //
  // The GPU addon (kernel.macho.gpuaddon, scripts/make-gpu-addon.py): files the kernel writes into the Data volume before its addon
  // mounts. Only its header is checked here; the kernel validates every entry.
  //
  CopyMem (TreePath, Request->KernelPath, Length);
  StrCatS (TreePath, Length / sizeof (CHAR16) + 11, L".gpuaddon");
  Status = ReadFile (Root, TreePath, SIZE_64MB, &Addon, &AddonSize);
  if (EFI_ERROR (Status) && (Status != EFI_NOT_FOUND)) { goto Fail; }
  if (Addon != NULL) {
    if ((AddonOffset == MAX_UINTN) || (U64 ((UINT8 *)Tree + AddonOffset) != 0) || (U64 ((UINT8 *)Tree + AddonOffset + 8) != 0) ||
        (AddonSize < 24) || (CompareMem (Addon, "NGPUADD2", 8) != 0) || (U64 ((UINT8 *)Addon + 16) != AddonSize)) {
      Status = EFI_COMPROMISED_DATA;
      goto Fail;
    }
  } else if (AddonOffset != MAX_UINTN) {
    Status = EFI_COMPROMISED_DATA;
    goto Fail;
  }
  // Root hash tables live outside the kernel's coalesced constant segments.
  // The kernel authenticates each envelope against its compiled owner anchor.
  CopyMem (TreePath, Request->KernelPath, Length);
  StrCatS (TreePath, Length / sizeof (CHAR16) + 11, L".vroot");
  Status = ReadFile (Root, TreePath, SIZE_128MB, &Policies, &PolicySize);
  if (EFI_ERROR (Status) && (Status != EFI_NOT_FOUND)) { goto Fail; }
  if (Policies != NULL) {
    if ((PolicyOffset == MAX_UINTN) || (U64 ((UINT8 *)Tree + PolicyOffset) != 0) ||
        (U64 ((UINT8 *)Tree + PolicyOffset + 8) != 0) || (PolicySize < 32) ||
        (CompareMem (Policies, "VROOTB01", 8) != 0) || (U64 ((UINT8 *)Policies + 8) != 1) ||
        (U64 ((UINT8 *)Policies + 16) == 0) || (U64 ((UINT8 *)Policies + 16) > 16) ||
        (U64 ((UINT8 *)Policies + 24) != PolicySize)) {
      Status = EFI_COMPROMISED_DATA;
      goto Fail;
    }
  } else if (PolicyOffset != MAX_UINTN) {
    Status = EFI_COMPROMISED_DATA;
    goto Fail;
  }
  Status = ReadBootVideo (Video);
  if (EFI_ERROR (Status)) { goto Fail; }
  RamdiskBytes = ALIGN_VALUE (KeepPacked ? Request->RamdiskSize : RamdiskExpandedSize, EFI_PAGE_SIZE);
  if (ExcludedOffset == MAX_UINTN) {
    //
    // Order matters, and it took a regression to see why.
    //
    // AllocateWindowInDram() was put first on 2026-11-26 because the map walker
    // had handed out holes (0x08000000 / 0x00D00000 / 0x000D0000). It works: the
    // panel says LOAD EC7E0000 and nothing faults. But on THAT address the kernel
    // stops returning at any checkpoint, while the old window at 0xD0004000
    // returned fine. The stub is copied to Address + Used, so moving the window
    // moves the stub, and loader_jump() consults tcr_el1 before it branches:
    //
    //     mrs  x10, tcr_el1
    //     and  x11, x10, #0x3f      ; t0sz
    //     lsr  x11, x8, x11         ; stub address >> (64 - t0sz)
    //     ccmp x11, #0, #0, hs
    //     b.eq ...                  ; else: silent ret
    //
    // A silent ret looks exactly like "nothing happened", which is what every
    // checkpoint above 139 has been showing. So the old order is back for this
    // test: map walker first, DRAM-checked allocator as the fallback.
    //
    Status = AllocateWindow (&Kernel, WindowSize, &Address);
    if (EFI_ERROR (Status)) {
      Status = AllocateWindowInDram (WindowSize, &Address);
    }
    Allocated = WindowSize;
  } else {
    PlaceImage (BLOCK_SIZE + (Kernel.Base & (BLOCK_SIZE - 1)), &Kernel, TreeSize, RamdiskBytes, TrustCacheSize, AddonSize, PolicySize, &Layout);
    HeadSize = ALIGN_VALUE (Layout.Used + DARWIN_WINDOW_RESERVE (WindowSize), EFI_PAGE_SIZE);
    Status = AllocateSpan (&Kernel, WindowSize, HeadSize, &Address);
    Allocated = HeadSize;
  }
  if (EFI_ERROR (Status)) { goto Fail; }
  //
  // Never write into a window outside DRAM: the fault is a third-level
  // translation abort with nothing on screen, which costs a full flash cycle to
  // diagnose. One comparison turns it into a readable line.
  //
  if ((UINT64)Address < MZ_DRAM_BASE) {
    CHAR16 Line[96];
    UnicodeSPrint (Line, sizeof (Line), L"WINDOW %lx BELOW DRAM", (UINT64)Address);
    DiagDraw (Line, 0);
    Status = EFI_LOAD_ERROR;
    goto Fail;
  }
  PlaceImage (Address, &Kernel, TreeSize, RamdiskBytes, TrustCacheSize, AddonSize, PolicySize, &Layout);
  ArgsAddress = Layout.Args;
  TreeAddress = Layout.Tree;
  RamdiskAddress = Layout.Ramdisk;
  TrustCacheAddress = Layout.TrustCache;
  AddonAddress = Layout.Addon;
  PolicyAddress = Layout.Policy;
  Used = Layout.Used;
  if (Used > WindowSize - BLOCK_SIZE) {
    Print (L"DARWINBOOT: used %lu window %lu kernel %lu ramdisk %lu\n", (UINT64)Used, (UINT64)WindowSize, (UINT64)(Kernel.End - Kernel.Base), (UINT64)RamdiskBytes);
    Status = EFI_BAD_BUFFER_SIZE;
    goto Fail;
  }
  ZeroMem ((VOID *)(UINTN)Address, (UINTN)Used);
  //
  // One line on the panel with the address every segment below is written
  // relative to. The "WIN ..." line AllocateWindow() draws is only reached on the
  // fallback path, so without this the successful run is silent about it.
  //
  {
    CHAR16 Line[96];
    UnicodeSPrint (Line, sizeof (Line), L"LOAD %lx USED %lx WANT %lx",
                   (UINT64)Address, (UINT64)Used, (UINT64)WindowSize);
    DiagDraw (Line, 1);
  }
  for (Index = 0; Index < Kernel.Count; Index++) {
    UINT64 Target;

    Target = Address + Kernel.Segments[Index].Address - Kernel.Base;
    if ((Target < MZ_DRAM_BASE) ||
        (((UINT64)Kernel.Segments[Index].FileSize != 0) &&
         ((Target + (UINT64)Kernel.Segments[Index].FileSize) > MZ_DRAM_END))) {
      CHAR16 Line[96];
      UnicodeSPrint (Line, sizeof (Line), L"SEG %d -> %lx OUTSIDE DRAM", (UINT64)Index, Target);
      DiagDraw (Line, 2);
      Status = EFI_LOAD_ERROR;
      goto Fail;
    }
    CopyMem ((VOID *)(UINTN)Target,
             (UINT8 *)Image + Kernel.Segments[Index].FileOffset, (UINTN)Kernel.Segments[Index].FileSize);
  }

  //
  // Hand the kernel a way to come back.
  //
  // hakios-xnu patches start.s with a slot the loader is expected to fill:
  //
  //     Lloader_stub_slot:
  //         .ascii "XNULDRST"   magic the loader searches for
  //         .quad  0            PA of the loader's return stub
  //         .quad  0            checkpoint number to stop at (0 = none)
  //         .quad  0            (physical - virtual) offset of the image
  //
  // The early exception vector and loader_return() both read word 1 and branch
  // to it when it is non-zero. When it is zero the exception path reaches
  // `cbz x9, .` and parks in a one-instruction loop, with nothing on screen.
  //
  // That is exactly what this port has been showing: the kernel faulted before
  // it could print, had no stub to hand the log to, and spun. Filling the slot
  // is what turns "silent" into "a coloured band and, on the loader_return path,
  // a log".
  //
  // The slot is found by its magic rather than by address: a hardcoded VA would
  // silently point elsewhere the moment a different kernel build is dropped into
  // the payload volume.
  //
  {
    UINTN  SlotOffset;
    UINTN  StubOffset;
    UINTN  StubSize;
    UINTN  StubSpan;
    UINTN  ParameterOffset;
    UINT64 *Slot;
    UINT64  Checkpoint;

    //
    // checkpoint=<n> from the launcher's boot arguments, 0 for none.
    //
    // The loader owns the command line (DarwinBoot builds it and hands it to the
    // kernel), so the value arrives here through CommandLine rather than through
    // a boot service variable -- there is nothing to read after ExitBootServices.
    //
    //
    // CommandLine is CHAR8 -- the kernel's boot arguments are ASCII, and the
    // launcher hands them over as a CHAR16 string that this code narrows on the
    // way in (see the copy loop above). So the search is byte-wise: a wide
    // L"checkpoint=" here would never match anything.
    //
    Checkpoint = 0;
    {
      CONST CHAR8  *Mark = NULL;
      UINTN         Index2;
      for (Index2 = 0; (CommandLine[Index2] != 0) && (Index2 + 11 < sizeof (CommandLine)); Index2++) {
        if (CompareMem (&CommandLine[Index2], "checkpoint=", 11) == 0) {
          Mark = &CommandLine[Index2 + 11];
          break;
        }
      }
      if (Mark != NULL) {
        while ((*Mark >= '0') && (*Mark <= '9')) {
          Checkpoint = Checkpoint * 10 + (UINT64)(*Mark - '0');
          Mark++;
        }
      }
    }

    SlotOffset = 0;
    for (Index = 0; Index + 32 <= ImageSize; Index++) {
      if (CompareMem ((UINT8 *)Image + Index, "XNULDRST", 8) == 0) {
        SlotOffset = Index;
        break;
      }
    }

    if (SlotOffset == 0) {
      Print (L"DARWINBOOT: no loader_stub_slot in this kernel, staying silent\n");
    } else {
      StubSize        = (UINTN)(DarwinKernelReturnStubEnd - DarwinKernelReturnStubStart);
      ParameterOffset = (UINTN)(DarwinKernelReturnStubParameters - DarwinKernelReturnStubStart);
      StubOffset      = ALIGN_VALUE (Used, 16);
      //
      // The span must cover the whole stub *and* both parameter words.
      //
      // This used to be ALIGN_VALUE (StubSize, 16), and on this build the two
      // numbers disagree: StubSize is 240 (0xF0) so the span ended at +0xF0,
      // while the second parameter word is written at ParameterOffset + 8 =
      // 0xE8 + 8 = 0xF0 for 8 bytes -- the first byte past the end.
      //
      // The panel proved it matters, because TopOfKernelData is exactly
      // Address + Used and XNU allocates upwards from there:
      //
      //     return stub at 0x0D130000  stub 240 bytes  params +0xE8
      //     Used  = 0x130000 + 0xF0  = 0x1300F0
      //     ctx   = 0x0D0004000 + 0x1300F0 = 0xD01340F0 = TopOfKernelData
      //
      // So the context pointer was stored in the first word the kernel was free
      // to hand out, and the return channel's own state could be overwritten
      // before the kernel ever reached the code that reads it.
      //
      StubSpan = ParameterOffset + 24;      // three words: fb, context, stride
      if (StubSpan < StubSize) { StubSpan = StubSize; }

      if ((StubOffset + StubSpan) > (WindowSize - BLOCK_SIZE)) {
        Print (L"DARWINBOOT: no room for the return stub, staying silent\n");
      } else {
        CopyMem ((VOID *)(UINTN)(Address + StubOffset),
                 (VOID *)DarwinKernelReturnStubStart,
                 StubSize);
        //
        // The stub reaches the framebuffer by physical address once it has
        // switched translation off, so the parameter word is filled here.
        //
        // The context pointer is handed over the same way. This is the address
        // of DarwinSavedContext in .data, and it is used as a physical address:
        // edk2 maps its own images identity, which is why every "Load driver at
        // 0x000CB05xxx" line names a usable physical address.
        //
        WriteUnaligned64 (
          (UINT64 *)(UINTN)(Address + StubOffset + ParameterOffset),
          Video[0]
          );
        WriteUnaligned64 (
          (UINT64 *)(UINTN)(Address + StubOffset + ParameterOffset + 8),
          (UINT64)(UINTN)&DarwinSavedContext
          );
        //
        // The row stride travels with the copy for a reason worth writing down.
        //
        // The stub is memcpy'd to the kernel window and executes from there. Any
        // `adr` inside it encodes a PC-relative offset, so after the copy it
        // resolves against the new address -- which is fine for labels inside the
        // copied block and wrong for anything outside it. The last build read
        // DarwinTrapStride (a .data word, far outside) that way: the value was
        // garbage, the row arithmetic went off the end of the framebuffer, and no
        // barcode appeared even though the magenta strip did.
        //
        // So the stride goes in the third parameter word, which is part of the
        // copied block and reachable with ldur.
        //
        WriteUnaligned64 (
          (UINT64 *)(UINTN)(Address + StubOffset + ParameterOffset + 16),
          Video[2]
          );

        Slot    = (UINT64 *)(UINTN)(Address + SlotOffset);
        Slot[1] = Address + StubOffset;
        //
        // Checkpoint 0: let the kernel run, and catch a real fault.
        //
        // The panel from build b343381 showed a thin magenta strip across the
        // very top, above the green band. That strip is 0x10000 bytes at
        // framebuffer base with a 4320-byte stride -- fifteen rows out of 1920,
        // 0.8% of the screen -- which is exactly the paint the return stub does
        // before it reads anything else. So the channel works: the kernel
        // faulted, the early-exception vector in start.s found a non-zero stub
        // address, and it jumped here.
        //
        // What did not happen was the report. Stub parameters sit at
        // ParameterOffset, and on this build that is 0xE8 past the stub start
        // while StubSize is 0xF0:
        //
        //     fb  = Address + 0x130000 + 0xE8 = 0xD01340E8   -- inside Used
        //     ctx = Address + 0x130000 + 0xF0 = 0xD01340F0   -- = TopOfKernelData
        //
        // So the framebuffer word survived, the magenta painted, and the
        // context pointer was overwritten by the kernel's first allocation
        // before the stub ever looked at it. StubSpan now covers both words.
        //
        // With the report path fixed, a checkpoint would only cut the kernel
        // short before its own fault. Ask for 0 and read the fault instead:
        // x3 = ESR_EL1, x4 = ELR_EL1, x5 = FAR_EL1 come back in the log.
        //
        // The number now comes from the launcher's boot arguments instead of
        // being compiled in.
        //
        // It was hardcoded to 0, which quietly disabled every checkpoint:
        // loader_checkpoint(n) only fires when slot[2] == n, so with slot[2]
        // pinned at 0 the whole series (10..21, 30..35, 40..44) could never
        // match. That is why an earlier attempt to ask for checkpoint 1 produced
        // nothing and looked like "the checkpoint code never ran" -- it did run,
        // and its compare was always false.
        //
        // Now the panel's kernel log stops at do_cacheid(), and the question is
        // exactly which of the checkpoints after it the kernel reaches. Booting
        // the same image with a different loader checkpoint= value answers that
        // without a rebuild.
        //
        Slot[2] = Checkpoint;
        Slot[3] = Address - Kernel.Base;

        //
        // Show what the kernel will actually compare against, on the two rows
        // that survive: row 2 sits under LOAD's block glyphs, and everything
        // below that is console scrollback. Nothing writes rows 0/1 after this
        // point, so these two lines are still readable when the kernel never
        // comes back.
        //
        {
          CHAR16  Line[96];
          UnicodeSPrint (Line, sizeof (Line), L"CP req %lx slot2 %lx",
                         (UINT64)Checkpoint, (UINT64)Slot[2]);
          DiagDraw (Line, 0);
          UnicodeSPrint (Line, sizeof (Line), L"slot1 %lx slot3 %lx",
                         (UINT64)Slot[1], (UINT64)Slot[3]);
          DiagDraw (Line, 1);
        }

        //
        // Extend the kernel data region over the stub: the kernel allocates
        // upwards from TopOfKernelData, and a stub outside that range would be
        // handed out and overwritten before it was ever needed.
        //
        // The boundary is rounded to SIZE_16KB, not merely to 16, and that
        // difference is the whole reason checkpoint 113 fired.
        //
        // args->TopOfKernelData is Address + Used, and XNU turns it back into a
        // virtual address on the second physmap slide:
        //
        //     orig_va = args->topOfKernelData - gPhysBase + gVirtBase
        //             = Used + gVirtBase            (gPhysBase == Address)
        //
        // then asserts ((orig_va & ARM_PGMASK) == 0). Used used to be the
        // 16 KiB-aligned Layout->Used plus StubSpan (0x100 for this kernel's
        // 0xF0 stub, since ParameterOffset + 24 = 0x100), so the sum ended in
        // 0x100 and the assert had nothing to do with Layout->Policy at all --
        // which is why every reconstruction from Policy and the segment sizes
        // said "aligned" while the phone said otherwise. The tail has to be a
        // page-granule multiple, both for ARM_PGMASK (4 KiB here) and for the
        // 16 KiB configuration the same source has to support.
        //
        // This also keeps the stub inside the region the kernel owns, so it is
        // not handed out to the first allocation above TopOfKernelData.
        //
        Used = ALIGN_VALUE (StubOffset + StubSpan, SIZE_16KB);

        Print (
          L"DARWINBOOT: checkpoint requested %lu\n",
          Checkpoint
          );
        Print (
          L"DARWINBOOT: return stub at 0x%lx, slot at file offset 0x%lx\n",
          (UINT64)(Address + StubOffset),
          (UINT64)SlotOffset
          );
        //
        // Read back what the stub will actually see. The previous build set the
        // slot and produced no magenta band, which is either "the kernel never
        // called the stub" or "the stub ran, found a zero parameter word, and
        // skipped the paint". The size and the parameter offset come from symbol
        // arithmetic; the readback proves the values landed where the copy put
        // them.
        //
        Print (
          L"DARWINBOOT: stub %lu bytes, params +0x%lx, fb 0x%lx\n",
          (UINT64)StubSize,
          (UINT64)ParameterOffset,
          (UINT64)Video[0]
          );
        //
        // The load address and its alignment, in full.
        //
        // Every kernel access to the slot goes through adrp, which works from
        // the page of the current PC. If the window base is not 4 KiB aligned
        // the page arithmetic lands elsewhere, the load returns something that
        // is not 1, and _start_first_cpu quietly takes the boot path instead of
        // the checkpoint. That failure is indistinguishable from "the kernel
        // never ran", so the value is worth printing rather than inferring from
        // delta and the stub address.
        //
        Print (
          L"DARWINBOOT: load 0x%016lx stuboff 0x%lx low 0x%lx\n",
          (UINT64)Address,
          (UINT64)StubOffset,
          (UINT64)Address & 0xFFF
          );
        Print (
          L"DARWINBOOT: stub reads back fb 0x%lx ctx 0x%lx\n",
          ReadUnaligned64 ((UINT64 *)(UINTN)(Address + StubOffset + ParameterOffset)),
          ReadUnaligned64 ((UINT64 *)(UINTN)(Address + StubOffset + ParameterOffset + 8))
          );
          //
          // Print the address of the parameter word next to the address the C
          // side passed in.
          //
          // The stub reaches its parameter block with adr, i.e. by PC-relative
          // offset from the copied code, while this line handed over the
          // link-time address of DarwinSavedContext. If those two disagree, the
          // stub stores the log somewhere C never reads, and
          // DarwinShowKernelLog reports Returned = 0 -- indistinguishable from
          // "the stub never ran", which is what four boots were spent on.
          //
        Print (
            L"DARWINBOOT: ctx word at 0x%lx, DarwinSavedContext at 0x%lx\n",
            (UINT64)(UINTN)(Address + StubOffset + ParameterOffset + 8),
            (UINT64)(UINTN)&DarwinSavedContext
          );
        //
        // Read the slot back too, and the magic with it.
        //
        // _start_first_cpu tests slot word 2 against 1 four instructions in, and
        // a value other than 1 there is the only remaining explanation for a
        // build that paints three bands and no cyan one. Printing all four words
        // separates "the store did not land" from "the kernel read somewhere
        // else", and the magic proves the copy landed on the slot rather than on
        // a lookalike.
        //
        Print (
          L"DARWINBOOT: slot magic 0x%lx stub 0x%lx checkpoint %lu delta 0x%lx\n",
          Slot[0],
          Slot[1],
          Slot[2],
          Slot[3]
          );
        CopyMem (mSlotDump, Slot, sizeof (mSlotDump));
        mSlotPointer = Slot;
      }
    }
  }

  Args = (DARWIN_BOOT_ARGS *)(UINTN)ArgsAddress;
  Args->Revision = 2;
  Args->Version = 2;
  Args->VirtualBase = Kernel.Base;
  Args->PhysicalBase = Address;
  Args->MemorySize = WindowSize;
  Args->MemorySizeActual = WindowSize;
  Args->TopOfKernelData = Address + Used;
  CopyMem (Args->Video, Video, sizeof (Video));
  //
  // A physical address, not a virtual one, and this line is why the kernel used
  // to stop dead between probe 45 and probe 58.
  //
  // arm_init() runs long before arm_vm_init() builds the kernel's own tables, so
  // it executes with the loader's identity mapping still in force. In that mode a
  // KVA like 0xFFFFFFF007004000 is simply not addressable. XNU expects exactly
  // that: PE_init_platform() stores the pointer verbatim --
  //
  //     PE_state.deviceTreeHead = boot_args_ptr->deviceTreeP;
  //
  // -- and the conversion to a virtual address happens much later, inside
  // arm_vm_init() itself:
  //
  //     arm_vm_physmap_slide(temp_ptov_table, end_kern, ...);
  //     if (!SecureDTIsLockedDown()) {
  //         PE_slide_devicetree(temp_ptov_table[ptov_index - 1].va - end_kern);
  //     }
  //
  // So deviceTreeP has to be the address the tree is reachable at *before* the
  // switch. Handing over Kernel.Base + TreeAddress - Address meant every device
  // tree read before arm_vm_init() touched an unmapped address.
  //
  // The read that killed it was PE_get_default("hw.memsize", ...), which sits
  // between processor_bootstrap() and arm_vm_init() and does walk the tree:
  //
  //     if (PE_parse_boot_argn("maxmem", ...))            { xmaxmem = ...; }
  //     else if (PE_get_default("hw.memsize", &memsize, ...)) { xmaxmem = memsize; }
  //     else                                              { xmaxmem = 0; }
  //
  // A data abort there is a panic, a panic before kprintf is up prints nothing,
  // and halt_all_cpus() hands back `reason 0` with a 192-byte log -- which is the
  // signature every probe after that point produced.
  //
  Args->DeviceTree = TreeAddress;
  Args->DeviceTreeLength = (UINT32)TreeSize;
  CopyMem (Args->CommandLine, CommandLine, sizeof (CommandLine));
  CopyMem ((VOID *)(UINTN)TreeAddress, Tree, TreeSize);
  if (Request->Ramdisk != NULL) {
    if (KeepPacked) { CopyMem ((VOID *)(UINTN)RamdiskAddress, Request->Ramdisk, Request->RamdiskSize); }
    else { CopyRamdisk ((VOID *)(UINTN)RamdiskAddress, Request->Ramdisk, Request->RamdiskSize, RamdiskPacked); }
    WriteUnaligned64 ((UINT64 *)(UINTN)(TreeAddress + RamdiskOffset), RamdiskAddress);
    WriteUnaligned64 ((UINT64 *)(UINTN)(TreeAddress + RamdiskOffset + 8), KeepPacked ? Request->RamdiskSize : RamdiskBytes);
  }
  if (TrustCaches != NULL) {
    CopyMem ((VOID *)(UINTN)TrustCacheAddress, TrustCaches, TrustCacheSize);
    WriteUnaligned64 ((UINT64 *)(UINTN)(TreeAddress + TrustCacheOffset), TrustCacheAddress);
    WriteUnaligned64 ((UINT64 *)(UINTN)(TreeAddress + TrustCacheOffset + 8), TrustCacheSize);
    FreePool (TrustCaches); TrustCaches = NULL;
  }
  if (Addon != NULL) {
    CopyMem ((VOID *)(UINTN)AddonAddress, Addon, AddonSize);
    WriteUnaligned64 ((UINT64 *)(UINTN)(TreeAddress + AddonOffset), AddonAddress);
    WriteUnaligned64 ((UINT64 *)(UINTN)(TreeAddress + AddonOffset + 8), AddonSize);
    FreePool (Addon); Addon = NULL;
  }
  if (Policies != NULL) {
    CopyMem ((VOID *)(UINTN)PolicyAddress, Policies, PolicySize);
    WriteUnaligned64 ((UINT64 *)(UINTN)(TreeAddress + PolicyOffset), PolicyAddress);
    WriteUnaligned64 ((UINT64 *)(UINTN)(TreeAddress + PolicyOffset + 8), PolicySize);
    FreePool (Policies); Policies = NULL;
  }
  FreePool (Image); Image = NULL;
  FreePool (Tree); Tree = NULL;
  FreePool (TreePath); TreePath = NULL;
  Root->Close (Root); Root = NULL;
  // Every file is read; the block device is asked once more, and only for a tree that wants the record.
  if (InputsOffset != MAX_UINTN) { LocateInputs (Request, Inputs); }
  Status = GetMap (&Map, &Capacity, &MapSize, &Key, &Stride);
  if (EFI_ERROR (Status)) { goto Fail; }
  Print (L"DARWINBOOT: ARM64 va=0x%lx pa=0x%lx args=0x%lx entry=0x%lx owned=0x%lx\n",
         Kernel.Base, Address, ArgsAddress, Address + Kernel.Entry - Kernel.Base, (UINT64)WindowSize);
  if (OutsideOffset != MAX_UINTN) {
    // As this map gives it; the table XNU reads comes from the map ExitBootServices accepts.
    OutsideCount = DarwinOutsideRanges (Map, MapSize, Stride, Address, WindowSize, SIZE_64KB, SIZE_1MB,
                                        (UINT8 *)(UINTN)(TreeAddress + OutsideOffset), OutsideCapacity, &OutsideBytes);
    Print (L"DARWINBOOT: free memory outside the window: %lu ranges of %lu, 0x%lx bytes\n",
           (UINT64)OutsideCount, (UINT64)OutsideCapacity, OutsideBytes);
    for (Index = 0; Index < OutsideCount; Index++) {
      Print (L"DARWINBOOT: outside 0x%lx + 0x%lx\n",
             DarwinRangeBase ((UINT8 *)(UINTN)(TreeAddress + OutsideOffset), Index),
             DarwinRangeSize ((UINT8 *)(UINTN)(TreeAddress + OutsideOffset), Index));
    }
  }
  if (InputsOffset != MAX_UINTN) {
    // The inputs as this map gives them; the records XNU reads come from the map ExitBootServices accepts.
    DarwinDescribeInputs (Map, &MapSize, Capacity, Stride, Address, WindowSize, ExcludedOffset != MAX_UINTN, Inputs);
    DarwinWriteInputs ((UINT8 *)(UINTN)(TreeAddress + InputsOffset), Inputs);
    Print (L"DARWINBOOT: payload disk 0x%lx + 0x%lx type %d state %x usable 0x%lx\n",
           Inputs[DARWIN_INPUT_PAYLOAD_DISK].Base, Inputs[DARWIN_INPUT_PAYLOAD_DISK].Size, (INT32)Inputs[DARWIN_INPUT_PAYLOAD_DISK].Type,
           Inputs[DARWIN_INPUT_PAYLOAD_DISK].State, Inputs[DARWIN_INPUT_PAYLOAD_DISK].Usable);
    Print (L"DARWINBOOT: initrd buffer 0x%lx + 0x%lx type %d state %x usable 0x%lx\n",
           Inputs[DARWIN_INPUT_INITRD].Base, Inputs[DARWIN_INPUT_INITRD].Size, (INT32)Inputs[DARWIN_INPUT_INITRD].Type,
           Inputs[DARWIN_INPUT_INITRD].State, Inputs[DARWIN_INPUT_INITRD].Usable);
  }
  if (ExcludedOffset != MAX_UINTN) {
    // The table as this map gives it; the map ExitBootServices accepts decides the one XNU reads.
    Excluded = (UINT8 *)(UINTN)(TreeAddress + ExcludedOffset);
    if (!DescribeWindow (Map, MapSize, Stride, Address, WindowSize, HeadSize, Excluded, ExcludedCapacity, Args, &ExcludedCount)) {
      Status = EFI_LOAD_ERROR;
      goto Fail;
    }
    Print (L"DARWINBOOT: window head=0x%lx usable=0x%lx excluded ranges=%lu of %lu\n",
           HeadSize, Args->MemorySizeActual, (UINT64)ExcludedCount, (UINT64)ExcludedCapacity);
    for (Index = 0; Index < ExcludedCount; Index++) {
      Print (L"DARWINBOOT: excluded 0x%lx + 0x%lx\n", DarwinRangeBase (Excluded, Index), DarwinRangeSize (Excluded, Index));
    }
  }
  Print (L"DARWINBOOT: video base=0x%lx display=%lu row=%lu width=%lu height=%lu depth=%lu\n",
         Video[0], Video[1], Video[2], Video[3], Video[4], Video[5]);
  Print (L"DARWINBOOT: command line: %a\n", CommandLine);
  Print (L"DARWINBOOT: inputs validated; exiting boot services\n");

  //
  // The same facts in large type over the whole screen. The firmware's log
  // draws far larger than the text console, and the form feed clears the
  // screen first. This is what stays visible if the kernel never draws.
  //
  DEBUG ((DEBUG_ERROR, "\fDARWINBOOT: hand-off to the kernel\n\n"));
  DEBUG ((DEBUG_ERROR, "kernel   va 0x%lx  pa 0x%lx\n", Kernel.Base, Address));
  DEBUG ((DEBUG_ERROR, "entry    pa 0x%lx\n", Address + Kernel.Entry - Kernel.Base));
  DEBUG ((DEBUG_ERROR, "args     pa 0x%lx  window 0x%lx bytes\n", ArgsAddress, (UINT64)WindowSize));
  if (Excluded != NULL) {
    DEBUG ((DEBUG_ERROR, "memory   usable 0x%lx  excluded ranges %lu\n", Args->MemorySizeActual, (UINT64)ExcludedCount));
  }
  if (InputsOffset != MAX_UINTN) {
    DEBUG ((DEBUG_ERROR, "disk     0x%lx + 0x%lx  type %d  state %x\n", Inputs[DARWIN_INPUT_PAYLOAD_DISK].Base,
            Inputs[DARWIN_INPUT_PAYLOAD_DISK].Size, (INT32)Inputs[DARWIN_INPUT_PAYLOAD_DISK].Type, Inputs[DARWIN_INPUT_PAYLOAD_DISK].State));
    DEBUG ((DEBUG_ERROR, "initrd   0x%lx + 0x%lx  type %d  state %x\n", Inputs[DARWIN_INPUT_INITRD].Base,
            Inputs[DARWIN_INPUT_INITRD].Size, (INT32)Inputs[DARWIN_INPUT_INITRD].Type, Inputs[DARWIN_INPUT_INITRD].State));
  }
  DEBUG ((DEBUG_ERROR, "video    base 0x%lx  %lux%lu  row %lu bytes  %lu bpp\n", Video[0], Video[3], Video[4], Video[2], Video[5]));
  DEBUG ((DEBUG_ERROR, "entry words %08x %08x %08x %08x\n",
          ReadUnaligned32 ((CONST UINT32 *)(UINTN)(Address + Kernel.Entry - Kernel.Base)),
          ReadUnaligned32 ((CONST UINT32 *)(UINTN)(Address + Kernel.Entry - Kernel.Base + 4)),
          ReadUnaligned32 ((CONST UINT32 *)(UINTN)(Address + Kernel.Entry - Kernel.Base + 8)),
          ReadUnaligned32 ((CONST UINT32 *)(UINTN)(Address + Kernel.Entry - Kernel.Base + 12))));
  DEBUG ((DEBUG_ERROR, "CurrentEL %lu  SCTLR_EL1 0x%lx  TCR_EL1 0x%lx\n", DarwinCurrentEl () >> 2, READ_SYSREG (sctlr_el1), READ_SYSREG (tcr_el1)));
  DEBUG ((DEBUG_ERROR, "ID_AA64MMFR0_EL1 0x%lx  (PARange %lu, 4 KiB granule %a)\n", READ_SYSREG (id_aa64mmfr0_el1),
          READ_SYSREG (id_aa64mmfr0_el1) & 0xF, (((READ_SYSREG (id_aa64mmfr0_el1) >> 28) & 0xF) == 0xF) ? "NOT supported" : "supported"));
  DEBUG ((DEBUG_ERROR, "ID_AA64PFR0_EL1  0x%lx\n", READ_SYSREG (id_aa64pfr0_el1)));
  DEBUG ((DEBUG_ERROR, "\nExiting boot services. A green bar across the top\nmarks the loader handoff before the kernel branch.\n"));
  for (Attempt = 0; Attempt < 3; Attempt++) {
    MapSize = Capacity;
    Status = gBS->GetMemoryMap (&MapSize, Map, &Key, &Stride, &Version);
    if (EFI_ERROR (Status)) {
      if (Attempt == 0) { goto Fail; }
      CpuDeadLoop ();
    }
    // No boot service runs between this map and ExitBootServices, so the records and the tables describe the
    // memory XNU gets and the free memory outside it.
    if (OutsideOffset != MAX_UINTN) {
      OutsideCount = DarwinOutsideRanges (Map, MapSize, Stride, Address, WindowSize, SIZE_64KB, SIZE_1MB,
                                          (UINT8 *)(UINTN)(TreeAddress + OutsideOffset), OutsideCapacity, &OutsideBytes);
    }
    if (InputsOffset != MAX_UINTN) {
      DarwinDescribeInputs (Map, &MapSize, Capacity, Stride, Address, WindowSize, Excluded != NULL, Inputs);
      DarwinWriteInputs ((UINT8 *)(UINTN)(TreeAddress + InputsOffset), Inputs);
    }
    if ((Excluded != NULL) &&
        !DescribeWindow (Map, MapSize, Stride, Address, WindowSize, HeadSize, Excluded, ExcludedCapacity, Args, &ExcludedCount)) {
      if (Attempt == 0) { Status = EFI_LOAD_ERROR; goto Fail; }
      CpuDeadLoop ();
    }
    Status = gBS->ExitBootServices (mImage, Key);
    if (!EFI_ERROR (Status)) {
      if (Excluded == NULL) {
        DarwinTrapStride = Video[2];
        DarwinEnter (ArgsAddress, Address + Kernel.Entry - Kernel.Base, Address, WindowSize, Video[0], Video[2] * Video[4]);
        //
        // Reaching this line at all means the kernel came back through the
        // loader-return stub: DarwinEnter does not otherwise return. The stub
        // restored this frame and set DarwinSavedContext.Returned.
        //
        DarwinShowKernelLog (Video);
        CpuDeadLoop ();
      }
      // The usable memory behind the head leaves the data cache as the head does in DarwinEnter. An excluded
      // range is not touched: the firmware may not even map it.
      Cursor = Address + HeadSize;
      for (Index = 0; Index < ExcludedCount; Index++) {
        if (DarwinRangeBase (Excluded, Index) > Cursor) { DarwinFlush (Cursor, DarwinRangeBase (Excluded, Index) - Cursor); }
        Cursor = DarwinRangeBase (Excluded, Index) + DarwinRangeSize (Excluded, Index);
      }
      if (Address + WindowSize > Cursor) { DarwinFlush (Cursor, Address + WindowSize - Cursor); }
      DarwinTrapStride = Video[2];
      DarwinEnter (ArgsAddress, Address + Kernel.Entry - Kernel.Base, Address, HeadSize, Video[0], Video[2] * Video[4]);
      //
      // Same as above: only the loader-return stub gets here.
      //
      DarwinShowKernelLog (Video);
      CpuDeadLoop ();
    }
    if (Status != EFI_INVALID_PARAMETER) { CpuDeadLoop (); }
  }
  CpuDeadLoop ();
  return EFI_ABORTED;
Fail:
  if (Root != NULL) { Root->Close (Root); }
  if (Image != NULL) { FreePool (Image); }
  if (Tree != NULL) { FreePool (Tree); }
  if (TrustCaches != NULL) { FreePool (TrustCaches); }
  if (Addon != NULL) { FreePool (Addon); }
  if (Policies != NULL) { FreePool (Policies); }
  if (TreePath != NULL) { FreePool (TreePath); }
  if (Map != NULL) { FreePool (Map); }
  if (Address != 0) { gBS->FreePages (Address, EFI_SIZE_TO_PAGES (Allocated)); }
  Print (L"DARWINBOOT: boot refused: %r; firmware retained\n", Status);
  return Status;
}

STATIC UNIXNU_LOADER_PROTOCOL mLoader = { UNIXNU_LOADER_REVISION, Boot };

STATIC
EFI_STATUS
EFIAPI
Unload (EFI_HANDLE ImageHandle)
{
  return gBS->UninstallMultipleProtocolInterfaces (ImageHandle, &gUniXNULoaderProtocolGuid, &mLoader, NULL);
}

EFI_STATUS
EFIAPI
DarwinBootEntry (EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable)
{
  EFI_LOADED_IMAGE_PROTOCOL *Loaded;
  EFI_STATUS               Status;
  VOID                     *Existing;

  (VOID)SystemTable;
  Status = gBS->LocateProtocol (&gUniXNULoaderProtocolGuid, NULL, &Existing);
  if (!EFI_ERROR (Status)) { return EFI_ALREADY_STARTED; }
  Status = gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&Loaded);
  if (EFI_ERROR (Status)) { return Status; }
  mImage = ImageHandle;
  Status = gBS->InstallMultipleProtocolInterfaces (&ImageHandle, &gUniXNULoaderProtocolGuid, &mLoader, NULL);
  if (!EFI_ERROR (Status)) {
    Loaded->Unload = Unload;
    Print (L"DARWINBOOT: loader v2 installed EL%u\n", (UINT32)(DarwinCurrentEl () >> 2));
  }
  return Status;
}
