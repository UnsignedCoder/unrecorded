#include "app/Public/Platform/Win/GlobalHotkeys.h"

#include <windows.h>

#include "app/Public/Platform/Win/MessageWindow.h"

#pragma comment(lib, "user32.lib")

namespace unsignedhx {

GlobalHotkeys::GlobalHotkeys(std::function<void(int)> InPressed) : Pressed(std::move(InPressed)) {
    Window = std::make_unique<MessageWindow>([this](void*, std::uint32_t Message, std::uintptr_t WParam, std::intptr_t, std::intptr_t& OutResult) {
        if (Message != WM_HOTKEY) {
            return false;
        }
        if (Pressed && Active.contains(static_cast<int>(WParam))) {
            Pressed(static_cast<int>(WParam));
        }
        OutResult = 0;
        return true;
    });
}

GlobalHotkeys::~GlobalHotkeys() { UnregisterAll(); }

bool GlobalHotkeys::Register(const int Id, const std::uint32_t Modifiers, const std::uint32_t VirtualKey, std::uint32_t& OutError) {
    OutError = 0;
    if (!Window || !Window->GetHandle() || Id <= 0 || Id > 0xBFFF || VirtualKey == 0) {
        OutError = ERROR_INVALID_PARAMETER;
        return false;
    }
    if (const auto It = Active.find(Id); It != Active.end()) {
        if (It->second == std::make_pair(Modifiers, VirtualKey)) {
            return true;
        }
        Unregister(Id);
    }
    if (!RegisterHotKey(static_cast<HWND>(Window->GetHandle()), Id, Modifiers | MOD_NOREPEAT, VirtualKey)) {
        OutError = GetLastError();
        return false;
    }
    Active[Id] = {Modifiers, VirtualKey};
    return true;
}

void GlobalHotkeys::Unregister(const int Id) {
    if (Active.erase(Id) > 0 && Window && Window->GetHandle()) {
        UnregisterHotKey(static_cast<HWND>(Window->GetHandle()), Id);
    }
}

void GlobalHotkeys::UnregisterAll() {
    while (!Active.empty()) {
        Unregister(Active.begin()->first);
    }
}

} // namespace unsignedhx
