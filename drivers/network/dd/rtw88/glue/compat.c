/*
 * PROJECT:     NocturnalOS RTL8822CE wireless driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Runtime behind rtwcompat.h on top of the NT kernel
 * FILE:        drivers/network/dd/rtw88/glue/compat.c
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntddk.h>
#include <stdarg.h>
#include "rtwos.h"

#define RTWC_TAG 'w8tr'

int __cdecl _vsnprintf(char *buf, size_t size, const char *fmt, va_list args);

/* mirrors of the rtwcompat.h layouts, checked below */
typedef struct { ULONGLONG lock; UCHAR irql; } RTWC_SPIN;
typedef struct { ULONGLONG storage[8]; } RTWC_MUTEX;
typedef struct { ULONGLONG storage[4]; } RTWC_COMPLETION;
typedef struct _RTWC_LIST { struct _RTWC_LIST *next, *prev; } RTWC_LIST;
typedef struct _RTWC_WORK { RTWC_LIST entry; void (*func)(struct _RTWC_WORK *); volatile int state; int q; } RTWC_WORK;
typedef struct { RTWC_WORK work; ULONG due; volatile int armed; RTWC_LIST dentry; } RTWC_DWORK;
typedef struct _RTWC_TIMER { ULONGLONG ktimer[8]; ULONGLONG kdpc[8]; void (*function)(struct _RTWC_TIMER *); ULONG expires; } RTWC_TIMER;
typedef struct { size_t size; const UCHAR *data; } RTWC_FIRMWARE;

C_ASSERT(sizeof(KMUTEX) <= sizeof(RTWC_MUTEX));
C_ASSERT(sizeof(KEVENT) <= sizeof(RTWC_COMPLETION));
C_ASSERT(sizeof(KTIMER) <= sizeof(((RTWC_TIMER *)0)->ktimer));
C_ASSERT(sizeof(KDPC) <= sizeof(((RTWC_TIMER *)0)->kdpc));

#define WORK_QUEUED  1
#define WORK_RUNNING 2

/* ---------------------------------------------------------------- memory, time */

void *rtwc_alloc(size_t size, BOOLEAN zero)
{
    void *p = ExAllocatePoolWithTag(NonPagedPool, size ? size : 1, RTWC_TAG);

    if (p && zero)
        RtlZeroMemory(p, size);
    return p;
}

void rtwc_free(const void *p)
{
    if (p)
        ExFreePoolWithTag((void *)p, RTWC_TAG);
}

ULONG rtwc_jiffies(void)
{
    return (ULONG)(KeQueryInterruptTime() / 10000);
}

void rtwc_msleep(unsigned int ms)
{
    LARGE_INTEGER due;

    if (KeGetCurrentIrql() > PASSIVE_LEVEL) {
        while (ms--)
            KeStallExecutionProcessor(1000);
        return;
    }
    due.QuadPart = -(LONGLONG)ms * 10000;
    KeDelayExecutionThread(KernelMode, FALSE, &due);
}

void rtwc_udelay(unsigned int us)
{
    if (us >= 2000 && KeGetCurrentIrql() == PASSIVE_LEVEL) {
        rtwc_msleep((us + 999) / 1000);
        return;
    }
    while (us > 50) {
        KeStallExecutionProcessor(50);
        us -= 50;
    }
    KeStallExecutionProcessor(us);
}

/* ---------------------------------------------------------------- log */

#define RTWC_LOG_SIZE 16384
static char LogRing[RTWC_LOG_SIZE];
static ULONG LogHead;
static ULONG LogUsed;
static KSPIN_LOCK LogLock;
static BOOLEAN LogInit;

void rtwc_log(int level, const char *fmt, ...)
{
    char line[256];
    va_list args;
    KIRQL irql;
    int n, i;

    va_start(args, fmt);
    n = _vsnprintf(line, sizeof(line) - 1, fmt, args);
    va_end(args);
    if (n < 0 || n > (int)sizeof(line) - 1)
        n = sizeof(line) - 1;
    line[n] = 0;
    DbgPrint("%s", line);

    if (!LogInit) {
        KeInitializeSpinLock(&LogLock);
        LogInit = TRUE;
    }
    KeAcquireSpinLock(&LogLock, &irql);
    for (i = 0; i < n; i++) {
        LogRing[LogHead] = line[i];
        LogHead = (LogHead + 1) % RTWC_LOG_SIZE;
    }
    LogUsed = min(LogUsed + n, RTWC_LOG_SIZE);
    KeReleaseSpinLock(&LogLock, irql);
}

unsigned int rtwc_log_read(char *buf, unsigned int size)
{
    ULONG start, n, i;
    KIRQL irql;

    if (!LogInit || !size)
        return 0;
    KeAcquireSpinLock(&LogLock, &irql);
    n = min(LogUsed, size);
    start = (LogHead + RTWC_LOG_SIZE - n) % RTWC_LOG_SIZE;
    for (i = 0; i < n; i++)
        buf[i] = LogRing[(start + i) % RTWC_LOG_SIZE];
    KeReleaseSpinLock(&LogLock, irql);
    return n;
}

void rtwc_warn(const char *file, int line)
{
    rtwc_log(1, "rtw88: warning at %s:%d\n", file, line);
}

int snprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list args;
    int n;

    if (!size)
        return 0;
    va_start(args, fmt);
    n = _vsnprintf(buf, size - 1, fmt, args);
    va_end(args);
    if (n < 0 || (size_t)n >= size - 1)
        n = (int)size - 1;
    buf[n] = 0;
    return n;
}

int scnprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list args;
    int n;

    if (!size)
        return 0;
    va_start(args, fmt);
    n = _vsnprintf(buf, size - 1, fmt, args);
    va_end(args);
    if (n < 0 || (size_t)n >= size - 1)
        n = (int)size - 1;
    buf[n] = 0;
    return n;
}

void sort(void *base, size_t num, size_t size, int (*cmp)(const void *, const void *), void *swp)
{
    UCHAR *b = base, tmp[64];
    size_t i, j;

    if (size > sizeof(tmp))
        return;
    for (i = 1; i < num; i++) {
        for (j = i; j > 0 && cmp(b + (j - 1) * size, b + j * size) > 0; j--) {
            RtlCopyMemory(tmp, b + j * size, size);
            RtlCopyMemory(b + j * size, b + (j - 1) * size, size);
            RtlCopyMemory(b + (j - 1) * size, tmp, size);
        }
    }
}

void rtwc_random(void *buf, size_t len)
{
    static ULONG seed;
    LARGE_INTEGER pc = KeQueryPerformanceCounter(NULL);
    UCHAR *p = buf;
    size_t i;

    seed ^= pc.LowPart ^ (ULONG)KeQueryInterruptTime() ^ (ULONG)(ULONG_PTR)buf;
    for (i = 0; i < len; i++) {
        pc = KeQueryPerformanceCounter(NULL);
        seed ^= pc.LowPart;
        p[i] = (UCHAR)(RtlRandomEx(&seed) >> 7);
    }
}

/* ---------------------------------------------------------------- locks */

void rtwc_spin_init(RTWC_SPIN *l)
{
    KeInitializeSpinLock((PKSPIN_LOCK)&l->lock);
}

void rtwc_spin_lock(RTWC_SPIN *l)
{
    KIRQL irql;

    KeAcquireSpinLock((PKSPIN_LOCK)&l->lock, &irql);
    l->irql = irql;
}

void rtwc_spin_unlock(RTWC_SPIN *l)
{
    KeReleaseSpinLock((PKSPIN_LOCK)&l->lock, l->irql);
}

void rtwc_mutex_init(RTWC_MUTEX *m)
{
    KeInitializeMutex((PKMUTEX)m, 0);
}

void rtwc_mutex_lock(RTWC_MUTEX *m)
{
    KeWaitForSingleObject(m, Executive, KernelMode, FALSE, NULL);
}

void rtwc_mutex_unlock(RTWC_MUTEX *m)
{
    KeReleaseMutex((PKMUTEX)m, FALSE);
}

void rtwc_completion_init(RTWC_COMPLETION *c)
{
    KeInitializeEvent((PKEVENT)c, NotificationEvent, FALSE);
}

void rtwc_complete(RTWC_COMPLETION *c)
{
    KeSetEvent((PKEVENT)c, IO_NO_INCREMENT, FALSE);
}

ULONG rtwc_wait_completion(RTWC_COMPLETION *c, ULONG timeout)
{
    LARGE_INTEGER due;
    ULONG start = rtwc_jiffies();

    if (KeGetCurrentIrql() > PASSIVE_LEVEL) {
        while (KeReadStateEvent((PKEVENT)c) == 0 && (!timeout || rtwc_jiffies() - start < timeout))
            KeStallExecutionProcessor(100);
        return KeReadStateEvent((PKEVENT)c) ? max(1, timeout - (rtwc_jiffies() - start)) : 0;
    }
    due.QuadPart = -(LONGLONG)timeout * 10000;
    if (KeWaitForSingleObject(c, Executive, KernelMode, FALSE, timeout ? &due : NULL) == STATUS_TIMEOUT)
        return 0;
    return timeout ? max(1, timeout - min(timeout, rtwc_jiffies() - start)) : 1;
}

/* ---------------------------------------------------------------- work queues */

#define RTWC_QUEUES 2

typedef struct
{
    KSPIN_LOCK Lock;
    KEVENT Wake;
    RTWC_LIST Ready;
    RTWC_LIST Delayed;
    PKTHREAD Thread;
    volatile BOOLEAN Stop;
    RTWC_WORK *Current;
} RTWC_QUEUE;

static RTWC_QUEUE Queues[RTWC_QUEUES];
static BOOLEAN QueuesUp;

static void ListInit(RTWC_LIST *l) { l->next = l->prev = l; }
static void ListAdd(RTWC_LIST *n, RTWC_LIST *h) { n->prev = h->prev; n->next = h; h->prev->next = n; h->prev = n; }
static void ListDel(RTWC_LIST *e) { e->prev->next = e->next; e->next->prev = e->prev; e->next = e->prev = e; }
static BOOLEAN ListEmpty(RTWC_LIST *h) { return h->next == h; }

static VOID NTAPI WorkerThread(PVOID Context)
{
    RTWC_QUEUE *q = Context;
    LARGE_INTEGER due;
    KIRQL irql;

    for (;;) {
        RTWC_WORK *w = NULL;
        ULONG now = rtwc_jiffies();
        LONG wait = -1;
        RTWC_LIST *e;

        KeAcquireSpinLock(&q->Lock, &irql);
        /* move delayed work that came due */
        for (e = q->Delayed.next; e != &q->Delayed;) {
            RTWC_DWORK *d = CONTAINING_RECORD(e, RTWC_DWORK, dentry);

            e = e->next;
            if ((LONG)(now - d->due) >= 0) {
                ListDel(&d->dentry);
                d->armed = 0;
                if (!(d->work.state & WORK_QUEUED)) {
                    d->work.state |= WORK_QUEUED;
                    ListAdd(&d->work.entry, &q->Ready);
                }
            } else if (wait < 0 || (LONG)(d->due - now) < wait) {
                wait = (LONG)(d->due - now);
            }
        }
        if (!ListEmpty(&q->Ready)) {
            w = CONTAINING_RECORD(q->Ready.next, RTWC_WORK, entry);
            ListDel(&w->entry);
            w->state = (w->state & ~WORK_QUEUED) | WORK_RUNNING;
            q->Current = w;
        }
        KeReleaseSpinLock(&q->Lock, irql);

        if (w) {
            w->func(w);
            KeAcquireSpinLock(&q->Lock, &irql);
            w->state &= ~WORK_RUNNING;
            q->Current = NULL;
            KeReleaseSpinLock(&q->Lock, irql);
            continue;
        }
        if (q->Stop)
            break;
        due.QuadPart = -(LONGLONG)(wait < 0 ? 1000 : max(wait, 1)) * 10000;
        KeWaitForSingleObject(&q->Wake, Executive, KernelMode, FALSE, &due);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

NTSTATUS rtwc_start(void)
{
    HANDLE h;
    int i;

    if (QueuesUp)
        return STATUS_SUCCESS;
    for (i = 0; i < RTWC_QUEUES; i++) {
        RTWC_QUEUE *q = &Queues[i];

        KeInitializeSpinLock(&q->Lock);
        KeInitializeEvent(&q->Wake, SynchronizationEvent, FALSE);
        ListInit(&q->Ready);
        ListInit(&q->Delayed);
        q->Stop = FALSE;
        if (!NT_SUCCESS(PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, WorkerThread, q)))
            return STATUS_INSUFFICIENT_RESOURCES;
        ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, NULL, KernelMode, (PVOID *)&q->Thread, NULL);
        ZwClose(h);
    }
    QueuesUp = TRUE;
    return STATUS_SUCCESS;
}

void rtwc_stop(void)
{
    int i;

    if (!QueuesUp)
        return;
    for (i = 0; i < RTWC_QUEUES; i++) {
        Queues[i].Stop = TRUE;
        KeSetEvent(&Queues[i].Wake, IO_NO_INCREMENT, FALSE);
        KeWaitForSingleObject(Queues[i].Thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(Queues[i].Thread);
    }
    QueuesUp = FALSE;
}

static RTWC_QUEUE *WorkQueue(RTWC_WORK *w)
{
    return &Queues[w->q < RTWC_QUEUES ? w->q : 0];
}

void rtwc_queue_work(RTWC_WORK *w)
{
    RTWC_QUEUE *q = WorkQueue(w);
    KIRQL irql;

    KeAcquireSpinLock(&q->Lock, &irql);
    if (!(w->state & WORK_QUEUED)) {
        w->state |= WORK_QUEUED;
        ListAdd(&w->entry, &q->Ready);
    }
    KeReleaseSpinLock(&q->Lock, irql);
    KeSetEvent(&q->Wake, IO_NO_INCREMENT, FALSE);
}

void rtwc_queue_delayed_work(RTWC_DWORK *d, ULONG delay)
{
    RTWC_QUEUE *q = WorkQueue(&d->work);
    KIRQL irql;

    if (!delay) {
        rtwc_queue_work(&d->work);
        return;
    }
    KeAcquireSpinLock(&q->Lock, &irql);
    if (!d->armed && !(d->work.state & WORK_QUEUED)) {
        d->due = rtwc_jiffies() + delay;
        d->armed = 1;
        ListAdd(&d->dentry, &q->Delayed);
    }
    KeReleaseSpinLock(&q->Lock, irql);
    KeSetEvent(&q->Wake, IO_NO_INCREMENT, FALSE);
}

static void WaitIdle(RTWC_QUEUE *q, RTWC_WORK *w)
{
    /* a work cancelling itself must not wait for itself */
    if (KeGetCurrentThread() == q->Thread)
        return;
    while (w->state & WORK_RUNNING)
        rtwc_msleep(1);
}

BOOLEAN rtwc_cancel_work(RTWC_WORK *w, BOOLEAN sync)
{
    RTWC_QUEUE *q = WorkQueue(w);
    BOOLEAN was = FALSE;
    KIRQL irql;

    if (!QueuesUp)
        return FALSE;
    KeAcquireSpinLock(&q->Lock, &irql);
    if (w->state & WORK_QUEUED) {
        ListDel(&w->entry);
        w->state &= ~WORK_QUEUED;
        was = TRUE;
    }
    KeReleaseSpinLock(&q->Lock, irql);
    if (sync)
        WaitIdle(q, w);
    return was;
}

BOOLEAN rtwc_cancel_delayed_work(RTWC_DWORK *d, BOOLEAN sync)
{
    RTWC_QUEUE *q = WorkQueue(&d->work);
    BOOLEAN was = FALSE;
    KIRQL irql;

    if (!QueuesUp)
        return FALSE;
    KeAcquireSpinLock(&q->Lock, &irql);
    if (d->armed) {
        ListDel(&d->dentry);
        d->armed = 0;
        was = TRUE;
    }
    KeReleaseSpinLock(&q->Lock, irql);
    return rtwc_cancel_work(&d->work, sync) || was;
}

void rtwc_flush_work(RTWC_WORK *w)
{
    RTWC_QUEUE *q = WorkQueue(w);

    while (w->state & WORK_QUEUED)
        rtwc_msleep(1);
    WaitIdle(q, w);
}

/* ---------------------------------------------------------------- timers */

static VOID NTAPI TimerDpc(PKDPC Dpc, PVOID Context, PVOID A1, PVOID A2)
{
    RTWC_TIMER *t = Context;

    t->function(t);
}

void rtwc_timer_setup(RTWC_TIMER *t, void (*fn)(RTWC_TIMER *))
{
    t->function = fn;
    KeInitializeTimer((PKTIMER)t->ktimer);
    KeInitializeDpc((PKDPC)t->kdpc, TimerDpc, t);
}

int rtwc_mod_timer(RTWC_TIMER *t, ULONG expires)
{
    LARGE_INTEGER due;
    LONG left = (LONG)(expires - rtwc_jiffies());

    t->expires = expires;
    due.QuadPart = -(LONGLONG)max(left, 1) * 10000;
    return KeSetTimer((PKTIMER)t->ktimer, due, (PKDPC)t->kdpc);
}

int rtwc_del_timer(RTWC_TIMER *t)
{
    BOOLEAN was = KeCancelTimer((PKTIMER)t->ktimer);

    KeFlushQueuedDpcs();
    return was;
}

/* ---------------------------------------------------------------- firmware */

int rtwc_request_firmware(const RTWC_FIRMWARE **out, const char *name)
{
    WCHAR path[128] = L"\\SystemRoot\\System32\\drivers\\";
    FILE_STANDARD_INFORMATION info;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    UNICODE_STRING us;
    RTWC_FIRMWARE *fw;
    NTSTATUS status;
    HANDLE file;
    size_t n = wcslen(path), i;

    *out = NULL;
    /* "rtw88/x.bin" lives as drivers\x.bin, setup has no subfolder for it */
    for (i = 0; name[i]; i++)
        if (name[i] == '/')
            name += i + 1, i = (size_t)-1;
    for (i = 0; name[i] && n < ARRAYSIZE(path) - 1; i++)
        path[n++] = (WCHAR)name[i];
    path[n] = 0;
    RtlInitUnicodeString(&us, path);
    InitializeObjectAttributes(&oa, &us, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);

    status = ZwCreateFile(&file, GENERIC_READ | SYNCHRONIZE, &oa, &iosb, NULL, FILE_ATTRIBUTE_NORMAL,
                          FILE_SHARE_READ, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(status)) {
        rtwc_log(0, "rtw88: cannot open %S (%lx)\n", path, status);
        return -2;
    }
    status = ZwQueryInformationFile(file, &iosb, &info, sizeof(info), FileStandardInformation);
    if (!NT_SUCCESS(status) || info.EndOfFile.QuadPart <= 0 || info.EndOfFile.QuadPart > 4 * 1024 * 1024) {
        ZwClose(file);
        return -5;
    }

    fw = rtwc_alloc(sizeof(*fw) + (size_t)info.EndOfFile.QuadPart, FALSE);
    if (!fw) {
        ZwClose(file);
        return -12;
    }
    fw->size = (size_t)info.EndOfFile.QuadPart;
    fw->data = (UCHAR *)(fw + 1);
    status = ZwReadFile(file, NULL, NULL, NULL, &iosb, (PVOID)fw->data, (ULONG)fw->size, NULL, NULL);
    ZwClose(file);
    if (!NT_SUCCESS(status) || iosb.Information != fw->size) {
        rtwc_free(fw);
        return -5;
    }
    rtwc_log(2, "rtw88: firmware %S, %Iu bytes\n", path, fw->size);
    *out = fw;
    return 0;
}

void rtwc_release_firmware(const RTWC_FIRMWARE *fw)
{
    rtwc_free(fw);
}
