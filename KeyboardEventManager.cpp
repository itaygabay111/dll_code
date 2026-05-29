#include "KeyboardEventManager.h"

KeyboardEventManager& KeyboardEventManager::getInstance()
{
    static KeyboardEventManager instance;
    return instance;
}

void KeyboardEventManager::onKey(WORD vkCode, bool isDown)
{
    DWORD flags = isDown ? 0 : KEYEVENTF_KEYUP;
    sendInput(flags, vkCode);
}

void KeyboardEventManager::sendInput(DWORD flags, WORD vkCode)
{
    INPUT input = {};
    input.type = INPUT_KEYBOARD;

    // wVk: Virtual-key code (e.g., VK_RETURN, 0x41). Identifies the key to simulate.
    input.ki.wVk = vkCode;

    // dwFlags: KEYEVENTF_KEYUP = key release; 0 = key press.
    // KEYEVENTF_EXTENDEDKEY can be OR'd for extended keys (e.g., right Alt).
    input.ki.dwFlags = flags;

    input.ki.time = 0;
    input.ki.dwExtraInfo = 0;

    ::SendInput(1, &input, sizeof(INPUT));
}
