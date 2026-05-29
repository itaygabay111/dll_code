#pragma once
#include <cstdint>

class Buffer
{
public:
	Buffer(size_t capacity);
	~Buffer();

	uint8_t* getData() const { return m_data; }
	size_t getBufferCapacity() const { return m_capacity; }
	size_t getBufferSize() const { return m_size; }
	void setSize(size_t new_size);

	// Reset metadata and logical size for reuse by the memory pool
	void reset();

	long long timestamp = 0;
	bool isKeyFrame = false;
private:
	uint8_t* m_data;  // מצביע למערך של בתים
	size_t m_capacity;
	size_t m_size;
};
