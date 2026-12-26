// C++17 | vgkesp.cpp | Win10/11 x64 console + layered overlay | external ESP for vgk_emu.sys
// Reads entity list + view matrix over emulated \\.\vgk READ_MEM, projects to screen, draws click-through overlay.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <cwchar>
#include <cmath>
#include <string>
#include <vector>
#include <algorithm>
#include "vgk_emu.h"

struct EspConfig {
    std::wstring target;
    uint32_t pid = 0;
    std::wstring device = L"\\\\.\\vgk";
    uint32_t maxEntities = 64;
    uint64_t entityListAddr = 0;
    std::wstring entityListModule;
    uint64_t entityListRva = 0;
    uint32_t entityStride = 8;
    bool entityPtr = true;
    uint32_t posOffset = 0;
    uint32_t healthOffset = 0;
    int healthMax = 100;
    float worldHeight = 72.0f;
    float boxWidthRatio = 0.55f;
    float scale = 1.0f;
    uint64_t viewMatrixAddr = 0;
    std::wstring viewMatrixModule;
    uint64_t viewMatrixRva = 0;
    bool matrixCol = false;
    bool showText = true;
    bool showHealth = true;
    uint32_t boxColor = 0x00E060;
    uint32_t healthColor = 0x30D040;
    uint32_t textColor = 0xF0F0F0;
    uint32_t bgColor = 0x101010;
    int boxThickness = 2;
    int fps = 60;
};

// ---------- string / config helpers ----------

static std::wstring TrimW(const std::wstring &s)
{
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'\r' || s[a] == L'\n')) a++;
    while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == L'\r' || s[b - 1] == L'\n')) b--;
    return s.substr(a, b - a);
}

static std::wstring LowerW(std::wstring s)
{
    for (auto &c : s) if (c >= L'A' && c <= L'Z') c = (wchar_t)(c + 32);
    return s;
}

static bool EqNoCase(const wchar_t *a, const wchar_t *b)
{
    return CompareStringOrdinal(a, -1, b, -1, TRUE) == CSTR_EQUAL;
}

static bool ParseU64(const std::wstring &s, uint64_t &out)
{
    if (s.empty()) return false;
    wchar_t *end = nullptr;
    unsigned long long v = wcstoull(s.c_str(), &end, 0);
    if (end == s.c_str() || (end && *end != 0)) return false;
    out = (uint64_t)v;
    return true;
}

static bool ParseBool(const std::wstring &s)
{
    std::wstring l = LowerW(s);
    return l == L"1" || l == L"true" || l == L"yes" || l == L"on";
}

static bool ParseColor(const std::wstring &s, uint32_t &out)
{
    std::wstring t = s;
    if (t.size() > 2 && t[0] == L'0' && (t[1] == L'x' || t[1] == L'X')) t = t.substr(2);
    if (!t.empty() && t[0] == L'#') t = t.substr(1);
    if (t.empty()) return false;
    wchar_t *end = nullptr;
    unsigned long v = wcstoul(t.c_str(), &end, 16);
    if (end == t.c_str()) return false;
    out = (uint32_t)(v & 0xFFFFFFu);
    return true;
}

static bool LoadConfig(const std::wstring &path, EspConfig &cfg)
{
    FILE *f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"r") != 0 || !f) return false;
    wchar_t line[1024];
    while (fgetws(line, 1024, f)) {
        std::wstring s = line;
        size_t cut = s.find_first_of(L"#;");
        if (cut != std::wstring::npos) s = s.substr(0, cut);
        size_t eq = s.find(L'=');
        if (eq == std::wstring::npos) continue;
        std::wstring k = LowerW(TrimW(s.substr(0, eq)));
        std::wstring v = TrimW(s.substr(eq + 1));
        if (k.empty() || v.empty()) continue;
        uint64_t n = 0;
        if (k == L"target") cfg.target = v;
        else if (k == L"pid") { if (ParseU64(v, n)) cfg.pid = (uint32_t)n; }
        else if (k == L"device") cfg.device = v;
        else if (k == L"max_entities") { if (ParseU64(v, n)) cfg.maxEntities = (uint32_t)std::clamp<uint64_t>(n, 1, 512); }
        else if (k == L"entity_list_addr") { if (ParseU64(v, n)) cfg.entityListAddr = n; }
        else if (k == L"entity_list_module") cfg.entityListModule = v;
        else if (k == L"entity_list_rva") { if (ParseU64(v, n)) cfg.entityListRva = n; }
        else if (k == L"entity_ptr") cfg.entityPtr = ParseBool(v);
        else if (k == L"entity_stride") { if (ParseU64(v, n)) cfg.entityStride = (uint32_t)std::clamp<uint64_t>(n, 8, 256); }
        else if (k == L"pos_offset") { if (ParseU64(v, n)) cfg.posOffset = (uint32_t)n; }
        else if (k == L"health_offset") { if (ParseU64(v, n)) cfg.healthOffset = (uint32_t)n; }
        else if (k == L"health_max") { if (ParseU64(v, n)) cfg.healthMax = (int)std::clamp<uint64_t>(n, 1, 100000); }
        else if (k == L"world_height") cfg.worldHeight = (float)_wtof(v.c_str());
        else if (k == L"box_width_ratio") cfg.boxWidthRatio = (float)_wtof(v.c_str());
        else if (k == L"scale") cfg.scale = (float)_wtof(v.c_str());
        else if (k == L"view_matrix_addr") { if (ParseU64(v, n)) cfg.viewMatrixAddr = n; }
        else if (k == L"view_matrix_module") cfg.viewMatrixModule = v;
        else if (k == L"view_matrix_rva") { if (ParseU64(v, n)) cfg.viewMatrixRva = n; }
        else if (k == L"matrix_layout") cfg.matrixCol = (LowerW(v) == L"col");
        else if (k == L"show_text") cfg.showText = ParseBool(v);
        else if (k == L"show_health") cfg.showHealth = ParseBool(v);
        else if (k == L"box_color") ParseColor(v, cfg.boxColor);
        else if (k == L"health_color") ParseColor(v, cfg.healthColor);
        else if (k == L"text_color") ParseColor(v, cfg.textColor);
        else if (k == L"bg_color") ParseColor(v, cfg.bgColor);
        else if (k == L"box_thickness") { if (ParseU64(v, n)) cfg.boxThickness = (int)std::clamp<uint64_t>(n, 1, 8); }
        else if (k == L"fps") { if (ParseU64(v, n)) cfg.fps = (int)std::clamp<uint64_t>(n, 10, 240); }
    }
    fclose(f);
    return true;
}

static bool ConfigHasAddresses(const EspConfig &cfg)
{
    bool ent = !cfg.entityListModule.empty() || cfg.entityListAddr != 0;
    bool vm = !cfg.viewMatrixModule.empty() || cfg.viewMatrixAddr != 0;
    bool who = cfg.pid != 0 || !cfg.target.empty();
    return ent && vm && who;
}

// ---------- emulated vgk device / memory reads ----------

static bool VgkPing(HANDLE h)
{
    ULONG magic = 0;
    DWORD ret = 0;
    return DeviceIoControl(h, VGK_IOCTL_PING, nullptr, 0, &magic, sizeof(magic), &ret, nullptr) && magic == 0x56474B31;
}

static HANDLE OpenEmulatedVgk(const std::wstring &preferred)
{
    std::vector<std::wstring> cands;
    if (!preferred.empty()) cands.push_back(preferred);
    if (preferred != L"\\\\.\\vgk") cands.push_back(L"\\\\.\\vgk");
    cands.push_back(L"\\\\.\\vgk_emu_dev");
    for (const auto &p : cands) {
        HANDLE h = CreateFileW(p.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        if (VgkPing(h)) return h;
        CloseHandle(h);
    }
    return INVALID_HANDLE_VALUE;
}

static bool ReadMem(HANDLE dev, uint32_t pid, uint64_t addr, void *out, uint32_t size)
{
    if (!size || size > 0x10000) return false;
    VGK_MEM_READ_REQ req{pid, size, addr};
    DWORD ret = 0;
    if (!DeviceIoControl(dev, VGK_IOCTL_READ_MEM, &req, (DWORD)sizeof(req), out, size, &ret, nullptr)) return false;
    return ret == size;
}

// ---------- process / module lookup ----------

static uint32_t FindPidByName(const std::wstring &name)
{
    if (name.empty()) return 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    uint32_t pid = 0;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (EqNoCase(pe.szExeFile, name.c_str())) { pid = pe.th32ProcessID; break; }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return pid;
}

static uint64_t FindModuleBase(uint32_t pid, const std::wstring &module)
{
    if (!pid || module.empty()) return 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    MODULEENTRY32W me{};
    me.dwSize = sizeof(me);
    uint64_t base = 0;
    if (Module32FirstW(snap, &me)) {
        do {
            if (EqNoCase(me.szModule, module.c_str())) { base = (uint64_t)(uintptr_t)me.modBaseAddr; break; }
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
    return base;
}

static bool ProcessAlive(uint32_t pid)
{
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    DWORD code = 0;
    bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    CloseHandle(h);
    return alive;
}

static bool ResolveAddresses(const EspConfig &cfg, uint32_t &pid, uint64_t &entityList, uint64_t &viewMatrix)
{
    if (pid == 0) {
        pid = cfg.pid ? cfg.pid : FindPidByName(cfg.target);
        if (pid == 0) return false;
    }
    entityList = 0;
    viewMatrix = 0;
    if (!cfg.entityListModule.empty()) {
        uint64_t base = FindModuleBase(pid, cfg.entityListModule);
        if (!base) return false;
        entityList = base + cfg.entityListRva;
    } else {
        entityList = cfg.entityListAddr;
    }
    if (!cfg.viewMatrixModule.empty()) {
        uint64_t base = FindModuleBase(pid, cfg.viewMatrixModule);
        if (!base) return false;
        viewMatrix = base + cfg.viewMatrixRva;
    } else {
        viewMatrix = cfg.viewMatrixAddr;
    }
    return entityList != 0 && viewMatrix != 0;
}

// ---------- projection ----------

static bool WorldToScreen(const float m[16], float px, float py, float pz, bool col, int w, int h, float &sx, float &sy)
{
    float cx, cy, cw;
    if (!col) {
        cx = px * m[0] + py * m[4] + pz * m[8] + m[12];
        cy = px * m[1] + py * m[5] + pz * m[9] + m[13];
        cw = px * m[3] + py * m[7] + pz * m[11] + m[15];
    } else {
        cx = px * m[0] + py * m[1] + pz * m[2] + m[3];
        cy = px * m[4] + py * m[5] + pz * m[6] + m[7];
        cw = px * m[12] + py * m[13] + pz * m[14] + m[15];
    }
    if (!(cw > 0.01f)) return false;
    sx = (cx / cw * 0.5f + 0.5f) * (float)w;
    sy = (0.5f - cy / cw * 0.5f) * (float)h;
    return true;
}

struct EspBox {
    float left, top, right, bottom;
    int hp;
    int hpMax;
    bool hasHealth;
};

static bool MakeBox(const float m[16], const EspConfig &cfg, const float pos[3], int hp, int hpMax,
                    bool hasHealth, int w, int h, EspBox &out)
{
    float fx, fy, hx, hy;
    float headY = pos[1] + cfg.worldHeight;
    if (!WorldToScreen(m, pos[0], pos[1], pos[2], cfg.matrixCol, w, h, fx, fy)) return false;
    if (!WorldToScreen(m, pos[0], headY, pos[2], cfg.matrixCol, w, h, hx, hy)) return false;
    float bh = (fy - hy) * cfg.scale;
    if (!(bh >= 4.0f)) return false;
    float bw = bh * cfg.boxWidthRatio;
    out.left = fx - bw * 0.5f;
    out.right = fx + bw * 0.5f;
    out.top = fy - bh;
    out.bottom = fy;
    out.hp = hp;
    out.hpMax = hpMax;
    out.hasHealth = hasHealth;
    if (out.right < 0 || out.left > (float)w || out.bottom < 0 || out.top > (float)h) return false;
    return true;
}

// ---------- layered overlay ----------

static inline uint32_t Px(uint32_t rgb)
{
    return 0xFF000000u | ((rgb & 0xFFu) << 16) | (rgb & 0xFF00u) | ((rgb >> 16) & 0xFFu);
}

static LRESULT CALLBACK EspWndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(h, m, w, l);
}

struct Overlay {
    HWND hwnd = nullptr;
    HDC memDC = nullptr;
    HBITMAP dib = nullptr;
    HGDIOBJ oldBmp = nullptr;
    uint32_t *bits = nullptr;
    int x = 0, y = 0, w = 0, h = 0;
    HFONT font = nullptr;
    bool quit = false;

    bool Create()
    {
        HINSTANCE hInst = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = EspWndProc;
        wc.hInstance = hInst;
        wc.lpszClassName = L"vgkesp_overlay";
        RegisterClassExW(&wc);
        x = GetSystemMetrics(SM_XVIRTUALSCREEN);
        y = GetSystemMetrics(SM_YVIRTUALSCREEN);
        w = GetSystemMetrics(SM_CXVIRTUALSCREEN);
        h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        if (w <= 0 || h <= 0) return false;
        hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                               L"vgkesp_overlay", L"vgkesp", WS_POPUP, x, y, w, h,
                               nullptr, nullptr, hInst, nullptr);
        if (!hwnd) return false;
        HDC screen = GetDC(nullptr);
        memDC = CreateCompatibleDC(screen);
        ReleaseDC(nullptr, screen);
        if (!memDC) return false;
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        void *p = nullptr;
        dib = CreateDIBSection(memDC, &bmi, DIB_RGB_COLORS, &p, nullptr, 0);
        if (!dib || !p) return false;
        oldBmp = SelectObject(memDC, dib);
        bits = (uint32_t *)p;
        font = CreateFontW(-15, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Consolas");
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        SetWindowPos(hwnd, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        return true;
    }

    void Destroy()
    {
        if (font) { DeleteObject(font); font = nullptr; }
        if (memDC) {
            if (oldBmp) SelectObject(memDC, oldBmp);
            DeleteDC(memDC);
            memDC = nullptr;
        }
        if (dib) { DeleteObject(dib); dib = nullptr; }
        if (hwnd) { DestroyWindow(hwnd); hwnd = nullptr; }
        bits = nullptr;
    }

    void Pump()
    {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) quit = true;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if ((GetAsyncKeyState(VK_ESCAPE) & 0x8000) || (GetAsyncKeyState(VK_END) & 0x8000)) quit = true;
    }

    void Clear()
    {
        if (bits) memset(bits, 0, (size_t)w * (size_t)h * 4);
    }

    void FillPx(int l, int t, int r, int b, uint32_t rgb)
    {
        if (!bits) return;
        l = std::max(l, 0);
        t = std::max(t, 0);
        r = std::min(r, w);
        b = std::min(b, h);
        if (r <= l || b <= t) return;
        uint32_t c = Px(rgb);
        for (int yy = t; yy < b; yy++) {
            uint32_t *row = bits + (size_t)yy * (size_t)w;
            for (int xx = l; xx < r; xx++) row[xx] = c;
        }
    }

    // GDI text leaves alpha=0 in the DIB; Flush() promotes any non-zero RGB pixel to opaque.
    void TextPx(int cx, int top, uint32_t rgb, const std::wstring &s, bool center)
    {
        if (!font || !memDC || s.empty()) return;
        HGDIOBJ old = SelectObject(memDC, font);
        SetBkMode(memDC, TRANSPARENT);
        SIZE sz{0, 0};
        GetTextExtentPoint32W(memDC, s.c_str(), (int)s.size(), &sz);
        int tx = center ? cx - sz.cx / 2 : cx;
        SetTextColor(memDC, RGB(0x10, 0x10, 0x10));
        TextOutW(memDC, tx + 1, top + 1, s.c_str(), (int)s.size());
        SetTextColor(memDC, RGB((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF));
        TextOutW(memDC, tx, top, s.c_str(), (int)s.size());
        SelectObject(memDC, old);
    }

    void Flush()
    {
        if (!hwnd || !memDC || !bits) return;
        GdiFlush();
        size_t n = (size_t)w * (size_t)h;
        for (size_t i = 0; i < n; i++) {
            uint32_t p = bits[i];
            if (p & 0x00FFFFFFu) bits[i] = p | 0xFF000000u;
        }
        POINT src{0, 0};
        POINT dst{x, y};
        SIZE sz{w, h};
        BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        UpdateLayeredWindow(hwnd, nullptr, &dst, &sz, memDC, &src, 0, &bf, ULW_ALPHA);
    }
};

// ---------- drawing ----------

static void DrawEspBox(Overlay &ov, const EspBox &b, const EspConfig &cfg)
{
    int l = (int)lroundf(b.left), t = (int)lroundf(b.top);
    int r = (int)lroundf(b.right), bt = (int)lroundf(b.bottom);
    int th = std::max(1, cfg.boxThickness);

    auto edges = [&](int extra, uint32_t col) {
        int x1 = l - extra, y1 = t - extra, x2 = r + extra, y2 = bt + extra, ww = th + extra;
        ov.FillPx(x1, y1, x2, y1 + ww, col);
        ov.FillPx(x1, y2 - ww, x2, y2, col);
        ov.FillPx(x1, y1, x1 + ww, y2, col);
        ov.FillPx(x2 - ww, y1, x2, y2, col);
    };
    edges(1, cfg.bgColor);
    edges(0, cfg.boxColor);

    if (b.hasHealth && cfg.showHealth && b.hpMax > 0) {
        float frac = std::clamp((float)b.hp / (float)b.hpMax, 0.0f, 1.0f);
        int bw = std::max(3, th + 1);
        int bx = l - bw - 3;
        int bh = bt - t;
        int fill = (int)lroundf((float)bh * frac);
        ov.FillPx(bx - 1, t - 1, bx + bw + 1, bt + 1, cfg.bgColor);
        ov.FillPx(bx, t + (bh - fill), bx + bw, bt, cfg.healthColor);
    }

    if (cfg.showText) {
        wchar_t buf[64];
        if (b.hasHealth) {
            swprintf_s(buf, (size_t)64, L"HP %d", b.hp);
            ov.TextPx((l + r) / 2, t - 18, cfg.textColor, buf, true);
        }
    }
}

struct FrameClock {
    LARGE_INTEGER freq{}, start{}, prev{};
    double per = 1.0 / 60.0;

    void Init(int fps)
    {
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&start);
        prev = start;
        per = 1.0 / (double)(fps > 0 ? fps : 60);
    }

    double Elapsed() const
    {
        LARGE_INTEGER n;
        QueryPerformanceCounter(&n);
        return (double)(n.QuadPart - start.QuadPart) / (double)freq.QuadPart;
    }

    bool Due()
    {
        LARGE_INTEGER n;
        QueryPerformanceCounter(&n);
        double since = (double)(n.QuadPart - prev.QuadPart) / (double)freq.QuadPart;
        if (since < per) return false;
        prev = n;
        return true;
    }
};

// ---------- entity gathering ----------

static std::vector<EspBox> GatherBoxes(HANDLE dev, uint32_t pid, uint64_t entList, uint64_t viewMatrix,
                                       const EspConfig &cfg, int w, int h)
{
    std::vector<EspBox> boxes;
    float m[16];
    if (!ReadMem(dev, pid, viewMatrix, m, sizeof(m))) return boxes;

    uint32_t count = std::min<uint32_t>(cfg.maxEntities, 0x10000u / cfg.entityStride);
    if (count == 0) return boxes;
    std::vector<uint8_t> list((size_t)count * cfg.entityStride);
    if (!ReadMem(dev, pid, entList, list.data(), (uint32_t)list.size())) return boxes;

    for (uint32_t i = 0; i < count; i++) {
        uint64_t ent;
        if (cfg.entityPtr) {
            memcpy(&ent, list.data() + (size_t)i * cfg.entityStride, 8);
        } else {
            ent = entList + (uint64_t)i * cfg.entityStride;
        }
        if (!ent) continue;
        float pos[3];
        if (!ReadMem(dev, pid, ent + cfg.posOffset, pos, sizeof(pos))) continue;
        int hp = cfg.healthMax;
        bool hasHealth = cfg.healthOffset != 0;
        if (hasHealth) {
            if (!ReadMem(dev, pid, ent + cfg.healthOffset, &hp, sizeof(hp))) continue;
            if (hp <= 0) continue;
            if (hp > cfg.healthMax) hp = cfg.healthMax;
        }
        EspBox box;
        if (MakeBox(m, cfg, pos, hp, cfg.healthMax, hasHealth, w, h, box)) boxes.push_back(box);
    }
    return boxes;
}

// ---------- demo mode (no driver, same projection + draw path) ----------

static std::vector<EspBox> BuildDemoBoxes(float t, const EspConfig &cfg, int w, int h)
{
    std::vector<EspBox> boxes;
    const float kPi = 3.14159265f;
    float aspect = (float)w / (float)h;
    float f = 1.0f / tanf(60.0f * 0.5f * kPi / 180.0f); // fovY 60 deg
    float m[16] = {};
    m[0] = f / aspect; // clip.x = x * m[0]
    m[5] = f;          // clip.y = y * m[5]
    m[11] = 1.0f;      // clip.w = z
    EspConfig dc = cfg;
    dc.matrixCol = false;
    dc.worldHeight = 0.85f;
    dc.boxWidthRatio = 0.45f;
    for (int i = 0; i < 6; i++) {
        float a = t * (0.5f + 0.06f * i) + i * 1.05f;
        float x = (1.7f + 0.12f * i) * sinf(a);
        float z = 4.2f + i * 0.7f + 1.2f * sinf(t * 0.35f + i);
        float yFeet = -0.9f + 0.12f * i;
        float pos[3] = {x, yFeet, z};
        int hp = (int)(cfg.healthMax * (0.35f + 0.65f * fabsf(sinf(t * 0.8f + i * 1.3f))));
        if (hp < 1) hp = 1;
        EspBox box;
        if (MakeBox(m, dc, pos, hp, cfg.healthMax, true, w, h, box)) boxes.push_back(box);
    }
    return boxes;
}

static int RunDemo(const EspConfig &cfg, double seconds)
{
    Overlay ov;
    if (!ov.Create()) {
        wprintf(L"overlay create failed err=%lu\n", GetLastError());
        return 1;
    }
    wprintf(L"vgkesp demo: %dx%d at (%d,%d); ESC or END to quit\n", ov.w, ov.h, ov.x, ov.y);
    FrameClock clk;
    clk.Init(cfg.fps);
    while (!ov.quit) {
        if (!clk.Due()) { Sleep(1); ov.Pump(); continue; }
        double elapsed = clk.Elapsed();
        if (seconds > 0 && elapsed >= seconds) break;
        ov.Pump();
        ov.Clear();
        auto boxes = BuildDemoBoxes((float)elapsed, cfg, ov.w, ov.h);
        for (const auto &b : boxes) DrawEspBox(ov, b, cfg);
        ov.Flush();
    }
    ov.Destroy();
    return 0;
}

// ---------- probe mode (one-shot read + projection dump, no overlay) ----------

static int RunProbe(const EspConfig &cfg)
{
    HANDLE dev = OpenEmulatedVgk(cfg.device);
    if (dev == INVALID_HANDLE_VALUE) {
        wprintf(L"probe: open emulated vgk failed (loopback driver loaded? elevated?)\n");
        return 1;
    }
    VGK_VERSION_INFO ver{};
    DWORD ret = 0;
    if (DeviceIoControl(dev, VGK_IOCTL_VERSION, nullptr, 0, &ver, sizeof(ver), &ret, nullptr))
        wprintf(L"probe: device ok, emulated vgk version %lu.%lu.%lu\n", ver.Major, ver.Minor, ver.Build);

    uint32_t pid = 0;
    uint64_t entList = 0, viewM = 0;
    bool ok = false;
    for (int i = 0; i < 20 && !ok; i++) {
        ok = ResolveAddresses(cfg, pid, entList, viewM);
        if (!ok) Sleep(150);
    }
    if (!ok) {
        wprintf(L"probe: target not running or module/address unresolved (pid=%lu)\n", pid);
        CloseHandle(dev);
        return 1;
    }
    wprintf(L"probe: pid=%lu entity_list=0x%llX view_matrix=0x%llX\n", pid,
            (unsigned long long)entList, (unsigned long long)viewM);
    float m[16];
    if (!ReadMem(dev, pid, viewM, m, sizeof(m))) {
        wprintf(L"probe: view matrix read failed err=%lu\n", GetLastError());
        CloseHandle(dev);
        return 1;
    }
    wprintf(L"probe: matrix[0..3]= %.4f %.4f %.4f %.4f  [12..15]= %.4f %.4f %.4f %.4f\n",
            m[0], m[1], m[2], m[3], m[12], m[13], m[14], m[15]);
    auto boxes = GatherBoxes(dev, pid, entList, viewM, cfg,
                             GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN));
    wprintf(L"probe: %zu boxes on screen\n", boxes.size());
    for (size_t i = 0; i < boxes.size(); i++) {
        wprintf(L"  [%02zu] x=%.0f..%.0f y=%.0f..%.0f hp=%d\n", i,
                boxes[i].left, boxes[i].right, boxes[i].top, boxes[i].bottom, boxes[i].hp);
    }
    CloseHandle(dev);
    return 0;
}

// ---------- target mode (driver reads + overlay) ----------

static int RunTarget(const EspConfig &cfg, double seconds)
{
    HANDLE dev = OpenEmulatedVgk(cfg.device);
    if (dev == INVALID_HANDLE_VALUE) {
        wprintf(L"open emulated vgk failed: load vgk_emu.sys first (driver loaded? elevated?)\n");
        return 1;
    }
    Overlay ov;
    if (!ov.Create()) {
        wprintf(L"overlay create failed err=%lu\n", GetLastError());
        CloseHandle(dev);
        return 1;
    }
    wprintf(L"vgkesp: overlay %dx%d at (%d,%d); ESC or END to quit\n", ov.w, ov.h, ov.x, ov.y);
    uint32_t pid = 0;
    uint64_t entList = 0, viewM = 0;
    bool resolved = false, waitingMsg = false;
    FrameClock clk;
    clk.Init(cfg.fps);
    while (!ov.quit) {
        if (resolved && !ProcessAlive(pid)) {
            resolved = false;
            waitingMsg = false;
            wprintf(L"target pid=%lu exited; waiting...\n", pid);
            pid = 0;
        }
        if (!resolved) {
            uint32_t tryPid = pid;
            if (ResolveAddresses(cfg, tryPid, entList, viewM)) {
                pid = tryPid;
                resolved = true;
                waitingMsg = false;
                wprintf(L"attached: pid=%lu entity_list=0x%llX view_matrix=0x%llX\n", pid,
                        (unsigned long long)entList, (unsigned long long)viewM);
            } else if (!waitingMsg) {
                waitingMsg = true;
                wprintf(L"waiting for target %ls...\n", cfg.target.empty() ? L"(pid)" : cfg.target.c_str());
            }
        }
        if (!clk.Due()) { Sleep(1); ov.Pump(); continue; }
        double elapsed = clk.Elapsed();
        if (seconds > 0 && elapsed >= seconds) break;
        ov.Pump();
        ov.Clear();
        if (resolved) {
            auto boxes = GatherBoxes(dev, pid, entList, viewM, cfg, ov.w, ov.h);
            for (const auto &b : boxes) DrawEspBox(ov, b, cfg);
        }
        ov.Flush();
    }
    ov.Destroy();
    CloseHandle(dev);
    return 0;
}

// ---------- entry ----------

static void SetDpiAware()
{
    typedef BOOL(WINAPI * SetDpiCtxFn)(HANDLE);
    HMODULE u = GetModuleHandleW(L"user32.dll");
    SetDpiCtxFn fn = u ? (SetDpiCtxFn)GetProcAddress(u, "SetProcessDpiAwarenessContext") : nullptr;
    if (fn) fn((HANDLE)(INT_PTR)-4); // PER_MONITOR_AWARE_V2
    else SetProcessDPIAware();
}

static void PrintUsage()
{
    wprintf(L"vgkesp - external ESP over emulated \\\\.\\vgk\n"
            L"  vgkesp.exe --demo [--seconds N]            synthetic entities, no driver needed\n"
            L"  vgkesp.exe --probe [--config file.ini]     one-shot memory read + projection dump\n"
            L"  vgkesp.exe [--config file.ini] [--seconds N]  target mode (default vgkesp.ini)\n"
            L"  ESC or END quits the overlay\n");
}

int wmain(int argc, wchar_t **argv)
{
    SetDpiAware();
    EspConfig cfg;
    std::wstring cfgPath = L"vgkesp.ini";
    bool demo = false, probe = false;
    double seconds = 0;
    for (int i = 1; i < argc; i++) {
        std::wstring a = argv[i];
        if (a == L"--demo") demo = true;
        else if (a == L"--probe") probe = true;
        else if (a == L"--config" && i + 1 < argc) cfgPath = argv[++i];
        else if (a == L"--seconds" && i + 1 < argc) seconds = _wtof(argv[++i]);
        else if (a == L"--help" || a == L"-h") { PrintUsage(); return 0; }
        else { wprintf(L"unknown arg: %ls\n", a.c_str()); PrintUsage(); return 2; }
    }
    if (demo) return RunDemo(cfg, seconds);
    if (!LoadConfig(cfgPath, cfg)) {
        wprintf(L"config not found: %ls (copy vgkesp.example.ini to vgkesp.ini or pass --config)\n", cfgPath.c_str());
        return 2;
    }
    if (!ConfigHasAddresses(cfg)) {
        wprintf(L"config incomplete: need target/pid, entity list address, view matrix address (see vgkesp.example.ini)\n");
        return 2;
    }
    if (probe) return RunProbe(cfg);
    return RunTarget(cfg, seconds);
}
