#include "stages.hpp"

#include "protocol.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

// ---------------------------------------------------------------- Stage 1

namespace {

constexpr double kMaxAbs = 1e100;

bool is_blank_char(char c) { return c == ' ' || c == '\t'; }
bool is_digit(char c) { return c >= '0' && c <= '9'; }

// Checks the token against:
// [+-]?([0-9]+(\.[0-9]*)?|\.[0-9]+)([eE][+-]?[0-9]+)?
bool token_matches_format(const std::string& t) {
    std::size_t i = 0, n = t.size();
    if (i < n && (t[i] == '+' || t[i] == '-')) ++i;

    std::size_t int_digits = 0;
    while (i < n && is_digit(t[i])) { ++i; ++int_digits; }

    std::size_t frac_digits = 0;
    bool has_dot = false;
    if (i < n && t[i] == '.') {
        has_dot = true;
        ++i;
        while (i < n && is_digit(t[i])) { ++i; ++frac_digits; }
    }
    if (int_digits == 0 && !(has_dot && frac_digits > 0)) return false;

    if (i < n && (t[i] == 'e' || t[i] == 'E')) {
        ++i;
        if (i < n && (t[i] == '+' || t[i] == '-')) ++i;
        std::size_t exp_digits = 0;
        while (i < n && is_digit(t[i])) { ++i; ++exp_digits; }
        if (exp_digits == 0) return false;
    }
    return i == n;
}

bool convert_token(const std::string& t, double& out, std::string& err) {
    if (!token_matches_format(t)) {
        err = "invalid numeric token '" + t + "'";
        return false;
    }
    errno = 0;
    char* end = nullptr;
    double v = std::strtod(t.c_str(), &end);  // C locale: setlocale is never called
    if (errno != 0 || end != t.c_str() + t.size()) {
        err = "conversion error for token '" + t + "'";
        return false;
    }
    if (!std::isfinite(v) || std::fabs(v) > kMaxAbs) {
        err = "value out of range: '" + t + "'";
        return false;
    }
    out = v;
    return true;
}

// Splits on spaces/tabs, validates and converts every token.
bool parse_line(const std::string& line, std::vector<double>& out, std::string& err) {
    out.clear();
    std::size_t i = 0, n = line.size();
    while (i < n) {
        while (i < n && is_blank_char(line[i])) ++i;
        if (i >= n) break;
        std::size_t start = i;
        while (i < n && !is_blank_char(line[i])) ++i;

        if (out.size() >= kMaxSamples) {
            err = "line has more than 100000 samples";
            return false;
        }
        double v;
        if (!convert_token(line.substr(start, i - start), v, err)) return false;
        out.push_back(v);
    }
    return true;
}

bool is_blank_line(const std::string& line) {
    for (char c : line)
        if (!is_blank_char(c)) return false;
    return true;
}

// Mask: 0 = healthy, 1 = outlier. Does not modify x.
std::vector<std::uint8_t> detect_outliers(const std::vector<double>& x) {
    const std::size_t n = x.size();
    std::vector<std::uint8_t> mask(n, 0);
    if (n < 50) return mask;

    std::vector<double> s(x);
    std::sort(s.begin(), s.end());
    const std::size_t lower_index = (n - 1) / 50;
    const std::size_t upper_index = (49 * (n - 1) + 49) / 50;
    const double L = s[lower_index];
    const double U = s[upper_index];

    for (std::size_t i = 0; i < n; ++i)
        mask[i] = (x[i] < L || x[i] > U) ? 1 : 0;
    return mask;
}

// Report the error locally and downstream, then return the exit code.
int stage1_fail(int to_stage2_fd, std::uint32_t code, const std::string& msg) {
    std::cerr << "[stage1] error: " << msg << "\n";
    send_error(to_stage2_fd, code, msg);  // best effort
    return 1;
}

int stage1_body(int path_read_fd, int to_stage2_fd) {
    // 1. receive the path
    MsgType type;
    std::vector<std::uint8_t> payload;
    IoResult r = recv_message(path_read_fd, type, payload);
    close(path_read_fd);  // not needed any more

    if (r != IoResult::Ok)
        return stage1_fail(to_stage2_fd, 10, "failed to receive input path");
    if (type != MsgType::Path)
        return stage1_fail(to_stage2_fd, 11, "unexpected message type instead of path");
    std::string path;
    decode_path(payload, path);
    if (path.empty())
        return stage1_fail(to_stage2_fd, 12, "input path is empty");

    // 2. open the file
    std::ifstream in(path);
    if (!in.is_open())
        return stage1_fail(to_stage2_fd, 13, "cannot open input file '" + path + "'");

    // 3. process line by line
    std::string line;
    std::vector<double> values;
    std::uint64_t physical_line = 0;
    std::uint64_t sequence = 0;

    while (std::getline(in, line)) {
        ++physical_line;
        if (!line.empty() && line.back() == '\r') line.pop_back();  // tolerate CRLF
        if (is_blank_line(line)) continue;  // counts as a line, gets no sequence

        std::string err;
        if (!parse_line(line, values, err))
            return stage1_fail(to_stage2_fd, 14,
                               "line " + std::to_string(physical_line) + ": " + err);

        std::vector<std::uint8_t> mask = detect_outliers(values);
        if (!send_array(to_stage2_fd, sequence, values, mask))
            return stage1_fail(to_stage2_fd, 15, "failed to send array to stage 2");
        ++sequence;
    }
    if (in.bad())
        return stage1_fail(to_stage2_fd, 16,
                           "read error near line " + std::to_string(physical_line + 1));

    // 4. successful end of stream
    if (!send_end(to_stage2_fd, sequence)) {
        std::cerr << "[stage1] failed to send end message\n";
        return 1;
    }
    return 0;
}

// ------------------------------------------------- shared helpers (stage 2/3)

enum class Kind { Array, End, Failed };

struct Upstream {
    std::uint64_t seq = 0;
    std::vector<double> values;
    std::vector<std::uint8_t> mask;
    std::uint64_t total = 0;  // for End
    std::uint32_t code = 0;   // for Failed
    std::string text;         // for Failed
    bool forwarded = false;   // Failed because upstream sent an Error message
};

Kind recv_upstream(int fd, Upstream& u) {
    MsgType type;
    std::vector<std::uint8_t> payload;
    IoResult r = recv_message(fd, type, payload);
    u.forwarded = false;
    if (r == IoResult::Eof) {
        u.code = 20; u.text = "premature EOF from upstream (no End message)";
        return Kind::Failed;
    }
    if (r == IoResult::Truncated) {
        u.code = 21; u.text = "truncated message from upstream";
        return Kind::Failed;
    }
    if (r == IoResult::Error) {
        u.code = 22; u.text = std::string("read/protocol error: ") + std::strerror(errno);
        return Kind::Failed;
    }
    switch (type) {
        case MsgType::Array:
            if (!decode_array(payload, u.seq, u.values, u.mask)) {
                u.code = 23; u.text = "malformed array message";
                return Kind::Failed;
            }
            return Kind::Array;
        case MsgType::End:
            if (!decode_end(payload, u.total)) {
                u.code = 24; u.text = "malformed end message";
                return Kind::Failed;
            }
            return Kind::End;
        case MsgType::Error:
            if (!decode_error(payload, u.code, u.text)) {
                u.code = 25; u.text = "malformed error message";
            } else {
                u.forwarded = true;
            }
            return Kind::Failed;
        default:
            u.code = 26; u.text = "unexpected message type";
            return Kind::Failed;
    }
}

bool reap_pid(pid_t pid) {
    int status = 0;
    pid_t r;
    do {
        r = waitpid(pid, &status, 0);
    } while (r < 0 && errno == EINTR);
    return r == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

struct Worker {
    pid_t pid;
    int read_fd;
    std::uint64_t window;
};

// Process one row: one forked worker per full window, at most `limit` unreaped
// workers at any time (batch method). Fills `flat` (K * W values, in window order).
// Returns false and sets `err` on failure; all children are reaped either way.
bool process_row(const Upstream& u, std::size_t W, unsigned limit,
                 int from_stage2_fd, int to_main_fd,
                 std::vector<double>& flat, std::string& err) {
    const std::size_t n = u.values.size();
    const std::size_t K = n / W;
    flat.assign(K * W, 0.0);
    bool ok = true;

    for (std::size_t first = 0; first < K && ok; first += limit) {
        const std::size_t last = std::min<std::size_t>(K, first + limit);
        std::vector<Worker> batch;

        // ---- spawn the whole batch
        for (std::size_t j = first; j < last && ok; ++j) {
            int pp[2];
            if (pipe(pp) < 0) {
                err = std::string("pipe failed: ") + std::strerror(errno);
                ok = false;
                break;
            }
            pid_t pid = fork();
            if (pid < 0) {
                err = std::string("fork(worker) failed: ") + std::strerror(errno);
                close(pp[0]);
                close(pp[1]);
                ok = false;
                break;
            }
            if (pid == 0) {
                // ---- worker: keep only its own write end
                close(pp[0]);
                close(from_stage2_fd);
                close(to_main_fd);
                for (const Worker& w : batch) close(w.read_fd);  // siblings' read ends
                std::vector<double> out =
                    correct_window(u.values.data() + j * W, u.mask.data() + j * W, W);
                bool sent = send_worker_reply(pp[1], j, out);
                close(pp[1]);
                _exit(sent ? 0 : 1);
            }
            close(pp[1]);  // parent: read end only
            batch.push_back({pid, pp[0], static_cast<std::uint64_t>(j)});
        }

        // ---- collect replies in window order (each pipe has its own reader
        //      so a big reply can never block on a waitpid)
        for (Worker& w : batch) {
            if (ok) {
                MsgType type;
                std::vector<std::uint8_t> payload;
                IoResult r = recv_message(w.read_fd, type, payload);
                std::uint64_t wid = 0;
                std::vector<double> vals;
                if (r != IoResult::Ok) {
                    err = "incomplete reply from worker for window " +
                          std::to_string(w.window);
                    ok = false;
                } else if (type != MsgType::WorkerReply ||
                           !decode_worker_reply(payload, wid, vals) ||
                           wid != w.window || vals.size() != W) {
                    err = "invalid reply from worker for window " +
                          std::to_string(w.window);
                    ok = false;
                } else {
                    std::copy(vals.begin(), vals.end(), flat.begin() + w.window * W);
                }
            }
            // On failure the read end is closed too: remaining workers get EPIPE
            // (SIGPIPE is ignored) and exit instead of blocking.
            close(w.read_fd);
            w.read_fd = -1;
        }

        // ---- reap the whole batch
        for (const Worker& w : batch) {
            if (!reap_pid(w.pid) && ok) {
                err = "worker for window " + std::to_string(w.window) +
                      " did not exit successfully";
                ok = false;
            }
        }
    }
    return ok;
}

}  // namespace

// ------------------------------------------------------- Stage 1 entry point

int run_stage1(int path_read_fd, int to_stage2_fd) {
    int rc = stage1_body(path_read_fd, to_stage2_fd);
    close(to_stage2_fd);  // lets Stage 2 see EOF
    return rc;
}

// ---------------------------------------------------------------- Stage 2

bool normalize_array(std::vector<double>& x) {
    if (x.empty()) return true;
    double a = x[0], b = x[0];
    for (double v : x) {
        a = std::min(a, v);
        b = std::max(b, v);
    }
    if (a == b) {
        std::fill(x.begin(), x.end(), 0.0);
        return true;
    }
    const double range = b - a;
    if (!std::isfinite(range) || range <= 0) return false;
    constexpr double kTol = 1e-12;
    for (double& v : x) {
        double y = (v - a) / range;
        if (!std::isfinite(y)) return false;
        if (y < 0.0) {
            if (y < -kTol) return false;
            y = 0.0;
        } else if (y > 1.0) {
            if (y > 1.0 + kTol) return false;
            y = 1.0;
        }
        v = y;
    }
    return true;
}

int run_stage2(int from_stage1_fd, int to_stage3_fd) {
    std::uint64_t expected = 0;
    for (;;) {
        Upstream u;
        Kind k = recv_upstream(from_stage1_fd, u);

        if (k == Kind::Failed) {
            if (!u.forwarded) std::cerr << "[stage2] error: " << u.text << "\n";
            send_error(to_stage3_fd, u.code, u.text);
            return 1;
        }
        if (k == Kind::End) {
            if (u.total != expected) {
                std::cerr << "[stage2] error: row count mismatch\n";
                send_error(to_stage3_fd, 27, "row count mismatch in stage 2");
                return 1;
            }
            if (!send_end(to_stage3_fd, expected)) {
                std::cerr << "[stage2] failed to send end message\n";
                return 1;
            }
            return 0;
        }
        // Array
        if (u.seq != expected) {
            std::cerr << "[stage2] error: unexpected sequence number\n";
            send_error(to_stage3_fd, 28, "unexpected sequence number in stage 2");
            return 1;
        }
        // Min/Max over ALL samples (outliers and the incomplete tail included).
        if (!normalize_array(u.values)) {
            std::cerr << "[stage2] error: normalization produced an invalid value\n";
            send_error(to_stage3_fd, 29, "normalization failed");
            return 1;
        }
        if (!send_array(to_stage3_fd, u.seq, u.values, u.mask)) {
            std::cerr << "[stage2] failed to send array: " << std::strerror(errno) << "\n";
            return 1;
        }
        ++expected;
    }
}

// ---------------------------------------------------------------- Stage 3

std::vector<double> correct_window(const double* values, const std::uint8_t* mask,
                                   std::size_t W) {
    std::vector<double> out(values, values + W);
    // nearest healthy index at or before / at or after i (-1 / W when none)
    std::vector<std::ptrdiff_t> left(W), right(W);
    std::ptrdiff_t last = -1;
    for (std::size_t i = 0; i < W; ++i) {
        if (mask[i] == 0) last = static_cast<std::ptrdiff_t>(i);
        left[i] = last;
    }
    std::ptrdiff_t next = static_cast<std::ptrdiff_t>(W);
    for (std::size_t i = W; i-- > 0;) {
        if (mask[i] == 0) next = static_cast<std::ptrdiff_t>(i);
        right[i] = next;
    }
    for (std::size_t i = 0; i < W; ++i) {
        if (mask[i] == 0) continue;
        const bool has_l = left[i] >= 0;
        const bool has_r = right[i] < static_cast<std::ptrdiff_t>(W);
        if (has_l && has_r) out[i] = (values[left[i]] + values[right[i]]) / 2.0;
        else if (has_l)     out[i] = values[left[i]];
        else if (has_r)     out[i] = values[right[i]];
        else                out[i] = 0.0;
    }
    return out;
}

int run_stage3(int from_stage2_fd, int to_main_fd,
               std::size_t window_size, unsigned worker_limit) {
    std::uint64_t expected = 0;
    for (;;) {
        Upstream u;
        Kind k = recv_upstream(from_stage2_fd, u);

        if (k == Kind::Failed) {
            if (!u.forwarded) std::cerr << "[stage3] error: " << u.text << "\n";
            send_error(to_main_fd, u.code, u.text);
            return 1;
        }
        if (k == Kind::End) {
            if (u.total != expected) {
                std::cerr << "[stage3] error: row count mismatch\n";
                send_error(to_main_fd, 30, "row count mismatch in stage 3");
                return 1;
            }
            if (!send_end(to_main_fd, expected)) {
                std::cerr << "[stage3] failed to send end message\n";
                return 1;
            }
            return 0;
        }
        // Array
        if (u.seq != expected) {
            std::cerr << "[stage3] error: unexpected sequence number\n";
            send_error(to_main_fd, 31, "unexpected sequence number in stage 3");
            return 1;
        }

        std::vector<double> flat;
        std::string err;
        if (!process_row(u, window_size, worker_limit, from_stage2_fd, to_main_fd,
                         flat, err)) {
            std::cerr << "[stage3] error: " << err << "\n";
            send_error(to_main_fd, 32, err);
            return 1;
        }
        const std::uint64_t K = u.values.size() / window_size;  // 0 => no workers
        if (!send_chunk_result(to_main_fd, u.seq, K, window_size, flat)) {
            std::cerr << "[stage3] failed to send row result: " << std::strerror(errno)
                      << "\n";
            return 1;
        }
        ++expected;
    }
}