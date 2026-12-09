#pragma once

namespace kx {

void App_Start();
void App_Shutdown();
void App_DrawUi(bool* showMenu);
bool App_IsStopping() noexcept;

}
