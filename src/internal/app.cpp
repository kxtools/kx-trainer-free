#include "app.h"

#include "config.h"
#include "hack.h"
#include "hack_gui.h"
#include "internal/hooks.h"
#include "path_util.h"
#include "version_gate.h"
#include "log.h"

#include "imgui/imgui.h"

#include <windows.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace kx {
namespace {

enum class AppState { Loading, Ready, Failed };

std::atomic<AppState> g_state{ AppState::Loading };
std::atomic<bool> g_openMenuWhenReady{ true };
std::atomic<bool> g_stopping{ false };
std::string g_errorMessage;
std::mutex g_mutex;
std::unique_ptr<Hack> g_hack;
std::unique_ptr<HackGUI> g_gui;
std::thread g_initThread;

void SetDllSearchPath() {
    const std::wstring directory = moduleDirectory(Hooks_Module());
    if (!directory.empty())
        SetDllDirectoryW(directory.c_str());
}

void DrawErrorUi() {
    std::string errorCopy;
    {
        std::lock_guard lock(g_mutex);
        errorCopy = g_errorMessage;
    }

    ImGui::SetNextWindowPos(ImVec2(20, 20), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(420, 250.f), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("KX Trainer - Error", nullptr, ImGuiWindowFlags_NoCollapse)) {
        if (ImGui::Button("Unload", ImVec2(-1.f, 0.f)))
            Hooks_Unload();
        ImGui::Separator();
        ImGui::TextWrapped("%s", errorCopy.c_str());
        ImGui::TextDisabled("Press Insert to hide this window.");
        ImGui::Separator();
        Log::renderInline();
    }
    ImGui::End();
}

void FailWithMessage(std::string message) {
    {
        std::lock_guard lock(g_mutex);
        g_errorMessage = std::move(message);
    }
    g_state.store(AppState::Failed, std::memory_order_release);
}

void AppInitThread() {
    SetDllSearchPath();
    Config::load();

    if (g_stopping.load(std::memory_order_acquire))
        return;

    VersionGate gate;
    if (!gate.check()) {
        if (g_stopping.load(std::memory_order_acquire))
            return;
        FailWithMessage(gate.lastMessage());
        return;
    }

    if (g_stopping.load(std::memory_order_acquire))
        return;

    auto hack = std::make_unique<Hack>();
    if (!hack->initialize()) {
        if (g_stopping.load(std::memory_order_acquire))
            return;
        FailWithMessage("Hack initialization failed. See log for details.");
        return;
    }

    if (g_stopping.load(std::memory_order_acquire)) {
        hack->restoreAll();
        return;
    }

    {
        std::lock_guard lock(g_mutex);
        g_hack = std::move(hack);
        g_gui = std::make_unique<HackGUI>(*g_hack, Hooks_Unload);
    }
    g_state.store(AppState::Ready, std::memory_order_release);
}

} // namespace

void App_Start() {
    g_stopping.store(false, std::memory_order_release);
    g_openMenuWhenReady.store(true, std::memory_order_release);
    g_state.store(AppState::Loading, std::memory_order_release);
    g_initThread = std::thread(AppInitThread);
}

void App_Shutdown() {
    g_stopping.store(true, std::memory_order_release);
    if (g_initThread.joinable())
        g_initThread.join();

    std::lock_guard lock(g_mutex);
    if (g_gui)
        g_gui->flushWindowLayout();
    if (g_hack)
        g_hack->restoreAll();
    g_gui.reset();
    g_hack.reset();
}

bool App_IsStopping() noexcept {
    return g_stopping.load(std::memory_order_acquire);
}

void App_DrawUi(bool* showMenu) {
    switch (g_state.load(std::memory_order_acquire)) {
    case AppState::Loading:
        if (showMenu)
            *showMenu = false;
        return;
    case AppState::Ready:
        if (showMenu && g_openMenuWhenReady.exchange(false, std::memory_order_acq_rel))
            *showMenu = true;
        {
            std::lock_guard lock(g_mutex);
            if (g_gui)
                g_gui->render(showMenu);
        }
        return;
    case AppState::Failed:
        if (showMenu && g_openMenuWhenReady.exchange(false, std::memory_order_acq_rel))
            *showMenu = true;
        if (showMenu && *showMenu)
            DrawErrorUi();
        return;
    }
}

} // namespace kx
