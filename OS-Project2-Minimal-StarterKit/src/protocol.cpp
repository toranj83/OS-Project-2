#include "protocol.hpp"

// TODO: Implement the communication protocol you design.
#include <cerrno>
#include <cstring>
#include <unistd.h>

IoResult read_full(int fd, void* buf, std::size_t len) {
    auto* p = static_cast<std::uint8_t*>(buf);
    std::size_t got = 0;
    while (got < len) {
        ssize_t r = ::read(fd, p + got, len - got);
        if (r > 0) {
            got += static_cast<std::size_t>(r);
        } else if (r == 0) {
            return got == 0 ? IoResult::Eof : IoResult::Truncated;
        } else if (errno != EINTR) {
            return IoResult::Error;
        }
    }
    return IoResult::Ok;
}

bool write_full(int fd, const void* buf, std::size_t len) {
    const auto* p = static_cast<const std::uint8_t*>(buf);
    std::size_t sent = 0;
    while (sent < len) {
        ssize_t w = ::write(fd, p + sent, len - sent);
        if (w > 0) {
            sent += static_cast<std::size_t>(w);
        } else if (w < 0 && errno == EINTR) {
            continue;
        } else {
            if (w == 0) errno = EIO;
            return false;
        }
    }
    return true;
}