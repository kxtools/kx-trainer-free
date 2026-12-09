#pragma once

#include <windows.h>

namespace kx {

bool Hooks_Init(HMODULE module);
HMODULE Hooks_Module() noexcept;
void Hooks_Shutdown();
void Hooks_Unload();

}
