/* NocturnalOS: the psdk winternl.h is off limits inside the tree, the loader only needs NTSTATUS */
#pragma once

#include <windef.h>

#if !defined(_NTDEF_) && !defined(_NTSECAPI_H)
typedef LONG NTSTATUS, *PNTSTATUS;
#endif

#ifndef STATUS_SUCCESS
#define STATUS_SUCCESS ((NTSTATUS)0x00000000L)
#endif
