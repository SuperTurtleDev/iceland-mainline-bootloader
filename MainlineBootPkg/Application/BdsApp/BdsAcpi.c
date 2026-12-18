/** @file
  ACPI tables for the OS from CONFIG\ACPI in the efisp config container.

  Plays the role of MdeModulePkg/Universal/Acpi/AcpiPlatformDxe with the
  firmware volume replaced by a directory. Every file is one ACPI table and
  is handed to EFI_ACPI_TABLE_PROTOCOL as it is read. The provider is always
  the edk2 AcpiTableDxe linked into this application (Library/AcpiTableDxeLib):
  the firmware's own ACPI table provider, where present, is taken down before
  it starts, so that the tables the firmware built cannot reach the OS.

  Loaded lazily, right before something is launched, never during platform
  initialization. Whatever the tables then do, the key window and the menu
  that came before them stay reachable, so a bad CONFIG\ACPI can always be
  emptied through the config-container export. One look per session: tables
  that are published cannot be taken back, and a second pass would install
  them twice. A missing or empty directory leaves ACPI alone.

  Nothing here may stop the rest of the BDS. Every failure is reported
  through DEBUG() and skipped, and the directory listing is bounded.

  Copyright (c) 2026, contributors to the canoe ABL tree.
  SPDX-License-Identifier: BSD-3-Clause
**/

#include "BdsApp.h"

#include <Guid/FileInfo.h>
#include <IndustryStandard/Acpi10.h>
#include <Library/AcpiTableDxeLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/SfbConfigStore.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/AcpiTable.h>
#include <Protocol/SimpleFileSystem.h>

#define BDS_ACPI_DIRECTORY   L"CONFIG\\ACPI"
#define BDS_ACPI_MAX_ENTRIES 4096
#define BDS_ACPI_NAME_CHARS  256
#define BDS_ACPI_PATH_CHARS (BDS_ACPI_NAME_CHARS + 16)

STATIC BOOLEAN                  mScanned;
STATIC EFI_ACPI_TABLE_PROTOCOL  *mAcpiTable;
STATIC BOOLEAN                  mDriverUnavailable;

/* EFI_NOT_FOUND when there is no CONFIG\ACPI, EFI_NOT_READY when the config
 * container is not mounted. */
STATIC
EFI_STATUS
BdsAcpiOpenDirectory (
  OUT EFI_FILE_PROTOCOL  **Root,
  OUT EFI_FILE_PROTOCOL  **Dir
  )
{
  EFI_STATUS                       Status;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs     = NULL;
  EFI_FILE_PROTOCOL                *Volume = NULL;
  EFI_FILE_PROTOCOL                *File   = NULL;
  EFI_FILE_INFO                    *Info;
  UINTN                            InfoSize;
  BOOLEAN                          IsDirectory;

  *Root = NULL;
  *Dir  = NULL;
  Status = SfbConfigStoreGetFs (&Fs, NULL);
  if (EFI_ERROR (Status) || (Fs == NULL)) {
    return EFI_ERROR (Status) ? Status : EFI_NOT_READY;
  }

  Status = Fs->OpenVolume (Fs, &Volume);
  if (EFI_ERROR (Status) || (Volume == NULL)) {
    return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
  }

  Status = Volume->Open (Volume, &File, BDS_ACPI_DIRECTORY, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status) || (File == NULL)) {
    Volume->Close (Volume);
    return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
  }

  // Reading a plain file yields its bytes, not EFI_FILE_INFO records.
  InfoSize    = SIZE_OF_EFI_FILE_INFO + sizeof (CHAR16);
  Info        = AllocateZeroPool (InfoSize);
  IsDirectory = FALSE;
  if (Info == NULL) {
    Status = EFI_OUT_OF_RESOURCES;
  } else {
    Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, Info);
    if (Status == EFI_BUFFER_TOO_SMALL) {
      FreePool (Info);
      Info = (InfoSize <= SIZE_1KB) ? AllocateZeroPool (InfoSize) : NULL;
      if (Info != NULL) {
        Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, Info);
      } else {
        Status = EFI_OUT_OF_RESOURCES;
      }
    }

    if (!EFI_ERROR (Status)) {
      IsDirectory = (BOOLEAN)((Info->Attribute & EFI_FILE_DIRECTORY) != 0);
    }

    FreePool (Info);
  }

  if (!IsDirectory) {
    File->Close (File);
    Volume->Close (Volume);
    return EFI_ERROR (Status) ? Status : EFI_INVALID_PARAMETER;
  }

  *Root = Volume;
  *Dir  = File;
  return EFI_SUCCESS;
}

/*
  Read one file of the directory into pool memory. *Reason names a file that
  is skipped; *Data is NULL unless EFI_SUCCESS is returned.
*/
STATIC
EFI_STATUS
BdsAcpiReadFile (
  IN  EFI_FILE_PROTOCOL  *Root,
  IN  CONST CHAR16       *Name,
  OUT VOID               **Data,
  OUT UINTN              *Size,
  OUT CONST CHAR8        **Reason
  )
{
  EFI_STATUS         Status;
  EFI_FILE_PROTOCOL  *File = NULL;
  EFI_FILE_INFO      *Info = NULL;
  UINTN              InfoSize;
  UINTN              ReadSize;
  CHAR16             Path[BDS_ACPI_PATH_CHARS];

  *Data   = NULL;
  *Size   = 0;
  *Reason = NULL;
  if (StrLen (Name) > BDS_ACPI_PATH_CHARS - sizeof (BDS_ACPI_DIRECTORY) / sizeof (CHAR16)) {
    *Reason = "name is too long";
    return EFI_BAD_BUFFER_SIZE;
  }

  StrCpyS (Path, BDS_ACPI_PATH_CHARS, BDS_ACPI_DIRECTORY);
  StrCatS (Path, BDS_ACPI_PATH_CHARS, L"\\");
  StrCatS (Path, BDS_ACPI_PATH_CHARS, Name);
  Status = Root->Open (Root, &File, Path, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status) || (File == NULL)) {
    return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
  }

  InfoSize = SIZE_OF_EFI_FILE_INFO + sizeof (CHAR16);
  Info     = AllocateZeroPool (InfoSize);
  if (Info == NULL) {
    Status = EFI_OUT_OF_RESOURCES;
    goto Done;
  }

  Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, Info);
  if (Status == EFI_BUFFER_TOO_SMALL) {
    FreePool (Info);
    Info = (InfoSize <= SIZE_1KB) ? AllocateZeroPool (InfoSize) : NULL;
    if (Info != NULL) {
      Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, Info);
    } else {
      Status = EFI_OUT_OF_RESOURCES;
    }
  }

  if (EFI_ERROR (Status)) {
    goto Done;
  }

  *Size = (UINTN)Info->FileSize;
  if (*Size < sizeof (EFI_ACPI_DESCRIPTION_HEADER)) {
    Status  = EFI_BAD_BUFFER_SIZE;
    *Reason = "shorter than the ACPI description header";
    goto Done;
  }

  *Data = AllocatePool (*Size);
  if (*Data == NULL) {
    Status = EFI_OUT_OF_RESOURCES;
    goto Done;
  }

  ReadSize = *Size;
  Status   = File->Read (File, &ReadSize, *Data);
  if (!EFI_ERROR (Status) && (ReadSize != *Size)) {
    Status = EFI_DEVICE_ERROR;
  }

Done:
  if (Info != NULL) {
    FreePool (Info);
  }

  File->Close (File);
  if (EFI_ERROR (Status) && (*Data != NULL)) {
    FreePool (*Data);
    *Data = NULL;
    *Size = 0;
  }

  return Status;
}

/*
  Take down the firmware's own ACPI table provider. Its tables are not
  usable on this platform, so only the embedded driver may own the ACPI the
  OS gets. Both of its interfaces go: an EFI_ACPI_SDT_PROTOCOL left behind
  would still lead into the firmware's orphaned tables.

  @retval EFI_SUCCESS  The firmware had no provider, or none is left.
  @retval other        A LocateHandleBuffer or UninstallProtocolInterface
                       call failed; a firmware instance may remain.
*/
STATIC
EFI_STATUS
BdsAcpiUninstallFirmwareProvider (
  IN OUT UINTN  *Removed
  )
{
  EFI_STATUS      Status;
  EFI_STATUS      ItemStatus;
  EFI_HANDLE      *Handles;
  UINTN           Count;
  UINTN           Index;
  UINTN           GuidIndex;
  VOID            *Interface;
  EFI_GUID        *Guids[] = { &gEfiAcpiSdtProtocolGuid, &gEfiAcpiTableProtocolGuid };

  *Removed = 0;
  Status   = EFI_SUCCESS;
  for (GuidIndex = 0; GuidIndex < ARRAY_SIZE (Guids); GuidIndex++) {
    ItemStatus = gBS->LocateHandleBuffer (ByProtocol, Guids[GuidIndex], NULL, &Count, &Handles);
    if (EFI_ERROR (ItemStatus)) {
      if (ItemStatus != EFI_NOT_FOUND) {
        Status = ItemStatus;
      }

      continue;
    }

    for (Index = 0; Index < Count; Index++) {
      ItemStatus = gBS->HandleProtocol (Handles[Index], Guids[GuidIndex], &Interface);
      if (!EFI_ERROR (ItemStatus)) {
        ItemStatus = gBS->UninstallProtocolInterface (Handles[Index], Guids[GuidIndex], Interface);
      }

      if (EFI_ERROR (ItemStatus)) {
        Status = ItemStatus;
      } else {
        (*Removed)++;
      }
    }

    FreePool (Handles);
  }

  return Status;
}

/*
  EFI_ACPI_TABLE_PROTOCOL of the embedded driver, started on first use. The
  firmware's provider goes first: the embedded driver is then the only one,
  so the lookup cannot find anything else. The tables the firmware published
  stay where they are; the first table installed here replaces the RSDP.
  NULL afterwards means ACPI is unavailable for the rest of the session.
*/
STATIC
EFI_ACPI_TABLE_PROTOCOL *
BdsAcpiGetProtocol (
  VOID
  )
{
  EFI_STATUS  Status;
  UINTN       Removed;

  if (mDriverUnavailable) {
    return NULL;
  }

  if (mAcpiTable != NULL) {
    return mAcpiTable;
  }

  Status = BdsAcpiUninstallFirmwareProvider (&Removed);
  if (!EFI_ERROR (Status)) {
    if (Removed != 0) {
      DEBUG ((DEBUG_INFO, "BDS: firmware ACPI table provider removed (%u interface(s))\n", Removed));
    }

    Status = InitializeAcpiTableDxe (gBdsImageHandle, gST);
  }

  if (!EFI_ERROR (Status)) {
    Status = gBS->LocateProtocol (&gEfiAcpiTableProtocolGuid, NULL, (VOID **)&mAcpiTable);
    if (EFI_ERROR (Status) || (mAcpiTable == NULL) || (mAcpiTable->InstallAcpiTable == NULL)) {
      mAcpiTable = NULL;
      Status     = EFI_ERROR (Status) ? Status : EFI_NOT_READY;
    }
  }

  if (EFI_ERROR (Status)) {
    mDriverUnavailable = TRUE;
    DEBUG ((DEBUG_ERROR, "BDS: no ACPI table protocol available: %r\n", Status));
  }

  return mAcpiTable;
}

VOID
BdsAcpiLoadConfig (
  VOID
  )
{
  EFI_STATUS          Status;
  EFI_FILE_PROTOCOL   *Root = NULL;
  EFI_FILE_PROTOCOL   *Dir  = NULL;
  EFI_FILE_INFO       *Info;
  UINTN               InfoSize;
  UINTN               BufferSize;
  UINTN               Entries;
  UINTN               Size;
  UINTN               Read;
  UINTN               TableHandle;
  VOID                *Data;
  CONST CHAR8         *Reason;
  CHAR8               Signature[5];
  BOOLEAN             Borrowed;

  if (mScanned) {
    return;
  }

  // One look per session; see the file header.
  mScanned = TRUE;
  Entries  = 0;
  Read     = 0;
  Data     = NULL;
  Borrowed = FALSE;

  Status = BdsAcpiOpenDirectory (&Root, &Dir);
  if (Status == EFI_NOT_READY) {
    // A fastboot session keeps the container unmounted: borrow it for this look.
    Borrowed = !EFI_ERROR (SfbConfigStoreMount ());
    if (Borrowed) {
      Status = BdsAcpiOpenDirectory (&Root, &Dir);
    }
  }

  if ((Status == EFI_NOT_FOUND) || (Status == EFI_NOT_READY)) {
    DEBUG ((DEBUG_INFO, "BDS: no %s, ACPI left alone\n", BDS_ACPI_DIRECTORY));
    goto Done;
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "BDS: cannot open %s: %r\n", BDS_ACPI_DIRECTORY, Status));
    goto Done;
  }

  InfoSize = SIZE_OF_EFI_FILE_INFO + BDS_ACPI_NAME_CHARS * sizeof (CHAR16);
  Info     = AllocateZeroPool (InfoSize);
  if (Info == NULL) {
    Status = EFI_OUT_OF_RESOURCES;
    goto Close;
  }

  Status = Dir->SetPosition (Dir, 0);
  while (!EFI_ERROR (Status)) {
    EFI_FILE_INFO  *Bigger;

    BufferSize = InfoSize;
    Status     = Dir->Read (Dir, &BufferSize, Info);
    if (Status == EFI_BUFFER_TOO_SMALL) {
      // A name longer than the budget: grow once and retry this entry.
      if ((BufferSize <= InfoSize) || (BufferSize > SIZE_1KB)) {
        Status = EFI_COMPROMISED_DATA;
        break;
      }

      Bigger = AllocateZeroPool (BufferSize);
      if (Bigger == NULL) {
        Status = EFI_OUT_OF_RESOURCES;
        break;
      }

      FreePool (Info);
      Info     = Bigger;
      InfoSize = BufferSize;
      Status   = EFI_SUCCESS;
      continue;
    }

    if (EFI_ERROR (Status)) {
      break;
    }

    // A zero-length read marks the end of the directory.
    if (BufferSize == 0) {
      Status = EFI_SUCCESS;
      break;
    }

    if ((BufferSize < SIZE_OF_EFI_FILE_INFO + sizeof (CHAR16)) ||
        (Info->Size > BufferSize) || (Info->Size < SIZE_OF_EFI_FILE_INFO + sizeof (CHAR16)) ||
        (StrnLenS (Info->FileName, (BufferSize - SIZE_OF_EFI_FILE_INFO) / sizeof (CHAR16)) >=
         (BufferSize - SIZE_OF_EFI_FILE_INFO) / sizeof (CHAR16)))
    {
      Status = EFI_COMPROMISED_DATA;
      break;
    }

    // A listing that never ends must not keep the BDS here.
    Entries++;
    if (Entries > BDS_ACPI_MAX_ENTRIES) {
      Status = EFI_COMPROMISED_DATA;
      break;
    }

    if ((Info->Attribute & EFI_FILE_DIRECTORY) != 0) {
      continue;
    }

    Status = BdsAcpiReadFile (Root, Info->FileName, &Data, &Size, &Reason);
    if (!EFI_ERROR (Status) && (BdsAcpiGetProtocol () == NULL)) {
      // Nothing can be installed anymore; keep the session going.
      FreePool (Data);
      Data   = NULL;
      Status = EFI_SUCCESS;
      break;
    }

    if (!EFI_ERROR (Status)) {
      CopyMem (Signature, Data, sizeof (Signature) - 1);
      Signature[sizeof (Signature) - 1] = '\0';
      TableHandle                        = 0;
      // AcpiTableDxe checks that the header Length equals the buffer size
      // and recomputes the checksum.
      Status = mAcpiTable->InstallAcpiTable (mAcpiTable, Data, Size, &TableHandle);
      if (!EFI_ERROR (Status)) {
        Read++;
        DEBUG ((DEBUG_INFO, "BDS: ACPI table %s\\%s: '%a', %u bytes\n", BDS_ACPI_DIRECTORY, Info->FileName, Signature, Size));
      } else {
        DEBUG ((DEBUG_ERROR, "BDS: ACPI table %s\\%s ('%a') not installed: %r\n", BDS_ACPI_DIRECTORY, Info->FileName, Signature, Status));
      }
    } else if (Reason != NULL) {
      DEBUG ((DEBUG_ERROR, "BDS: %s\\%s skipped: %a\n", BDS_ACPI_DIRECTORY, Info->FileName, Reason));
    } else {
      DEBUG ((DEBUG_ERROR, "BDS: %s\\%s skipped: %r\n", BDS_ACPI_DIRECTORY, Info->FileName, Status));
    }

    if (Data != NULL) {
      FreePool (Data);
      Data = NULL;
    }

    // A bad file is left behind; the next one is still looked at.
    Status = EFI_SUCCESS;
  }

  FreePool (Info);
  DEBUG ((DEBUG_INFO, "BDS: %u ACPI table(s) read from %s\n", Read, BDS_ACPI_DIRECTORY));

Close:
  Dir->Close (Dir);
  Root->Close (Root);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "BDS: reading %s stopped early: %r\n", BDS_ACPI_DIRECTORY, Status));
  }

Done:
  if (Borrowed) {
    SfbConfigStoreUnmount ();
  }
}
