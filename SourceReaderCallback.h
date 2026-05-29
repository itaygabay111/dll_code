#pragma once
#include <atomic>
#include <mfidl.h>
#include <mfreadwrite.h>



// Forward declaration to avoid circular dependency
class CaptureEngine;

// IMFSourceReaderCallback implementation used by CaptureEngine for async capture
class SourceReaderCallback final : public IMFSourceReaderCallback
{
public:
    explicit SourceReaderCallback(CaptureEngine* owner);

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;

    // IMFSourceReaderCallback
    STDMETHODIMP OnReadSample(HRESULT hrStatus, DWORD dwStreamIndex,
        DWORD dwStreamFlags, LONGLONG llTimestamp, IMFSample* pSample) override;

    STDMETHODIMP OnEvent(DWORD dwStreamIndex, IMFMediaEvent* pEvent) override;

    STDMETHODIMP OnFlush(DWORD dwStreamIndex) override;

private:
    std::atomic<ULONG> m_refCount{ 1 };
    CaptureEngine* m_owner; // non-owning, CaptureEngine lifetime must outlive callback
};

