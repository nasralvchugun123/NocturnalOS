/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Terminal sessions
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * Session space is not separate per session: session images, pool and
 * views use the global system ranges. A session is the identity of a group
 * of processes (its ID, locale and members), which is what the window
 * manager and the session manager rely on.
 */

/* GLOBALS *******************************************************************/

#define MI_MAXIMUM_SESSIONS                 64

static RTL_BITMAP MiSessionIdBitmap;
static ULONG MiSessionIdBuffer[MI_MAXIMUM_SESSIONS / 32];
static KSPIN_LOCK MiSessionListLock;
static MM_SESSION_SPACE MiDefaultSession;

/* INITIALIZATION ************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeSessionSpaceLayout(VOID)
{
    MmSessionBase = (PVOID)MI_SESSION_SPACE_START;
    MmSessionSize = (SIZE_T)(MI_SESSION_SPACE_END - MI_SESSION_SPACE_START);
    MiSessionSpaceEnd = (PVOID)MI_SESSION_SPACE_END;

    MmSessionImageSize = (SIZE_T)MI_SESSION_IMAGE_SIZE;
    MmSessionViewSize = (SIZE_T)MI_SESSION_VIEW_SIZE;
    MmSessionPoolSize = (SIZE_T)MI_SESSION_POOL_SIZE;

    MiSessionImageEnd = MiSessionSpaceEnd;
    MiSessionImageStart = (PVOID)((ULONG_PTR)MiSessionImageEnd - MmSessionImageSize);
    MiSessionViewStart = (PVOID)MI_SESSION_SPACE_START;
    MiSessionPoolStart = (PVOID)((ULONG_PTR)MiSessionViewStart + MmSessionViewSize);
    MiSessionPoolEnd = (PVOID)((ULONG_PTR)MiSessionPoolStart + MmSessionPoolSize);
    MiSessionSpaceWs = MiSessionPoolEnd;

    MiSessionBasePte = MiGetPteAddress(MmSessionBase);
    MiSessionLastPte = MiGetPteAddress(MiSessionSpaceEnd);
    MiSessionImagePteStart = MiGetPteAddress(MiSessionImageStart);
    MiSessionImagePteEnd = MiGetPteAddress(MiSessionImageEnd);

    MmSessionSpace = NULL;
}

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeSessionIds(VOID)
{
    RtlInitializeBitMap(&MiSessionIdBitmap, MiSessionIdBuffer, MI_MAXIMUM_SESSIONS);
    RtlClearAllBits(&MiSessionIdBitmap);
    KeInitializeSpinLock(&MiSessionListLock);

    //
    // Processes outside any session behave as session 0 members
    //
    RtlZeroMemory(&MiDefaultSession, sizeof(MiDefaultSession));
    MiDefaultSession.SessionId = 0;
    MiDefaultSession.ReferenceCount = 1;
    MiDefaultSession.LocaleId = PsDefaultSystemLocaleId;
    InitializeListHead(&MiDefaultSession.ProcessList);
    KeInitializeEvent(&MiDefaultSession.AttachEvent, NotificationEvent, FALSE);
}

VOID
NTAPI
MiInitializeSessionPool(VOID)
{
    NOTHING;
}

NTSTATUS
NTAPI
MiSessionCommitPageTables(
    _In_ PVOID StartVa,
    _In_ PVOID EndVa)
{
    return MiFillSystemPageDirectory(StartVa, (ULONG_PTR)EndVa - (ULONG_PTR)StartVa + 1);
}

/* MEMBERSHIP ****************************************************************/

static
VOID
MiReferenceSession(
    _In_ PMM_SESSION_SPACE Session)
{
    InterlockedIncrement(&Session->ReferenceCount);
}

static
VOID
MiDereferenceSession(
    _In_ PMM_SESSION_SPACE Session)
{
    KIRQL OldIrql;

    if (Session == &MiDefaultSession) return;
    if (InterlockedDecrement(&Session->ReferenceCount) != 0) return;

    KeAcquireSpinLock(&MiSessionListLock, &OldIrql);
    RemoveEntryList(&Session->WsListEntry);
    KeReleaseSpinLock(&MiSessionListLock, OldIrql);

    KeAcquireGuardedMutex(&MiSessionIdMutex);
    RtlClearBit(&MiSessionIdBitmap, Session->SessionId);
    KeReleaseGuardedMutex(&MiSessionIdMutex);

    ExFreePoolWithTag(Session, TAG_MM_SESSION);
}

static
VOID
MiJoinSession(
    _In_ PEPROCESS Process,
    _In_ PMM_SESSION_SPACE Session)
{
    KIRQL OldIrql;

    MiReferenceSession(Session);

    KeAcquireSpinLock(&MiSessionListLock, &OldIrql);
    InsertTailList(&Session->ProcessList, &Process->SessionProcessLinks);
    Session->ResidentProcessCount++;
    KeReleaseSpinLock(&MiSessionListLock, OldIrql);

    Process->Session = Session;
    InterlockedOr((PLONG)&Process->Flags, PSF_PROCESS_IN_SESSION_BIT);
}

VOID
NTAPI
MiSessionAddProcess(
    _In_ PEPROCESS NewProcess)
{
    PMM_SESSION_SPACE Session = (PMM_SESSION_SPACE)PsGetCurrentProcess()->Session;

    //
    // A child joins its creator's session
    //
    if (Session && (Session != &MiDefaultSession)) MiJoinSession(NewProcess, Session);
}

VOID
NTAPI
MiSessionRemoveProcess(VOID)
{
    PEPROCESS Process = PsGetCurrentProcess();
    PMM_SESSION_SPACE Session = (PMM_SESSION_SPACE)Process->Session;
    KIRQL OldIrql;

    if (!Session || !Process->ProcessInSession) return;

    KeAcquireSpinLock(&MiSessionListLock, &OldIrql);
    RemoveEntryList(&Process->SessionProcessLinks);
    Session->ResidentProcessCount--;
    KeReleaseSpinLock(&MiSessionListLock, OldIrql);

    InterlockedAnd((PLONG)&Process->Flags, ~PSF_PROCESS_IN_SESSION_BIT);
    Process->Session = NULL;

    MiDereferenceSession(Session);
}

/* SESSION OBJECTS ***********************************************************/

NTSTATUS
NTAPI
MmSessionCreate(
    _Out_ PULONG SessionId)
{
    PEPROCESS Process = PsGetCurrentProcess();
    PMM_SESSION_SPACE Session;
    ULONG Id;
    KIRQL OldIrql;

    if (Process->ProcessInSession) return STATUS_ALREADY_COMMITTED;

    KeAcquireGuardedMutex(&MiSessionIdMutex);
    Id = RtlFindClearBitsAndSet(&MiSessionIdBitmap, 1, 0);
    KeReleaseGuardedMutex(&MiSessionIdMutex);
    if (Id == MAXULONG) return STATUS_NO_MEMORY;

    Session = ExAllocatePoolZero(NonPagedPool, sizeof(MM_SESSION_SPACE), TAG_MM_SESSION);
    if (!Session)
    {
        KeAcquireGuardedMutex(&MiSessionIdMutex);
        RtlClearBit(&MiSessionIdBitmap, Id);
        KeReleaseGuardedMutex(&MiSessionIdMutex);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Session->GlobalVirtualAddress = Session;
    Session->SessionId = Id;
    Session->ReferenceCount = 0;
    Session->LocaleId = PsDefaultSystemLocaleId;
    Session->u.Flags.Initialized = 1;
    InitializeListHead(&Session->ProcessList);
    InitializeListHead(&Session->ImageList);
    KeInitializeEvent(&Session->AttachEvent, NotificationEvent, FALSE);

    KeAcquireSpinLock(&MiSessionListLock, &OldIrql);
    InsertTailList(&MmSessionGlobalList, &Session->WsListEntry);
    KeReleaseSpinLock(&MiSessionListLock, OldIrql);

    MiJoinSession(Process, Session);

    *SessionId = Id;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
MmSessionDelete(
    _In_ ULONG SessionId)
{
    PEPROCESS Process = PsGetCurrentProcess();
    PMM_SESSION_SPACE Session = (PMM_SESSION_SPACE)Process->Session;

    if (!Session || !Process->ProcessInSession || (Session->SessionId != SessionId))
    {
        return STATUS_UNABLE_TO_FREE_VM;
    }

    MiSessionRemoveProcess();
    return STATUS_SUCCESS;
}

PVOID
NTAPI
MmGetSessionById(
    _In_ ULONG SessionId)
{
    PMM_SESSION_SPACE Session;
    PLIST_ENTRY Entry;
    KIRQL OldIrql;

    KeAcquireSpinLock(&MiSessionListLock, &OldIrql);
    for (Entry = MmSessionGlobalList.Flink; Entry != &MmSessionGlobalList; Entry = Entry->Flink)
    {
        Session = CONTAINING_RECORD(Entry, MM_SESSION_SPACE, WsListEntry);
        if (Session->SessionId == SessionId)
        {
            MiReferenceSession(Session);
            KeReleaseSpinLock(&MiSessionListLock, OldIrql);
            return Session;
        }
    }
    KeReleaseSpinLock(&MiSessionListLock, OldIrql);

    return (SessionId == 0) ? &MiDefaultSession : NULL;
}

VOID
NTAPI
MmQuitNextSession(
    _Inout_ PVOID SessionEntry)
{
    MiDereferenceSession((PMM_SESSION_SPACE)SessionEntry);
}

NTSTATUS
NTAPI
MmAttachSession(
    _Inout_ PVOID SessionEntry,
    _Out_ PKAPC_STATE ApcState)
{
    //
    // Session space is shared: there is nothing to switch to
    //
    UNREFERENCED_PARAMETER(SessionEntry);
    RtlZeroMemory(ApcState, sizeof(*ApcState));
    return STATUS_SUCCESS;
}

VOID
NTAPI
MmDetachSession(
    _Inout_ PVOID SessionEntry,
    _Out_ PKAPC_STATE ApcState)
{
    UNREFERENCED_PARAMETER(SessionEntry);
    UNREFERENCED_PARAMETER(ApcState);
}

/* QUERIES *******************************************************************/

ULONG
NTAPI
MmGetSessionId(
    _In_ PEPROCESS Process)
{
    PMM_SESSION_SPACE Session = (PMM_SESSION_SPACE)Process->Session;
    return (Session && Process->ProcessInSession) ? Session->SessionId : 0;
}

ULONG
NTAPI
MmGetSessionIdEx(
    _In_ PEPROCESS Process)
{
    PMM_SESSION_SPACE Session = (PMM_SESSION_SPACE)Process->Session;
    return (Session && Process->ProcessInSession) ? Session->SessionId : (ULONG)-1;
}

BOOLEAN
NTAPI
MmIsSessionAddress(
    _In_ PVOID Address)
{
    return MI_IS_SESSION_ADDRESS(Address);
}

ULONG
NTAPI
MmGetSessionLocaleId(VOID)
{
    PEPROCESS Process = PsGetCurrentProcess();
    PMM_SESSION_SPACE Session = (PMM_SESSION_SPACE)Process->Session;

    if (Session && Process->ProcessInSession) return Session->LocaleId;
    return PsDefaultThreadLocaleId;
}

VOID
NTAPI
MmSetSessionLocaleId(
    _In_ LCID LocaleId)
{
    PEPROCESS Process = PsGetCurrentProcess();
    PMM_SESSION_SPACE Session = (PMM_SESSION_SPACE)Process->Session;

    if (Session && Process->ProcessInSession) Session->LocaleId = LocaleId;
    else PsDefaultThreadLocaleId = LocaleId;
}

/* EOF */
