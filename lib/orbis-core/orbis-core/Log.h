// SPDX-License-Identifier: MIT OR Apache-2.0
#pragma once

#include <string>
#include <vector>

// The library's warnings: a value a reader took because the file didn't
// say, a part of a clip left out, a record it couldn't use. They go to
// stderr, and to the LogCapture open on the calling thread, if there is one,
// so whoever read a file can say what the read had to say about it (a clip
// report).

namespace orbiscore {

// printf-style, one line (a trailing newline is optional).
[[gnu::format(printf, 1, 2)]] void Warn(const char *fmt, ...);

// While one exists, the Warn lines of the thread that made it are kept here
// as well (without their newline). Nested captures each get the lines said
// while they are the innermost.
class LogCapture {
public:
    LogCapture();
    ~LogCapture();
    LogCapture(const LogCapture &) = delete;
    LogCapture &operator=(const LogCapture &) = delete;

    const std::vector<std::string> &lines() const { return m_lines; }

private:
    friend void Warn(const char *fmt, ...);
    std::vector<std::string> m_lines;
    LogCapture *m_outer = nullptr;
};

} // namespace orbiscore
