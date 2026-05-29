#include "SocketManager.h"

// Suppress Windows.h min/max macros that break std::numeric_limits<T>::max()
// and std::min / std::max from <algorithm>.
#undef min
#undef max

#include <algorithm>    // std::min
#include <cstring>
#include <limits>       // std::numeric_limits
#include <stdexcept>
#include <string>

// ── Private static helpers ────────────────────────────────────────────────────

std::string SocketManager::wsaErrorString(int code)
{
    char* buf = nullptr;
    ::FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
        FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        static_cast<DWORD>(code),
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<LPSTR>(&buf),
        0, nullptr);

    std::string msg = buf ? buf : "(unknown WSA error)";
    ::LocalFree(buf);

    // Trim trailing CR/LF that FormatMessage appends.
    while (!msg.empty() && (msg.back() == '\n' || msg.back() == '\r'))
        msg.pop_back();

    return msg + " (WSA " + std::to_string(code) + ")";
}

void SocketManager::throwWsaError(const char* context)
{
    throw std::runtime_error(
        std::string(context) + ": " + wsaErrorString(::WSAGetLastError()));
}

void SocketManager::closeSocket(SOCKET& sock) noexcept
{
    if (sock != INVALID_SOCKET)
    {
        ::shutdown(sock, SD_BOTH);
        ::closesocket(sock);
        sock = INVALID_SOCKET;
    }
}

void SocketManager::applyTimeouts(SOCKET sock)
{
    // WinSock timeout options take a DWORD in milliseconds.
    const DWORD recvMs = static_cast<DWORD>(kRecvTimeoutMs);
    const DWORD sendMs = static_cast<DWORD>(kSendTimeoutMs);

    if (::setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO,
        reinterpret_cast<const char*>(&recvMs),
        sizeof(recvMs)) == SOCKET_ERROR)
        throwWsaError("SocketManager::applyTimeouts SO_RCVTIMEO");

    if (::setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO,
        reinterpret_cast<const char*>(&sendMs),
        sizeof(sendMs)) == SOCKET_ERROR)
        throwWsaError("SocketManager::applyTimeouts SO_SNDTIMEO");
}

// ── Constructor / Destructor ──────────────────────────────────────────────────

SocketManager::SocketManager()
{
    WSADATA wsa{};
    const int rc = ::WSAStartup(MAKEWORD(2, 2), &wsa);
    if (rc != 0)
        throw std::runtime_error(
            "SocketManager: WSAStartup failed: " + wsaErrorString(rc));

    m_wsaInitialised = true;
}

SocketManager::~SocketManager() noexcept
{
    disconnect();
    if (m_wsaInitialised)
        ::WSACleanup();
}

// ── Move semantics ────────────────────────────────────────────────────────────

SocketManager::SocketManager(SocketManager&& other) noexcept
    : m_listenSocket(other.m_listenSocket)
    , m_dataSocket(other.m_dataSocket)
    , m_wsaInitialised(other.m_wsaInitialised)
{
    other.m_listenSocket = INVALID_SOCKET;
    other.m_dataSocket = INVALID_SOCKET;
    other.m_wsaInitialised = false;
}

SocketManager& SocketManager::operator=(SocketManager&& other) noexcept
{
    if (this != &other)
    {
        disconnect();
        if (m_wsaInitialised) ::WSACleanup();

        m_listenSocket = other.m_listenSocket;
        m_dataSocket = other.m_dataSocket;
        m_wsaInitialised = other.m_wsaInitialised;

        other.m_listenSocket = INVALID_SOCKET;
        other.m_dataSocket = INVALID_SOCKET;
        other.m_wsaInitialised = false;
    }
    return *this;
}

// ── Connection setup ──────────────────────────────────────────────────────────

void SocketManager::listen(int port)
{
    // ── 1. Create the listening socket ───────────────────────────────────────
    m_listenSocket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (m_listenSocket == INVALID_SOCKET)
        throwWsaError("SocketManager::listen socket()");

    // Allow address reuse so re-launching the server doesn't wait for TIME_WAIT.
    const BOOL reuse = TRUE;
    ::setsockopt(m_listenSocket, SOL_SOCKET, SO_REUSEADDR,
        reinterpret_cast<const char*>(&reuse), sizeof(reuse));

    // ── 2. Bind ───────────────────────────────────────────────────────────────
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = ::htons(static_cast<u_short>(port));
    addr.sin_addr.s_addr = INADDR_ANY;

    if (::bind(m_listenSocket,
        reinterpret_cast<sockaddr*>(&addr),
        sizeof(addr)) == SOCKET_ERROR)
    {
        closeSocket(m_listenSocket);
        throwWsaError("SocketManager::listen bind()");
    }

    // ── 3. Listen ─────────────────────────────────────────────────────────────
    if (::listen(m_listenSocket, kListenBacklog) == SOCKET_ERROR)
    {
        closeSocket(m_listenSocket);
        throwWsaError("SocketManager::listen listen()");
    }

    // ── 4. Block until one client connects ───────────────────────────────────
    sockaddr_in clientAddr{};
    int addrLen = sizeof(clientAddr);

    m_dataSocket = ::accept(m_listenSocket,
        reinterpret_cast<sockaddr*>(&clientAddr),
        &addrLen);

    if (m_dataSocket == INVALID_SOCKET)
    {
        closeSocket(m_listenSocket);
        throwWsaError("SocketManager::listen accept()");
    }

    // The listen socket is no longer needed; we support only one connection.
    closeSocket(m_listenSocket);

    applyTimeouts(m_dataSocket);
}

void SocketManager::connect(const std::string& ip, int port)
{
    // ── 1. Create socket ──────────────────────────────────────────────────────
    m_dataSocket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (m_dataSocket == INVALID_SOCKET)
        throwWsaError("SocketManager::connect socket()");

    // ── 2. Resolve the server address ─────────────────────────────────────────
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = ::htons(static_cast<u_short>(port));

    if (::inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) != 1)
    {
        closeSocket(m_dataSocket);
        throw std::runtime_error(
            "SocketManager::connect: invalid IPv4 address \"" + ip + "\"");
    }

    // ── 3. Connect ────────────────────────────────────────────────────────────
    if (::connect(m_dataSocket,
        reinterpret_cast<sockaddr*>(&addr),
        sizeof(addr)) == SOCKET_ERROR)
    {
        closeSocket(m_dataSocket);
        throwWsaError("SocketManager::connect connect()");
    }

    applyTimeouts(m_dataSocket);
}

void SocketManager::disconnect() noexcept
{
    closeSocket(m_dataSocket);
    closeSocket(m_listenSocket);
}

bool SocketManager::isConnected() const noexcept
{
    return m_dataSocket != INVALID_SOCKET;
}

// ── Core primitives ───────────────────────────────────────────────────────────

bool SocketManager::sendAll(const uint8_t* data, std::size_t length)
{
    std::size_t totalSent = 0;

    while (totalSent < length)
    {
        // Cast to int: send() on WinSock accepts an int for length.
        // Clamp to INT_MAX per call; the outer loop handles the rest.
        const std::size_t remaining_s = length - totalSent;
        const std::size_t clamped_s = std::min(remaining_s, static_cast<std::size_t>(std::numeric_limits<int>::max()));
        const int         toSend = static_cast<int>(clamped_s);

        const int sent = ::send(
            m_dataSocket,
            reinterpret_cast<const char*>(data + totalSent),
            toSend,
            0);

        if (sent == SOCKET_ERROR)
        {
            const int err = ::WSAGetLastError();

            if (err == WSAEWOULDBLOCK)
            {
                // Non-blocking send buffer full — yield and retry.
                ::Sleep(1);
                continue;
            }

            if (err == WSAECONNRESET || err == WSAECONNABORTED)
                return false;  // Peer disconnected

            throwWsaError("SocketManager::sendAll send()");
        }

        if (sent == 0)
            return false;  // Clean shutdown from peer

        totalSent += static_cast<std::size_t>(sent);
    }

    return true;
}

bool SocketManager::recvAll(uint8_t* dest, std::size_t length)
{
    std::size_t totalRecv = 0;

    while (totalRecv < length)
    {
        const std::size_t remaining_r = length - totalRecv;
        const std::size_t clamped_r = std::min(remaining_r, static_cast<std::size_t>(std::numeric_limits<int>::max()));
        const int         toRecv = static_cast<int>(clamped_r);

        const int received = ::recv(
            m_dataSocket,
            reinterpret_cast<char*>(dest + totalRecv),
            toRecv,
            0);

        if (received == SOCKET_ERROR)
        {
            const int err = ::WSAGetLastError();

            if (err == WSAETIMEDOUT)
                throw std::runtime_error(
                    "SocketManager::recvAll: receive timed out after " +
                    std::to_string(kRecvTimeoutMs) + " ms — peer may be unresponsive");

            if (err == WSAECONNRESET || err == WSAECONNABORTED)
                return false;  // Peer disconnected

            throwWsaError("SocketManager::recvAll recv()");
        }

        if (received == 0)
            return false;  // Clean TCP close from peer

        totalRecv += static_cast<std::size_t>(received);
    }

    return true;
}

// ── Public send / receive ─────────────────────────────────────────────────────

bool SocketManager::sendPacket(const std::vector<uint8_t>& packet)
{
    if (!isConnected())
        throw std::logic_error("SocketManager::sendPacket: not connected");

    if (packet.empty())
        return true;  // Nothing to send — not an error.

    return sendAll(packet.data(), packet.size());
}

bool SocketManager::receivePacket(std::vector<uint8_t>& outBuffer)
{
    if (!isConnected())
        throw std::logic_error("SocketManager::receivePacket: not connected");

    // ── 1. Read the 4-byte Total Size header ─────────────────────────────────
    uint8_t header[kTotalSizeFieldBytes]{};

    if (!recvAll(header, kTotalSizeFieldBytes))
        return false;  // Peer disconnected before sending the header

    // Decode little-endian uint32 — mirrors PacketParser::readU32LE exactly.
    uint32_t payloadSize = 0;
    std::memcpy(&payloadSize, header, sizeof(payloadSize));

#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
    payloadSize = ((payloadSize & 0x000000FFu) << 24)
        | ((payloadSize & 0x0000FF00u) << 8)
        | ((payloadSize & 0x00FF0000u) >> 8)
        | ((payloadSize & 0xFF000000u) >> 24);
#endif

    // ── 2. Allocate the full packet buffer (header + payload) ─────────────────
    //
    //  PacketParser::parse() expects the 4-byte header to be present in the
    //  buffer it receives, so we prepend it here before handing off to the
    //  caller.
    //
    const std::size_t totalBytes =
        kTotalSizeFieldBytes + static_cast<std::size_t>(payloadSize);

    outBuffer.resize(totalBytes);

    // Copy the already-read header into the front of the output buffer.
    std::memcpy(outBuffer.data(), header, kTotalSizeFieldBytes);

    // ── 3. Read exactly payloadSize bytes into the remainder ──────────────────
    if (payloadSize == 0)
        return true;  // Valid empty packet (e.g. heartbeat / ping)

    return recvAll(outBuffer.data() + kTotalSizeFieldBytes,
        static_cast<std::size_t>(payloadSize));
}

