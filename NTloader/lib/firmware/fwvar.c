/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     UEFI variable access
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>

DBG_DEFAULT_CHANNEL(FIRMWARE);

#define BL_OS_INDICATIONS_BOOT_TO_FW_UI     0x0000000000000001ULL

/* FUNCTIONS ******************************************************************/

NTSTATUS
BlFwGetVariable(
    _In_ PCWSTR Name,
    _In_ const EFI_GUID *VendorGuid,
    _Out_writes_bytes_opt_(*DataSize) PVOID Data,
    _Inout_ PULONG DataSize,
    _Out_opt_ PULONG Attributes)
{
    EFI_STATUS Status;
    UINTN Size = *DataSize;
    UINT32 Attr = 0;

    Status = BlpRuntimeServices->GetVariable((CHAR16 *)Name,
                                             (EFI_GUID *)VendorGuid,
                                             &Attr,
                                             &Size,
                                             Data);
    *DataSize = (ULONG)Size;
    if (Attributes)
        *Attributes = Attr;

    return EfiStatusToNtStatus(Status);
}

NTSTATUS
BlFwGetVariableAllocate(
    _In_ PCWSTR Name,
    _In_ const EFI_GUID *VendorGuid,
    _Out_ PVOID *Data,
    _Out_ PULONG DataSize,
    _Out_opt_ PULONG Attributes)
{
    NTSTATUS Status;
    ULONG Size = 0;
    PVOID Buffer;

    *Data = NULL;
    *DataSize = 0;

    Status = BlFwGetVariable(Name, VendorGuid, NULL, &Size, Attributes);
    if (Status != STATUS_BUFFER_TOO_SMALL)
        return NT_SUCCESS(Status) ? STATUS_NOT_FOUND : Status;

    Buffer = BlMmAllocateHeap(Size);
    if (!Buffer)
        return STATUS_NO_MEMORY;

    Status = BlFwGetVariable(Name, VendorGuid, Buffer, &Size, Attributes);
    if (!NT_SUCCESS(Status))
    {
        BlMmFreeHeap(Buffer);
        return Status;
    }

    *Data = Buffer;
    *DataSize = Size;
    return STATUS_SUCCESS;
}

NTSTATUS
BlFwSetVariable(
    _In_ PCWSTR Name,
    _In_ const EFI_GUID *VendorGuid,
    _In_ ULONG Attributes,
    _In_reads_bytes_opt_(DataSize) PVOID Data,
    _In_ ULONG DataSize)
{
    EFI_STATUS Status;

    Status = BlpRuntimeServices->SetVariable((CHAR16 *)Name,
                                             (EFI_GUID *)VendorGuid,
                                             Attributes,
                                             DataSize,
                                             Data);
    if (EFI_ERROR(Status))
        WARN("SetVariable(%S) failed: 0x%Ix\n", Name, Status);

    return EfiStatusToNtStatus(Status);
}

BOOLEAN
BlFwIsSecureBootEnabled(VOID)
{
    UCHAR Value = 0;
    ULONG Size = sizeof(Value);

    if (!NT_SUCCESS(BlFwGetVariable(EFI_SECURE_BOOT_MODE_NAME,
                                    &BlpGlobalVariableGuid,
                                    &Value,
                                    &Size,
                                    NULL)))
    {
        return FALSE;
    }

    return (Size == sizeof(Value)) && (Value == 1);
}

BOOLEAN
BlFwCanBootToFirmwareUi(VOID)
{
    ULONGLONG Supported = 0;
    ULONG Size = sizeof(Supported);

    if (!NT_SUCCESS(BlFwGetVariable(EFI_OS_INDICATIONS_SUPPORT_VARIABLE_NAME,
                                    &BlpGlobalVariableGuid,
                                    &Supported,
                                    &Size,
                                    NULL)))
    {
        return FALSE;
    }

    return (Size >= sizeof(ULONG)) && (Supported & BL_OS_INDICATIONS_BOOT_TO_FW_UI);
}

NTSTATUS
BlFwRequestBootToFirmwareUi(VOID)
{
    ULONGLONG Indications = 0;
    ULONG Size = sizeof(Indications);

    /* Keep whatever else is pending */
    if (!NT_SUCCESS(BlFwGetVariable(EFI_OS_INDICATIONS_VARIABLE_NAME,
                                    &BlpGlobalVariableGuid,
                                    &Indications,
                                    &Size,
                                    NULL)) ||
        Size != sizeof(Indications))
    {
        Indications = 0;
    }

    Indications |= BL_OS_INDICATIONS_BOOT_TO_FW_UI;

    return BlFwSetVariable(EFI_OS_INDICATIONS_VARIABLE_NAME,
                           &BlpGlobalVariableGuid,
                           EFI_VARIABLE_NON_VOLATILE |
                           EFI_VARIABLE_BOOTSERVICE_ACCESS |
                           EFI_VARIABLE_RUNTIME_ACCESS,
                           &Indications,
                           sizeof(Indications));
}

/* EOF */
