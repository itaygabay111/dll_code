#include "MouseEventManager.h"

#include <algorithm>
#include <cmath>
#include <utility>

void MouseEventManager::updateCurrentPosition()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    ::GetCursorPos(&m_currentPos);
}

POINT MouseEventManager::getCurrentPos() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_currentPos;
}

std::optional<std::pair<double, double>> MouseEventManager::getNormalizedPosition(
    int screenWidth, int screenHeight) const
{
    if (screenWidth <= 0 || screenHeight <= 0)
    {
        return std::nullopt;
    }

    std::lock_guard<std::mutex> lock(m_mutex);

    double nx = static_cast<double>(m_currentPos.x) / screenWidth;
    double ny = static_cast<double>(m_currentPos.y) / screenHeight;

    nx = std::clamp(nx, 0.0, 1.0);
    ny = std::clamp(ny, 0.0, 1.0);

    return std::make_pair(nx, ny);
}

void MouseEventManager::onMove(double normalizedX, double normalizedY)
{
    double nx = std::clamp(normalizedX, 0.0, 1.0);
    double ny = std::clamp(normalizedY, 0.0, 1.0);

    // SendInput expects absolute coordinates in 0–65535 range for virtual desktop.
    long x = static_cast<long>(std::round(nx * 65535.0));
    long y = static_cast<long>(std::round(ny * 65535.0));

    sendInput(MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_MOVE | MOUSEEVENTF_VIRTUALDESK, x, y);
}

void MouseEventManager::onClick(int button, bool isDown)
{
    DWORD flags = 0;

    switch (button)
    {
    case 0: // left
        flags = isDown ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
        break;
    case 1: // right
        flags = isDown ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
        break;
    case 2: // middle
        flags = isDown ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP;
        break;
    default:
        return;
    }

    sendInput(flags, 0, 0);
}

void MouseEventManager::sendInput(DWORD flags, long x, long y)
{
    INPUT input = {};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = flags;
    input.mi.dx = x;
    input.mi.dy = y;

    ::SendInput(1, &input, sizeof(INPUT));
}
