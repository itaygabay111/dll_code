#include "MemoryPool.h"

MemoryPool& MemoryPool::getInstance() {
    static MemoryPool instance;
    return instance;
}

MemoryPool::~MemoryPool() {
    std::lock_guard<std::mutex> lock(m_mutex);
    while (!m_freeBuffers.empty()) {
        Buffer* buf = m_freeBuffers.front();
        m_freeBuffers.pop();
        delete buf;
    }
}

void MemoryPool::init(size_t count, size_t cap) {
    std::lock_guard<std::mutex> lock(m_mutex);

    // Prevent re-initialization; buffers are fixed-size for the process lifetime.
    if (m_initialized) {
        return;
    }

    for (size_t i = 0; i < count; ++i) {
        Buffer* buf = new Buffer(cap);
        m_freeBuffers.push(buf);
    }

    m_initialized = true;
}

std::shared_ptr<Buffer> MemoryPool::acquireBuffer() {
    std::lock_guard<std::mutex> lock(m_mutex);

    if (m_freeBuffers.empty()) {
        return nullptr;
    }

    Buffer* buf = m_freeBuffers.front();
    m_freeBuffers.pop();

    return std::shared_ptr<Buffer>(buf, [this](Buffer* b) {
        this->releaseBuffer(b);
        });
}

void MemoryPool::releaseBuffer(Buffer* buf) {
    std::lock_guard<std::mutex> lock(m_mutex);

    if (buf) {
        // Reset buffer state before returning it to the pool
        buf->reset();

        m_freeBuffers.push(buf);
    }
}