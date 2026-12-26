// C++17 | vgkemu_client.cpp | Win10/11 x64 console | harness for vgk_emu.sys
// Opens \\.\vgkemu + \\.\vgk; cfg/scan/events/modules/read/write/strip test.
#include <windows.h>
#include <cstdio>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cwchar>
#include <string>
#include <vector>
#include "vgk_emu.h"

static HANDLE g_Ctl = INVALID_HANDLE_VALUE;
static HANDLE g_Vgk = INVALID_HANDLE_VALUE;

static HANDLE OpenDev(const wchar_t *Path)
{
    return CreateFileW(Path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                       nullptr, OPEN_EXISTING, 0, nullptr);
}

template <typename T>
static bool Ioctl(HANDLE h, DWORD Code, const void *In, DWORD InLen, T *Out, DWORD *Returned = nullptr)
{
    DWORD ret = 0;
    BOOL ok = DeviceIoControl(h, Code, (LPVOID)In, InLen, Out, (DWORD)sizeof(T), &ret, nullptr);
    if (Returned) *Returned = ret;
    return ok != FALSE;
}

static bool IoctlVoid(HANDLE h, DWORD Code, const void *In, DWORD InLen)
{
    DWORD ret = 0;
    return DeviceIoControl(h, Code, (LPVOID)In, InLen, nullptr, 0, &ret, nullptr) != FALSE;
}

static bool VgkResponds(HANDLE h)
{
    ULONG magic = 0;
    DWORD ret = 0;
    return Ioctl(h, VGK_IOCTL_PING, nullptr, 0, &magic, &ret) && magic == 0x56474B31;
}

static const wchar_t *EventName(ULONG Type)
{
    switch (Type) {
    case VgkEventProcessCreate: return L"proc+";
    case VgkEventProcessExit:   return L"proc-";
    case VgkEventImageLoad:     return L"image";
    case VgkEventHandleStrip:   return L"strip";
    case VgkEventIoctl:         return L"ioctl";
    case VgkEventScan:          return L"scan";
    case VgkEventDriverLoad:    return L"load";
    default:                    return L"?";
    }
}

static void DoPing(void)
{
    ULONG magic = 0;
    DWORD ret = 0;
    if (Ioctl(g_Vgk, VGK_IOCTL_PING, nullptr, 0, &magic, &ret))
        wprintf(L"vgk ping: 0x%08lX\n", magic);
    else
        wprintf(L"vgk PING failed: %lu (real Vanguard owns \\\\.\\vgk?)\n", GetLastError());
}

static void DoVersion(void)
{
    VGK_VERSION_INFO v{};
    DWORD ret = 0;
    if (Ioctl(g_Vgk, VGK_IOCTL_VERSION, nullptr, 0, &v, &ret))
        wprintf(L"vgk version: %lu.%lu.%lu flags=0x%lX\n", v.Major, v.Minor, v.Build, v.Flags);
    else
        wprintf(L"vgk VERSION failed: %lu\n", GetLastError());
}

static void DoHeartbeat(int Count)
{
    for (int i = 0; i < Count; i++) {
        ULONG v = 0;
        DWORD ret = 0;
        if (!Ioctl(g_Vgk, VGK_IOCTL_HEARTBEAT, nullptr, 0, &v, &ret)) {
            wprintf(L"HEARTBEAT failed: %lu\n", GetLastError());
            return;
        }
        wprintf(L"heartbeat: %lu\n", v);
    }
}

static void DoConfig(const wchar_t *Target, ULONG Pid, ULONG Strip, ULONG ScanHb)
{
    VGKEMU_CONFIG cfg{};
    cfg.StripHandles = Strip;
    cfg.LogEvents = 1;
    cfg.ScanOnHeartbeat = ScanHb;
    cfg.TargetPid = Pid;
    wcsncpy_s(cfg.TargetName, _countof(cfg.TargetName), Target, _TRUNCATE);
    DWORD ret = 0;
    if (!Ioctl(g_Ctl, VGKEMU_IOCTL_SET_CONFIG, &cfg, sizeof(cfg), &cfg, &ret)) {
        wprintf(L"SET_CONFIG failed: %lu\n", GetLastError());
        return;
    }
    if (!Ioctl(g_Ctl, VGKEMU_IOCTL_GET_CONFIG, nullptr, 0, &cfg, &ret)) {
        wprintf(L"GET_CONFIG failed: %lu\n", GetLastError());
        return;
    }
    wprintf(L"config: target='%ls' pid=%lu strip=%lu log=%lu scan_hb=%lu\n",
            cfg.TargetName, cfg.TargetPid, cfg.StripHandles, cfg.LogEvents, cfg.ScanOnHeartbeat);
}

static bool DoScan(VGKEMU_SCAN_RESULT *Out = nullptr)
{
    VGKEMU_SCAN_RESULT res{};
    DWORD ret = 0;
    BOOL ok = Ioctl(g_Ctl, VGKEMU_IOCTL_SCAN, nullptr, 0, &res, &ret);
    if (!ok) wprintf(L"SCAN failed: %lu\n", GetLastError());
    else wprintf(L"scan: pid=%lu modules=%lu suspicious=%lu vmread_handles=%lu flags=0x%lX detail='%ls'\n",
                 res.TargetPid, res.Modules, res.SuspiciousModules, res.HandlesWithVmRead, res.Flags, res.Detail);
    if (Out) *Out = res;
    return ok != FALSE;
}

static void DoEvents(void)
{
    VGKEMU_EVENT_BATCH batch{};
    DWORD ret = 0;
    if (!Ioctl(g_Ctl, VGKEMU_IOCTL_GET_EVENTS, nullptr, 0, &batch, &ret)) {
        wprintf(L"GET_EVENTS failed: %lu\n", GetLastError());
        return;
    }
    wprintf(L"events: %lu (dropped %lu)\n", batch.Count, batch.Dropped);
    for (ULONG i = 0; i < batch.Count; i++) {
        const VGKEMU_EVENT &e = batch.Events[i];
        wprintf(L"  [%03lu] %-6ls pid=%lu info=0x%llX %ls\n", i, EventName(e.Type), e.Pid,
                (unsigned long long)e.Info, e.Name[0] ? e.Name : L"-");
    }
}

static void DoMods(ULONG Pid, ULONG Count)
{
    for (ULONG i = 0; i < Count; i++) {
        VGK_MODULE_REQ req{Pid, i};
        VGK_MODULE_INFO info{};
        DWORD ret = 0;
        if (!Ioctl(g_Vgk, VGK_IOCTL_GET_MODULE, &req, sizeof(req), &info, &ret)) break;
        wprintf(L"  [%02lu] 0x%016llX 0x%08lX %ls\n", i, (unsigned long long)info.Base, info.Size, info.Name);
    }
}

static void DoRead(ULONG Pid, ULONG64 Addr, ULONG Size)
{
    if (Size == 0 || Size > 0x10000) { wprintf(L"size 1..65536\n"); return; }
    std::vector<unsigned char> buf(Size);
    VGK_MEM_READ_REQ req{Pid, Size, Addr};
    DWORD ret = 0;
    if (!DeviceIoControl(g_Vgk, VGK_IOCTL_READ_MEM, &req, sizeof(req), buf.data(), Size, &ret, nullptr)) {
        wprintf(L"READ_MEM failed: %lu\n", GetLastError());
        return;
    }
    wprintf(L"read 0x%llX [%lu] -> %lu bytes\n", (unsigned long long)Addr, Size, ret);
    for (ULONG i = 0; i < ret; i += 16) {
        wprintf(L"  %04lX:", i);
        for (ULONG j = 0; j < 16 && i + j < ret; j++) wprintf(L" %02X", buf[i + j]);
        wprintf(L"\n");
    }
}

static int HexVal(wchar_t c)
{
    if (c >= L'0' && c <= L'9') return c - L'0';
    if (c >= L'a' && c <= L'f') return c - L'a' + 10;
    if (c >= L'A' && c <= L'F') return c - L'A' + 10;
    return -1;
}

static bool ParseHexBytes(const wchar_t *Hex, std::vector<uint8_t> &Out)
{
    int hi = -1;
    for (const wchar_t *p = Hex; *p; p++) {
        if (*p == L' ' || *p == L',' || *p == L'-') continue;
        int v = HexVal(*p);
        if (v < 0) return false;
        if (hi < 0) hi = v;
        else { Out.push_back((uint8_t)((hi << 4) | v)); hi = -1; }
    }
    return hi < 0 && !Out.empty();
}

static void DoWrite(ULONG Pid, ULONG64 Addr, const std::vector<uint8_t> &Data)
{
    size_t hdr = offsetof(VGK_MEM_WRITE_REQ, Data);
    std::vector<uint8_t> buf(hdr + Data.size());
    VGK_MEM_WRITE_REQ *req = (VGK_MEM_WRITE_REQ *)buf.data();
    req->Pid = Pid;
    req->Size = (ULONG)Data.size();
    req->Address = Addr;
    memcpy(req->Data, Data.data(), Data.size());
    DWORD ret = 0;
    if (!DeviceIoControl(g_Vgk, VGK_IOCTL_WRITE_MEM, buf.data(), (DWORD)buf.size(), nullptr, 0, &ret, nullptr))
        wprintf(L"WRITE_MEM failed: %lu\n", GetLastError());
    else
        wprintf(L"wrote %lu bytes at 0x%llX\n", ret, (unsigned long long)Addr);
}

static void DoStripTest(ULONG Pid)
{
    HANDLE h = OpenProcess(PROCESS_VM_READ, FALSE, Pid);
    if (!h) {
        wprintf(L"strip test: OpenProcess(pid=%lu, VM_READ) failed err=%lu\n", Pid, GetLastError());
        return;
    }
    unsigned char b = 0;
    SIZE_T rd = 0;
    BOOL ok = ReadProcessMemory(h, (LPCVOID)0, &b, 1, &rd);
    DWORD err = GetLastError();
    CloseHandle(h);
    if (!ok && err == ERROR_ACCESS_DENIED)
        wprintf(L"strip test: pid=%lu OpenProcess ok but ReadProcessMemory err=5 -> strip ACTIVE\n", Pid);
    else
        wprintf(L"strip test: pid=%lu ReadProcessMemory ok=%d err=%lu -> strip NOT active (or caller is target)\n", Pid, ok, err);
}

int wmain(int argc, wchar_t **argv)
{
    g_Ctl = OpenDev(L"\\\\.\\vgkemu");
    g_Vgk = OpenDev(L"\\\\.\\vgk");
    if (g_Vgk == INVALID_HANDLE_VALUE || !VgkResponds(g_Vgk)) {
        // real Vanguard owns \\.\vgk and rejects our PING; use the emulator's fallback name
        if (g_Vgk != INVALID_HANDLE_VALUE) CloseHandle(g_Vgk);
        g_Vgk = OpenDev(L"\\\\.\\vgk_emu_dev");
    }
    if (g_Ctl == INVALID_HANDLE_VALUE && g_Vgk == INVALID_HANDLE_VALUE) {
        wprintf(L"open failed: vgkemu=%lu vgk=%lu (driver loaded? elevated?)\n", GetLastError(), GetLastError());
        return 1;
    }

    if (argc < 2) {
        wprintf(L"smoke run\n");
        if (g_Vgk != INVALID_HANDLE_VALUE) { DoPing(); DoVersion(); DoHeartbeat(1); }
        if (g_Ctl != INVALID_HANDLE_VALUE) {
            VGKEMU_SCAN_RESULT res{};
            if (DoScan(&res) && res.TargetPid) {
                wprintf(L"modules of pid %lu:\n", res.TargetPid);
                DoMods(res.TargetPid, 12);
                DoStripTest(res.TargetPid);
            }
            DoEvents();
        }
        return 0;
    }

    std::wstring cmd = argv[1];
    if (cmd == L"ping" && g_Vgk != INVALID_HANDLE_VALUE) DoPing();
    else if (cmd == L"ver" && g_Vgk != INVALID_HANDLE_VALUE) DoVersion();
    else if (cmd == L"hb" && g_Vgk != INVALID_HANDLE_VALUE) DoHeartbeat(argc > 2 ? _wtoi(argv[2]) : 1);
    else if (cmd == L"cfg" && g_Ctl != INVALID_HANDLE_VALUE) {
        if (argc < 3) { wprintf(L"cfg <targetName> [pid] [strip] [scan_hb]\n"); return 2; }
        DoConfig(argv[2], argc > 3 ? (ULONG)_wtoi(argv[3]) : 0, argc > 4 ? (ULONG)_wtoi(argv[4]) : 1,
                 argc > 5 ? (ULONG)_wtoi(argv[5]) : 1);
    }
    else if (cmd == L"scan" && g_Ctl != INVALID_HANDLE_VALUE) DoScan();
    else if (cmd == L"events" && g_Ctl != INVALID_HANDLE_VALUE) DoEvents();
    else if (cmd == L"clear" && g_Ctl != INVALID_HANDLE_VALUE) { IoctlVoid(g_Ctl, VGKEMU_IOCTL_CLEAR_EVENTS, nullptr, 0); wprintf(L"events cleared\n"); }
    else if (cmd == L"mods" && g_Vgk != INVALID_HANDLE_VALUE) {
        if (argc < 3) { wprintf(L"mods <pid> [count]\n"); return 2; }
        DoMods((ULONG)_wtoi(argv[2]), argc > 3 ? (ULONG)_wtoi(argv[3]) : 32);
    }
    else if (cmd == L"read" && g_Vgk != INVALID_HANDLE_VALUE) {
        if (argc < 5) { wprintf(L"read <pid> <hexaddr> <size>\n"); return 2; }
        DoRead((ULONG)_wtoi(argv[2]), wcstoull(argv[3], nullptr, 16), (ULONG)_wtoi(argv[4]));
    }
    else if (cmd == L"write" && g_Vgk != INVALID_HANDLE_VALUE) {
        if (argc < 5) { wprintf(L"write <pid> <hexaddr> <hexbytes>\n"); return 2; }
        std::vector<uint8_t> data;
        if (!ParseHexBytes(argv[4], data)) { wprintf(L"bad hex bytes\n"); return 2; }
        DoWrite((ULONG)_wtoi(argv[2]), wcstoull(argv[3], nullptr, 16), data);
    }
    else if (cmd == L"strip" && g_Ctl != INVALID_HANDLE_VALUE) {
        if (argc < 3) { wprintf(L"strip <pid>\n"); return 2; }
        DoStripTest((ULONG)_wtoi(argv[2]));
    }
    else { wprintf(L"unknown cmd or missing device: %ls\n", cmd.c_str()); return 2; }

    if (g_Ctl != INVALID_HANDLE_VALUE) CloseHandle(g_Ctl);
    if (g_Vgk != INVALID_HANDLE_VALUE) CloseHandle(g_Vgk);
    return 0;
}
