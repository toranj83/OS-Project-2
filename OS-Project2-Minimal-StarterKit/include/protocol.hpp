#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Wire format (binary, host byte order; all processes run on the same machine):
//   header  : u32 type | u64 payload_length          (12 bytes)
//   payload : depends on type
//     PATH         : raw path bytes (length = header length)
//     ARRAY        : u64 sequence | u64 n | n * double | n * u8 mask
//     CHUNK_RESULT : u64 sequence | u64 chunk_count | u64 window_size
//                    | chunk_count * window_size * double   (windows in order)
//     WORKER_REPLY : u64 window_id | u64 count | count * double
//     END          : u64 total_rows
//     ERROR        : u32 code | message bytes

constexpr std::uint64_t kMaxPayload = 16ull << 20;  // sanity limit: 16 MiB
constexpr std::size_t kMaxSamples = 100000;

enum class MsgType : std::uint32_t {
    Path = 1,
    Array = 2,
    ChunkResult = 3,
    WorkerReply = 4,
    End = 5,
    Error = 6
};

enum class IoResult {
    Ok,         // everything was read
    Eof,        // clean EOF before the first byte
    Truncated,  // EOF in the middle of a message
    Error       // read error or invalid length (errno is set)
};

// Low-level helpers: loop on partial I/O, retry on EINTR.
IoResult read_full(int fd, void* buf, std::size_t len);
bool write_full(int fd, const void* buf, std::size_t len);

bool send_message(int fd, MsgType type, const void* payload, std::size_t len);
IoResult recv_message(int fd, MsgType& type, std::vector<std::uint8_t>& payload);

bool send_path(int fd, const std::string& path);
bool decode_path(const std::vector<std::uint8_t>& payload, std::string& path);

bool send_array(int fd, std::uint64_t sequence,
                const std::vector<double>& values,
                const std::vector<std::uint8_t>& mask);
bool decode_array(const std::vector<std::uint8_t>& payload,
                  std::uint64_t& sequence,
                  std::vector<double>& values,
                  std::vector<std::uint8_t>& mask);

// Stage 3 -> main. `flat` holds chunk_count * window_size values, window after window.
bool send_chunk_result(int fd, std::uint64_t sequence, std::uint64_t chunk_count,
                       std::uint64_t window_size, const std::vector<double>& flat);
bool decode_chunk_result(const std::vector<std::uint8_t>& payload,
                         std::uint64_t& sequence, std::uint64_t& chunk_count,
                         std::uint64_t& window_size, std::vector<double>& flat);

// worker -> Stage 3 (private pipe).
bool send_worker_reply(int fd, std::uint64_t window_id,
                       const std::vector<double>& values);
bool decode_worker_reply(const std::vector<std::uint8_t>& payload,
                         std::uint64_t& window_id, std::vector<double>& values);

bool send_end(int fd, std::uint64_t total_rows);
bool decode_end(const std::vector<std::uint8_t>& payload, std::uint64_t& total_rows);

bool send_error(int fd, std::uint32_t code, const std::string& text);
bool decode_error(const std::vector<std::uint8_t>& payload,
                  std::uint32_t& code, std::string& text);