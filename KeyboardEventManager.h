#pragma once

#include <Windows.h>

// KeyboardEventManager
// --------------------
// Meyers' Singleton that simulates keyboard input on the host machine for
// Remote Desktop scenarios. Uses the Win32 SendInput API with INPUT_KEYBOARD.
//
// Usage:
//   KeyboardEventManager::getInstance().onKey(VK_RETURN, true);   // Enter down
//   KeyboardEventManager::getInstance().onKey(VK_RETURN, false);  // Enter up
//   KeyboardEventManager::getInstance().onKey(0x41, true);        // 'A' down
class KeyboardEventManager final
{
public:
    static KeyboardEventManager& getInstance();

    // Simulate a key press or release.
    // vkCode: Windows virtual-key code (e.g., VK_RETURN, 0x41 for 'A').
    // isDown: true = KEYDOWN, false = KEYUP.
    void onKey(WORD vkCode, bool isDown);

    KeyboardEventManager(const KeyboardEventManager&) = delete;
    KeyboardEventManager& operator=(const KeyboardEventManager&) = delete;

private:
    KeyboardEventManager() = default;
    ~KeyboardEventManager() = default;

    // Low-level SendInput wrapper for keyboard events.
    // flags: KEYEVENTF_KEYUP for release, 0 for press; optionally KEYEVENTF_EXTENDEDKEY.
    // vkCode: virtual-key code stored in KEYBDINPUT::wVk.
    void sendInput(DWORD flags, WORD vkCode);

    // No member state required; SendInput is stateless per call.
};
