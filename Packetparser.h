#pragma once

#include <cstdint>
#include <cstring>
#include <functional>
#include <span>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

// ── Protocol wire-format constants ────────────────────────────────────────────
//
//  Super Packet layout:
//
//  +──────────────+──────────────────────────────────────────────────────────+
//  |  TotalSize   |  [Type | Timestamp | PayloadSize | Payload]  [...]      |
//  |   4 bytes LE |   1 B  |  8 bytes  |   4 bytes   |  N bytes             |
//  +──────────────+──────────────────────────────────────────────────────────+
//
//  These are defined as globals so both PacketAssembler and PacketParser
//  share a single source of truth without duplication.

inline constexpr std::size_t kTotalSizeFieldBytes = 4;   ///< Outer Super Packet header
inline constexpr std::size_t kTypeFieldBytes = 1;   ///< Sub-packet type tag
inline constexpr std::size_t kTimestampFieldBytes = 8;   ///< QPC millisecond timestamp
inline constexpr std::size_t kPayloadSizeFieldBytes = 4;   ///< Sub-packet payload length
inline constexpr std::size_t kSubPacketHeaderBytes =
kTypeFieldBytes + kTimestampFieldBytes + kPayloadSizeFieldBytes;  ///< 13 bytes total

// ── PacketType ────────────────────────────────────────────────────────────────

enum class PacketType : uint8_t
{
    Screen = 0x01,
    Audio = 0x02,
    Mouse = 0x03,
    Keyboard = 0x04,
    Clipboard = 0x05,
};

// ── ParsedPacket ──────────────────────────────────────────────────────────────

/**
 * Zero-copy view of a single parsed sub-packet.
 * The span points directly into the original input buffer — no allocation.
 * Do not use payload after the source vector is destroyed or mutated.
 */
struct ParsedPacket
{
    PacketType               type;       ///< Decoded type tag
    uint64_t                 timestamp;  ///< QPC-derived capture time in milliseconds
    std::span<const uint8_t> payload;    ///< Non-owning view of the raw payload bytes
};

// ── Callback type ─────────────────────────────────────────────────────────────

using PacketCallback = std::function<void(const ParsedPacket&)>;

// ── PacketParser ──────────────────────────────────────────────────────────────

/**
 * PacketParser
 *
 * Deconstructs a Super Packet binary buffer and dispatches each sub-packet
 * to the registered callback for its PacketType.
 *
 * Usage
 * ─────
 *   PacketParser parser;
 *   parser.registerCallback(PacketType::Screen, onScreen);
 *   parser.registerCallback(PacketType::Audio,  onAudio);
 *   parser.parse(receivedBuffer);
 */
class PacketParser
{
public:
    PacketParser() = default;
    ~PacketParser() = default;

    /**
     * Register (or replace) the handler for a given PacketType.
     * Pass an empty std::function{} to deregister.
     */
    void registerCallback(PacketType type, PacketCallback callback);

    /**
     * Parse a complete Super Packet and dispatch sub-packets to callbacks.
     *
     * @throws std::runtime_error on any structural malformation.
     */
    void parse(const std::vector<uint8_t>& buffer) const;

private:
    static uint32_t readU32LE(const uint8_t* src) noexcept;
    static uint64_t readU64LE(const uint8_t* src) noexcept;
    static uint8_t  readU8(const uint8_t* src) noexcept;

    std::unordered_map<uint8_t, PacketCallback> m_callbacks;
};