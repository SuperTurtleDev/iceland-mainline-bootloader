/*
 * Static-library flavour of MdeModulePkg/Universal/Acpi/AcpiTableDxe: the
 * unmodified edk2 ACPI table driver, linked into a UEFI application and
 * started by hand instead of by the DXE dispatcher.
 *
 * Copyright (c) 2026, contributors to the canoe ABL tree.
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef __ACPI_TABLE_DXE_LIB_H__
#define __ACPI_TABLE_DXE_LIB_H__

#include <Uefi.h>

/*
 * The driver's own entry point (AcpiTable.c). Allocates the RSDP/XSDT and
 * installs EFI_ACPI_TABLE_PROTOCOL, plus EFI_ACPI_SDT_PROTOCOL when
 * PcdInstallAcpiSdtProtocol is set, on a new handle. ImageHandle is the
 * handle of the image the driver is linked into; SystemTable is its gST.
 *
 * Nothing is published to the EFI configuration table here. The first
 * InstallAcpiTable () call installs the ACPI 2.0+ RSDP under gEfiAcpiTableGuid,
 * replacing an RSDP the firmware published under the same GUID.
 *
 * Resident-image contract: the protocols and every table installed through
 * them refer into the caller's linked image and memory. After a successful
 * call the caller must not return, Exit() or unload; it stays resident until
 * ExitBootServices or platform reset.
 *
 * @retval EFI_SUCCESS            The protocols are installed.
 * @retval EFI_LOAD_ERROR         The RSDP/XSDT could not be allocated.
 * @retval EFI_OUT_OF_RESOURCES   The instance could not be allocated.
 * @retval other                  The protocols could not be installed.
 */
EFI_STATUS
EFIAPI
InitializeAcpiTableDxe (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  );

#endif /* __ACPI_TABLE_DXE_LIB_H__ */
