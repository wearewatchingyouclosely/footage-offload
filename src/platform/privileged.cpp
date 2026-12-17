/*
 * SPDX-License-Identifier: MIT
 */

#include "privileged.h"

#include <array>
#include <cerrno>
#include <csignal>
#include <cstring>

#include <sys/wait.h>
#include <unistd.h>

namespace platform {
namespace {

constexpr const char* kSudo = "/usr/bin/sudo";

void trim_trailing_newlines(std::string& text) {
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
}

std::string join(const std::vector<std::string>& argv) {
    std::string text;
    for (const auto& word : argv) {
        if (!text.empty()) text.push_back(' ');
        text += word;
    }
    return text;
}

// sudo with the password on stdin, and its own prompt silenced so it can't end up in the output we
// show on screen.
std::vector<std::string> sudo_argv(const std::vector<std::string>& argv) {
    std::vector<std::string> command = {kSudo, "-S", "-p", "", "--"};
    command.insert(command.end(), argv.begin(), argv.end());
    return command;
}

} // namespace

CaptureResult capture(const std::vector<std::string>& argv, const std::string& input) {
    CaptureResult result;
    if (argv.empty()) {
        result.error = "nothing to run";
        return result;
    }

    int in_pipe[2] = {-1, -1};
    int out_pipe[2] = {-1, -1};
    if (pipe(in_pipe) != 0) {
        result.error = std::string("pipe failed: ") + std::strerror(errno);
        return result;
    }
    if (pipe(out_pipe) != 0) {
        result.error = std::string("pipe failed: ") + std::strerror(errno);
        close(in_pipe[0]);
        close(in_pipe[1]);
        return result;
    }

    const pid_t pid = fork();
    if (pid < 0) {
        result.error = std::string("fork failed: ") + std::strerror(errno);
        for (const int fd : {in_pipe[0], in_pipe[1], out_pipe[0], out_pipe[1]}) close(fd);
        return result;
    }
    if (pid == 0) {
        dup2(in_pipe[0], STDIN_FILENO);
        dup2(out_pipe[1], STDOUT_FILENO);
        dup2(out_pipe[1], STDERR_FILENO);
        for (const int fd : {in_pipe[0], in_pipe[1], out_pipe[0], out_pipe[1]}) close(fd);
        std::vector<char*> args;
        args.reserve(argv.size() + 1);
        for (const auto& word : argv) args.push_back(const_cast<char*>(word.c_str()));
        args.push_back(nullptr);
        execv(args[0], args.data());
        execvp(args[0], args.data());  // a bare name like "dpkg-query": look it up on PATH
        _exit(127);
    }

    close(in_pipe[0]);
    close(out_pipe[1]);
    result.started = true;

    // The child can exit before reading everything (a wrong password, a command that ignores stdin),
    // which would raise SIGPIPE on the write below and kill us.
    auto* previous_sigpipe = std::signal(SIGPIPE, SIG_IGN);
    for (size_t written = 0; written < input.size();) {
        const auto n = write(in_pipe[1], input.data() + written, input.size() - written);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            break;
        }
        written += static_cast<size_t>(n);
    }
    close(in_pipe[1]);
    std::signal(SIGPIPE, previous_sigpipe);

    std::array<char, 4096> buffer{};
    for (;;) {
        const auto n = read(out_pipe[0], buffer.data(), buffer.size());
        if (n > 0) {
            result.output.append(buffer.data(), static_cast<size_t>(n));
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        break;
    }
    close(out_pipe[0]);
    trim_trailing_newlines(result.output);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            result.error = std::string("waitpid failed: ") + std::strerror(errno);
            return result;
        }
    }
    if (WIFEXITED(status)) result.exit_code = WEXITSTATUS(status);
    else if (WIFSIGNALED(status)) result.exit_code = 128 + WTERMSIG(status);
    if (result.exit_code == 127 && result.output.empty()) result.error = argv.front() + ": not found";
    return result;
}

bool sudo_ready() {
#if USE_DESKTOP
    return false;
#else
    return capture({kSudo, "-n", "-v"}).ok();
#endif
}

bool sudo_authenticate(const std::string& password, std::string* error) {
#if USE_DESKTOP
    if (password.empty()) {
        if (error) *error = "Enter the device password";
        return false;
    }
    return true;  // the simulator has no device password and changes nothing
#else
    if (password.empty() && !sudo_ready()) {
        if (error) *error = "Enter the device password";
        return false;
    }
    const auto result = capture({kSudo, "-S", "-p", "", "-v"}, password + "\n");
    if (result.ok()) return true;
    if (error) {
        *error = !result.started ? result.error
                 : result.output.find("try again") != std::string::npos ||
                           result.output.find("incorrect password") != std::string::npos
                     ? "Wrong password"
                     : result.output.empty() ? "Wrong password" : result.output;
    }
    return false;
#endif
}

CaptureResult sudo_run(const std::vector<std::string>& argv, const std::string& password) {
#if USE_DESKTOP
    (void)password;
    CaptureResult result;
    result.started = true;
    result.exit_code = 0;
    result.output = "simulator: nothing was changed; would have run: " + join(sudo_argv(argv));
    return result;
#else
    return capture(sudo_argv(argv), password.empty() ? std::string() : password + "\n");
#endif
}

void sudo_invalidate() {
#if !USE_DESKTOP
    capture({kSudo, "-k"});
#endif
}

} // namespace platform
