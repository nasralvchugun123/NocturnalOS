/*
 * PROJECT:     NocturnalOS AMD RDNA2 graphics driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     SMU (MP1 13.0.8) mailbox
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "rdna2.h"

/* smu_v13_0_1_ppsmc.h */
#define PPSMC_MSG_TestMessage       0x01
#define PPSMC_MSG_GetSmuVersion     0x02
#define PPSMC_MSG_DisallowGfxOff    0x1A

#define SMU_RESP_OK                 0x01
#define SMU_RESP_BUSY_OTHER         0xFC
#define SMU_TIMEOUT_US              2000000

static FAST_MUTEX Rdna2SmuLock;
static BOOLEAN Rdna2SmuLockReady;

#define MP1(A, r)                   ((A)->Ip[Rdna2IpMp1].Base[0] + (r))

NTSTATUS
Rdna2SmuSend(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_ ULONG Message,
    _In_ ULONG Parameter,
    _Out_opt_ PULONG Result)
{
    ULONG Resp, Try, Waited;
    NTSTATUS Status = STATUS_IO_TIMEOUT;

    PAGED_CODE();

    ExAcquireFastMutex(&Rdna2SmuLock);

    for (Try = 0; Try < 3; Try++)
    {
        /* 0: still on the message before */
        for (Waited = 0; Waited < 100; Waited++)
        {
            if (Rdna2Read(Adapter, MP1(Adapter, RDNA2_MP1_C2PMSG_90)) != 0)
                break;
            Rdna2SleepMs(1);
        }

        Rdna2Write(Adapter, MP1(Adapter, RDNA2_MP1_C2PMSG_90), 0);
        Rdna2Write(Adapter, MP1(Adapter, RDNA2_MP1_C2PMSG_82), Parameter);
        Rdna2Write(Adapter, MP1(Adapter, RDNA2_MP1_C2PMSG_66), Message);

        if (!Rdna2WaitReg(Adapter, MP1(Adapter, RDNA2_MP1_C2PMSG_90), 0xFFFFFFFF, SMU_RESP_OK, SMU_TIMEOUT_US))
        {
            Resp = Rdna2Read(Adapter, MP1(Adapter, RDNA2_MP1_C2PMSG_90));
            if (Resp == SMU_RESP_BUSY_OTHER)
            {
                Rdna2SleepMs(1);
                continue;
            }

            Rdna2Log("rdna2: SMU message 0x%02lx (0x%08lx) answered 0x%08lx\n", Message, Parameter, Resp);
            Status = Resp ? STATUS_UNSUCCESSFUL : STATUS_IO_TIMEOUT;
            break;
        }

        if (Result)
            *Result = Rdna2Read(Adapter, MP1(Adapter, RDNA2_MP1_C2PMSG_82));
        Status = STATUS_SUCCESS;
        break;
    }

    ExReleaseFastMutex(&Rdna2SmuLock);
    return Status;
}

NTSTATUS
Rdna2SmuInitialize(
    _In_ PRDNA2_ADAPTER Adapter)
{
    ULONG Echo = 0, Version = 0;
    NTSTATUS Status;

    PAGED_CODE();

    if (!Rdna2SmuLockReady)
    {
        ExInitializeFastMutex(&Rdna2SmuLock);
        Rdna2SmuLockReady = TRUE;
    }

    /* Older PMFWs echo the parameter plus one; the answer code is what counts */
    Status = Rdna2SmuSend(Adapter, PPSMC_MSG_TestMessage, 0x1234, &Echo);
    if (!NT_SUCCESS(Status))
    {
        Rdna2Log("rdna2: the SMU does not answer (0x%lx)\n", Status);
        return Status;
    }
    Rdna2Log("rdna2: SMU test message answered, echo 0x%lx\n", Echo);

    if (NT_SUCCESS(Rdna2SmuSend(Adapter, PPSMC_MSG_GetSmuVersion, 0, &Version)))
        Adapter->SmuVersion = Version;

    /* SDMA sits in the GFX power domain: it must not power down under the driver */
    Status = Rdna2SmuSend(Adapter, PPSMC_MSG_DisallowGfxOff, 0, NULL);
    if (!NT_SUCCESS(Status))
        Rdna2Log("rdna2: DisallowGfxOff failed (0x%lx)\n", Status);

    Rdna2Log("rdna2: SMU firmware %lu.%lu.%lu, GFXOFF disallowed\n",
             (Version >> 16) & 0xFF, (Version >> 8) & 0xFF, Version & 0xFF);

    Adapter->SmuReady = TRUE;
    return STATUS_SUCCESS;
}
