#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX            // Prevent Windows.h from defining min/max macros
#include <winsock2.h>
#include <ws2tcpip.h>

#include "PacketParser.h"   // kTotalSizeFieldBytes + PacketType constants

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

// Link against Winsock2 automatically (MSVC / MinGW)
#pragma comment(lib, "Ws2_32.lib")

// ── Tunable constants ─────────────────────────────────────────────────────────

/// Receive timeout in milliseconds.  Prevents the UI thread from blocking
/// forever when the remote peer stops sending (e.g. network interruption).
inline constexpr int kRecvTimeoutMs = 5'000;   // 5 seconds

/// Send timeout in milliseconds.  Guards against a stalled send on a
/// saturated link without silently dropping data.
inline constexpr int kSendTimeoutMs = 5'000;   // 5 seconds

/// Listen backlog for the server accept queue.
inline constexpr int kListenBacklog = 1;

// ── SocketManager ─────────────────────────────────────────────────────────────

/**
 * SocketManager
 *
 * Thin, RAII WinSock2 wrapper that turns a raw TCP stream into a
 * packet-aware channel whose framing matches PacketAssembler / PacketParser.
 *
 * Wire framing
 * ────────────
 *   [Total Size : 4 bytes LE]  [sub-packet data : Total Size bytes]
 *
 * sendPacket()    writes the whole vector in a loop (handles partial sends).
 * receivePacket() first reads exactly 4 bytes to learn the payload length,
 *                 then reads exactly that many bytes — no more, no less.
 *
 * Modes
 * ─────
 *   Server:  socketMgr.listen(port);    // blocks until a client connects
 *   Client:  socketMgr.connect(ip, port);
 *
 * Thread safety
 * ─────────────
 *   A single SocketManager instance must be used from one thread at a time.
 *   Use separate instances (or external locking) for concurrent send/receive.
 */
class SocketManager
{
public:
    SocketManager();
    ~SocketManager() noexcept;

    // Non-copyable (owns raw SOCKET handles)
    SocketManager(const SocketManager&) = delete;
    SocketManager& operator=(const SocketManager&) = delete;

    // Movable
    SocketManager(SocketManager&& other) noexcept;
    SocketManager& operator=(SocketManager&& other) noexcept;

    // ── Connection setup ──────────────────────────────────────────────────────

    /**
     * Server mode: bind, listen, and block until exactly one client connects.
     *
     * @param port  TCP port to listen on (1–65535).
     * @throws std::runtime_error on any WinSock failure.
     */
    void listen(int port);

    /**
     * Client mode: connect to a remote server.
     *
     * @param ip    IPv4 address string (e.g. "192.168.1.100").
     * @param port  TCP port the server is listening on.
     * @throws std::runtime_error on any WinSock failure or connection refusal.
     */
    void connect(const std::string& ip, int port);

    /**
     * Close the data socket (and, on the server, the listen socket).
     * Safe to call multiple times.
     */
    void disconnect() noexcept;

    /// Returns true if the data socket is open and connected.
    [[nodiscard]] bool isConnected() const noexcept;

    // ── Data transfer ─────────────────────────────────────────────────────────

    /**
     * Send a complete packet buffer over the socket.
     *
     * Loops until every byte in `packet` has been accepted by the kernel,
     * handling both partial sends and WSAEWOULDBLOCK transparently.
     *
     * @param packet  Buffer produced by PacketAssembler::finalize().
     * @return true   on success.
     * @return false  if the peer disconnected cleanly during the send.
     * @throws std::runtime_error on a hard socket error.
     */
    bool sendPacket(const std::vector<uint8_t>& packet);

    /**
     * Receive one complete packet from the socket.
     *
     * Reads the 4-byte Total Size header first, then reads exactly that many
     * additional bytes.  Blocks until the full packet arrives or the receive
     * timeout expires.
     *
     * @param outBuffer  Populated with the raw packet bytes on success
     *                   (including the 4-byte header so PacketParser can
     *                   consume it directly).
     * @return true   on success.
     * @return false  if the peer disconnected cleanly (recv returned 0).
     * @throws std::runtime_error on timeout or hard socket error.
     */
    bool receivePacket(std::vector<uint8_t>& outBuffer);


    // בתוך ה-class SocketManager תחת public:

private:
    // ── Helpers ───────────────────────────────────────────────────────────────

    /// Apply send/receive timeouts to `sock`.
    static void applyTimeouts(SOCKET sock);

    /// Build a human-readable WinSock error string for the last WSA error.
    static std::string wsaErrorString(int code);

    /// Throw std::runtime_error with the last WSA error embedded.
    [[noreturn]] static void throwWsaError(const char* context);

    /// Close a SOCKET handle safely, setting it to INVALID_SOCKET.
    static void closeSocket(SOCKET& sock) noexcept;

    // ── Core send/receive primitives (exact-byte loops) ───────────────────────

    /**
     * Send exactly `length` bytes from `data`, retrying on partial sends.
     * Returns false on clean peer disconnect; throws on error.
     */
    bool sendAll(const uint8_t* data, std::size_t length);

    /**
     * Receive exactly `length` bytes into `dest`, retrying on partial reads.
     * Returns false on clean peer disconnect; throws on timeout or error.
     */
    bool recvAll(uint8_t* dest, std::size_t length);

    // ── State ─────────────────────────────────────────────────────────────────

    SOCKET m_listenSocket = INVALID_SOCKET; ///< Server only: accept socket
    SOCKET m_dataSocket = INVALID_SOCKET; ///< Active data connection
    bool   m_wsaInitialised = false;        ///< WSAStartup succeeded
};