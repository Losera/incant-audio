#pragma once
// CloseProbe -- counts close() calls on descriptors that are not open.
//
// A double close is silent when the number is still free and destructive when
// another thread has been handed the same number in between: it closes THAT
// thread's file. Neither ASan nor TSan reports it, so this replaces close() for
// the test binary. JUCE's modules are compiled into the binary, so calls made
// from JUCE land here too; calls made inside libc (fclose) do not, which is
// fine -- the second, explicit close() is the one that must never happen.
//
// Include from exactly ONE translation unit per test binary.
#include <atomic>
#include <cerrno>
#include <fcntl.h>
#include <sys/syscall.h>
#include <unistd.h>

inline std::atomic<int> closesOfUnopenedFd { 0 };

// The subset made off the main thread. JUCE itself runs juce::ChildProcess on the
// main thread to ask the desktop for its dark-mode and scale settings, double
// close included; a GUI test cannot assert the total is zero, only that none came
// from the worker it is testing.
inline std::atomic<int> closesOfUnopenedFdOffMainThread { 0 };

extern "C" int close(int fd)
{
    if (::fcntl(fd, F_GETFD) == -1 && errno == EBADF)
    {
        ++closesOfUnopenedFd;
        if (::syscall(SYS_gettid) != ::getpid())
            ++closesOfUnopenedFdOffMainThread;
    }
    return static_cast<int>(::syscall(SYS_close, fd));
}
