// C/C++ | vgk_emu.h | user+kernel shared ABI | Vanguard emulator
// IOCTL codes, event/config/scan structs; include after windows.h or ntddk.h.
#pragma once

#ifdef _KERNEL_MODE
#include <ntddk.h>
#else
#include <windows.h>
#include <winioctl.h>
#endif

#define VGKEMU_DEVICE_NAME L"\\Device\\vgkemu"
#define VGKEMU_DOS_NAME    L"\\DosDevices\\vgkemu"
#define VGK_DEVICE_NAME    L"\\Device\\vgk"
#define VGK_DOS_NAME       L"\\DosDevices\\vgk"
// fallback when real Vanguard already owns \Device\vgk
#define VGK_EMU_DEVICE_NAME L"\\Device\\vgk_emu_dev"
#define VGK_EMU_DOS_NAME    L"\\DosDevices\\vgk_emu_dev"

#define VGKEMU_NAME_MAX        64
#define VGKEMU_EVENT_RING_SIZE 1024
#define VGKEMU_EVENT_BATCH_MAX 64

typedef enum _VGKEMU_EVENT_TYPE {
    VgkEventProcessCreate = 1,
    VgkEventProcessExit   = 2,
    VgkEventImageLoad     = 3,
    VgkEventHandleStrip   = 4,
    VgkEventIoctl         = 5,
    VgkEventScan          = 6,
    VgkEventDriverLoad    = 7
} VGKEMU_EVENT_TYPE;

typedef struct _VGKEMU_EVENT {
    ULONG   Type;
    ULONG   Pid;
    ULONG64 Time;   // KeQueryInterruptTime ticks
    ULONG64 Info;   // strip: original access | scan: flags | image: base
    WCHAR   Name[VGKEMU_NAME_MAX];
} VGKEMU_EVENT;

typedef struct _VGKEMU_CONFIG {
    ULONG StripHandles;     // strip VM_READ/WRITE/OPERATION etc. on target handles
    ULONG LogEvents;        // 0 = ring off
    ULONG ScanOnHeartbeat;  // run scan on \\.\vgk heartbeat
    ULONG TargetPid;        // 0 = resolve by TargetName
    WCHAR TargetName[VGKEMU_NAME_MAX];
} VGKEMU_CONFIG;

typedef struct _VGKEMU_EVENT_BATCH {
    ULONG        Count;
    ULONG        Dropped;
    VGKEMU_EVENT Events[VGKEMU_EVENT_BATCH_MAX];
} VGKEMU_EVENT_BATCH;

typedef struct _VGKEMU_SCAN_RESULT {
    ULONG TargetPid;
    ULONG Modules;
    ULONG SuspiciousModules;
    ULONG HandlesWithVmRead;
    ULONG Flags;            // 1 no target, 2 suspicious, 4 vmread handles, 8 walk fault
    WCHAR Detail[256];
} VGKEMU_SCAN_RESULT;

typedef struct _VGK_MEM_READ_REQ {
    ULONG   Pid;
    ULONG   Size;
    ULONG64 Address;
} VGK_MEM_READ_REQ;

typedef struct _VGK_MEM_WRITE_REQ {
    ULONG   Pid;
    ULONG   Size;
    ULONG64 Address;
    UCHAR   Data[1];
} VGK_MEM_WRITE_REQ;

typedef struct _VGK_MODULE_REQ {
    ULONG Pid;
    ULONG Index;
} VGK_MODULE_REQ;

typedef struct _VGK_MODULE_INFO {
    ULONG64 Base;
    ULONG   Size;
    WCHAR   Name[VGKEMU_NAME_MAX];
} VGK_MODULE_INFO;

typedef struct _VGK_VERSION_INFO {
    ULONG Major;
    ULONG Minor;
    ULONG Build;
    ULONG Flags;
} VGK_VERSION_INFO;

// control device \\.\vgkemu
#define VGKEMU_IOCTL_GET_EVENTS   CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800, METHOD_BUFFERED, FILE_READ_DATA)
#define VGKEMU_IOCTL_SET_CONFIG   CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_WRITE_DATA)
#define VGKEMU_IOCTL_GET_CONFIG   CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_READ_DATA)
#define VGKEMU_IOCTL_CLEAR_EVENTS CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803, METHOD_BUFFERED, FILE_WRITE_DATA)
#define VGKEMU_IOCTL_SCAN         CTL_CODE(FILE_DEVICE_UNKNOWN, 0x804, METHOD_BUFFERED, FILE_READ_DATA | FILE_WRITE_DATA)

// emulated vanguard device \\.\vgk
#define VGK_IOCTL_PING        CTL_CODE(FILE_DEVICE_UNKNOWN, 0x900, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define VGK_IOCTL_VERSION     CTL_CODE(FILE_DEVICE_UNKNOWN, 0x901, METHOD_BUFFERED, FILE_READ_DATA)
#define VGK_IOCTL_HEARTBEAT   CTL_CODE(FILE_DEVICE_UNKNOWN, 0x902, METHOD_BUFFERED, FILE_WRITE_DATA)
#define VGK_IOCTL_READ_MEM    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x903, METHOD_BUFFERED, FILE_READ_DATA)
#define VGK_IOCTL_WRITE_MEM   CTL_CODE(FILE_DEVICE_UNKNOWN, 0x904, METHOD_BUFFERED, FILE_WRITE_DATA)
#define VGK_IOCTL_GET_MODULE  CTL_CODE(FILE_DEVICE_UNKNOWN, 0x905, METHOD_BUFFERED, FILE_READ_DATA)
