#pragma once

#include "core/file_descriptor.hpp"

#include <fcntl.h>
#include <sys/file.h>

namespace usbc {

// The kernel releases this flock when the process exits, including at
// shutdown. Keep the file itself: unlinking it would let another process
// lock a new inode.
class InstanceLock {
public:
    explicit InstanceLock(const char* path)
        : file_(open(path, O_CREAT | O_WRONLY | O_NOFOLLOW | O_NONBLOCK, 0600)),
          acquired_(file_.valid() && flock(file_.get(), LOCK_EX | LOCK_NB) == 0) {}

    InstanceLock(const InstanceLock&) = delete;
    InstanceLock& operator=(const InstanceLock&) = delete;

    [[nodiscard]] bool acquired() const noexcept { return acquired_; }

    [[nodiscard]] bool release() noexcept {
        acquired_ = false;
        return file_.close();
    }

private:
    FileDescriptor file_;
    bool acquired_;
};

} // namespace usbc