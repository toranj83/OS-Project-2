#include "protocol.hpp"
#include "stages.hpp"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <iostream>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

// Strict parse: decimal digits only, 1 <= value <= max.
bool parse_positive(const char* s, unsigned long max, unsigned long& out) {
    if (s == nullptr || *s == '\0') return false;
    for (const char* p = s; *p; ++p)
        if (*p < '0' || *p > '9') return false;
    errno = 0;
    char* end = nullptr;
    unsigned long v = std::strtoul(s, &end, 10);
    if (errno != 0 || *end != '\0' || v < 1 || v > max) return false;
    out = v;
    return true;
}

void close_fds(std::initializer_list<int> fds) {
    for (int fd : fds)
        if (fd >= 0) close(fd);
}

// Returns true if the child exited normally with status 0.
bool reap(pid_t pid, const char* name) {
    int status = 0;
    pid_t r;
    do {
        r = waitpid(pid, &status, 0);
    } while (r < 0 && errno == EINTR);
    if (r < 0) {
        std::cerr << "waitpid(" << name << ") failed: " << std::strerror(errno) << "\n";
        return false;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        std::cerr << name << " did not exit successfully\n";
        return false;
    }
    return true;
}

// Appends "ROW ..." and all "CHUNK ..." records of one row.
void append_row(std::string& out, std::uint64_t seq, std::uint64_t K, std::uint64_t W,
                const std::vector<double>& flat) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "ROW %llu %llu\n",
                  static_cast<unsigned long long>(seq),
                  static_cast<unsigned long long>(K));
    out += buf;
    for (std::uint64_t j = 0; j < K; ++j) {
        std::snprintf(buf, sizeof buf, "CHUNK %llu", static_cast<unsigned long long>(j));
        out += buf;
        for (std::uint64_t i = 0; i < W; ++i) {
            std::snprintf(buf, sizeof buf, " %.6f", flat[j * W + i]);
            out += buf;
        }
        out += '\n';
    }
}

// Reads Stage 3's messages until a valid End. Writes every row to out_fd.
bool collect_results(int in_fd, int out_fd, std::uint64_t W) {
    std::uint64_t rows = 0;
    for (;;) {
        MsgType type;
        std::vector<std::uint8_t> payload;
        IoResult r = recv_message(in_fd, type, payload);
        if (r == IoResult::Eof) {
            std::cerr << "error: result channel closed before End message\n";
            return false;
        }
        if (r == IoResult::Truncated) {
            std::cerr << "error: truncated message on result channel\n";
            return false;
        }
        if (r == IoResult::Error) {
            std::cerr << "error: result channel: " << std::strerror(errno) << "\n";
            return false;
        }

        if (type == MsgType::ChunkResult) {
            std::uint64_t seq, K, w;
            std::vector<double> flat;
            if (!decode_chunk_result(payload, seq, K, w, flat) || seq != rows || w != W) {
                std::cerr << "error: malformed or out-of-order row result\n";
                return false;
            }
            std::string text;
            append_row(text, seq, K, W, flat);
            if (!write_full(out_fd, text.data(), text.size())) {
                std::cerr << "error: writing output file failed: " << std::strerror(errno)
                          << "\n";
                return false;
            }
            ++rows;
        } else if (type == MsgType::End) {
            std::uint64_t total;
            if (!decode_end(payload, total) || total != rows) {
                std::cerr << "error: row count mismatch in End message\n";
                return false;
            }
            return true;
        } else if (type == MsgType::Error) {
            std::uint32_t code = 0;
            std::string text;
            if (decode_error(payload, code, text))
                std::cerr << "error (code " << code << "): " << text << "\n";
            else
                std::cerr << "error: malformed error message\n";
            return false;
        } else {
            std::cerr << "error: unexpected message type on result channel\n";
            return false;
        }
    }
}

}  // namespace

int main(int argc, char* argv[]) {
    // ---- arguments: input.txt [W] [C]
    if (argc < 2 || argc > 4) {
        std::cerr << "usage: " << argv[0] << " input.txt [W] [C]\n";
        return 2;
    }
    const std::string path = argv[1];
    if (path.empty()) {
        std::cerr << "error: input path is empty\n";
        return 2;
    }
    unsigned long W = 44100, C = 4;
    if (argc >= 3 && !parse_positive(argv[2], 44100, W)) {
        std::cerr << "error: W must be an integer in [2, 44100]\n";
        return 2;
    }
    if (W < 2) {
        std::cerr << "error: W must be an integer in [2, 44100]\n";
        return 2;
    }
    if (argc == 4 && !parse_positive(argv[3], 4, C)) {
        std::cerr << "error: C must be an integer in [1, 4]\n";
        return 2;
    }

    // A broken pipe must become EPIPE, not kill the process.
    std::signal(SIGPIPE, SIG_IGN);

    // ---- all four pipes BEFORE the first fork
    int p1[2], p2[2], p3[2], p4[2];  // [0] = read end, [1] = write end
    if (pipe(p1) < 0 || pipe(p2) < 0 || pipe(p3) < 0 || pipe(p4) < 0) {
        std::cerr << "pipe failed: " << std::strerror(errno) << "\n";
        return 1;
    }

    // ---- Stage 1: keeps p1[0] (read path) and p2[1] (write arrays)
    pid_t pid1 = fork();
    if (pid1 < 0) {
        std::cerr << "fork(stage1) failed: " << std::strerror(errno) << "\n";
        close_fds({p1[0], p1[1], p2[0], p2[1], p3[0], p3[1], p4[0], p4[1]});
        return 1;
    }
    if (pid1 == 0) {
        close_fds({p1[1], p2[0], p3[0], p3[1], p4[0], p4[1]});
        int rc = run_stage1(p1[0], p2[1]);  // closes both of its fds itself
        _exit(rc);
    }

    // ---- Stage 2: keeps p2[0] (read) and p3[1] (write)
    pid_t pid2 = fork();
    if (pid2 < 0) {
        std::cerr << "fork(stage2) failed: " << std::strerror(errno) << "\n";
        close_fds({p1[0], p1[1], p2[0], p2[1], p3[0], p3[1], p4[0], p4[1]});
        reap(pid1, "stage1");
        return 1;
    }
    if (pid2 == 0) {
        close_fds({p1[0], p1[1], p2[1], p3[0], p4[0], p4[1]});
        int rc = run_stage2(p2[0], p3[1]);
        close_fds({p2[0], p3[1]});
        _exit(rc);
    }

    // ---- Stage 3: keeps p3[0] (read) and p4[1] (write)
    pid_t pid3 = fork();
    if (pid3 < 0) {
        std::cerr << "fork(stage3) failed: " << std::strerror(errno) << "\n";
        close_fds({p1[0], p1[1], p2[0], p2[1], p3[0], p3[1], p4[0], p4[1]});
        reap(pid1, "stage1");
        reap(pid2, "stage2");
        return 1;
    }
    if (pid3 == 0) {
        close_fds({p1[0], p1[1], p2[0], p2[1], p3[1], p4[0]});
        int rc = run_stage3(p3[0], p4[1], static_cast<std::size_t>(W),
                            static_cast<unsigned>(C));
        close_fds({p3[0], p4[1]});
        _exit(rc);
    }

    // ---- main: keep only p1[1] (send path) and p4[0] (read results)
    close_fds({p1[0], p2[0], p2[1], p3[0], p3[1], p4[1]});

    // Temp output file, opened AFTER the forks so no child inherits its FD.
    // Same directory as the final output.txt so rename() is atomic.
    std::string tmp_name = "output.txt.tmp.XXXXXX";
    std::vector<char> tmpl(tmp_name.begin(), tmp_name.end());
    tmpl.push_back('\0');
    int out_fd = mkstemp(tmpl.data());
    bool ok = true;
    if (out_fd < 0) {
        std::cerr << "error: cannot create temporary output file: "
                  << std::strerror(errno) << "\n";
        ok = false;
    } else {
        mode_t um = umask(0);
        umask(um);
        fchmod(out_fd, 0666 & ~um);  // mkstemp creates 0600; honour the umask instead
    }

    if (ok && !send_path(p1[1], path)) {
        std::cerr << "failed to send path to stage 1: " << std::strerror(errno) << "\n";
        ok = false;
    }
    close(p1[1]);  // path sent (or abandoned); nothing more goes to Stage 1

    if (ok) ok = collect_results(p4[0], out_fd, W);
    close(p4[0]);  // on failure this also makes Stage 3 fail fast with EPIPE

    // Always reap all three stages (no zombies), even on failure.
    ok = reap(pid1, "stage1") && ok;
    ok = reap(pid2, "stage2") && ok;
    ok = reap(pid3, "stage3") && ok;

    if (out_fd >= 0) {
        if (ok && fsync(out_fd) != 0) {
            std::cerr << "error: fsync failed: " << std::strerror(errno) << "\n";
            ok = false;
        }
        if (close(out_fd) != 0 && ok) {
            std::cerr << "error: closing output file failed: " << std::strerror(errno)
                      << "\n";
            ok = false;
        }
        if (ok) {
            if (std::rename(tmpl.data(), "output.txt") != 0) {
                std::cerr << "error: rename failed: " << std::strerror(errno) << "\n";
                ok = false;
            }
        }
        if (!ok) unlink(tmpl.data());  // never leave partial data; old output.txt untouched
    }
    return ok ? 0 : 1;
}