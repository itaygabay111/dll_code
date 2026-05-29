#include "ScreenCapturer.h"
#include <stdexcept>
#include <string>

// ── Win32 error helper ────────────────────────────────────────────────────────

static std::string lastWin32Error()
{
    const DWORD code = ::GetLastError();
    if (code == 0) return "(no error)";

    char* buf = nullptr;
    ::FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
        FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code,
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<LPSTR>(&buf), 0, nullptr);

    std::string msg = buf ? buf : "(unknown error)";
    if (buf) ::LocalFree(buf);
    while (!msg.empty() && (msg.back() == '\n' || msg.back() == '\r'))
        msg.pop_back();
    return msg + " (code " + std::to_string(code) + ")";
}

// ── Constructor / Destructor ──────────────────────────────────────────────────

ScreenCapturer::ScreenCapturer()
{
    // Cache QPC frequency once — QueryPerformanceFrequency is expensive
    // and the value is constant for the lifetime of the process.
    LARGE_INTEGER freq;
    ::QueryPerformanceFrequency(&freq);
    m_qpcFrequency = static_cast<uint64_t>(freq.QuadPart);

    const int w = ::GetSystemMetrics(SM_CXSCREEN);
    const int h = ::GetSystemMetrics(SM_CYSCREEN);
    if (w <= 0 || h <= 0)
        throw std::runtime_error("ScreenCapturer: invalid screen dimensions");
    init(w, h);
}

ScreenCapturer::~ScreenCapturer() noexcept
{
    cleanup();
}

// ── Private: timing ───────────────────────────────────────────────────────────

uint64_t ScreenCapturer::getCurrentTimestamp() const noexcept
{
    LARGE_INTEGER now;
    ::QueryPerformanceCounter(&now);
    // Convert to milliseconds using the cached frequency.
    return static_cast<uint64_t>((now.QuadPart * 1000ULL) / m_qpcFrequency);
}

bool ScreenCapturer::shouldCapture(uint64_t now) noexcept
{
    if (m_targetFPS <= 0) return true;

    const uint64_t msPerFrame = 1000ULL / static_cast<uint64_t>(m_targetFPS);
    if (now - m_lastCaptureTime >= msPerFrame)
    {
        m_lastCaptureTime = now;
        return true;
    }
    return false;
}

// ── Private: GDI resource management ─────────────────────────────────────────

void ScreenCapturer::init(int width, int height)
{
    cleanup();   // Release any existing resources first

    m_screenDC = ::GetDC(nullptr);
    if (!m_screenDC)
        throw std::runtime_error("ScreenCapturer::init: GetDC failed: " + lastWin32Error());

    m_memDC = ::CreateCompatibleDC(m_screenDC);
    if (!m_memDC)
    {
        ::ReleaseDC(nullptr, m_screenDC);
        m_screenDC = nullptr;
        throw std::runtime_error("ScreenCapturer::init: CreateCompatibleDC failed: " + lastWin32Error());
    }

    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = height;  // positive = bottom-up (required for CreateDIBSection)
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* pBits = nullptr;
    m_bitmap = ::CreateDIBSection(m_memDC, &bmi, DIB_RGB_COLORS, &pBits, nullptr, 0);
    if (!m_bitmap)
    {
        ::DeleteDC(m_memDC);             m_memDC = nullptr;
        ::ReleaseDC(nullptr, m_screenDC); m_screenDC = nullptr;
        throw std::runtime_error("ScreenCapturer::init: CreateDIBSection failed: " + lastWin32Error());
    }

    m_oldBitmap = static_cast<HBITMAP>(::SelectObject(m_memDC, m_bitmap));
    m_width = width;
    m_height = height;
}

void ScreenCapturer::cleanup() noexcept
{
    // FIX: null every handle after release to prevent double-free when
    // cleanup() is called from init() (on resolution change) and then
    // again from the destructor.
    if (m_memDC && m_oldBitmap)
    {
        ::SelectObject(m_memDC, m_oldBitmap);
        m_oldBitmap = nullptr;
    }
    if (m_bitmap)
    {
        ::DeleteObject(m_bitmap);
        m_bitmap = nullptr;
    }
    if (m_memDC)
    {
        ::DeleteDC(m_memDC);
        m_memDC = nullptr;
    }
    if (m_screenDC)
    {
        ::ReleaseDC(nullptr, m_screenDC);
        m_screenDC = nullptr;
    }
    m_width = 0;
    m_height = 0;
}

// ── Public: capture ───────────────────────────────────────────────────────────

bool ScreenCapturer::capture(std::vector<uint8_t>& outBuffer, uint64_t& timestamp)
{
    // ── 1. FPS pacing ─────────────────────────────────────────────────────────
    const uint64_t now = getCurrentTimestamp();
    if (!shouldCapture(now))
        return false;   // Too early — caller should skip this tick

    // ── 2. Resolution-change detection ───────────────────────────────────────
    const int currentW = ::GetSystemMetrics(SM_CXSCREEN);
    const int currentH = ::GetSystemMetrics(SM_CYSCREEN);
    if (currentW != m_width || currentH != m_height)
        init(currentW, currentH);

    // ── 3. BitBlt screen → memory DC ─────────────────────────────────────────
    //  CAPTUREBLT includes layered / DWM-composited windows (tooltips, etc.)
    if (!::BitBlt(m_memDC, 0, 0, m_width, m_height,
        m_screenDC, 0, 0, SRCCOPY | CAPTUREBLT))
        throw std::runtime_error("ScreenCapturer::capture: BitBlt failed: " + lastWin32Error());

    // ── 4. Timestamp — taken right after BitBlt ───────────────────────────────
    //  This is the tightest possible AV-sync anchor; the pixels are stable
    //  in the memory DC at this point.
    timestamp = getCurrentTimestamp();

    // ── 5. Resize output buffer only when necessary ───────────────────────────
    const std::size_t required = static_cast<std::size_t>(m_width) * m_height * 4;
    if (outBuffer.size() != required)
        outBuffer.resize(required);

    // ── 6. GetDIBits with negative biHeight → top-down row order ─────────────
    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = m_width;
    bmi.bmiHeader.biHeight = -m_height;  // NEGATIVE = top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    if (!::GetDIBits(m_memDC, m_bitmap, 0,
        static_cast<UINT>(m_height),
        outBuffer.data(), &bmi, DIB_RGB_COLORS))
        throw std::runtime_error("ScreenCapturer::capture: GetDIBits failed: " + lastWin32Error());

    return true;
}