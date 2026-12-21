// The sanitizer build must stop at the first UBSan error, also when the
// runtime's options do not apply. When the first report falls inside a
// window where every descriptor slot is taken, UBSAN_OPTIONS does not apply:
// the defaults (recover, no halt) do, and a recoverable check prints its
// report and lets the process run on.
// test_default_scratch_fallback_create_failure_e2e printed four such reports
// and still exited 0 under halt_on_error=1.
//
// Each mode runs as a fresh child (an exec of this binary, so no runtime
// state is inherited) and makes one signed overflow. Both modes must die with
// a "runtime error:" report and must not reach the line after the overflow.
#include <sys/resource.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

constexpr const char* kSurvived = "sanitizer halt probe: child survived the overflow";
constexpr const char* kMaxInt = "2147483647";

int overflow(const char* text) {
    // The operand comes from argv, so the compiler cannot fold the overflow.
    const int value = std::atoi(text);
    return value + 1;
}

int report_survival(int result) {
    std::printf("%s (result %d)\n", kSurvived, result);
    std::fflush(stdout);
    return 0;
}

int child_outside(const char* text) {
    return report_survival(overflow(text));
}

int child_inside(const char* text) {
    struct rlimit saved {};
    if (::getrlimit(RLIMIT_NOFILE, &saved) != 0) {
        std::perror("sanitizer halt probe: getrlimit");
        return 3;
    }
    struct rlimit limited = saved;
    limited.rlim_cur = 64;
    if (::setrlimit(RLIMIT_NOFILE, &limited) != 0) {
        std::perror("sanitizer halt probe: setrlimit");
        return 3;
    }
    // Take every free slot below the limit with duplicates of stderr.
    while (::fcntl(STDERR_FILENO, F_DUPFD, 0) >= 0) {
    }
    if (errno != EMFILE) {
        std::perror("sanitizer halt probe: filling descriptor slots");
        return 3;
    }
    // The window counts only if opening /proc/self/environ fails with EMFILE.
    const int environ_fd = ::open("/proc/self/environ", O_RDONLY | O_CLOEXEC);
    if (environ_fd >= 0 || errno != EMFILE) {
        std::fprintf(stderr, "sanitizer halt probe: the descriptor window is not closed\n");
        return 3;
    }
    const int result = overflow(text);
    // Reached only when the runtime let the overflow pass. Give the exit path
    // its descriptors back first, so only the survival line decides the row.
    ::setrlimit(RLIMIT_NOFILE, &saved);
    return report_survival(result);
}

struct Outcome {
    bool started = false;
    int status = 0;
    std::string output;
};

Outcome run_child(const char* mode) {
    Outcome outcome;
    int pipe_fds[2];
    if (::pipe2(pipe_fds, O_CLOEXEC) != 0) {
        std::perror("sanitizer halt probe: pipe2");
        return outcome;
    }
    const pid_t pid = ::fork();
    if (pid < 0) {
        std::perror("sanitizer halt probe: fork");
        ::close(pipe_fds[0]);
        ::close(pipe_fds[1]);
        return outcome;
    }
    if (pid == 0) {
        ::dup2(pipe_fds[1], STDOUT_FILENO);
        ::dup2(pipe_fds[1], STDERR_FILENO);
        ::execl("/proc/self/exe", "test_sanitizer_halt_probe", mode, kMaxInt,
                static_cast<char*>(nullptr));
        ::_exit(127);
    }
    ::close(pipe_fds[1]);
    char buffer[4096];
    for (;;) {
        const ssize_t got = ::read(pipe_fds[0], buffer, sizeof buffer);
        if (got > 0) {
            outcome.output.append(buffer, static_cast<std::size_t>(got));
            continue;
        }
        if (got < 0 && errno == EINTR) continue;
        break;
    }
    ::close(pipe_fds[0]);
    while (::waitpid(pid, &outcome.status, 0) < 0) {
        if (errno != EINTR) {
            std::perror("sanitizer halt probe: waitpid");
            return outcome;
        }
    }
    outcome.started = true;
    return outcome;
}

bool check_mode(const char* mode) {
    const Outcome outcome = run_child(mode);
    const bool exited_zero = WIFEXITED(outcome.status) && WEXITSTATUS(outcome.status) == 0;
    const bool died = outcome.started && !exited_zero;
    const bool reported = outcome.output.find("runtime error:") != std::string::npos;
    const bool survived = outcome.output.find(kSurvived) != std::string::npos;
    const bool ok = died && reported && !survived;
    std::printf("%s: exited=%d code=%d signaled=%d signal=%d report=%s survived=%s -> %s\n",
                mode, WIFEXITED(outcome.status) ? 1 : 0,
                WIFEXITED(outcome.status) ? WEXITSTATUS(outcome.status) : -1,
                WIFSIGNALED(outcome.status) ? 1 : 0,
                WIFSIGNALED(outcome.status) ? WTERMSIG(outcome.status) : -1,
                reported ? "yes" : "no", survived ? "yes" : "no", ok ? "PASS" : "FAIL");
    if (!ok) {
        std::printf("--- %s child output (first 2048 bytes) ---\n%s\n--- end ---\n", mode,
                    outcome.output.substr(0, 2048).c_str());
    }
    return ok;
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::strcmp(argv[1], "child-outside") == 0) return child_outside(argv[2]);
    if (argc == 3 && std::strcmp(argv[1], "child-inside") == 0) return child_inside(argv[2]);
    if (argc != 1) {
        std::fprintf(stderr, "usage: test_sanitizer_halt_probe\n");
        return 2;
    }
    const bool outside = check_mode("child-outside");
    const bool inside = check_mode("child-inside");
    if (outside && inside) {
        std::printf("test_sanitizer_halt_probe: PASS\n");
        return 0;
    }
    std::printf("test_sanitizer_halt_probe: FAIL (a UBSan error did not stop its process)\n");
    return 1;
}
