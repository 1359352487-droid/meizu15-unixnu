/* Included after Mach-O segments are loaded, before boot services exit. */
  {
    UINTN I, J, Found = 0, Matches = 0, Count = 0;
    UINT32 *Page = NULL;
    EFI_HANDLE *Handles = NULL;
    EFI_BLOCK_IO_PROTOCOL *Disk = NULL;
    EFI_STATUS Result;
    for (I = 0; I < Kernel.Count; I++) {
      UINT64 Base = Address + Kernel.Segments[I].Address - Kernel.Base;
      UINT64 Bytes = Kernel.Segments[I].FileSize;
      for (J = (UINTN)((0 - Base) & 4095); J + 4096 <= Bytes; J += 4096) {
        UINT32 *P = (UINT32 *)(UINTN)(Base + J);
        if (P[0] == 0x620e4d5aU && P[1] == 0xa37895bcU &&
            P[1023] == 0x8da113e6U) {
          Page = P;
          Found++;
        }
      }
    }
    if (Found == 1) {
      Page[2] = 1;
      Page[3] = (UINT32)(UINTN)Page;
      Result = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid,
                                        NULL, &Count, &Handles);
      if (!EFI_ERROR (Result)) {
        Page[2] = 2;
        for (I = 0; I < Count; ++I) {
          EFI_BLOCK_IO_PROTOCOL *Io = NULL;
          if (!EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiBlockIoProtocolGuid,
                                               (VOID **)&Io)) && Io && Io->Media &&
              !Io->Media->LogicalPartition && !Io->Media->RemovableMedia &&
              Io->Media->MediaPresent && Io->Media->BlockSize == 512 &&
              Io->Media->LastBlock == 244277247ULL) {
            Disk = Io;
            Matches++;
          }
        }
        FreePool (Handles);
        Page[4] = (UINT32)Matches;
        if (Matches == 1 && Disk->Media->IoAlign <= 512) {
          Page[2] = 3;
          Result = Disk->ReadBlocks (Disk, Disk->Media->MediaId, 1, 512, Page + 768);
          Page[5] = (UINT32)Result;
          if (!EFI_ERROR (Result)) {
            Page[2] = 4;
            if (!EFI_ERROR (gBS->CalculateCrc32 (Page + 768, 512, Page + 6))) {
              Page[2] = 5;
            }
          }
        }
      }
    }
  }
