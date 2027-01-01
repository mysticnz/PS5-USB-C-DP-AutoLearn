#pragma once

#include <cstdarg>
#include <cstdio>
#include <utility>

namespace usbc {

// Owns the report stream. The explicit close() lets the caller observe a final
// write failure; the destructor also closes it on an early return.
class Report {
public:
    explicit Report(FILE* stream) noexcept : stream_(stream) {}
    ~Report() { static_cast<void>(close()); }

    Report(const Report&) = delete;
    Report& operator=(const Report&) = delete;

    void write(const char* format, ...) const __attribute__((format(printf, 2, 3))) {
        va_list arguments;
        va_start(arguments, format);
        std::vfprintf(stream_, format, arguments);
        va_end(arguments);
    }

    [[nodiscard]] bool flush() const noexcept {
        return std::fflush(stream_) == 0 && std::ferror(stream_) == 0;
    }

    [[nodiscard]] bool close() noexcept {
        if (!stream_) return true;
        FILE* stream = std::exchange(stream_, nullptr);
        const bool written = std::ferror(stream) == 0;
        return std::fclose(stream) == 0 && written;
    }

private:
    FILE* stream_;
};

} // namespace usbc