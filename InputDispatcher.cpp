#include "InputDispatcher.h"
#include "MouseEventManager.h"
#include "KeyboardEventManager.h"

#include <cstring>

InputDispatcher& InputDispatcher::getInstance()
{
    static InputDispatcher instance;
    return instance;
}

void InputDispatcher::dispatch(const std::vector<uint8_t>& packet)
{
    if (packet.size() < MIN_PACKET_SIZE)
    {
        return;
    }

    const uint8_t eventType = packet[0];
    const uint8_t* payload = packet.data() + 1;
    const size_t payloadSize = packet.size() - 1;

    switch (eventType)
    {
    case EVENT_MOUSE_MOVE:
        parseMouseMove(payload, payloadSize);
        break;
    case EVENT_MOUSE_CLICK:
        parseMouseClick(payload, payloadSize);
        break;
    case EVENT_KEYBOARD:
        parseKeyboard(payload, payloadSize);
        break;
    default:
        break;
    }
}

bool InputDispatcher::parseMouseMove(const uint8_t* data, size_t size)
{
    if (size < MOUSE_MOVE_SIZE - 1)  // payload only: 16 bytes
    {
        return false;
    }

    double x = 0.0;
    double y = 0.0;
    std::memcpy(&x, data, sizeof(double));
    std::memcpy(&y, data + sizeof(double), sizeof(double));

    MouseEventManager::getInstance().onMove(x, y);
    return true;
}

bool InputDispatcher::parseMouseClick(const uint8_t* data, size_t size)
{
    if (size < MOUSE_CLICK_SIZE - 1)  // payload only: 5 bytes
    {
        return false;
    }

    int button = 0;
    bool isDown = false;
    std::memcpy(&button, data, sizeof(int));
    std::memcpy(&isDown, data + sizeof(int), sizeof(bool));

    MouseEventManager::getInstance().onClick(button, isDown);
    return true;
}

bool InputDispatcher::parseKeyboard(const uint8_t* data, size_t size)
{
    if (size < KEYBOARD_SIZE - 1)  // payload only: 3 bytes
    {
        return false;
    }

    WORD vkCode = 0;
    bool isDown = false;
    std::memcpy(&vkCode, data, sizeof(WORD));
    std::memcpy(&isDown, data + sizeof(WORD), sizeof(bool));

    KeyboardEventManager::getInstance().onKey(vkCode, isDown);
    return true;
}
