#pragma once

#include <cstdint>
#include <vector>

// InputDispatcher
// ----------------
// Meyers' Singleton that receives raw network packets, parses the custom
// protocol, and dispatches to MouseEventManager or KeyboardEventManager.
//
// Packet structure (byte 0 = event type):
//   0x01 Mouse Move:  [0x01][8 bytes X][8 bytes Y]  (two doubles, 17 bytes total)
//   0x02 Mouse Click: [0x02][4 bytes button][1 byte isDown]  (6 bytes total)
//   0x03 Keyboard:    [0x03][2 bytes vkCode][1 byte isDown]  (4 bytes total)
//
// Usage:
//   InputDispatcher::getInstance().dispatch(packet);
class InputDispatcher final
{
public:
    static InputDispatcher& getInstance();

    // Parse the packet and dispatch to the appropriate manager.
    // Returns immediately if the packet is too short or invalid.
    void dispatch(const std::vector<uint8_t>& packet);

    InputDispatcher(const InputDispatcher&) = delete;
    InputDispatcher& operator=(const InputDispatcher&) = delete;

private:
    InputDispatcher() = default;
    ~InputDispatcher() = default;

    bool parseMouseMove(const uint8_t* data, size_t size);
    bool parseMouseClick(const uint8_t* data, size_t size);
    bool parseKeyboard(const uint8_t* data, size_t size);

    static constexpr uint8_t EVENT_MOUSE_MOVE  = 0x01;
    static constexpr uint8_t EVENT_MOUSE_CLICK = 0x02;
    static constexpr uint8_t EVENT_KEYBOARD    = 0x03;

    static constexpr size_t MIN_PACKET_SIZE = 1;  // at least event type
    static constexpr size_t MOUSE_MOVE_SIZE = 1 + 8 + 8;   // type + 2 doubles
    static constexpr size_t MOUSE_CLICK_SIZE = 1 + 4 + 1;  // type + int + bool
    static constexpr size_t KEYBOARD_SIZE   = 1 + 2 + 1;   // type + WORD + bool
};
