/*
 * PROJECT:     NocturnalOS NETIO driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Network Module Registrar, the provider side
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntddk.h>

#define NDEBUG
#include <debug.h>

/*
 * Network Module Registrar: providers of a Network Programming Interface
 * register here and get attached to the clients of the same NPI.
 *
 * Nothing on the system registers as an NMR client yet (NmrRegisterClient is
 * not exported), so a provider is recorded and never attached: deregistration
 * completes at once. The characteristics stay the caller's, as documented,
 * until NmrWaitForProviderDeregisterComplete returns.
 */

#define NMR_TAG             'rmNN'
#define NMR_PROVIDER_MAGIC  0x50524D4E  /* 'NMRP' */

typedef struct _NMR_PROVIDER
{
    ULONG Magic;
    LIST_ENTRY Link;
    const VOID *Characteristics;    /* NPI_PROVIDER_CHARACTERISTICS */
    PVOID ProviderContext;
    BOOLEAN Deregistering;
    KEVENT Deregistered;
} NMR_PROVIDER, *PNMR_PROVIDER;

static LIST_ENTRY NmrProviderList = { &NmrProviderList, &NmrProviderList };
static KSPIN_LOCK NmrLock;      /* a zeroed spin lock is an initialized one */

static
PNMR_PROVIDER
NmrpReferenceProvider(
    _In_ HANDLE Handle)
{
    PNMR_PROVIDER Provider = (PNMR_PROVIDER)Handle;

    if (!Provider || Provider->Magic != NMR_PROVIDER_MAGIC)
        return NULL;
    return Provider;
}

NTSTATUS
NTAPI
NmrRegisterProvider(
    _In_ const VOID *ProviderCharacteristics,
    _In_opt_ PVOID ProviderContext,
    _Out_ PHANDLE NmrProviderHandle)
{
    PNMR_PROVIDER Provider;
    KIRQL OldIrql;

    if (!ProviderCharacteristics || !NmrProviderHandle)
        return STATUS_INVALID_PARAMETER;

    *NmrProviderHandle = NULL;

    Provider = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Provider), NMR_TAG);
    if (!Provider)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlZeroMemory(Provider, sizeof(*Provider));
    Provider->Magic = NMR_PROVIDER_MAGIC;
    Provider->Characteristics = ProviderCharacteristics;
    Provider->ProviderContext = ProviderContext;
    KeInitializeEvent(&Provider->Deregistered, NotificationEvent, FALSE);

    KeAcquireSpinLock(&NmrLock, &OldIrql);
    InsertTailList(&NmrProviderList, &Provider->Link);
    KeReleaseSpinLock(&NmrLock, OldIrql);

    *NmrProviderHandle = (HANDLE)Provider;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
NmrDeregisterProvider(
    _In_ HANDLE NmrProviderHandle)
{
    PNMR_PROVIDER Provider = NmrpReferenceProvider(NmrProviderHandle);
    KIRQL OldIrql;

    if (!Provider)
        return STATUS_INVALID_HANDLE;

    KeAcquireSpinLock(&NmrLock, &OldIrql);
    if (Provider->Deregistering)
    {
        KeReleaseSpinLock(&NmrLock, OldIrql);
        return STATUS_INVALID_DEVICE_STATE;
    }
    Provider->Deregistering = TRUE;
    RemoveEntryList(&Provider->Link);
    KeReleaseSpinLock(&NmrLock, OldIrql);

    /* No client is ever attached: nothing to detach */
    KeSetEvent(&Provider->Deregistered, IO_NO_INCREMENT, FALSE);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
NmrWaitForProviderDeregisterComplete(
    _In_ HANDLE NmrProviderHandle)
{
    PNMR_PROVIDER Provider = NmrpReferenceProvider(NmrProviderHandle);

    PAGED_CODE();

    if (!Provider || !Provider->Deregistering)
        return STATUS_INVALID_HANDLE;

    KeWaitForSingleObject(&Provider->Deregistered, Executive, KernelMode, FALSE, NULL);

    Provider->Magic = 0;
    ExFreePoolWithTag(Provider, NMR_TAG);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
NmrProviderDetachClientComplete(
    _In_ HANDLE NmrBindingHandle)
{
    /* There are no bindings to complete a detach for */
    UNREFERENCED_PARAMETER(NmrBindingHandle);
    return STATUS_INVALID_HANDLE;
}
