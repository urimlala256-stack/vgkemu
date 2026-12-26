// C | vgk_emu.c | WDK kernel driver, Win10/11 x64 | emulates vgk.sys detection surface
// Creates \Device\vgk + control device \Device\vgkemu; Ob strip, notify hooks, PEB/handle scan.
#include <ntifs.h>
#include <ntstrsafe.h>
#include "vgk_emu.h"

#define VGKEMU_TAG 'UMEV'
#define VGKEMU_OB_ALTITUDE L"380000"

// Kernel headers omit several documented NT APIs/constants; declare what we use.
#ifndef PROCESS_TERMINATE
#define PROCESS_TERMINATE 0x0001
#endif
#ifndef PROCESS_CREATE_THREAD
#define PROCESS_CREATE_THREAD 0x0002
#endif
#ifndef PROCESS_VM_OPERATION
#define PROCESS_VM_OPERATION 0x0008
#endif
#ifndef PROCESS_VM_READ
#define PROCESS_VM_READ 0x0010
#endif
#ifndef PROCESS_VM_WRITE
#define PROCESS_VM_WRITE 0x0020
#endif
#ifndef PROCESS_SET_INFORMATION
#define PROCESS_SET_INFORMATION 0x0200
#endif
#ifndef PROCESS_SUSPEND_RESUME
#define PROCESS_SUSPEND_RESUME 0x0800
#endif
#ifndef PROCESS_QUERY_INFORMATION
#define PROCESS_QUERY_INFORMATION 0x0400
#endif

NTSYSAPI NTSTATUS NTAPI ZwQuerySystemInformation(ULONG SystemInformationClass,
    PVOID SystemInformation, ULONG SystemInformationLength, PULONG ReturnLength);
NTSYSAPI PPEB NTAPI PsGetProcessPeb(PEPROCESS Process);
NTSTATUS NTAPI MmCopyVirtualMemory(PEPROCESS SourceProcess, PVOID SourceAddress,
    PEPROCESS TargetProcess, PVOID TargetAddress, SIZE_T BufferSize,
    KPROCESSOR_MODE PreviousMode, PSIZE_T ReturnSize);

typedef struct _VGKEMU_STATE {
    VGKEMU_CONFIG   Config;
    KSPIN_LOCK      Lock;
    VGKEMU_EVENT   *Ring;
    ULONG           Head;
    ULONG           Count;
    ULONG           Dropped;
    PDEVICE_OBJECT  ControlDevice;
    PDEVICE_OBJECT  VgkDevice;
    BOOLEAN         VgkFallback;
    PVOID           RegCookie;
    ULONGLONG       Heartbeats;
    BOOLEAN         ObRegistered;
    BOOLEAN         ProcNotify;
    BOOLEAN         ImageNotify;
} VGKEMU_STATE;

static VGKEMU_STATE g_State;

// partial PEB/LDR structs, no dependency on WDK PEB/LDR_DATA_TABLE_ENTRY visibility
typedef struct _VGKEMU_PEB {
    UCHAR  InheritedAddressSpace;
    UCHAR  ReadImageFileExecOptions;
    UCHAR  BeingDebugged;
    UCHAR  BitField;
    UCHAR  Padding0[4];
    HANDLE Mutant;
    PVOID  ImageBaseAddress;
    PVOID  Ldr; // PEB_LDR_DATA*
} VGKEMU_PEB;

typedef struct _VGKEMU_LDR_DATA {
    ULONG      Length;
    BOOLEAN    Initialized;
    PVOID      SsHandle;
    LIST_ENTRY InLoadOrderModuleList;
    LIST_ENTRY InMemoryOrderModuleList;
    LIST_ENTRY InInitializationOrderModuleList;
} VGKEMU_LDR_DATA;

typedef struct _VGKEMU_LDR_ENTRY {
    LIST_ENTRY     InLoadOrderLinks;
    LIST_ENTRY     InMemoryOrderLinks;
    LIST_ENTRY     InInitializationOrderLinks;
    PVOID          DllBase;
    PVOID          EntryPoint;
    ULONG          SizeOfImage;
    UNICODE_STRING FullDllName;
    UNICODE_STRING BaseDllName;
} VGKEMU_LDR_ENTRY;

typedef struct _VGKEMU_SYSTEM_PROCESS_INFORMATION {
    ULONG         NextEntryOffset;
    ULONG         NumberOfThreads;
    LARGE_INTEGER WorkingSetPrivateSize;
    ULONG         HardFaultCount;
    ULONG         NumberOfThreadsHighWatermark;
    ULONGLONG     CycleTime;
    LARGE_INTEGER CreateTime;
    LARGE_INTEGER UserTime;
    LARGE_INTEGER KernelTime;
    UNICODE_STRING ImageName;
    KPRIORITY     BasePriority;
    HANDLE        UniqueProcessId;
    HANDLE        InheritedFromUniqueProcessId;
    ULONG         HandleCount;
    ULONG         SessionId;
    ULONG_PTR     UniqueProcessKey;
    SIZE_T        PeakVirtualSize;
    SIZE_T        VirtualSize;
    ULONG         PageFaultCount;
    SIZE_T        PeakWorkingSetSize;
    SIZE_T        WorkingSetSize;
    SIZE_T        QuotaPeakPagedPoolUsage;
    SIZE_T        QuotaPagedPoolUsage;
    SIZE_T        QuotaPeakNonPagedPoolUsage;
    SIZE_T        QuotaNonPagedPoolUsage;
    SIZE_T        PagefileUsage;
    SIZE_T        PeakPagefileUsage;
    SIZE_T        PrivatePageCount;
    LARGE_INTEGER ReadOperationCount;
    LARGE_INTEGER WriteOperationCount;
    LARGE_INTEGER OtherOperationCount;
    LARGE_INTEGER ReadTransferCount;
    LARGE_INTEGER WriteTransferCount;
    LARGE_INTEGER OtherTransferCount;
} VGKEMU_SYSTEM_PROCESS_INFORMATION;

typedef struct _VGKEMU_HANDLE_ENTRY_EX {
    PVOID     Object;
    ULONG_PTR UniqueProcessId;
    ULONG_PTR HandleValue;
    ULONG     GrantedAccess;
    USHORT    CreatorBackTraceIndex;
    USHORT    ObjectTypeIndex;
    ULONG     HandleAttributes;
    ULONG     Reserved;
} VGKEMU_HANDLE_ENTRY_EX;

typedef struct _VGKEMU_HANDLE_INFO_EX {
    ULONG_PTR NumberOfHandles;
    ULONG_PTR Reserved;
    VGKEMU_HANDLE_ENTRY_EX Handles[1];
} VGKEMU_HANDLE_INFO_EX;

static ULONG VgkEmuStrLen(PCWSTR S)
{
    ULONG n = 0;
    while (S && S[n]) n++;
    return n;
}

static BOOLEAN VgkEmuContainsNoCase(PCWSTR Hay, ULONG HayChars, PCWSTR Needle)
{
    ULONG nlen = VgkEmuStrLen(Needle), i, j;
    if (nlen == 0 || HayChars < nlen) return FALSE;
    for (i = 0; i + nlen <= HayChars; i++) {
        for (j = 0; j < nlen; j++) {
            WCHAR a = Hay[i + j], b = Needle[j];
            if (a >= 'A' && a <= 'Z') a = (WCHAR)(a + 32);
            if (b >= 'A' && b <= 'Z') b = (WCHAR)(b + 32);
            if (a != b) break;
        }
        if (j == nlen) return TRUE;
    }
    return FALSE;
}

static VOID VgkEmuPushEvent(ULONG Type, ULONG Pid, ULONG64 Info, PCWSTR Name, ULONG NameChars)
{
    KIRQL irql;
    VGKEMU_EVENT *ev;
    if (!g_State.Config.LogEvents || !g_State.Ring) return;
    KeAcquireSpinLock(&g_State.Lock, &irql);
    ev = &g_State.Ring[g_State.Head];
    RtlZeroMemory(ev, sizeof(*ev));
    ev->Type = Type;
    ev->Pid = Pid;
    ev->Time = KeQueryInterruptTime();
    ev->Info = Info;
    if (Name && NameChars) {
        if (NameChars >= VGKEMU_NAME_MAX) NameChars = VGKEMU_NAME_MAX - 1;
        RtlCopyMemory(ev->Name, Name, NameChars * sizeof(WCHAR));
        ev->Name[NameChars] = 0;
    }
    g_State.Head = (g_State.Head + 1) % VGKEMU_EVENT_RING_SIZE;
    if (g_State.Count < VGKEMU_EVENT_RING_SIZE) g_State.Count++;
    else g_State.Dropped++;
    KeReleaseSpinLock(&g_State.Lock, irql);
}

static VOID VgkEmuSnapshotEvents(VGKEMU_EVENT_BATCH *Batch, ULONG Max)
{
    KIRQL irql;
    ULONG i, count, start;
    KeAcquireSpinLock(&g_State.Lock, &irql);
    count = g_State.Count;
    if (count > Max) count = Max;
    start = (g_State.Head + VGKEMU_EVENT_RING_SIZE - count) % VGKEMU_EVENT_RING_SIZE;
    for (i = 0; i < count; i++) Batch->Events[i] = g_State.Ring[(start + i) % VGKEMU_EVENT_RING_SIZE];
    Batch->Count = count;
    Batch->Dropped = g_State.Dropped;
    KeReleaseSpinLock(&g_State.Lock, irql);
}

static VOID VgkEmuStripAccess(ACCESS_MASK *Desired, ACCESS_MASK Original, ACCESS_MASK Strip, ULONG CallerPid)
{
    if (Original & Strip) {
        *Desired &= ~Strip;
        VgkEmuPushEvent(VgkEventHandleStrip, CallerPid, Original, NULL, 0);
    }
}

static OB_PREOP_CALLBACK_STATUS VgkEmuPreOperation(PVOID RegistrationContext, POB_PRE_OPERATION_INFORMATION Info)
{
    ULONG targetPid, callerPid;
    ACCESS_MASK strip;
    PEPROCESS owner;
    UNREFERENCED_PARAMETER(RegistrationContext);

    if (!g_State.Config.StripHandles || Info->KernelHandle) return OB_PREOP_SUCCESS;
    targetPid = g_State.Config.TargetPid;
    if (targetPid == 0) return OB_PREOP_SUCCESS;
    callerPid = (ULONG)(ULONG_PTR)PsGetCurrentProcessId();
    if (callerPid == targetPid) return OB_PREOP_SUCCESS;

    if (Info->ObjectType == *PsProcessType) {
        if ((ULONG)(ULONG_PTR)PsGetProcessId((PEPROCESS)Info->Object) != targetPid) return OB_PREOP_SUCCESS;
        strip = PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION | PROCESS_SUSPEND_RESUME |
                PROCESS_SET_INFORMATION | PROCESS_CREATE_THREAD | PROCESS_DUP_HANDLE;
    } else if (Info->ObjectType == *PsThreadType) {
        owner = IoThreadToProcess((PETHREAD)Info->Object);
        if ((ULONG)(ULONG_PTR)PsGetProcessId(owner) != targetPid) return OB_PREOP_SUCCESS;
        strip = THREAD_SET_CONTEXT | THREAD_SET_INFORMATION | THREAD_SUSPEND_RESUME | THREAD_TERMINATE;
    } else {
        return OB_PREOP_SUCCESS;
    }

    if (Info->Operation == OB_OPERATION_HANDLE_CREATE) {
        VgkEmuStripAccess(&Info->Parameters->CreateHandleInformation.DesiredAccess,
                          Info->Parameters->CreateHandleInformation.OriginalDesiredAccess, strip, callerPid);
    } else if (Info->Operation == OB_OPERATION_HANDLE_DUPLICATE) {
        VgkEmuStripAccess(&Info->Parameters->DuplicateHandleInformation.DesiredAccess,
                          Info->Parameters->DuplicateHandleInformation.OriginalDesiredAccess, strip, callerPid);
    }
    return OB_PREOP_SUCCESS;
}

static VOID VgkEmuRegisterOb(VOID)
{
    OB_OPERATION_REGISTRATION ops[2];
    OB_CALLBACK_REGISTRATION reg;
    UNICODE_STRING altitude;

    RtlZeroMemory(ops, sizeof(ops));
    RtlZeroMemory(&reg, sizeof(reg));
    ops[0].ObjectType = PsProcessType;
    ops[0].Operations = OB_OPERATION_HANDLE_CREATE | OB_OPERATION_HANDLE_DUPLICATE;
    ops[0].PreOperation = VgkEmuPreOperation;
    ops[1].ObjectType = PsThreadType;
    ops[1].Operations = OB_OPERATION_HANDLE_CREATE | OB_OPERATION_HANDLE_DUPLICATE;
    ops[1].PreOperation = VgkEmuPreOperation;

    RtlInitUnicodeString(&altitude, VGKEMU_OB_ALTITUDE);
    reg.Version = OB_FLT_REGISTRATION_VERSION;
    reg.OperationRegistrationCount = 2;
    reg.Altitude = altitude;
    reg.OperationRegistration = ops;
    if (NT_SUCCESS(ObRegisterCallbacks(&reg, &g_State.RegCookie))) g_State.ObRegistered = TRUE;
}

static VOID VgkEmuProcessNotify(PEPROCESS Process, HANDLE ProcessId, PPS_CREATE_NOTIFY_INFO CreateInfo)
{
    ULONG pid = (ULONG)(ULONG_PTR)ProcessId;
    UNREFERENCED_PARAMETER(Process);
    if (CreateInfo) {
        if (CreateInfo->ImageFileName && CreateInfo->ImageFileName->Buffer) {
            ULONG chars = CreateInfo->ImageFileName->Length / sizeof(WCHAR);
            VgkEmuPushEvent(VgkEventProcessCreate, pid, 0, CreateInfo->ImageFileName->Buffer, chars);
            if (g_State.Config.TargetName[0] &&
                VgkEmuContainsNoCase(CreateInfo->ImageFileName->Buffer, chars, g_State.Config.TargetName)) {
                g_State.Config.TargetPid = pid;
                VgkEmuPushEvent(VgkEventScan, pid, 0x100, g_State.Config.TargetName, VgkEmuStrLen(g_State.Config.TargetName));
            }
        } else {
            VgkEmuPushEvent(VgkEventProcessCreate, pid, 0, NULL, 0);
        }
    } else {
        VgkEmuPushEvent(VgkEventProcessExit, pid, 0, NULL, 0);
        if (pid == g_State.Config.TargetPid) g_State.Config.TargetPid = 0;
    }
}

static VOID VgkEmuImageNotify(PUNICODE_STRING FullImageName, HANDLE ProcessId, PIMAGE_INFO ImageInfo)
{
    ULONG pid = (ULONG)(ULONG_PTR)ProcessId;
    if (pid == 0) return;
    if (g_State.Config.TargetPid && pid != g_State.Config.TargetPid) return;
    if (FullImageName && FullImageName->Buffer) {
        VgkEmuPushEvent(VgkEventImageLoad, pid,
                        ImageInfo ? (ULONG64)(ULONG_PTR)ImageInfo->ImageBase : 0,
                        FullImageName->Buffer, FullImageName->Length / sizeof(WCHAR));
    }
}

static ULONG VgkEmuFindProcessByName(PCWSTR Name)
{
    ULONG size = 1 << 20, retLen = 0, attempt, pid = 0;
    PVOID buf = NULL;
    NTSTATUS st = STATUS_UNSUCCESSFUL;
    PUCHAR p;

    for (attempt = 0; attempt < 5; attempt++) {
        buf = ExAllocatePoolWithTag(NonPagedPool, size, VGKEMU_TAG);
        if (!buf) return 0;
        st = ZwQuerySystemInformation(5, buf, size, &retLen);
        if (st == STATUS_INFO_LENGTH_MISMATCH) {
            ExFreePoolWithTag(buf, VGKEMU_TAG);
            buf = NULL;
            size = retLen + 0x10000;
            continue;
        }
        break;
    }
    if (!buf) return 0;
    if (NT_SUCCESS(st)) {
        p = (PUCHAR)buf;
        for (;;) {
            VGKEMU_SYSTEM_PROCESS_INFORMATION *spi = (VGKEMU_SYSTEM_PROCESS_INFORMATION *)p;
            if (spi->ImageName.Buffer && spi->ImageName.Length &&
                VgkEmuContainsNoCase(spi->ImageName.Buffer, spi->ImageName.Length / sizeof(WCHAR), Name)) {
                pid = (ULONG)(ULONG_PTR)spi->UniqueProcessId;
                break;
            }
            if (spi->NextEntryOffset == 0) break;
            p += spi->NextEntryOffset;
        }
    }
    ExFreePoolWithTag(buf, VGKEMU_TAG);
    return pid;
}

static ULONG VgkEmuCountVmReadHandles(ULONG TargetPid)
{
    ULONG size = 1 << 20, retLen = 0, attempt, count = 0, checked = 0;
    PVOID buf = NULL;
    NTSTATUS st = STATUS_UNSUCCESSFUL;
    PEPROCESS target = NULL;
    VGKEMU_HANDLE_INFO_EX *info;
    ULONG_PTR i, n;

    if (!NT_SUCCESS(PsLookupProcessByProcessId((HANDLE)(ULONG_PTR)TargetPid, &target))) return 0;
    for (attempt = 0; attempt < 5; attempt++) {
        buf = ExAllocatePoolWithTag(NonPagedPool, size, VGKEMU_TAG);
        if (!buf) break;
        st = ZwQuerySystemInformation(64, buf, size, &retLen);
        if (st == STATUS_INFO_LENGTH_MISMATCH) {
            ExFreePoolWithTag(buf, VGKEMU_TAG);
            buf = NULL;
            size = retLen + 0x10000;
            continue;
        }
        break;
    }
    if (buf && NT_SUCCESS(st)) {
        info = (VGKEMU_HANDLE_INFO_EX *)buf;
        n = info->NumberOfHandles;
        for (i = 0; i < n && count < 64 && checked < 8192; i++) {
            VGKEMU_HANDLE_ENTRY_EX *h = &info->Handles[i];
            PEPROCESS owner = NULL;
            KAPC_STATE apc;
            PVOID obj = NULL;
            if (!(h->GrantedAccess & PROCESS_VM_READ)) continue;
            if ((ULONG)h->UniqueProcessId == TargetPid) continue;
            if (!NT_SUCCESS(PsLookupProcessByProcessId((HANDLE)h->UniqueProcessId, &owner))) continue;
            checked++;
            KeStackAttachProcess(owner, &apc);
            st = ObReferenceObjectByHandle((HANDLE)h->HandleValue, 0, *PsProcessType, KernelMode, &obj, NULL);
            KeUnstackDetachProcess(&apc);
            if (NT_SUCCESS(st) && obj) {
                if (obj == target) count++;
                ObDereferenceObject(obj);
            }
            ObDereferenceObject(owner);
        }
    }
    if (buf) ExFreePoolWithTag(buf, VGKEMU_TAG);
    ObDereferenceObject(target);
    return count;
}

static VOID VgkEmuScanModules(ULONG Pid, VGKEMU_SCAN_RESULT *Res)
{
    PEPROCESS proc = NULL;
    KAPC_STATE apc;
    if (!NT_SUCCESS(PsLookupProcessByProcessId((HANDLE)(ULONG_PTR)Pid, &proc))) return;
    KeStackAttachProcess(proc, &apc);
    __try {
        VGKEMU_PEB *peb = (VGKEMU_PEB *)PsGetProcessPeb(proc);
        VGKEMU_LDR_DATA *ldr = peb ? (VGKEMU_LDR_DATA *)peb->Ldr : NULL;
        if (ldr) {
            LIST_ENTRY *head = &ldr->InLoadOrderModuleList;
            LIST_ENTRY *entry = head->Flink;
            while (entry != head) {
                VGKEMU_LDR_ENTRY *mod = CONTAINING_RECORD(entry, VGKEMU_LDR_ENTRY, InLoadOrderLinks);
                WCHAR name[VGKEMU_NAME_MAX];
                ULONG chars = 0;
                if (mod->BaseDllName.Buffer && mod->BaseDllName.Length) {
                    chars = mod->BaseDllName.Length / sizeof(WCHAR);
                    if (chars >= VGKEMU_NAME_MAX) chars = VGKEMU_NAME_MAX - 1;
                    RtlCopyMemory(name, mod->BaseDllName.Buffer, chars * sizeof(WCHAR));
                }
                name[chars] = 0;
                Res->Modules++;
                if (chars == 0 || VgkEmuContainsNoCase(name, chars, L"cheat") ||
                    VgkEmuContainsNoCase(name, chars, L"inject") ||
                    VgkEmuContainsNoCase(name, chars, L"hook") ||
                    VgkEmuContainsNoCase(name, chars, L"vgkemu")) {
                    Res->SuspiciousModules++;
                    if (Res->Detail[0] == 0) RtlStringCchCopyNW(Res->Detail, 256, name, chars);
                }
                entry = entry->Flink;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Res->Flags |= 8;
    }
    KeUnstackDetachProcess(&apc);
    ObDereferenceObject(proc);
}

static NTSTATUS VgkEmuRunScan(VGKEMU_SCAN_RESULT *Res)
{
    ULONG pid = g_State.Config.TargetPid;
    RtlZeroMemory(Res, sizeof(*Res));
    if (pid == 0 && g_State.Config.TargetName[0]) {
        pid = VgkEmuFindProcessByName(g_State.Config.TargetName);
        if (pid) g_State.Config.TargetPid = pid;
    }
    Res->TargetPid = pid;
    if (pid == 0) {
        Res->Flags = 1;
        RtlStringCchCopyW(Res->Detail, 256, L"target not running");
        return STATUS_NOT_FOUND;
    }
    VgkEmuScanModules(pid, Res);
    Res->HandlesWithVmRead = VgkEmuCountVmReadHandles(pid);
    if (Res->SuspiciousModules) Res->Flags |= 2;
    if (Res->HandlesWithVmRead) Res->Flags |= 4;
    VgkEmuPushEvent(VgkEventScan, pid, Res->Flags, NULL, 0);
    return STATUS_SUCCESS;
}

static NTSTATUS VgkEmuGetModule(ULONG Pid, ULONG Index, VGK_MODULE_INFO *Out)
{
    PEPROCESS proc = NULL;
    KAPC_STATE apc;
    NTSTATUS st;
    BOOLEAN found = FALSE;
    RtlZeroMemory(Out, sizeof(*Out));
    st = PsLookupProcessByProcessId((HANDLE)(ULONG_PTR)Pid, &proc);
    if (!NT_SUCCESS(st)) return st;
    KeStackAttachProcess(proc, &apc);
    __try {
        VGKEMU_PEB *peb = (VGKEMU_PEB *)PsGetProcessPeb(proc);
        VGKEMU_LDR_DATA *ldr = peb ? (VGKEMU_LDR_DATA *)peb->Ldr : NULL;
        if (ldr) {
            LIST_ENTRY *head = &ldr->InLoadOrderModuleList;
            LIST_ENTRY *entry = head->Flink;
            ULONG i = 0;
            while (entry != head) {
                VGKEMU_LDR_ENTRY *mod = CONTAINING_RECORD(entry, VGKEMU_LDR_ENTRY, InLoadOrderLinks);
                if (i == Index) {
                    ULONG chars = 0;
                    Out->Base = (ULONG64)(ULONG_PTR)mod->DllBase;
                    Out->Size = mod->SizeOfImage;
                    if (mod->BaseDllName.Buffer && mod->BaseDllName.Length) {
                        chars = mod->BaseDllName.Length / sizeof(WCHAR);
                        if (chars >= VGKEMU_NAME_MAX) chars = VGKEMU_NAME_MAX - 1;
                        RtlCopyMemory(Out->Name, mod->BaseDllName.Buffer, chars * sizeof(WCHAR));
                    }
                    Out->Name[chars] = 0;
                    found = TRUE;
                    break;
                }
                i++;
                entry = entry->Flink;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        st = GetExceptionCode();
    }
    KeUnstackDetachProcess(&apc);
    ObDereferenceObject(proc);
    if (found) return STATUS_SUCCESS;
    return NT_SUCCESS(st) ? STATUS_NOT_FOUND : st;
}

static NTSTATUS VgkEmuReadMem(ULONG Pid, ULONG64 Address, PVOID Out, ULONG Size, PULONG Bytes)
{
    PEPROCESS target = NULL;
    NTSTATUS st;
    SIZE_T copied = 0;
    if (Size == 0 || Size > 0x10000) return STATUS_INVALID_PARAMETER;
    st = PsLookupProcessByProcessId((HANDLE)(ULONG_PTR)Pid, &target);
    if (!NT_SUCCESS(st)) return st;
    st = MmCopyVirtualMemory(target, (PVOID)(ULONG_PTR)Address, PsGetCurrentProcess(), Out, Size, KernelMode, &copied);
    ObDereferenceObject(target);
    *Bytes = (ULONG)copied;
    return st;
}

static NTSTATUS VgkEmuWriteMem(ULONG Pid, ULONG64 Address, PVOID In, ULONG Size, PULONG Bytes)
{
    PEPROCESS target = NULL;
    NTSTATUS st;
    SIZE_T copied = 0;
    if (Size == 0 || Size > 0x10000) return STATUS_INVALID_PARAMETER;
    st = PsLookupProcessByProcessId((HANDLE)(ULONG_PTR)Pid, &target);
    if (!NT_SUCCESS(st)) return st;
    st = MmCopyVirtualMemory(PsGetCurrentProcess(), In, target, (PVOID)(ULONG_PTR)Address, Size, KernelMode, &copied);
    ObDereferenceObject(target);
    *Bytes = (ULONG)copied;
    return st;
}

static NTSTATUS VgkEmuDispatchDefault(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_INVALID_DEVICE_REQUEST;
}

static NTSTATUS VgkEmuDispatchCreate(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = FILE_OPENED;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS VgkEmuDispatchClose(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS VgkEmuHandleControl(ULONG Code, PVOID InBuf, ULONG InLen, PVOID OutBuf, ULONG OutLen, PULONG_PTR Info)
{
    VGKEMU_CONFIG tmp;
    VGKEMU_SCAN_RESULT *res;

    switch (Code) {
    case VGKEMU_IOCTL_GET_EVENTS:
        if (OutLen < sizeof(VGKEMU_EVENT_BATCH)) return STATUS_BUFFER_TOO_SMALL;
        VgkEmuSnapshotEvents((VGKEMU_EVENT_BATCH *)OutBuf, VGKEMU_EVENT_BATCH_MAX);
        *Info = sizeof(VGKEMU_EVENT_BATCH);
        return STATUS_SUCCESS;
    case VGKEMU_IOCTL_SET_CONFIG:
        if (InLen < sizeof(tmp)) return STATUS_BUFFER_TOO_SMALL;
        RtlCopyMemory(&tmp, InBuf, sizeof(tmp));
        tmp.TargetName[VGKEMU_NAME_MAX - 1] = 0;
        g_State.Config.StripHandles = tmp.StripHandles;
        g_State.Config.LogEvents = tmp.LogEvents;
        g_State.Config.ScanOnHeartbeat = tmp.ScanOnHeartbeat;
        g_State.Config.TargetPid = tmp.TargetPid;
        RtlStringCchCopyW(g_State.Config.TargetName, VGKEMU_NAME_MAX, tmp.TargetName);
        *Info = 0;
        return STATUS_SUCCESS;
    case VGKEMU_IOCTL_GET_CONFIG:
        if (OutLen < sizeof(VGKEMU_CONFIG)) return STATUS_BUFFER_TOO_SMALL;
        RtlCopyMemory(OutBuf, &g_State.Config, sizeof(VGKEMU_CONFIG));
        ((VGKEMU_CONFIG *)OutBuf)->TargetName[VGKEMU_NAME_MAX - 1] = 0;
        *Info = sizeof(VGKEMU_CONFIG);
        return STATUS_SUCCESS;
    case VGKEMU_IOCTL_CLEAR_EVENTS: {
        KIRQL irql;
        KeAcquireSpinLock(&g_State.Lock, &irql);
        g_State.Head = 0;
        g_State.Count = 0;
        g_State.Dropped = 0;
        KeReleaseSpinLock(&g_State.Lock, irql);
        *Info = 0;
        return STATUS_SUCCESS;
    }
    case VGKEMU_IOCTL_SCAN:
        if (OutLen < sizeof(VGKEMU_SCAN_RESULT)) return STATUS_BUFFER_TOO_SMALL;
        res = (VGKEMU_SCAN_RESULT *)OutBuf;
        VgkEmuRunScan(res);
        *Info = sizeof(VGKEMU_SCAN_RESULT);
        return STATUS_SUCCESS;
    default:
        return STATUS_INVALID_DEVICE_REQUEST;
    }
}

static NTSTATUS VgkEmuHandleVgk(ULONG Code, PVOID InBuf, ULONG InLen, PVOID OutBuf, ULONG OutLen, PULONG_PTR Info)
{
    switch (Code) {
    case VGK_IOCTL_PING:
        if (OutLen < sizeof(ULONG)) return STATUS_BUFFER_TOO_SMALL;
        *(ULONG *)OutBuf = 0x56474B31; // "VGK1"
        *Info = sizeof(ULONG);
        return STATUS_SUCCESS;
    case VGK_IOCTL_VERSION: {
        VGK_VERSION_INFO *v = (VGK_VERSION_INFO *)OutBuf;
        if (OutLen < sizeof(*v)) return STATUS_BUFFER_TOO_SMALL;
        v->Major = 1; v->Minor = 0; v->Build = 0; v->Flags = 0;
        *Info = sizeof(*v);
        return STATUS_SUCCESS;
    }
    case VGK_IOCTL_HEARTBEAT:
        g_State.Heartbeats++;
        if (OutLen >= sizeof(ULONG)) { *(ULONG *)OutBuf = (ULONG)g_State.Heartbeats; *Info = sizeof(ULONG); }
        if (g_State.Config.ScanOnHeartbeat) {
            VGKEMU_SCAN_RESULT res;
            VgkEmuRunScan(&res);
        }
        return STATUS_SUCCESS;
    case VGK_IOCTL_READ_MEM: {
        VGK_MEM_READ_REQ *req = (VGK_MEM_READ_REQ *)InBuf;
        ULONG bytes = 0, pid, size;
        ULONG64 addr;
        NTSTATUS st;
        if (InLen < sizeof(*req)) return STATUS_BUFFER_TOO_SMALL;
        pid = req->Pid; size = req->Size; addr = req->Address;
        if (size == 0 || size > OutLen) return STATUS_BUFFER_TOO_SMALL;
        st = VgkEmuReadMem(pid, addr, OutBuf, size, &bytes);
        *Info = bytes;
        return st;
    }
    case VGK_IOCTL_WRITE_MEM: {
        VGK_MEM_WRITE_REQ *req = (VGK_MEM_WRITE_REQ *)InBuf;
        ULONG bytes = 0, pid, size;
        ULONG64 addr;
        NTSTATUS st;
        if (InLen < (ULONG)FIELD_OFFSET(VGK_MEM_WRITE_REQ, Data)) return STATUS_BUFFER_TOO_SMALL;
        pid = req->Pid; size = req->Size; addr = req->Address;
        if (size == 0 || size > InLen - (ULONG)FIELD_OFFSET(VGK_MEM_WRITE_REQ, Data)) return STATUS_BUFFER_TOO_SMALL;
        st = VgkEmuWriteMem(pid, addr, req->Data, size, &bytes);
        *Info = bytes;
        return st;
    }
    case VGK_IOCTL_GET_MODULE: {
        VGK_MODULE_REQ *req = (VGK_MODULE_REQ *)InBuf;
        VGK_MODULE_INFO *out = (VGK_MODULE_INFO *)OutBuf;
        ULONG pid, index;
        NTSTATUS st;
        if (InLen < sizeof(*req)) return STATUS_BUFFER_TOO_SMALL;
        if (OutLen < sizeof(*out)) return STATUS_BUFFER_TOO_SMALL;
        pid = req->Pid; index = req->Index;
        st = VgkEmuGetModule(pid, index, out);
        *Info = NT_SUCCESS(st) ? sizeof(*out) : 0;
        return st;
    }
    default:
        VgkEmuPushEvent(VgkEventIoctl, (ULONG)(ULONG_PTR)PsGetCurrentProcessId(), Code, NULL, 0);
        return STATUS_INVALID_DEVICE_REQUEST;
    }
}

static NTSTATUS VgkEmuDispatchControl(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(Irp);
    ULONG code = stack->Parameters.DeviceIoControl.IoControlCode;
    PVOID buf = Irp->AssociatedIrp.SystemBuffer;
    ULONG inLen = stack->Parameters.DeviceIoControl.InputBufferLength;
    ULONG outLen = stack->Parameters.DeviceIoControl.OutputBufferLength;
    ULONG_PTR info = 0;
    NTSTATUS st;

    if (DeviceObject == g_State.ControlDevice)
        st = VgkEmuHandleControl(code, buf, inLen, buf, outLen, &info);
    else if (DeviceObject == g_State.VgkDevice)
        st = VgkEmuHandleVgk(code, buf, inLen, buf, outLen, &info);
    else
        st = STATUS_INVALID_DEVICE_REQUEST;

    Irp->IoStatus.Status = st;
    Irp->IoStatus.Information = info;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return st;
}

static BOOLEAN VgkEmuCreateVgkDevice(PDRIVER_OBJECT DriverObject, PDEVICE_OBJECT *OutDevice, BOOLEAN *OutFallback)
{
    const WCHAR *names[2][2] = {
        { VGK_DEVICE_NAME, VGK_DOS_NAME },
        { VGK_EMU_DEVICE_NAME, VGK_EMU_DOS_NAME }
    };
    int i;
    for (i = 0; i < 2; i++) {
        UNICODE_STRING devName, dosName;
        PDEVICE_OBJECT dev = NULL;
        RtlInitUnicodeString(&devName, names[i][0]);
        RtlInitUnicodeString(&dosName, names[i][1]);
        if (!NT_SUCCESS(IoCreateDevice(DriverObject, 0, &devName, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN,
                                       FALSE, &dev))) continue;
        dev->Flags |= DO_BUFFERED_IO;
        if (!NT_SUCCESS(IoCreateSymbolicLink(&dosName, &devName))) {
            IoDeleteDevice(dev);
            continue;
        }
        *OutDevice = dev;
        *OutFallback = (BOOLEAN)(i == 1);
        return TRUE;
    }
    return FALSE;
}

static VOID VgkEmuUnload(PDRIVER_OBJECT DriverObject)
{
    UNICODE_STRING dos;
    UNREFERENCED_PARAMETER(DriverObject);
    if (g_State.ProcNotify) { PsSetCreateProcessNotifyRoutineEx(VgkEmuProcessNotify, TRUE); g_State.ProcNotify = FALSE; }
    if (g_State.ImageNotify) { PsRemoveLoadImageNotifyRoutine(VgkEmuImageNotify); g_State.ImageNotify = FALSE; }
    if (g_State.ObRegistered) { ObUnRegisterCallbacks(g_State.RegCookie); g_State.ObRegistered = FALSE; }
    if (g_State.VgkDevice) {
        RtlInitUnicodeString(&dos, g_State.VgkFallback ? VGK_EMU_DOS_NAME : VGK_DOS_NAME);
        IoDeleteSymbolicLink(&dos);
        IoDeleteDevice(g_State.VgkDevice);
        g_State.VgkDevice = NULL;
    }
    if (g_State.ControlDevice) {
        RtlInitUnicodeString(&dos, VGKEMU_DOS_NAME);
        IoDeleteSymbolicLink(&dos);
        IoDeleteDevice(g_State.ControlDevice);
        g_State.ControlDevice = NULL;
    }
    if (g_State.Ring) { ExFreePoolWithTag(g_State.Ring, VGKEMU_TAG); g_State.Ring = NULL; }
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    NTSTATUS st;
    UNICODE_STRING ctlName, ctlDos;
    ULONG i;
    UNREFERENCED_PARAMETER(RegistryPath);

    RtlZeroMemory(&g_State, sizeof(g_State));
    KeInitializeSpinLock(&g_State.Lock);
    g_State.Config.StripHandles = 1;
    g_State.Config.LogEvents = 1;
    g_State.Config.ScanOnHeartbeat = 1;
    RtlStringCchCopyW(g_State.Config.TargetName, VGKEMU_NAME_MAX, L"VALORANT-Win64-Shipping.exe");

    g_State.Ring = (VGKEMU_EVENT *)ExAllocatePoolWithTag(NonPagedPool,
        sizeof(VGKEMU_EVENT) * VGKEMU_EVENT_RING_SIZE, VGKEMU_TAG);
    if (!g_State.Ring) return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(g_State.Ring, sizeof(VGKEMU_EVENT) * VGKEMU_EVENT_RING_SIZE);

    DriverObject->DriverUnload = VgkEmuUnload;
    for (i = 0; i <= (ULONG)IRP_MJ_MAXIMUM_FUNCTION; i++) DriverObject->MajorFunction[i] = VgkEmuDispatchDefault;
    DriverObject->MajorFunction[IRP_MJ_CREATE] = VgkEmuDispatchCreate;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = VgkEmuDispatchClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = VgkEmuDispatchControl;

    RtlInitUnicodeString(&ctlName, VGKEMU_DEVICE_NAME);
    RtlInitUnicodeString(&ctlDos, VGKEMU_DOS_NAME);
    st = IoCreateDevice(DriverObject, 0, &ctlName, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN,
                        FALSE, &g_State.ControlDevice);
    if (!NT_SUCCESS(st)) goto fail;
    g_State.ControlDevice->Flags |= DO_BUFFERED_IO;
    st = IoCreateSymbolicLink(&ctlDos, &ctlName);
    if (!NT_SUCCESS(st)) goto fail;

    // \Device\vgk unless real Vanguard owns it, then \Device\vgk_emu_dev
    if (!VgkEmuCreateVgkDevice(DriverObject, &g_State.VgkDevice, &g_State.VgkFallback))
        g_State.VgkDevice = NULL;

    VgkEmuRegisterOb();
    if (NT_SUCCESS(PsSetCreateProcessNotifyRoutineEx(VgkEmuProcessNotify, FALSE))) g_State.ProcNotify = TRUE;
    if (NT_SUCCESS(PsSetLoadImageNotifyRoutine(VgkEmuImageNotify))) g_State.ImageNotify = TRUE;

    VgkEmuPushEvent(VgkEventDriverLoad, (ULONG)(ULONG_PTR)PsGetCurrentProcessId(), 0, L"vgk_emu", 7);
    return STATUS_SUCCESS;

fail:
    VgkEmuUnload(DriverObject);
    return st;
}
