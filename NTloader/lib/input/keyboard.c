/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Keyboard input and idle waits
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>

DBG_DEFAULT_CHANNEL(INPUT);

/* GLOBALS ********************************************************************/

static EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *BlpInputEx;
static EFI_EVENT BlpTimerEvent;

/* FUNCTIONS ******************************************************************/

VOID
BlpInputInitialize(VOID)
{
    PVOID Interface;

    /*
     * The extended protocol sees every key on USB keyboards, the plain one
     * drops some function keys on a few firmwares. Fall back when absent.
     */
    if (BlpSystemTable->ConsoleInHandle &&
        NT_SUCCESS(BlFwGetProtocol(BlpSystemTable->ConsoleInHandle,
                                   &BlpSimpleTextInputExProtocolGuid,
                                   &Interface)))
    {
        BlpInputEx = Interface;
    }

    if (EFI_ERROR(BlpBootServices->CreateEvent(EVT_TIMER, TPL_APPLICATION, NULL, NULL, &BlpTimerEvent)))
        BlpTimerEvent = NULL;

    TRACE("Keyboard through %s\n", BlpInputEx ? "SimpleTextInputEx" : "ConIn");
}

BOOLEAN
BlInputPollKey(
    _Out_ PBL_KEY Key)
{
    EFI_STATUS Status;

    Key->ScanCode = BL_KEY_NONE;
    Key->Char = UNICODE_NULL;

    if (BlpBootServicesExited)
        return FALSE;

    for (;;)
    {
        if (BlpInputEx)
        {
            EFI_KEY_DATA KeyData;

            Status = BlpInputEx->ReadKeyStrokeEx(BlpInputEx, &KeyData);
            if (EFI_ERROR(Status))
                return FALSE;

            Key->ScanCode = KeyData.Key.ScanCode;
            Key->Char = KeyData.Key.UnicodeChar;
        }
        else
        {
            EFI_INPUT_KEY InputKey;

            Status = BlpSystemTable->ConIn->ReadKeyStroke(BlpSystemTable->ConIn, &InputKey);
            if (EFI_ERROR(Status))
                return FALSE;

            Key->ScanCode = InputKey.ScanCode;
            Key->Char = InputKey.UnicodeChar;
        }

        /* Pure toggle state changes (Caps Lock...) carry no key */
        if (Key->ScanCode != BL_KEY_NONE || Key->Char != UNICODE_NULL)
            return TRUE;
    }
}

VOID
BlInputFlush(VOID)
{
    BL_KEY Key;

    while (BlInputPollKey(&Key));
}

BOOLEAN
BlInputWaitKey(
    _Out_ PBL_KEY Key,
    _In_ ULONG TimeoutMs)
{
    EFI_EVENT Events[2];
    UINTN Index, Count = 1;

    if (BlInputPollKey(Key))
        return TRUE;

    if (TimeoutMs == 0)
        return FALSE;

    Events[0] = BlpInputEx ? BlpInputEx->WaitForKeyEx : BlpSystemTable->ConIn->WaitForKey;

    if (TimeoutMs != MAXULONG)
    {
        if (!BlpTimerEvent ||
            EFI_ERROR(BlpBootServices->SetTimer(BlpTimerEvent, TimerRelative, (UINT64)TimeoutMs * 10000)))
        {
            ULONG Start = BlTimeQueryMilliseconds();

            /* No timer: poll gently */
            while (BlTimeQueryMilliseconds() - Start < TimeoutMs)
            {
                if (BlInputPollKey(Key))
                    return TRUE;
                BlFwStall(1000);
            }
            return FALSE;
        }

        Events[1] = BlpTimerEvent;
        Count = 2;
    }

    /* The CPU sleeps in the firmware until a key or the timer arrives */
    if (EFI_ERROR(BlpBootServices->WaitForEvent(Count, Events, &Index)))
    {
        BlFwStall(1000);
        return BlInputPollKey(Key);
    }

    if (Count == 2)
        BlpBootServices->SetTimer(BlpTimerEvent, TimerCancel, 0);

    return BlInputPollKey(Key);
}

VOID
BlIdle(
    _In_ ULONG Milliseconds)
{
    UINTN Index;

    if (Milliseconds == 0)
        return;

    if (BlpTimerEvent &&
        !EFI_ERROR(BlpBootServices->SetTimer(BlpTimerEvent, TimerRelative, (UINT64)Milliseconds * 10000)) &&
        !EFI_ERROR(BlpBootServices->WaitForEvent(1, &BlpTimerEvent, &Index)))
    {
        return;
    }

    BlFwStall(Milliseconds * 1000);
}

/* EOF */
