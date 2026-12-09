#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Wire format (binary, host byte order; all processes run on the same machine):
//   header  : u32 type | u64 payload_length          (12 bytes)
//   payload : depends on type
//     PATH  : raw path bytes (length = header length)
//     ARRAY : u64 sequence | u64 n | n * double | n * u8 mask
//     END   : u64 total_rows
//     ERROR : u32 code | message bytes
// Stage 3 / worker messages (CHUNK_RESULT, WORKER_REPLY) are added later.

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