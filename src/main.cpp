// venice - externo FiveM. Sem injecao. x64.
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dwmapi.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <cstdio>
#include <cfloat>
#include <cmath>
#include <vector>
#include <chrono>
#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dwmapi.lib")

// ============================ MEMORIA ============================
struct Mem {
    HANDLE proc = nullptr;
    uintptr_t base = 0;
    size_t baseSize = 0;

    template <typename T> T rd(uintptr_t a) {
        T o{};
        if (proc) ReadProcessMemory(proc, (void*)a, &o, sizeof(T), nullptr);
        return o;
    }
    bool rd_buf(uintptr_t a, void* b, size_t n) {
        return proc && ReadProcessMemory(proc, (void*)a, b, n, nullptr);
    }
    template <typename T> void wr(uintptr_t a, const T& v) {
        if (proc) WriteProcessMemory(proc, (void*)a, &v, sizeof(T), nullptr);
    }
    uintptr_t scan(const char* sig, const char* mask) {
        if (!proc || !baseSize) return 0;
        std::vector<uint8_t> buf(baseSize);
        if (!rd_buf(base, buf.data(), baseSize)) return 0;
        size_t ml = strlen(mask);
        for (size_t i = 0; i + ml < baseSize; ++i) {
            bool ok = true;
            for (size_t j = 0; j < ml; ++j)
                if (mask[j] == 'x' && buf[i + j] != (uint8_t)sig[j]) { ok = false; break; }
            if (ok) return base + i;
        }
        return 0;
    }
    uintptr_t ptrSlot(const char* sig, const char* mask, int dOff, int len, uintptr_t fb) {
        uintptr_t hit = scan(sig, mask);
        if (hit) {
            int32_t d = rd<int32_t>(hit + dOff);
            return hit + len + d;
        }
        return base + fb;
    }
};
static Mem g_mem;

static bool attach() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{ sizeof(pe) };
    DWORD pid = 0;
    if (Process32FirstW(snap, &pe)) do {
        if (wcsstr(pe.szExeFile, L"_GTAProcess.exe")) { pid = pe.th32ProcessID; break; }
    } while (Process32NextW(snap, &pe));
    CloseHandle(snap);
    if (!pid) return false;

    g_mem.proc = OpenProcess(PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION |
                             PROCESS_QUERY_INFORMATION, FALSE, pid);
    if (!g_mem.proc) return false;

    HMODULE mods[1024]; DWORD need = 0;
    if (!EnumProcessModulesEx(g_mem.proc, mods, sizeof(mods), &need, LIST_MODULES_ALL)) return false;
    g_mem.base = (uintptr_t)mods[0];
    MODULEINFO mi{};
    if (!GetModuleInformation(g_mem.proc, (HMODULE)g_mem.base, &mi, sizeof(mi))) return false;
    g_mem.baseSize = mi.SizeOfImage;
    return true;
}

// ============================ OFFSETS ============================
namespace off {
    uintptr_t World = 0, Replay = 0, Viewport = 0;
    namespace ped {
        constexpr uintptr_t player_info = 0x10A8;
        constexpr uintptr_t health      = 0x280;
        constexpr uintptr_t armor       = 0x150C;
        constexpr uintptr_t navigation  = 0x30;
        constexpr uintptr_t bone_matrix = 0xFF8;  // 3751+ -> 0x12B8
        constexpr uintptr_t skel_o1     = 0x78;
        constexpr uintptr_t skel_stride = 0x40;
        constexpr uintptr_t skel_trans  = 0xC;
    }
    constexpr uintptr_t info_name = 0x100;
    constexpr uintptr_t nav_pos   = 0x50;
    constexpr uintptr_t ped_iface = 0x18;

    void init() {
        World = g_mem.rd<uintptr_t>(g_mem.ptrSlot(
            "\x48\x8B\x05\x00\x00\x00\x00\x48\x8B\x88\x00\x00\x00\x00\x48\x8B\x01",
            "xxx????xx????xxx", 3, 7, 0x25D7108));
        Replay = g_mem.rd<uintptr_t>(g_mem.ptrSlot(
            "\x48\x8B\x0D\x00\x00\x00\x00\x48\x8B\x01\x48\x8B\x58",
            "xxx????xxxxx", 3, 7, 0x1F9A9D8));
        Viewport = g_mem.rd<uintptr_t>(g_mem.ptrSlot(
            "\x48\x8B\x05\x00\x00\x00\x00\x48\x8B\x48\x20",
            "xxx????xxxx", 3, 7, 0x20431C0));
    }
}

// ============================ SDK ============================
struct Vec3 { float x, y, z; };
struct Vec2 { float x, y; };
struct Matrix { float m[16]; };

static bool valid(uintptr_t p) { return p > 0x10000 && p < 0x7FFFFFFFFFFF; }

static Vec2 w2s(const Matrix& vm, const Vec3& p, int w, int h) {
    float cx = vm.m[0]*p.x + vm.m[4]*p.y + vm.m[8]*p.z  + vm.m[12];
    float cy = vm.m[1]*p.x + vm.m[5]*p.y + vm.m[9]*p.z  + vm.m[13];
    float cw = vm.m[3]*p.x + vm.m[7]*p.y + vm.m[11]*p.z + vm.m[15];
    if (cw < 0.001f) return { -1.f, -1.f };
    float x = cx / cw, y = cy / cw;
    return { (w * 0.5f) * (1.f + x), (h * 0.5f) * (1.f - y) };
}

static uintptr_t localPed() { return g_mem.rd<uintptr_t>(off::World + 0x8); }

static Vec3 pedPos(uintptr_t ped) {
    uintptr_t n = g_mem.rd<uintptr_t>(ped + off::ped::navigation);
    if (!valid(n)) return {};
    return g_mem.rd<Vec3>(n + off::nav_pos);
}

static Vec3 bonePos(uintptr_t ped, int b) {
    uintptr_t f = g_mem.rd<uintptr_t>(ped + off::ped::bone_matrix);
    if (!valid(f)) return {};
    uintptr_t s = g_mem.rd<uintptr_t>(f + off::ped::skel_o1);
    if (!valid(s)) return {};
    return g_mem.rd<Vec3>(s + b * off::ped::skel_stride + off::ped::skel_trans);
}

static Matrix readVM() {
    Matrix m{};
    if (valid(off::Viewport)) g_mem.rd_buf(off::Viewport + 0x250, &m, sizeof(m));
    return m;
}

enum Bone {
    ROOT=0, PELVIS=1, L_THIGH=2, L_CALF=3, L_FOOT=4, R_THIGH=5, R_CALF=6, R_FOOT=7,
    SPINE3=12, NECK=13, HEAD=14, L_CLAV=15, L_UPPER=16, L_FORE=17, L_HAND=18,
    R_CLAV=19, R_UPPER=20, R_FORE=21, R_HAND=22
};

// ============================ CONFIG ============================
struct EspCfg {
    bool on = true, skeleton = true, lines = true, names = false;
    bool hat = true, health = true, rainbow = true;
    float thick = 1.2f, hatOffset = 30.f, maxDist = 400.f;
    ImU32 colSkel = IM_COL32(0,255,220,255);
    ImU32 colLine = IM_COL32(0,255,220,170);
    ImU32 colHat  = IM_COL32(255,0,200,255);
};
struct AimCfg {
    bool on = true, drawFov = true;
    float fov = 90.f, smooth = 5.f, maxDist = 300.f;
    int key = VK_XBUTTON2, bone = HEAD;
    ImU32 colFov = IM_COL32(255,255,255,90);
};

static EspCfg espCfg;
static AimCfg aimCfg;
static bool g_god = false, g_stam = false, g_aimLock = false;

static ImU32 rainbow(ImU32 a) {
    using namespace std::chrono;
    float t = duration<float>(steady_clock::now().time_since_epoch()).count();
    float r, g, b;
    ImGui::ColorConvertHSVtoRGB(fmodf(t * 0.25f, 1.f), 1.f, 1.f, r, g, b);
    return IM_COL32((int)(r*255), (int)(g*255), (int)(b*255), a & 0xFF);
}

// ============================ ESP ============================
static void esp_tick(ImDrawList* dl, const Matrix& vm, int w, int h) {
    EspCfg& c = espCfg;
    if (!c.on || !valid(off::Replay)) return;
    uintptr_t pi = g_mem.rd<uintptr_t>(off::Replay + off::ped_iface);
    if (!valid(pi)) return;

    uintptr_t self = localPed();
    Vec3 sp = pedPos(self);

    for (int i = 0; i < 256; ++i) {
        uintptr_t ped = g_mem.rd<uintptr_t>(pi + 8 + i * 0x10);
        if (!valid(ped) || ped == self) continue;

        Vec3 pos = pedPos(ped);
        if (!pos.x && !pos.y) continue;
        float dist = sqrtf(powf(pos.x-sp.x,2) + powf(pos.y-sp.y,2) + powf(pos.z-sp.z,2));
        if (sp.x && dist > c.maxDist) continue;

        float hp = g_mem.rd<float>(ped + off::ped::health);
        if (hp <= 0.f || hp > 1000.f) continue;

        ImU32 col = c.rainbow ? rainbow(255) : c.colSkel;
        auto P = [&](int b) { return w2s(vm, bonePos(ped, b), w, h); };

        if (c.skeleton) {
            static const int pairs[][2] = {
                {HEAD,NECK},{NECK,SPINE3},{SPINE3,L_CLAV},{SPINE3,R_CLAV},
                {L_CLAV,L_UPPER},{L_UPPER,L_FORE},{L_FORE,L_HAND},
                {R_CLAV,R_UPPER},{R_UPPER,R_FORE},{R_FORE,R_HAND},
                {PELVIS,L_THIGH},{L_THIGH,L_CALF},{L_CALF,L_FOOT},
                {PELVIS,R_THIGH},{R_THIGH,R_CALF},{R_CALF,R_FOOT}
            };
            for (auto& p : pairs) {
                Vec2 a = P(p[0]), b = P(p[1]);
                if (a.x < 0 || b.x < 0) continue;
                dl->AddLine({a.x,a.y}, {b.x,b.y}, col, c.thick);
            }
        }
        if (c.lines) {
            Vec2 b = P(PELVIS);
            if (b.x > 0) dl->AddLine({w*0.5f, (float)h}, {b.x, b.y}, c.colLine, c.thick);
        }
        if (c.hat) {
            Vec2 hd = P(HEAD);
            if (hd.x > 0) {
                ImU32 hc = c.rainbow ? rainbow(255) : c.colHat;
                dl->AddTriangleFilled({hd.x, hd.y - c.hatOffset - 8},
                                      {hd.x - 7, hd.y - c.hatOffset + 4},
                                      {hd.x + 7, hd.y - c.hatOffset + 4}, hc);
            }
        }
        if (c.health) {
            Vec2 t = P(HEAD), b = P(R_FOOT);
            if (t.x > 0 && b.x > 0) {
                float f = fminf(hp / 200.f, 1.f);
                dl->AddRectFilled({t.x-4, t.y-8}, {t.x-2, b.y}, IM_COL32(0,0,0,140));
                dl->AddRectFilled({t.x-4, b.y-(b.y-t.y-8)*f}, {t.x-2, b.y}, IM_COL32(60,255,60,255));
            }
        }
        if (c.names) {
            uintptr_t ip = g_mem.rd<uintptr_t>(ped + off::ped::player_info);
            if (valid(ip)) {
                char nm[32]{};
                g_mem.rd_buf(ip + off::info_name, nm, 24);
                Vec2 hd = P(HEAD);
                if (nm[0] && hd.x > 0) {
                    float tw = ImGui::CalcTextSize(nm).x;
                    dl->AddText({hd.x - tw*0.5f, hd.y - 30}, col, nm);
                }
            }
        }
    }
}

// ============================ AIM ============================
static void aim_tick(const Matrix& vm, int w, int h) {
    AimCfg& c = aimCfg;
    g_aimLock = false;
    if (!c.on || !(GetAsyncKeyState(c.key) & 0x8000)) return;
    if (!valid(off::Replay)) return;

    uintptr_t pi = g_mem.rd<uintptr_t>(off::Replay + off::ped_iface);
    if (!valid(pi)) return;
    uintptr_t self = localPed();
    Vec3 sp = pedPos(self);

    float best = c.fov;
    Vec3 target{};
    bool found = false;

    for (int i = 0; i < 256; ++i) {
        uintptr_t ped = g_mem.rd<uintptr_t>(pi + 8 + i * 0x10);
        if (!valid(ped) || ped == self) continue;
        if (g_mem.rd<float>(ped + off::ped::health) <= 0.f) continue;

        Vec3 pos = pedPos(ped);
        float dist = sqrtf(powf(pos.x-sp.x,2) + powf(pos.y-sp.y,2) + powf(pos.z-sp.z,2));
        if (sp.x && dist > c.maxDist) continue;

        Vec2 s = w2s(vm, bonePos(ped, c.bone), w, h);
        if (s.x < 0) continue;
        float d = hypotf(s.x - w*0.5f, s.y - h*0.5f);
        if (d < best) { best = d; target = bonePos(ped, c.bone); found = true; }
    }
    if (!found) return;
    g_aimLock = true;

    Vec2 s = w2s(vm, target, w, h);
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = MOUSEEVENTF_MOVE;
    in.mi.dx = (LONG)((s.x - w*0.5f) / c.smooth);
    in.mi.dy = (LONG)((s.y - h*0.5f) / c.smooth);
    SendInput(1, &in, sizeof(in));
}

// ============================ JOGADOR ============================
static void player_tick() {
    uintptr_t self = localPed();
    if (!valid(self)) return;
    if (g_god) {
        float mx = g_mem.rd<float>(self + off::ped::health + 4);
        if (mx > 0.f) {
            g_mem.wr<float>(self + off::ped::health, mx);
            g_mem.wr<float>(self + off::ped::armor, 100.f);
        }
    }
    if (g_stam) {
        uintptr_t ip = g_mem.rd<uintptr_t>(self + off::ped::player_info);
        if (valid(ip)) g_mem.wr<float>(ip + 0x16E4, 100.f);
    }
}

// ============================ OVERLAY ============================
static HWND g_win = nullptr, g_game = nullptr;
static ID3D11Device* g_dev = nullptr;
static ID3D11DeviceContext* g_ctx = nullptr;
static IDXGISwapChain1* g_sc = nullptr;
static ID3D11RenderTargetView* g_rtv = nullptr;
static bool g_run = true, g_open = true, g_keyDown = false;
static int g_menuKey = VK_INSERT;
static ImVec4 g_accent = ImVec4(0.00f, 0.85f, 0.78f, 1.00f);
static ImVec4 g_bg = ImVec4(0.067f, 0.067f, 0.078f, 0.97f);
static ImVec2 g_cursor{ 300, 300 };
static RECT g_rect{};

static void clickThrough(bool on) {
    LONG_PTR ex = GetWindowLongPtrW(g_win, GWL_EXSTYLE);
    ex = on ? (ex | WS_EX_TRANSPARENT) : (ex & ~WS_EX_TRANSPARENT);
    SetWindowLongPtrW(g_win, GWL_EXSTYLE, ex);
}

static const char* keyName(int vk) {
    static char b[24];
    if (vk >= 'A' && vk <= 'Z') { b[0] = (char)vk; b[1] = 0; return b; }
    if (vk >= VK_F1 && vk <= VK_F12) { sprintf_s(b, "F%d", vk - VK_F1 + 1); return b; }
    switch (vk) {
        case VK_INSERT: return "INSERT";
        case VK_DELETE: return "DELETE";
        case VK_HOME: return "HOME";
        case VK_END: return "END";
        case VK_XBUTTON1: return "MOUSE 4";
        case VK_XBUTTON2: return "MOUSE 5";
        case VK_LSHIFT: return "SHIFT";
        case VK_LCONTROL: return "CTRL";
    }
    sprintf_s(b, "VK %d", vk);
    return b;
}

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (g_open && ImGui_ImplWin32_WndProcHandler(h, m, w, l)) return 1;
    if (m == WM_INPUT && g_open) {
        UINT sz = sizeof(RAWINPUT);
        RAWINPUT ri{};
        if (GetRawInputData((HRAWINPUT)l, RID_INPUT, &ri, &sz, sizeof(RAWINPUTHEADER)) == sz &&
            ri.header.dwType == RIM_TYPEMOUSE) {
            g_cursor.x += (float)ri.data.mouse.lLastX;
            g_cursor.y += (float)ri.data.mouse.lLastY;
            if (g_cursor.x < (float)g_rect.left) g_cursor.x = (float)g_rect.left;
            if (g_cursor.y < (float)g_rect.top) g_cursor.y = (float)g_rect.top;
            if (g_cursor.x > (float)g_rect.right) g_cursor.x = (float)g_rect.right;
            if (g_cursor.y > (float)g_rect.bottom) g_cursor.y = (float)g_rect.bottom;
        }
    }
    return DefWindowProcW(h, m, w, l);
}

static bool makeWindow() {
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"Win32Class_0x1";
    RegisterClassExW(&wc);

    g_win = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TRANSPARENT | WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP,
        wc.lpszClassName, L"venice", WS_POPUP,
        0, 0, 1280, 720, nullptr, nullptr, wc.hInstance, nullptr);
    if (!g_win) return false;

    SetLayeredWindowAttributes(g_win, 0, 255, LWA_ALPHA);
    ShowWindow(g_win, SW_SHOWNOACTIVATE);

    RAWINPUTDEVICE rid{};
    rid.usUsagePage = 0x01;
    rid.usUsage = 0x02;
    rid.dwFlags = RIDEV_INPUTSINK;
    rid.hwndTarget = g_win;
    RegisterRawInputDevices(&rid, 1, sizeof(rid));
    return true;
}

static bool makeDevice() {
    IDXGIFactory2* fac = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory2), (void**)&fac))) return false;

    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    sd.Scaling = DXGI_SCALING_STRETCH;

    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
        nullptr, 0, D3D11_SDK_VERSION, &g_dev, nullptr, &g_ctx))) { fac->Release(); return false; }

    HRESULT hr = fac->CreateSwapChainForComposition(g_dev, &sd, nullptr, &g_sc);
    fac->Release();
    if (FAILED(hr)) return false;

    ID3D11Texture2D* back = nullptr;
    g_sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back);
    if (!back) return false;
    g_dev->CreateRenderTargetView(back, nullptr, &g_rtv);
    back->Release();
    return g_rtv != nullptr;
}

struct FindCtx { HWND out; DWORD pid; };

static BOOL CALLBACK findProc(HWND w, LPARAM lp) {
    auto* c = (FindCtx*)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (pid == c->pid && IsWindowVisible(w) && !GetWindow(w, GW_OWNER)) {
        RECT rc{};
        if (GetClientRect(w, &rc) && rc.right > 200) { c->out = w; return FALSE; }
    }
    return TRUE;
}

static HWND findGameWindow() {
    HWND h = FindWindowW(nullptr, L"FiveM");
    if (h && IsWindowVisible(h)) return h;
    FindCtx c{ nullptr, GetProcessId(g_mem.proc) };
    EnumWindows(findProc, (LPARAM)&c);
    return c.out;
}

static void drawMenu() {
    ImGui::SetNextWindowSize({520, 400}, ImGuiCond_Once);
    ImGui::SetNextWindowPos({60, 60}, ImGuiCond_Once);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, g_bg);
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1,1,1,0.08f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.92f,0.92f,0.92f,1));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(1,1,1,0.05f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 6.f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0,0});

    ImGui::Begin("##venice", nullptr,
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar);

    ImGui::BeginChild("##side", {132, 0}, ImGuiChildFlags_Borders);
    ImGui::Dummy({0, 12});
    ImGui::Indent(14);
    ImGui::TextDisabled("VENICE");
    ImGui::Dummy({0, 8});

    static int tab = 0;
    auto item = [&](const char* n, int id) {
        bool on = tab == id;
        ImVec2 p = ImGui::GetCursorScreenPos();
        if (on) ImGui::GetWindowDrawList()->AddRectFilled({p.x-14, p.y}, {p.x-12, p.y+20},
                                                          ImGui::GetColorU32(g_accent));
        if (on) ImGui::PushStyleColor(ImGuiCol_Text, g_accent);
        if (ImGui::Selectable(n, on, 0, {100, 20})) tab = id;
        if (on) ImGui::PopStyleColor();
    };
    item("AIM", 0);
    item("ESP", 1);
    item("PLAYER", 2);
    item("CONFIG", 3);

    ImGui::SetCursorPosY(ImGui::GetWindowHeight() - 40);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(1,1,1,0.06f));
    if (ImGui::Button("UNLOAD", {100, 24})) g_run = false;
    ImGui::PopStyleColor();
    ImGui::EndChild();

    ImGui::SameLine();
    ImGui::BeginChild("##body", {0,0}, ImGuiChildFlags_Borders);
    ImGui::Dummy({0, 10});
    ImGui::Indent(16);

    if (tab == 0) {
        ImGui::TextDisabled("AIMBOT");
        ImGui::Checkbox("Ativo", &aimCfg.on);
        ImGui::SliderFloat("FOV", &aimCfg.fov, 20.f, 400.f, "%.0f px");
        ImGui::Checkbox("Desenhar FOV", &aimCfg.drawFov);
        ImGui::ColorEdit4("Cor FOV", &aimCfg.colFov, ImGuiColorEditFlags_NoInputs);
        ImGui::SliderFloat("Smooth", &aimCfg.smooth, 1.f, 20.f);
        ImGui::SliderFloat("Alcance", &aimCfg.maxDist, 20.f, 800.f, "%.0f m");
        ImGui::Combo("Osso", &aimCfg.bone, "Cabeca\0Pescoco\0Peito\0");
    }
    if (tab == 1) {
        ImGui::TextDisabled("ESP");
        ImGui::Checkbox("Ativo", &espCfg.on);
        ImGui::Checkbox("Esqueleto", &espCfg.skeleton);
        ImGui::Checkbox("Linhas", &espCfg.lines);
        ImGui::Checkbox("Nomes", &espCfg.names);
        ImGui::Checkbox("Chapeu", &espCfg.hat);
        ImGui::Checkbox("Barra de vida", &espCfg.health);
        ImGui::Checkbox("RGB", &espCfg.rainbow);
        ImGui::SliderFloat("Espessura", &espCfg.thick, 0.5f, 4.f);
        ImGui::SliderFloat("Offset chapeu", &espCfg.hatOffset, 5.f, 80.f);
        ImGui::SliderFloat("Distancia", &espCfg.maxDist, 20.f, 1000.f, "%.0f m");
        ImGui::ColorEdit4("Cor esqueleto", &espCfg.colSkel, ImGuiColorEditFlags_NoInputs);
        ImGui::ColorEdit4("Cor linhas", &espCfg.colLine, ImGuiColorEditFlags_NoInputs);
        ImGui::ColorEdit4("Cor chapeu", &espCfg.colHat, ImGuiColorEditFlags_NoInputs);
    }
    if (tab == 2) {
        ImGui::TextDisabled("JOGADOR");
        ImGui::Text("Vida: %.0f", g_mem.rd<float>(localPed() + off::ped::health));
        ImGui::Text("Base: 0x%llX", (unsigned long long)g_mem.base);
        ImGui::Spacing();
        ImGui::Checkbox("Godmode (escrita)", &g_god);
        ImGui::Checkbox("Stamina infinita", &g_stam);
    }
    if (tab == 3) {
        ImGui::TextDisabled("CONFIGURACOES");
        ImGui::ColorEdit4("Cor do painel", (float*)&g_bg, ImGuiColorEditFlags_NoInputs);
        ImGui::ColorEdit4("Cor de destaque", (float*)&g_accent, ImGuiColorEditFlags_NoInputs);
        ImGui::Spacing();
        ImGui::Text("Tecla do painel");
        static bool wait = false;
        if (ImGui::Button(wait ? "pressione..." : keyName(g_menuKey), {130, 22})) wait = true;
        if (wait) {
            for (int k = 8; k < 256; ++k) {
                if (k == VK_LBUTTON) continue;
                if (GetAsyncKeyState(k) & 0x8000) { g_menuKey = k; wait = false; break; }
            }
        }
        ImGui::TextDisabled("padrao: INSERT");
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Button, g_accent);
        if (ImGui::Button("UNLOAD", {130, 26})) g_run = false;
        ImGui::PopStyleColor();
    }

    ImGui::EndChild();
    ImGui::End();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(4);
}

// ============================ MAIN ============================
int main() {
    if (!attach()) {
        MessageBoxW(nullptr, L"Abra o FiveM primeiro e rode como administrador.",
                    L"venice", MB_ICONWARNING);
        return 1;
    }
    off::init();

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (!makeWindow() || !makeDevice()) {
        MessageBoxW(nullptr, L"Falha ao criar o overlay.", L"venice", MB_ICONERROR);
        return 1;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    if (!io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 15.f))
        io.Fonts->AddFontDefault();

    ImGui_ImplWin32_Init(g_win);
    ImGui_ImplDX11_Init(g_dev, g_ctx);

    g_game = findGameWindow();
    if (g_game) GetClientRect(g_game, &g_rect);

    MSG msg{};
    while (g_run) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        bool down = (GetAsyncKeyState(g_menuKey) & 0x8000) != 0;
        if (down && !g_keyDown) {
            g_open = !g_open;
            clickThrough(!g_open);
            if (g_open) g_cursor = { (g_rect.left + g_rect.right) * 0.5f,
                                     (g_rect.top + g_rect.bottom) * 0.5f };
        }
        g_keyDown = down;

        if (!g_game || !IsWindow(g_game)) g_game = findGameWindow();
        if (g_game) {
            RECT rc{};
            GetClientRect(g_game, &rc);
            POINT tl{ 0, 0 };
            ClientToScreen(g_game, &tl);
            g_rect = { tl.x, tl.y, tl.x + rc.right, tl.y + rc.bottom };
            SetWindowPos(g_win, HWND_TOPMOST, g_rect.left, g_rect.top,
                         rc.right, rc.bottom, SWP_NOACTIVATE);
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImVec2 cur{ g_cursor.x - g_rect.left, g_cursor.y - g_rect.top };
        io.MousePos = g_open ? cur : ImVec2(-FLT_MAX, -FLT_MAX);
        io.MouseDown[0] = g_open && (GetAsyncKeyState(VK_LBUTTON) & 0x8000);
        ImGui::NewFrame();

        int w = g_rect.right - g_rect.left;
        int h = g_rect.bottom - g_rect.top;
        if (w > 0 && h > 0 && valid(off::World)) {
            Matrix vm = readVM();
            ImDrawList* bg = ImGui::GetBackgroundDrawList();
            if (espCfg.on) esp_tick(bg, vm, w, h);
            if (aimCfg.drawFov && aimCfg.on) {
                bg->AddCircle({w*0.5f, h*0.5f}, aimCfg.fov, aimCfg.colFov, 72, 1.5f);
                if (g_aimLock) bg->AddCircleFilled({w*0.5f, h*0.5f}, 2.5f, IM_COL32(255,60,60,255));
            }
            if (!g_open) aim_tick(vm, w, h);
            player_tick();
        }

        if (g_open) {
            drawMenu();
            ImGui::GetForegroundDrawList()->AddTriangleFilled(
                {cur.x, cur.y}, {cur.x + 11, cur.y + 4}, {cur.x + 4, cur.y + 11},
                ImGui::GetColorU32(g_accent));
        }

        ImGui::Render();
        const float clear[4] = { 0, 0, 0, 0 };
        g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_ctx->ClearRenderTargetView(g_rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_sc->Present(0, 0);
        Sleep(1);
    }

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    if (g_rtv) g_rtv->Release();
    if (g_sc) g_sc->Release();
    if (g_ctx) g_ctx->Release();
    if (g_dev) g_dev->Release();
    DestroyWindow(g_win);
    return 0;
}
