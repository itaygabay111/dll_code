#pragma once
#include <cstdint>
#include <mutex>
#include <optional>
#include <utility>
#include <Windows.h>

class MouseEventManager final
{
public:
    static MouseEventManager& getInstance() {
        static MouseEventManager instance;
        return instance;
    }

    MouseEventManager(const MouseEventManager&) = delete;
    MouseEventManager& operator=(const MouseEventManager&) = delete;

    void updateCurrentPosition();
    POINT getCurrentPos() const;
    std::optional<std::pair<double, double>> getNormalizedPosition(int screenWidth, int screenHeight) const;

    void onMove(double normalizedX, double normalizedY);
    void onClick(int button, bool isDown);

private:
    MouseEventManager() = default;
    ~MouseEventManager() = default;

    void sendInput(DWORD flags, long x, long y);

    mutable std::mutex m_mutex;
    POINT m_currentPos{ 0, 0 };
};