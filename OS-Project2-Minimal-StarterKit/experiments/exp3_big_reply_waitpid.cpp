// Experiment 3: large worker reply vs. waitpid order.
// The child writes a reply (100000 doubles = 800 KB, using the project's own
// protocol) that is far larger than the pipe capacity (usually 64 KiB).
//   Mode 1: waitpid first, read later -> child blocks in write() because the
//           pipe is full, parent blocks in waitpid(): DEADLOCK. A SIGALRM
//           timeout detects it, then the child is killed and reaped.
//   Mode 2: drain the pipe first, waitpid after -> completes normally.
#include "protocol.hpp"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

static const std::size_t kCount = 100000;

static void on_alarm(int) {}  // only purpose: interrupt waitpid (no SA_RESTART)

static pid_t spawn_worker(int rfd, int wfd) {
    pid_t pid = fork();
    if (pid == 0) {
        close(rfd);
        std::vector<double> v(kCount);
        for (std::size_t i = 0; i < kCount; ++i) v[i] = static_cast<double>(i);
        bool ok = send_worker_reply(wfd, 7, v);
        close(wfd);
        _exit(ok ? 0 : 1);
    }
    return pid;
}

static void mode_wait_first() {
    std::printf("\n--- mode 1: waitpid BEFORE draining the pipe ---\n");
    std::fflush(stdout);
    int p[2];
    if (pipe(p) < 0) { std::perror("pipe"); return; }
    std::printf("  pipe capacity: %d bytes, reply size: ~%zu bytes\n",
                fcntl(p[0], F_GETPIPE_SZ), kCount * sizeof(double));

    pid_t pid = spawn_worker(p[0], p[1]);
    if (pid < 0) { std::perror("fork"); return; }
    close(p[1]);

    struct sigaction sa {};
    sa.sa_handler = on_alarm;       // no SA_RESTART -> waitpid returns EINTR
    sigaction(SIGALRM, &sa, nullptr);
    alarm(2);

    int status = 0;
    pid_t r = waitpid(pid, &status, 0);
    if (r < 0 && errno == EINTR) {
        std::printf("  RESULT: DEADLOCK, waitpid still blocked after 2s "
                    "(child stuck in write on a full pipe)\n");
        kill(pid, SIGKILL);
        waitpid(pid, &status, 0);   // reap, no zombie
    } else {
        alarm(0);
        std::printf("  RESULT: waitpid returned (unexpected)\n");
    }
    close(p[0]);
}

static void mode_drain_first() {
    std::printf("\n--- mode 2: drain the pipe BEFORE waitpid ---\n");
    std::fflush(stdout);
    int p[2];
    if (pipe(p) < 0) { std::perror("pipe"); return; }

    pid_t pid = spawn_worker(p[0], p[1]);
    if (pid < 0) { std::perror("fork"); return; }
    close(p[1]);

    MsgType type;
    std::vector<std::uint8_t> payload;
    IoResult ir = recv_message(p[0], type, payload);
    std::uint64_t id = 0;
    std::vector<double> vals;
    bool ok = ir == IoResult::Ok && type == MsgType::WorkerReply &&
              decode_worker_reply(payload, id, vals) && vals.size() == kCount &&
              vals[kCount - 1] == static_cast<double>(kCount - 1);
    close(p[0]);

    int status = 0;
    waitpid(pid, &status, 0);
    bool exited = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    std::printf("  window_id=%llu values=%zu\n", static_cast<unsigned long long>(id), vals.size());
    std::printf("  RESULT: %s\n", ok && exited ? "reply fully received, child reaped, no deadlock"
                                               : "FAILED");
}

int main() {
    std::signal(SIGPIPE, SIG_IGN);
    mode_wait_first();
    mode_drain_first();
    return 0;
}
