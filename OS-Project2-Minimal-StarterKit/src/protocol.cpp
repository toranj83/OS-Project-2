#include "protocol.hpp"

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

bool send_path(int fd, const std::string& path) {
    return send_message(fd, MsgType::Path, path.data(), path.size());
}

bool decode_path(const std::vector<std::uint8_t>& payload, std::string& path) {
    path.assign(payload.begin(), payload.end());
    return true;
}

bool send_array(int fd, std::uint64_t sequence,
                const std::vector<double>& values,
                const std::vector<std::uint8_t>& mask) {
    if (values.size() != mask.size()) {
        errno = EINVAL;
        return false;
    }
    const std::uint64_t n = values.size();
    std::vector<std::uint8_t> buf(16 + n * sizeof(double) + n);
    std::memcpy(buf.data(), &sequence, 8);
    std::memcpy(buf.data() + 8, &n, 8);
    if (n > 0) {
        std::memcpy(buf.data() + 16, values.data(), n * sizeof(double));
        std::memcpy(buf.data() + 16 + n * sizeof(double), mask.data(), n);
    }
    return send_message(fd, MsgType::Array, buf.data(), buf.size());
}

bool decode_array(const std::vector<std::uint8_t>& payload,
                  std::uint64_t& sequence,
                  std::vector<double>& values,
                  std::vector<std::uint8_t>& mask) {
    if (payload.size() < 16) return false;
    std::uint64_t n;
    std::memcpy(&sequence, payload.data(), 8);
    std::memcpy(&n, payload.data() + 8, 8);
    if (n > kMaxSamples) return false;
    if (payload.size() != 16 + n * sizeof(double) + n) return false;
    values.resize(n);
    mask.resize(n);
    if (n > 0) {
        std::memcpy(values.data(), payload.data() + 16, n * sizeof(double));
        std::memcpy(mask.data(), payload.data() + 16 + n * sizeof(double), n);
        for (std::uint8_t m : mask)
            if (m > 1) return false;  // mask must be strictly 0/1
    }
    return true;
}

bool send_chunk_result(int fd, std::uint64_t sequence, std::uint64_t chunk_count,
                       std::uint64_t window_size, const std::vector<double>& flat) {
    if (flat.size() != chunk_count * window_size) {
        errno = EINVAL;
        return false;
    }
    std::vector<std::uint8_t> buf(24 + flat.size() * sizeof(double));
    std::memcpy(buf.data(), &sequence, 8);
    std::memcpy(buf.data() + 8, &chunk_count, 8);
    std::memcpy(buf.data() + 16, &window_size, 8);
    if (!flat.empty())
        std::memcpy(buf.data() + 24, flat.data(), flat.size() * sizeof(double));
    return send_message(fd, MsgType::ChunkResult, buf.data(), buf.size());
}

bool decode_chunk_result(const std::vector<std::uint8_t>& payload,
                         std::uint64_t& sequence, std::uint64_t& chunk_count,
                         std::uint64_t& window_size, std::vector<double>& flat) {
    if (payload.size() < 24) return false;
    std::memcpy(&sequence, payload.data(), 8);
    std::memcpy(&chunk_count, payload.data() + 8, 8);
    std::memcpy(&window_size, payload.data() + 16, 8);
    if (chunk_count > kMaxSamples || window_size > kMaxSamples) return false;
    const std::uint64_t total = chunk_count * window_size;  // <= 1e10, no overflow
    if (total > kMaxSamples) return false;
    if (payload.size() != 24 + total * sizeof(double)) return false;
    flat.resize(total);
    if (total > 0)
        std::memcpy(flat.data(), payload.data() + 24, total * sizeof(double));
    return true;
}

bool send_worker_reply(int fd, std::uint64_t window_id,
                       const std::vector<double>& values) {
    const std::uint64_t count = values.size();
    std::vector<std::uint8_t> buf(16 + count * sizeof(double));
    std::memcpy(buf.data(), &window_id, 8);
    std::memcpy(buf.data() + 8, &count, 8);
    if (count > 0)
        std::memcpy(buf.data() + 16, values.data(), count * sizeof(double));
    return send_message(fd, MsgType::WorkerReply, buf.data(), buf.size());
}

bool decode_worker_reply(const std::vector<std::uint8_t>& payload,
                         std::uint64_t& window_id, std::vector<double>& values) {
    if (payload.size() < 16) return false;
    std::uint64_t count;
    std::memcpy(&window_id, payload.data(), 8);
    std::memcpy(&count, payload.data() + 8, 8);
    if (count > kMaxSamples) return false;
    if (payload.size() != 16 + count * sizeof(double)) return false;
    values.resize(count);
    if (count > 0)
        std::memcpy(values.data(), payload.data() + 16, count * sizeof(double));
    return true;
}

bool send_end(int fd, std::uint64_t total_rows) {
    return send_message(fd, MsgType::End, &total_rows, sizeof total_rows);
}

bool decode_end(const std::vector<std::uint8_t>& payload, std::uint64_t& total_rows) {
    if (payload.size() != 8) return false;
    std::memcpy(&total_rows, payload.data(), 8);
    return true;
}

bool send_error(int fd, std::uint32_t code, const std::string& text) {
    std::vector<std::uint8_t> buf(4 + text.size());
    std::memcpy(buf.data(), &code, 4);
    if (!text.empty()) std::memcpy(buf.data() + 4, text.data(), text.size());
    return send_message(fd, MsgType::Error, buf.data(), buf.size());
}

bool decode_error(const std::vector<std::uint8_t>& payload,
                  std::uint32_t& code, std::string& text) {
    if (payload.size() < 4) return false;
    std::memcpy(&code, payload.data(), 4);
    text.assign(payload.begin() + 4, payload.end());
    return true;
}