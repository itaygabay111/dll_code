#pragma once

#include "PacketParser.h"  // PacketType enum + all k* wire-format constants
// (kTotalSizeFieldBytes, kTypeFieldBytes,
//  kTimestampFieldBytes, kPayloadSizeFieldBytes,
//  kSubPacketHeaderBytes)

#include <cstdint>
#include <stdexcept>
#include <vector>

/**
 * PacketAssembler
 *
 * Constructs Super Packet binary buffers that exactly match the TLV layout
 * consumed by PacketParser.
 *
 * Wire layout per sub-packet:
 *   [Type : 1 B] [Timestamp : 8 B LE] [PayloadSize : 4 B LE] [Payload : N B]
 *
 * Typical usage
 * ─────────────
 *   PacketAssembler assembler;
 *   assembler.beginPacket();
 *   assembler.addSubPacket(PacketType::Screen, jpegBuffer, captureTimestamp);
 *   assembler.addSubPacket(PacketType::Audio,  pcmBuffer,  audioTimestamp);
 *   const std::vector<uint8_t> wire = assembler.finalize();  // value-copy!
 *   socket.sendPacket(wire);
 *
 * IMPORTANT: finalize() returns a const-ref to the internal buffer.
 * Always copy it to a local vector before calling beginPacket() again.
 */
    class PacketAssembler
{
public:
    PacketAssembler() = default;
    ~PacketAssembler() = default;

    /**
     * Start a new Super Packet.
     * Clears the internal buffer and reserves the 4-byte Total Size slot.
     *
     * @param reserveBytes  Optional capacity hint to avoid reallocation.
     */
    void beginPacket(std::size_t reserveBytes = 0);

    /**
     * Append a sub-packet with an embedded timestamp.
     *
     * Wire layout: [type:1B][timestamp:8B LE][payloadSize:4B LE][payload:NB]
     *
     * @param type       PacketType tag.
     * @param payload    Raw bytes.  Empty payloads (size 0) are valid.
     * @param timestamp  QPC-derived capture time in milliseconds.
     *
     * @throws std::logic_error   If called before beginPacket().
     * @throws std::length_error  If payload.size() > UINT32_MAX.
     */
    void addSubPacket(PacketType                  type,
        const std::vector<uint8_t>& payload,
        uint64_t                    timestamp);

    /**
     * Finalise and return the complete wire buffer.
     *
     * Back-fills the 4-byte Total Size header.  Returns a const-ref to the
     * internal buffer — zero copy.  The reference is valid until the next
     * call to beginPacket() or the destructor.
     *
     * ALWAYS copy the result before calling beginPacket() again:
     *   const std::vector<uint8_t> wire = assembler.finalize();
     *
     * @throws std::logic_error  If called before beginPacket().
     */
    const std::vector<uint8_t>& finalize();

private:
    // NOTE: Do NOT redeclare kTotalSizeFieldBytes / kTypeFieldBytes etc. here.
    // They are already defined as inline constexpr globals in PacketParser.h
    // which this header includes.  Redeclaring them as static members causes
    // silent shadowing and potential inconsistencies.

    static void writeU32LE(uint8_t* dest, uint32_t value) noexcept;
    static void writeU64LE(uint8_t* dest, uint64_t value) noexcept;

    std::vector<uint8_t> m_buffer;
    bool                 m_begun = false;
};