#include "Buffer.h"
#include <cstring>

Buffer::Buffer(size_t capacity) : m_capacity(capacity), m_size(0)
{
	m_data = new uint8_t[m_capacity];
}

Buffer::~Buffer()
{
	delete[] m_data;
}


void Buffer::setSize(size_t new_size)
{
	if (new_size <= m_capacity)
	{
		m_size = new_size;
	}
}

void Buffer::reset()
{
	m_size = 0;
	timestamp = 0;
	isKeyFrame = false;
}