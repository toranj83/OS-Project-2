// Experiment 2: the "lost EOF".
// read() returns 0 (EOF) only when EVERY write end of the pipe, in every
// process, is closed. Three cases:
//   A) all write ends closed correctly         -> reader sees EOF
//   B) reader keeps its own inherited write end -> EOF never arrives
//   C) parent forgets to close its write end    -> EOF never arrives
// The reader arms alarm(2), so a missing EOF is detected (it is killed by
// SIGALRM) instead of hanging the experiment forever.
#include <csignal>
#include <cstdio>
#include <cstring>
#include <sys/wait.h>
#include <unistd.h>

static void run_case(const char* name, bool child_closes_write, bool parent_closes_write) {
    std::printf("\n--- case %s ---\n", name);
    std::fflush(stdout);

    int p[2];
    if (pipe(p) < 0) { std::perror("pipe"); return; }

    pid_t pid = fork();
    if (pid < 0) { std::perror("fork"); return; }

    if (pid == 0) {
        alarm(2);                       // watchdog: die if EOF never comes
        if (child_closes_write) close(p[1]);
        char buf[64];
        for (;;) {
            ssize_t n = read(p[0], buf, sizeof buf);
            if (n > 0) {
                std::printf("  reader: got %zd bytes\n", n);
                std::fflush(stdout);
            } else if (n == 0) {
                std::printf("  reader: EOF seen\n");
                std::fflush(stdout);
                _exit(0);
            } else {
                std::perror("  reader: read");
                _exit(1);
            }
        }
    }

    close(p[0]);
    const char* msg = "hello";
    if (write(p[1], msg, std::strlen(msg)) < 0) std::perror("write");
    if (parent_closes_write) close(p[1]);

    int status = 0;
    waitpid(pid, &status, 0);
    if (!parent_closes_write) close(p[1]);

    if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
        std::printf("  RESULT: EOF delivered\n");
    else if (WIFSIGNALED(status) && WTERMSIG(status) == SIGALRM)
        std::printf("  RESULT: NO EOF within 2s (a write end was still open somewhere)\n");
    else
        std::printf("  RESULT: reader failed unexpectedly (status=0x%x)\n", status);
}

int main() {
    run_case("A: every write end closed", true, true);
    run_case("B: reader keeps its inherited write end", false, true);
    run_case("C: parent keeps its write end open", true, false);
    return 0;
}
