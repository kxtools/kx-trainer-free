#include "hooks.h"
#include "overlay.h"

#include "MinHook.h"

#include <d3d11.h>
#include <dxgi.h>
#include <dxgi1_2.h>

#include <atomic>
#include <mutex>

namespace kx {
namespace {

std::atomic<bool> g_unloading{ false };
std::atomic<bool> g_shutDown{ false };
std::atomic<int> g_inFlightHooks{ 0 };

std::mutex g_mhMutex;
bool g_mhInitialized = false;
HANDLE g_initThread = nullptr;
HMODULE g_module = nullptr;

using PresentFn = HRESULT(WINAPI*)(IDXGISwapChain*, UINT, UINT);
using Present1Fn = HRESULT(WINAPI*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
using ResizeFn = HRESULT(WINAPI*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);

PresentFn oPresent = nullptr;
Present1Fn oPresent1 = nullptr;
ResizeFn oResize = nullptr;

struct HookCallGuard {
    HookCallGuard() noexcept { g_inFlightHooks.fetch_add(1, std::memory_order_acq_rel); }
    ~HookCallGuard() noexcept { g_inFlightHooks.fetch_sub(1, std::memory_order_acq_rel); }
};

bool EnsureMinHookLocked() {
    if (g_mhInitialized)
        return true;
    const MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED)
        return false;
    g_mhInitialized = true;
    return true;
}

bool HookLocked(void* target, void* detour, void** original) {
    MH_STATUS st = MH_CreateHook(target, detour, original);
    if (st == MH_ERROR_ALREADY_CREATED) {
        MH_RemoveHook(target);
        st = MH_CreateHook(target, detour, original);
    }
    return st == MH_OK;
}

bool GetDxgiVtable(void** present, void** present1, void** resize) {
    WNDCLASSEXW wc{ sizeof(wc), CS_CLASSDC, DefWindowProcW, 0, 0, GetModuleHandleW(nullptr),
                    nullptr, nullptr, nullptr, nullptr, L"KX_HOOK", nullptr };
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowW(wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100,
                              nullptr, nullptr, wc.hInstance, nullptr);

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 1;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    IDXGISwapChain* sc = nullptr;
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    D3D_FEATURE_LEVEL fl{};
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0 };

    const HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 1, D3D11_SDK_VERSION,
        &sd, &sc, &dev, &fl, &ctx);

    bool ok = false;
    if (SUCCEEDED(hr) && sc) {
        auto** vtbl = *reinterpret_cast<void***>(sc);
        *present = vtbl[8];
        *resize = vtbl[13];
        *present1 = nullptr;
        IDXGISwapChain1* sc1 = nullptr;
        if (SUCCEEDED(sc->QueryInterface(IID_PPV_ARGS(&sc1))) && sc1) {
            // IDXGISwapChain1::Present1 is vtable slot 20 (22 is IDXGISwapChain2::SetMaximumFrameLatency).
            *present1 = (*reinterpret_cast<void***>(sc1))[20];
            sc1->Release();
        }
        ok = *present && *resize;
    }

    if (ctx) ctx->Release();
    if (dev) dev->Release();
    if (sc) sc->Release();
    if (hwnd) DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return ok;
}

void OnPresent(IDXGISwapChain* swapChain) {
    if (g_unloading.load(std::memory_order_acquire))
        return;

    static thread_local bool active = false;
    if (active)
        return;
    active = true;

    if (!Overlay_IsReady()) {
        ID3D11Device* device = nullptr;
        if (SUCCEEDED(swapChain->GetDevice(IID_PPV_ARGS(&device))) && device) {
            Overlay_Init(swapChain, device);
            device->Release();
        }
    }
    if (Overlay_IsReady())
        Overlay_OnPresent(swapChain);

    active = false;
}

HRESULT WINAPI hkPresent(IDXGISwapChain* sc, UINT a, UINT b) {
    HookCallGuard guard;
    OnPresent(sc);
    return oPresent(sc, a, b);
}

HRESULT WINAPI hkPresent1(IDXGISwapChain1* sc, UINT a, UINT b, const DXGI_PRESENT_PARAMETERS* p) {
    HookCallGuard guard;
    OnPresent(sc);
    if (!oPresent1)
        return E_FAIL;
    return oPresent1(sc, a, b, p);
}

HRESULT WINAPI hkResize(IDXGISwapChain* sc, UINT a, UINT b, UINT c, DXGI_FORMAT d, UINT e) {
    HookCallGuard guard;
    // Release our back-buffer RTV before ResizeBuffers so DXGI does not fail with DXGI_ERROR_INVALID_CALL.
    if (!g_unloading.load(std::memory_order_acquire) && Overlay_IsReady())
        Overlay_OnResize();
    return oResize(sc, a, b, c, d, e);
}

DWORD WINAPI HooksInitThread(LPVOID) {
    void* present = nullptr;
    void* present1 = nullptr;
    void* resize = nullptr;
    if (!GetDxgiVtable(&present, &present1, &resize))
        return 1;

    std::lock_guard lock(g_mhMutex);
    if (g_unloading.load(std::memory_order_acquire) || !EnsureMinHookLocked())
        return 1;

    if (!HookLocked(present, &hkPresent, reinterpret_cast<void**>(&oPresent)))
        return 1;
    if (!HookLocked(resize, &hkResize, reinterpret_cast<void**>(&oResize)))
        return 1;

    MH_EnableHook(present);
    MH_EnableHook(resize);
    if (present1 && HookLocked(present1, &hkPresent1, reinterpret_cast<void**>(&oPresent1)))
        MH_EnableHook(present1);

    return 0;
}

DWORD WINAPI UnloadThread(LPVOID) {
    Sleep(50);
    Hooks_Shutdown();
    Sleep(100);
    if (g_module)
        FreeLibraryAndExitThread(g_module, 0);
    return 0;
}

} // namespace

bool Hooks_Init(HMODULE module) {
    g_module = module;
    HANDLE t = CreateThread(nullptr, 0, HooksInitThread, nullptr, 0, nullptr);
    if (!t)
        return false;
    g_initThread = t;
    return true;
}

HMODULE Hooks_Module() noexcept {
    return g_module;
}

void Hooks_Shutdown() {
    if (g_shutDown.exchange(true, std::memory_order_acq_rel))
        return;

    g_unloading.store(true, std::memory_order_release);

    if (g_initThread) {
        WaitForSingleObject(g_initThread, 5000);
        CloseHandle(g_initThread);
        g_initThread = nullptr;
    }

    {
        std::lock_guard lock(g_mhMutex);
        if (g_mhInitialized)
            MH_DisableHook(MH_ALL_HOOKS);
    }

    for (int i = 0; i < 200 && g_inFlightHooks.load(std::memory_order_acquire) > 0; ++i)
        Sleep(5);

    Overlay_Shutdown();

    {
        std::lock_guard lock(g_mhMutex);
        if (g_mhInitialized) {
            MH_Uninitialize();
            g_mhInitialized = false;
        }
    }
}

void Hooks_Unload() {
    if (g_unloading.exchange(true, std::memory_order_acq_rel))
        return;

    HANDLE t = CreateThread(nullptr, 0, UnloadThread, nullptr, 0, nullptr);
    if (t)
        CloseHandle(t);
}

} // namespace kx
