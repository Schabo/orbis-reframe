// SPDX-License-Identifier: MIT OR Apache-2.0
#include <orbis-core/Log.h>

#include <cstdarg>
#include <cstdio>

namespace orbiscore {

namespace {
thread_local LogCapture *t_capture = nullptr;
} // namespace

LogCapture::LogCapture()
    : m_outer(t_capture)
{
    t_capture = this;
}

LogCapture::~LogCapture() { t_capture = m_outer; }

void Warn(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    va_list again;
    va_copy(again, ap);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    if (t_capture) {
        const int n = std::vsnprintf(nullptr, 0, fmt, again);
        va_end(again);
        if (n > 0) {
            std::string line(static_cast<size_t>(n), '\0');
            va_start(ap, fmt);
            std::vsnprintf(line.data(), line.size() + 1, fmt, ap);
            va_end(ap);
            while (!line.empty() && line.back() == '\n')
                line.pop_back();
            t_capture->m_lines.push_back(std::move(line));
        }
    } else {
        va_end(again);
    }
}

} // namespace orbiscore
