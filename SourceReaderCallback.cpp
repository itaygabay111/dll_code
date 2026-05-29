#include "SourceReaderCallback.h"
#include "CaptureEngine.h"
#include <iostream>

SourceReaderCallback::SourceReaderCallback(CaptureEngine* owner)
    : m_owner(owner)
{
}

STDMETHODIMP SourceReaderCallback::QueryInterface(REFIID riid, void** ppv)
{
    if (!ppv)
    {
        return E_POINTER;
    }

    if (riid == __uuidof(IUnknown) ||
        riid == __uuidof(IMFSourceReaderCallback))
    {
        *ppv = static_cast<IMFSourceReaderCallback*>(this);
        AddRef();
        return S_OK;
    }

    *ppv = nullptr;
    return E_NOINTERFACE;
}

STDMETHODIMP_(ULONG) SourceReaderCallback::AddRef()
{
    return ++m_refCount;
}

STDMETHODIMP_(ULONG) SourceReaderCallback::Release()
{
    ULONG ref = --m_refCount;
    if (ref == 0)
    {
        delete this;
    }
    return ref;
}

STDMETHODIMP SourceReaderCallback::OnReadSample(
    HRESULT hrStatus,
    DWORD dwStreamIndex,
    DWORD dwStreamFlags,
    LONGLONG llTimestamp,
    IMFSample* pSample)
{
    std::cout << "[DEBUG] OnReadSample fired! Sample: " << (pSample ? "YES" : "NO") << std::endl;

    if (FAILED(hrStatus)) {
        std::cout << "[DEBUG] hrStatus Error: " << std::hex << hrStatus << std::endl;
        return S_OK;
    }

    if (FAILED(hrStatus)) {
        return S_OK;
    }

    if (dwStreamFlags & MF_SOURCE_READERF_ENDOFSTREAM) {
        return S_OK;
    }

    if (m_owner && pSample) {
        UINT32 isCleanPoint = 0;
        pSample->GetUINT32(MFSampleExtension_CleanPoint, &isCleanPoint);

        bool isKey = (isCleanPoint != 0);

        m_owner->onSample(pSample, llTimestamp, isKey);
    }

    if (m_owner) {
        m_owner->requestNextSample();
    }

    return S_OK;
}

STDMETHODIMP SourceReaderCallback::OnEvent(DWORD, IMFMediaEvent*)
{
    // Not used in this minimal implementation
    return S_OK;
}

STDMETHODIMP SourceReaderCallback::OnFlush(DWORD)
{
    // Not used in this minimal implementation
    return S_OK;
}

