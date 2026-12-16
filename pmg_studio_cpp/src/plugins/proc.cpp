// Outside tools, run safely (see proc.h). POSIX only (Linux, Termux/Android, macOS).
#include "pmg/plugins/proc.h"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace pmg::dsp::proc {

bool is_exec(const std::string& path) {
    struct stat st {};
    return !path.empty() && ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && ::access(path.c_str(), X_OK) == 0;
}

std::string which(const std::string& name) {
    if (name.empty()) return "";
    if (name.find('/') != std::string::npos) return is_exec(name) ? name : "";
    const char* pe = std::getenv("PATH");
    if (!pe) return "";
    std::string path = pe;
    size_t a = 0;
    while (a <= path.size()) {
        size_t b = path.find(':', a);
        if (b == std::string::npos) b = path.size();
        const std::string dir = path.substr(a, b - a);
        if (!dir.empty()) {
            const std::string c = dir + "/" + name;
            if (is_exec(c)) return c;
        }
        a = b + 1;
    }
    return "";
}

namespace {
struct Fd {
    int fd = -1;
    ~Fd() { if (fd >= 0) ::close(fd); }
    void close() { if (fd >= 0) { ::close(fd); fd = -1; } }
};
}  // namespace

Result run(const std::vector<std::string>& argv, double timeout_s, size_t max_out) {
    Result res;
    if (argv.empty() || argv[0].empty()) { res.err = "no program"; return res; }
    for (const auto& a : argv)
        if (a.find('\0') != std::string::npos) { res.err = "NUL in an argument"; return res; }
    int po[2], pe[2];
    if (::pipe(po) != 0) { res.err = std::strerror(errno); return res; }
    if (::pipe(pe) != 0) { ::close(po[0]); ::close(po[1]); res.err = std::strerror(errno); return res; }
    Fd out_r{po[0]}, out_w{po[1]}, err_r{pe[0]}, err_w{pe[1]};
    ::fcntl(out_r.fd, F_SETFD, FD_CLOEXEC);
    ::fcntl(err_r.fd, F_SETFD, FD_CLOEXEC);

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, out_w.fd, 1);
    posix_spawn_file_actions_adddup2(&fa, err_w.fd, 2);
    posix_spawn_file_actions_addclose(&fa, out_r.fd);
    posix_spawn_file_actions_addclose(&fa, err_r.fd);

    std::vector<char*> cargv;
    for (const auto& a : argv) cargv.push_back(const_cast<char*>(a.c_str()));
    cargv.push_back(nullptr);
    pid_t pid = -1;
    const int rc = ::posix_spawn(&pid, argv[0].c_str(), &fa, nullptr, cargv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    out_w.close();
    err_w.close();
    if (rc != 0) { res.err = std::string("could not start: ") + std::strerror(rc); return res; }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(long(timeout_s * 1000.0));
    char buf[65536];
    bool open_o = true, open_e = true;
    while (open_o || open_e) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline -
                                                                               std::chrono::steady_clock::now());
        if (left.count() <= 0) { res.timed_out = true; break; }
        pollfd fds[2];
        nfds_t k = 0;
        if (open_o) fds[k++] = {out_r.fd, POLLIN, 0};
        if (open_e) fds[k++] = {err_r.fd, POLLIN, 0};
        const int pr = ::poll(fds, k, int(std::min<long long>(left.count(), 1000)));
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (nfds_t j = 0; j < k; ++j) {
            if (!(fds[j].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            const bool is_out = fds[j].fd == out_r.fd;
            const ssize_t got = ::read(fds[j].fd, buf, sizeof buf);
            if (got <= 0) {
                (is_out ? open_o : open_e) = false;
                continue;
            }
            std::string& dst = is_out ? res.out : res.err;
            const size_t cap = is_out ? max_out : size_t(1) << 16;
            if (dst.size() < cap) dst.append(buf, std::min(size_t(got), cap - dst.size()));
        }
    }
    int status = 0;
    if (res.timed_out) {
        ::kill(pid, SIGKILL);
        ::waitpid(pid, &status, 0);
        res.code = -1;
        return res;
    }
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    res.code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    return res;
}

}  // namespace pmg::dsp::proc
