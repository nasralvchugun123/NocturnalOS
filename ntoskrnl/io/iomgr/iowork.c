/*
 * PROJECT:         ReactOS Kernel
 * LICENSE:         GPL - See COPYING in the top level directory
 * FILE:            ntoskrnl/io/iomgr/iowork.c
 * PURPOSE:         I/O Wrappers for the Executive Work Item Functions
 * PROGRAMMERS:     Alex Ionescu (alex.ionescu@reactos.org)
 *                  Robert Dickenson (odin@pnc.com.au)
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

/* PRIVATE FUNCTIONS *********************************************************/

VOID
NTAPI
IopWorkItemCallback(IN PVOID Parameter)
{
    PIO_WORKITEM IoWorkItem = (PIO_WORKITEM)Parameter;
    PVOID IoObject = IoWorkItem->IoObject;
    PAGED_CODE();

    /* Call the work routine. It may free or requeue the work item */
    if (IoWorkItem->WorkerRoutineEx)
        IoWorkItem->WorkerRoutineEx(IoObject, IoWorkItem->Context, IoWorkItem);
    else
        IoWorkItem->WorkerRoutine(IoWorkItem->DeviceObject, IoWorkItem->Context);

    /* Dereference the device or driver object */
    ObDereferenceObject(IoObject);
}

static
VOID
IopInitializeWorkItem(IN PIO_WORKITEM IoWorkItem,
                      IN PVOID IoObject)
{
    RtlZeroMemory(IoWorkItem, sizeof(IO_WORKITEM));
    IoWorkItem->DeviceObject = IoObject;
    IoWorkItem->IoObject = IoObject;
    ExInitializeWorkItem(&IoWorkItem->Item, IopWorkItemCallback, IoWorkItem);
}

/* PUBLIC FUNCTIONS **********************************************************/

/*
 * @implemented
 */
VOID
NTAPI
IoQueueWorkItem(IN PIO_WORKITEM IoWorkItem,
                IN PIO_WORKITEM_ROUTINE WorkerRoutine,
                IN WORK_QUEUE_TYPE QueueType,
                IN PVOID Context)
{
    /* Make sure we're called at DISPATCH or lower */
    ASSERT_IRQL_LESS_OR_EQUAL(DISPATCH_LEVEL);

    /* Reference the device object */
    ObReferenceObject(IoWorkItem->IoObject);

    /* Setup the work item */
    IoWorkItem->WorkerRoutine = WorkerRoutine;
    IoWorkItem->WorkerRoutineEx = NULL;
    IoWorkItem->Context = Context;

    /* Queue the work item */
    ExQueueWorkItem(&IoWorkItem->Item, QueueType);
}

/*
 * @implemented NT 6.0
 */
VOID
NTAPI
IoQueueWorkItemEx(IN PIO_WORKITEM IoWorkItem,
                  IN PIOP_WORKITEM_ROUTINE_EX WorkerRoutine,
                  IN WORK_QUEUE_TYPE QueueType,
                  IN PVOID Context)
{
    ASSERT_IRQL_LESS_OR_EQUAL(DISPATCH_LEVEL);

    ObReferenceObject(IoWorkItem->IoObject);

    IoWorkItem->WorkerRoutine = NULL;
    IoWorkItem->WorkerRoutineEx = WorkerRoutine;
    IoWorkItem->Context = Context;

    ExQueueWorkItem(&IoWorkItem->Item, QueueType);
}

/*
 * @implemented
 */
VOID
NTAPI
IoFreeWorkItem(IN PIO_WORKITEM IoWorkItem)
{
    /* Free the work item */
    ExFreePoolWithTag(IoWorkItem, TAG_IOWI);
}

/*
 * @implemented
 */
PIO_WORKITEM
NTAPI
IoAllocateWorkItem(IN PDEVICE_OBJECT DeviceObject)
{
    PIO_WORKITEM IoWorkItem;

    /* Allocate the work item */
    IoWorkItem = ExAllocatePoolWithTag(NonPagedPool,
                                       sizeof(IO_WORKITEM),
                                       TAG_IOWI);
    if (!IoWorkItem) return NULL;

    /* Initialize it */
    IopInitializeWorkItem(IoWorkItem, DeviceObject);

    /* Return it */
    return IoWorkItem;
}

/*
 * @implemented NT 6.0
 *
 * For a work item the caller allocated itself, IoSizeofWorkItem bytes.
 * IoObject is a device or a driver object.
 */
VOID
NTAPI
IoInitializeWorkItem(IN PVOID IoObject,
                     IN PIO_WORKITEM IoWorkItem)
{
    IopInitializeWorkItem(IoWorkItem, IoObject);
}

/*
 * @implemented NT 6.0
 */
VOID
NTAPI
IoUninitializeWorkItem(IN PIO_WORKITEM IoWorkItem)
{
    /* Nothing was allocated for it */
    UNREFERENCED_PARAMETER(IoWorkItem);
}

/*
 * @implemented NT 6.0
 */
ULONG
NTAPI
IoSizeofWorkItem(VOID)
{
    return sizeof(IO_WORKITEM);
}

/* EOF */
