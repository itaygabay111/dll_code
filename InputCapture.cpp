#include "InputCapture.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <chrono>

InputCapture& InputCapture::getInstance()
{
    static InputCapture instance;
    return instance;
}

InputCapture::~InputCapture()
{
    stop();
}

void InputCapture::start()
{
    if (m_running.exchange(true, std::memory_order_acq_rel))
    {
        return;
    }

    m_lastMousePos = { -1, -1 };
    m_captureThreadId.store(0, std::memory_order_release);
    m_captureThread = std::thread(&InputCapture::messageLoop, this);
}

void InputCapture::stop()
{
    if (!m_running.exchange(false, std::memory_order_acq_rel))
    {
        return;
    }

    // Wait briefly for the capture thread to publish a valid thread id.
    for (int i = 0; i < 50; ++i)
    {
        const DWORD threadId = m_captureThreadId.load(std::memory_order_acquire);
        if (threadId != 0)
        {
            PostThreadMessage(threadId, WM_QUIT, 0, 0);
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    if (m_captureThread.joinable())
    {
        m_captureThread.join();
    }
}

std::optional<std::vector<uint8_t>> InputCapture::getNextPacket()
{
    std::lock_guard<std::mutex> lock(m_queueMutex);
    if (m_packetQueue.empty())
    {
        return std::nullopt;
    }

    std::vector<uint8_t> packet = std::move(m_packetQueue.front());
    m_packetQueue.pop();
    return packet;
}

void InputCapture::messageLoop()
{
    // Ensure this thread has a message queue before installing timer/hooks.
    MSG warmupMsg;
    PeekMessage(&warmupMsg, nullptr, 0, 0, PM_NOREMOVE);
    m_captureThreadId.store(GetCurrentThreadId(), std::memory_order_release);

    m_keyboardHook = SetWindowsHookEx(
        WH_KEYBOARD_LL,
        lowLevelKeyboardProc,
        GetModuleHandle(nullptr),
        0);

    m_mouseHook = SetWindowsHookEx(
        WH_MOUSE_LL,
        lowLevelMouseProc,
        GetModuleHandle(nullptr),
        0);

    if (!m_keyboardHook || !m_mouseHook)
    {
        if (m_keyboardHook) UnhookWindowsHookEx(m_keyboardHook);
        if (m_mouseHook)    UnhookWindowsHookEx(m_mouseHook);
        m_running.store(false, std::memory_order_release);
        return;
    }

    SetTimer(nullptr, MOUSE_POLL_TIMER_ID, MOUSE_POLL_INTERVAL_MS, mousePollTimerProc);

    MSG msg;
    while (GetMessage(&msg, nullptr, 0, 0))
    {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    KillTimer(nullptr, MOUSE_POLL_TIMER_ID);
    UnhookWindowsHookEx(m_keyboardHook);
    UnhookWindowsHookEx(m_mouseHook);
    m_keyboardHook = nullptr;
    m_mouseHook    = nullptr;
}

void CALLBACK InputCapture::mousePollTimerProc(HWND, UINT, UINT_PTR id, DWORD)
{
    if (id != MOUSE_POLL_TIMER_ID)
    {
        return;
    }

    auto& cap = getInstance();
    if (!cap.m_running.load(std::memory_order_acquire))
    {
        return;
    }

    const int vLeft   = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vTop    = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vWidth  = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int vHeight = GetSystemMetrics(SM_CYVIRTUALSCREEN);

    if (vWidth <= 0 || vHeight <= 0)
    {
        return;
    }

    POINT pos;
    if (!GetCursorPos(&pos))
    {
        return;
    }

    int dx = pos.x - cap.m_lastMousePos.x;
    int dy = pos.y - cap.m_lastMousePos.y;
    if (cap.m_lastMousePos.x < 0 || cap.m_lastMousePos.y < 0 ||
        dx * dx + dy * dy > MOVE_THRESHOLD_PX * MOVE_THRESHOLD_PX)
    {
        cap.m_lastMousePos = pos;
        double nx = static_cast<double>(pos.x - vLeft) / vWidth;
        double ny = static_cast<double>(pos.y - vTop) / vHeight;
        nx = std::clamp(nx, 0.0, 1.0);
        ny = std::clamp(ny, 0.0, 1.0);
        cap.emitMouseMove(nx, ny);
    }
}

void InputCapture::pushPacket(std::vector<uint8_t>&& packet)
{
    std::lock_guard<std::mutex> lock(m_queueMutex);
    m_packetQueue.push(std::move(packet));
}

void InputCapture::emitMouseMove(double nx, double ny)
{
    std::vector<uint8_t> packet(17);
    packet[0] = EVENT_MOUSE_MOVE;
    std::memcpy(packet.data() + 1, &nx, sizeof(double));
    std::memcpy(packet.data() + 9, &ny, sizeof(double));
    pushPacket(std::move(packet));
}

void InputCapture::emitMouseClick(int button, bool isDown)
{
    std::vector<uint8_t> packet(6);
    packet[0] = EVENT_MOUSE_CLICK;
    std::memcpy(packet.data() + 1, &button, sizeof(int));
    packet[5] = static_cast<uint8_t>(isDown);
    pushPacket(std::move(packet));
}

void InputCapture::emitKeyboard(WORD vkCode, bool isDown)
{
    std::vector<uint8_t> packet(4);
    packet[0] = EVENT_KEYBOARD;
    std::memcpy(packet.data() + 1, &vkCode, sizeof(WORD));
    packet[3] = static_cast<uint8_t>(isDown);
    pushPacket(std::move(packet));
}

LRESULT CALLBACK InputCapture::lowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam)
{
    if (nCode >= 0)
    {
        auto* kbd = reinterpret_cast<KBDLLHOOKSTRUCT*>(lParam);
        if (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN)
        {
            getInstance().emitKeyboard(static_cast<WORD>(kbd->vkCode), true);
        }
        else if (wParam == WM_KEYUP || wParam == WM_SYSKEYUP)
        {
            getInstance().emitKeyboard(static_cast<WORD>(kbd->vkCode), false);
        }
    }

    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

LRESULT CALLBACK InputCapture::lowLevelMouseProc(int nCode, WPARAM wParam, LPARAM lParam)
{
    if (nCode >= 0)
    {
        auto& cap = getInstance();

        switch (wParam)
        {
        case WM_LBUTTONDOWN:
            cap.emitMouseClick(0, true);
            break;
        case WM_LBUTTONUP:
            cap.emitMouseClick(0, false);
            break;
        case WM_RBUTTONDOWN:
            cap.emitMouseClick(1, true);
            break;
        case WM_RBUTTONUP:
            cap.emitMouseClick(1, false);
            break;
        default:
            break;
        }
    }

    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}
