// Experiment 1: memory after fork().
// Prediction: the child gets a private copy of the address space, so changes
// made in the child are NOT visible in the parent. Addresses print identically
// (same virtual address) but refer to different physical pages (copy-on-write).
#include <cstdio>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

int main() {
    int value = 42;
    std::vector<int> vec{1, 2, 3};

    std::printf("[before fork] pid=%d value=%d vec[0]=%d &value=%p\n",
                getpid(), value, vec[0], static_cast<void*>(&value));
    std::fflush(stdout);

    pid_t pid = fork();
    if (pid < 0) { std::perror("fork"); return 1; }

    if (pid == 0) {
        value = 99;
        vec[0] = -1;
        std::printf("[child ] pid=%d value=%d vec[0]=%d &value=%p\n",
                    getpid(), value, vec[0], static_cast<void*>(&value));
        std::fflush(stdout);
        _exit(0);
    }

    int status = 0;
    if (waitpid(pid, &status, 0) < 0) { std::perror("waitpid"); return 1; }

    std::printf("[parent] pid=%d value=%d vec[0]=%d &value=%p\n",
                getpid(), value, vec[0], static_cast<void*>(&value));
    std::printf("%s\n", value == 42 && vec[0] == 1
                            ? "RESULT: parent memory unchanged (separate address spaces)"
                            : "RESULT: UNEXPECTED, parent memory was modified");
    return 0;
}
