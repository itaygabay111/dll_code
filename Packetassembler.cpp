#include "PacketAssembler.h"

#include <cstring>
#include <limits>
#include <stdexcept>

// ── Private write helpers ─────────────────────────────────────────────────────

void PacketAssembler::writeU32LE(uint8_t* dest, uint32_t value) noexcept
{
    // Explicit byte-by-byte write — correct on both LE and BE hosts,
    // no UB, and the compiler reduces it to a single store on x86/x64.
    dest[0] = static_cast<uint8_t>((value >> 0) & 0xFF);
    dest[1] = static_cast<uint8_t>((value >> 8) & 0xFF);
    dest[2] = static_cast<uint8_t>((value >> 16) & 0xFF);
    dest[3] = static_cast<uint8_t>((value >> 24) & 0xFF);
}

void PacketAssembler::writeU64LE(uint8_t* dest, uint64_t value) noexcept
{
    // FIX: memcpy writes host byte order — use explicit bytes instead.
    // This mirrors PacketParser::readU64LE which also uses memcpy (LE-only).
    // Using the same explicit approach here makes both sides consistent and
    // safe on any future big-endian port.
    for (int i = 0; i < 8; ++i)
        dest[i] = static_cast<uint8_t>((value >> (i * 8)) & 0xFF);
}

// ── Public API ────────────────────────────────────────────────────────────────

void PacketAssembler::beginPacket(std::size_t reserveBytes)
{
    m_buffer.clear();

    if (reserveBytes > 0)
        m_buffer.reserve(reserveBytes);

    // Reserve the first 4 bytes for the Total Size field.
    // finalize() will back-fill the real value once all sub-packets are added.
    m_buffer.resize(kTotalSizeFieldBytes, 0x00);

    m_begun = true;
}

void PacketAssembler::addSubPacket(PacketType type,
    const std::vector<uint8_t>& payload,
    uint64_t timestamp)
{
    if (!m_begun)
        throw std::logic_error(
            "PacketAssembler::addSubPacket: beginPacket() must be called first");

    if (payload.size() > static_cast<std::size_t>((std::numeric_limits<uint32_t>::max)()))
        throw std::length_error(
            "PacketAssembler::addSubPacket: payload size (" +
            std::to_string(payload.size()) +
            ") exceeds uint32 max — cannot be encoded in 4 bytes");

    // ── 1. Type tag (1 byte) ──────────────────────────────────────────────────
    m_buffer.push_back(static_cast<uint8_t>(type));

    // ── 2. Timestamp (8 bytes LE) ─────────────────────────────────────────────
    {
        const std::size_t offset = m_buffer.size();
        m_buffer.resize(offset + kTimestampFieldBytes);
        writeU64LE(m_buffer.data() + offset, timestamp);
    }

    // ── 3. Payload size (4 bytes LE) ──────────────────────────────────────────
    {
        const std::size_t offset = m_buffer.size();
        m_buffer.resize(offset + kPayloadSizeFieldBytes);
        writeU32LE(m_buffer.data() + offset, static_cast<uint32_t>(payload.size()));
    }

    // ── 4. Payload (bulk copy — single memcpy for trivially-copyable uint8_t) ─
    m_buffer.insert(m_buffer.end(), payload.begin(), payload.end());
}

const std::vector<uint8_t>& PacketAssembler::finalize()
{
    if (!m_begun)
        throw std::logic_error(
            "PacketAssembler::finalize: beginPacket() must be called first");

    // Back-fill the 4-byte Total Size field at the front of the buffer.
    // Total = everything after the 4-byte outer header.
    const std::size_t totalPayloadSize = m_buffer.size() - kTotalSizeFieldBytes;
    writeU32LE(m_buffer.data(), static_cast<uint32_t>(totalPayloadSize));

    m_begun = false;   // Force beginPacket() before next use

    return m_buffer;   // Const-ref — caller must copy before next beginPacket()
}