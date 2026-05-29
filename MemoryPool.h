#pragma once
#include <queue>
#include <mutex>
#include <memory>
#include "Buffer.h"

class MemoryPool {
public:
    static MemoryPool& getInstance();

    ~MemoryPool();

    void init(size_t count, size_t cap);

    std::shared_ptr<Buffer> acquireBuffer();

private:
    MemoryPool() = default;
    MemoryPool(const MemoryPool&) = delete;
    MemoryPool& operator=(const MemoryPool&) = delete;

    void releaseBuffer(Buffer* buf);

    std::queue<Buffer*> m_freeBuffers;
    std::mutex m_mutex;
    bool m_initialized = false;
};