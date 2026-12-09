#include "internal/app.h"
#include "internal/hooks.h"

#include <windows.h>

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    switch (reason) {
    case DLL_PROCESS_ATTACH:
        DisableThreadLibraryCalls(module);
        kx::Hooks_Init(module);
        kx::App_Start();
        break;
    case DLL_PROCESS_DETACH:
        if (reserved == nullptr)
            kx::Hooks_Shutdown();
        break;
    }
    return TRUE;
}
