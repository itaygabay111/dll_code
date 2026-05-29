#pragma once

#include <cstdint>
#include <Windows.h>
#include <vector>
#include <optional>
#include <mutex>
#include <queue>
#include <atomic>
#include <thread>

// InputCapture
// ------------
// Meyers' Singleton that captures local mouse and keyboard events and
// produces packets in the InputDispatcher protocol format.
//
// Mouse: GetCursorPos with movement threshold; WH_MOUSE_LL for clicks.
// Keyboard: WH_KEYBOARD_LL (low-level hook).
// Requires a Windows message loop in the capture thread.
//
// Packet format (matches InputDispatcher):
//   0x01 Mouse Move:  [0x01][double x][double y]  (17 bytes, normalized 0.0-1.0)
//   0x02 Mouse Click: [0x02][int button][bool isDown]  (6 bytes)
//   0x03 Keyboard:    [0x03][WORD vkCode][bool isDown]  (4 bytes)
//
// Usage:
//   InputCapture::getInstance().start();
//   while (auto pkt = InputCapture::getInstance().getNextPacket()) { send(*pkt); }
//   InputCapture::getInstance().stop();
class InputCapture final
{
public:
    static InputCapture& getInstance();

    // Start the capture thread (installs hooks and runs message loop).
    void start();

    // Stop the capture thread (uninstalls hooks, posts WM_QUIT).
    void stop();

    // Pop the next packet. Returns nullopt if queue is empty. Thread-safe.
    std::optional<std::vector<uint8_t>> getNextPacket();

    bool isCapturing() const noexcept { return m_running.load(std::memory_order_acquire); }

    InputCapture(const InputCapture&) = delete;
    InputCapture& operator=(const InputCapture&) = delete;

private:
    InputCapture() = default;
    ~InputCapture();

    void messageLoop();

    void pushPacket(std::vector<uint8_t>&& packet);
    void emitMouseMove(double nx, double ny);
    void emitMouseClick(int button, bool isDown);
    void emitKeyboard(WORD vkCode, bool isDown);

    static LRESULT CALLBACK lowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK lowLevelMouseProc(int nCode, WPARAM wParam, LPARAM lParam);
    static void CALLBACK mousePollTimerProc(HWND, UINT, UINT_PTR id, DWORD);

    static constexpr uint8_t EVENT_MOUSE_MOVE  = 0x01;
    static constexpr uint8_t EVENT_MOUSE_CLICK = 0x02;
    static constexpr uint8_t EVENT_KEYBOARD    = 0x03;

    // Only emit mouse move if distance from last position exceeds this (pixels).
    static constexpr int MOVE_THRESHOLD_PX = 2;
    static constexpr UINT_PTR MOUSE_POLL_TIMER_ID = 1;
    static constexpr UINT MOUSE_POLL_INTERVAL_MS = 10;

    std::atomic<bool> m_running{ false };
    std::thread m_captureThread;
    std::atomic<DWORD> m_captureThreadId{ 0 };

    std::mutex m_queueMutex;
    std::queue<std::vector<uint8_t>> m_packetQueue;

    HHOOK m_keyboardHook = nullptr;
    HHOOK m_mouseHook    = nullptr;

    POINT m_lastMousePos{ -1, -1 };
};
