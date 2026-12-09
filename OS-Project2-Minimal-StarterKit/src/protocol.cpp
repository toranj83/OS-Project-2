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

bool send_message(int fd, MsgType type, const void* payload, std::size_t len) {
    std::uint8_t header[12];
    std::uint32_t t = static_cast<std::uint32_t>(type);
    std::uint64_t l = len;
    std::memcpy(header, &t, 4);
    std::memcpy(header + 4, &l, 8);
    if (!write_full(fd, header, sizeof header)) return false;
    return len == 0 || write_full(fd, payload, len);
}

IoResult recv_message(int fd, MsgType& type, std::vector<std::uint8_t>& payload) {
    std::uint8_t header[12];
    IoResult r = read_full(fd, header, sizeof header);
    if (r != IoResult::Ok) return r;  // Eof here = clean end of stream

    std::uint32_t t;
    std::uint64_t l;
    std::memcpy(&t, header, 4);
    std::memcpy(&l, header + 4, 8);
    if (l > kMaxPayload) {
        errno = EMSGSIZE;
        return IoResult::Error;
    }
    type = static_cast<MsgType>(t);
    payload.assign(static_cast<std::size_t>(l), 0);
    if (l > 0) {
        r = read_full(fd, payload.data(), payload.size());
        if (r == IoResult::Eof) return IoResult::Truncated;  // header but no body
        if (r != IoResult::Ok) return r;
    }
    return IoResult::Ok;
}