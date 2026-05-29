#include "PacketParser.h"

#include <cstdio>
#include <stdexcept>
#include <string>

// ── Diagnostic helper ─────────────────────────────────────────────────────────

static std::string hexDump(const uint8_t* data, std::size_t size,
    std::size_t maxBytes = 32)
{
    std::string out;
    const std::size_t n = (size < maxBytes) ? size : maxBytes;
    char buf[4];
    for (std::size_t i = 0; i < n; ++i)
    {
        std::snprintf(buf, sizeof(buf), "%02X ", data[i]);
        out += buf;
    }
    if (size > maxBytes) out += "...";
    return out;
}

// ── Private static read helpers ───────────────────────────────────────────────

uint32_t PacketParser::readU32LE(const uint8_t* src) noexcept
{
    uint32_t value = 0;
    std::memcpy(&value, src, sizeof(value));
    return value;
}

uint64_t PacketParser::readU64LE(const uint8_t* src) noexcept
{
    uint64_t value = 0;
    std::memcpy(&value, src, sizeof(value));
    return value;
}

uint8_t PacketParser::readU8(const uint8_t* src) noexcept
{
    return *src;
}

// ── Public API ────────────────────────────────────────────────────────────────

void PacketParser::registerCallback(PacketType type, PacketCallback callback)
{
    const uint8_t key = static_cast<uint8_t>(type);
    if (callback)
        m_callbacks[key] = std::move(callback);
    else
        m_callbacks.erase(key);
}

void PacketParser::parse(const std::vector<uint8_t>& buffer) const
{
    const uint8_t* const data = buffer.data();
    const std::size_t    bufSize = buffer.size();

    // ── 1. Validate outer 4-byte Total Size header ────────────────────────────
    if (bufSize < kTotalSizeFieldBytes)
        throw std::runtime_error(
            "PacketParser::parse: buffer too short for total-size header (got " +
            std::to_string(bufSize) + " bytes) | hex: [" + hexDump(data, bufSize) + "]");

    const uint32_t    declaredSize = readU32LE(data);
    const std::size_t payloadStart = kTotalSizeFieldBytes;
    const std::size_t payloadEnd = payloadStart + declaredSize;

    if (payloadEnd > bufSize)
        throw std::runtime_error(
            "PacketParser::parse: declared size (" + std::to_string(declaredSize) +
            ") exceeds available buffer (" +
            std::to_string(bufSize - kTotalSizeFieldBytes) + " bytes after header)"
            " | first bytes: [" + hexDump(data, bufSize) + "]");

    // ── 2. Walk sub-packet sequence ───────────────────────────────────────────
    std::size_t cursor = payloadStart;

    while (cursor < payloadEnd)
    {
        const std::size_t remaining = payloadEnd - cursor;

        // Need at least 13 bytes for a sub-packet header (1+8+4)
        if (remaining < kSubPacketHeaderBytes)
            throw std::runtime_error(
                "PacketParser::parse: truncated sub-packet header at offset " +
                std::to_string(cursor) + " — need " +
                std::to_string(kSubPacketHeaderBytes) + " bytes, only " +
                std::to_string(remaining) + " remain"
                " | bytes: [" + hexDump(data + cursor, remaining) + "]");

        // ── a. Type (1 byte) ──────────────────────────────────────────────────
        const uint8_t  rawType = readU8(data + cursor);

        // ── b. Timestamp (8 bytes LE) ─────────────────────────────────────────
        const uint64_t timestamp = readU64LE(data + cursor + kTypeFieldBytes);

        // ── c. Payload size (4 bytes LE) ──────────────────────────────────────
        const uint32_t payloadSize = readU32LE(
            data + cursor + kTypeFieldBytes + kTimestampFieldBytes);

        cursor += kSubPacketHeaderBytes;   // advance past [type|timestamp|payloadSize]

        // ── d. Bounds-check payload ───────────────────────────────────────────
        if (static_cast<std::size_t>(payloadSize) > (payloadEnd - cursor))
            throw std::runtime_error(
                "PacketParser::parse: sub-packet type 0x" +
                [rawType] { char b[3]; std::snprintf(b, sizeof(b), "%02X", rawType);
        return std::string(b); }() +
            " at offset " + std::to_string(cursor - kSubPacketHeaderBytes) +
            " claims payload size " + std::to_string(payloadSize) +
            " but only " + std::to_string(payloadEnd - cursor) + " remain"
            " | declaredSize=" + std::to_string(declaredSize) +
            " bufSize=" + std::to_string(bufSize));

        // ── e. Zero-copy span + dispatch ──────────────────────────────────────
        const std::span<const uint8_t> payloadSpan{ data + cursor, payloadSize };

        const auto it = m_callbacks.find(rawType);
        if (it != m_callbacks.end() && it->second)
        {
            it->second(ParsedPacket{
                static_cast<PacketType>(rawType),
                timestamp,
                payloadSpan
                });
        }
        // Unregistered types are silently skipped — forward-compatible.

        cursor += static_cast<std::size_t>(payloadSize);
    }
}