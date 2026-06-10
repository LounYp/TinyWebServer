#include "buffer.h"

Buffer::Buffer(int initBufferSize)
	:buffer_(initBufferSize),
	readPos_(0),
	writePos_(0)
{

}

size_t Buffer::WritableBytes() const {
	return buffer_.size() - writePos_;
}

size_t Buffer::ReadableBytes() const {
	return writePos_ - readPos_;
}

size_t Buffer::PrependableBytes() const {
	return readPos_;
}

const char* Buffer::Peek() const {
	return BeginPtr_() + readPos_;
}

void Buffer::EnsureWriteable(size_t len) {
	if (WritableBytes() < len) {
		MakeSpace_(len);
	}
}

void Buffer::HasWritten(size_t len) {
	writePos_ += len;
}

void Buffer::Retrieve(size_t len) {
	assert(len <= ReadableBytes());
	readPos_ += len;
}

void Buffer::RetrieveUntil(const char* end) {
	assert(Peek() <= end);
	Retrieve(end - Peek());
}

void Buffer::RetrieveAll() {
	readPos_ = 0;
	writePos_ = 0;
}

std::string Buffer::RetrieveAllToStr() {
	std::string str(Peek(), ReadableBytes());
	RetrieveAll();
	return str;
}

const char* Buffer::BeginWriteConst() const {
	return BeginPtr_() + writePos_;
}

char* Buffer::BeginWrite() {
	return BeginPtr_() + writePos_;
}

void Buffer::Append(const std::string& str) {
	Append(str.data(), str.size());
}

void Buffer::Append(const char* str, size_t len) {
	assert(str);
	EnsureWriteable(len);
	std::copy(str, str + len, BeginWrite());
	HasWritten(len);
}

void Buffer::Append(const void* data, size_t len) {
	Append(static_cast<const char*>(data), len);
}

void Buffer::Append(const Buffer& buff) {
	Append(buff.Peek(), buff.ReadableBytes());
}

ssize_t Buffer::ReadFd(int fd, int* Errno) {
	char extrabuf[65536];
	struct iovec iov[2];

	const size_t writable = WritableBytes();

	iov[0].iov_base = BeginPtr_() + writePos_;
	iov[0].iov_len = writable;

	iov[1].iov_base = extrabuf;
	iov[1].iov_len = sizeof(extrabuf);

	const int iovcnt = (writable < sizeof(extrabuf)) ? 2 : 1;

	ssize_t len = readv(fd, iov, iovcnt);

	if (len < 0) {
		*Errno = errno;
	}
	else if(static_cast<size_t>(len)<=writable){
		writePos_ += len;
	}
	else {
		writePos_ = buffer_.size();
		Append(extrabuf, len - writable);
	}

	return len;

}

ssize_t Buffer::WriteFd(int fd, int* Errno) {
	ssize_t len = write(fd, Peek(), ReadableBytes());
	if (len < 0) {
		*Errno = errno;
		return len;
	}
	readPos_ += len;
	return len;
	
}

char* Buffer::BeginPtr_() {
	return buffer_.data();
}

const char* Buffer::BeginPtr_()const {
	return buffer_.data();
}

void Buffer::MakeSpace_(size_t len) {
	if (PrependableBytes() + WritableBytes() < len) {
		buffer_.resize(writePos_ + len + 1);
	}
	else {
		size_t readable = ReadableBytes();
		std::copy(BeginPtr_() + readPos_,
			BeginPtr_() + writePos_,
			BeginPtr_());
		readPos_ = 0;
		writePos_ = readable;
		assert(readable == ReadableBytes());
	}
}