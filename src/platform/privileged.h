/*
 * SPDX-License-Identifier: MIT
 *
 * Running a command and reading its output, and the same under sudo with a password typed on the
 * device. The launcher's own Store does it this way (cp0_sudo_command.hpp): `sudo -S` with the
 * password on stdin, so it never appears in argv where `ps` would show it.
 */

#pragma once

#include <string>
#include <vector>

namespace platform {

struct CaptureResult {
    bool started = false;
    int exit_code = -1;     // exit status, or 128 + signal number if it was killed
    std::string output;     // stdout and stderr together, trimmed of trailing newlines
    std::string error;      // why it couldn't be started at all
    bool ok() const { return started && exit_code == 0; }
};

// Runs argv directly (no shell, so nothing is word-split or expanded) and waits for it, feeding
// `input` to its stdin. Use this for the read-only queries: dpkg-query, apt-get -s.
CaptureResult capture(const std::vector<std::string>& argv, const std::string& input = {});

// True if sudo would run right now without asking for anything (`sudo -n -v`): it caches an
// authentication for a few minutes, so the password is usually typed once per session.
bool sudo_ready();

// Checks a password with `sudo -S -v` and caches it in sudo's own timestamp on success. The password
// is only ever written to sudo's stdin: it is not stored, logged or passed as an argument.
bool sudo_authenticate(const std::string& password, std::string* error);

// Runs argv as root. `password` may be empty when sudo_ready() is true.
CaptureResult sudo_run(const std::vector<std::string>& argv, const std::string& password);

// Drops sudo's cached authentication (`sudo -k`). Called when we're done with root.
void sudo_invalidate();

} // namespace platform
