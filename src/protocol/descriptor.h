#ifndef BACKCHANNEL_DESCRIPTOR_H
#define BACKCHANNEL_DESCRIPTOR_H

#include <unistd.h>

class FileDescriptor {
private:
    int fd_= -1;
    void reset() noexcept { if (fd_ >= 0) ::close(fd_); fd_ = -1; }
public:
    FileDescriptor() = default;
    explicit FileDescriptor(int fd) noexcept : fd_(fd) {}
    ~FileDescriptor() { reset(); }

    FileDescriptor(const FileDescriptor&) = delete;
    FileDescriptor& operator=(const FileDescriptor&) = delete;

    FileDescriptor(FileDescriptor&& other) noexcept : fd_(other.release()) {}
    FileDescriptor& operator=(FileDescriptor&& other) noexcept {
        if (this != &other) { reset(); fd_ = other.release(); }
        return *this;
    }

    int get() const noexcept { return fd_; }
    bool valid() const noexcept { return fd_ >= 0; }
    int release() noexcept { int fd = fd_; fd_ = -1; return fd; }
};

#endif // BACKCHANNEL_DESCRIPTOR_H
