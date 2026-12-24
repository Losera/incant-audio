#pragma once
// Subprocess -- run a program and read its output. Replaces juce::ChildProcess.
//
// WHY NOT juce::ChildProcess. Its POSIX destructor does fclose(readHandle) and
// then close(pipeHandle), and readHandle was fdopen()ed from that same
// descriptor (JUCE 7.0.9 juce_SharedCode_posix.h:1157-1164, :1195). So once any
// output has been read, the descriptor is closed twice. If another thread opens
// a file between the two calls it is given the same number, and the second
// close() shuts THAT file. Here the other thread is usually the compile worker
// inside libfaust reading a .lib, which surfaced as "input in flex scanner
// failed" on patches that compile; in a DAW it could be any file the host has
// open. JUCE lives outside this repo and still has the bug on master.
//
// Same method names and results as the juce::ChildProcess calls it replaces,
// including: start() succeeds even if the program does not exist (that shows up
// as exit code 255), empty arguments are dropped, and a process that was killed
// by a signal reports exit code 0.
#include <juce_core/juce_core.h>

#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <mutex>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

class Subprocess
{
public:
    enum StreamFlags { wantStdOut = 1, wantStdErr = 2 };

    Subprocess() = default;

    // Like juce::ChildProcess, this does not terminate a running child.
    ~Subprocess()
    {
        if (outputFd >= 0)
            ::close(outputFd);
    }

    // One launch per object. Returns false if the pipe or fork failed.
    bool start(const juce::StringArray& arguments,
               int streamFlags = wantStdOut | wantStdErr)
    {
        // Everything that allocates happens before fork(): in a multi-threaded
        // process the child may only make async-signal-safe calls before exec.
        std::vector<char*> argv;
        for (const auto& arg : arguments)
            if (arg.isNotEmpty())
                argv.push_back(const_cast<char*>(arg.toRawUTF8()));

        if (argv.empty() || outputFd >= 0)
            return false;

        argv.push_back(nullptr);

        // As JUCE does: a quoted program path in an environment variable still runs.
        // argv[0] loses its quotes too: a venv's Python finds its packages from it.
        const juce::String program = juce::String::fromUTF8(argv[0]).unquoted();
        argv[0] = const_cast<char*>(program.toRawUTF8());

        // O_CLOEXEC so a child started elsewhere in the process cannot inherit
        // this pipe and hold it open. dup2 clears the flag on the child's copies.
        int fds[2];
        if (::pipe2(fds, O_CLOEXEC) != 0)
            return false;

        const pid_t child = ::fork();

        if (child < 0)
        {
            ::close(fds[0]);
            ::close(fds[1]);
            return false;
        }

        if (child == 0)
        {
            const int devNull = ::open("/dev/null", O_WRONLY | O_CLOEXEC);
            ::dup2((streamFlags & wantStdOut) != 0 ? fds[1] : devNull, STDOUT_FILENO);
            ::dup2((streamFlags & wantStdErr) != 0 ? fds[1] : devNull, STDERR_FILENO);
            ::execvp(argv[0], argv.data());
            ::_exit(255);
        }

        ::close(fds[1]);
        outputFd = fds[0];

        const std::lock_guard<std::mutex> lock(stateMutex);
        pid = child;
        return true;
    }

    bool waitForProcessToFinish(int timeoutMs)
    {
        const auto deadline = juce::Time::getMillisecondCounterHiRes() + timeoutMs;

        while (isRunning())
        {
            if (juce::Time::getMillisecondCounterHiRes() >= deadline)
                return false;
            juce::Thread::sleep(2);
        }
        return true;
    }

    // Blocks until every holder of the pipe's write end has closed it.
    juce::String readAllProcessOutput()
    {
        juce::MemoryOutputStream result;
        char buffer[4096];

        while (outputFd >= 0)
        {
            const auto n = ::read(outputFd, buffer, sizeof(buffer));
            if (n > 0)
                result.write(buffer, static_cast<size_t>(n));
            else if (n == 0 || errno != EINTR)
                break;
        }
        return result.toString();
    }

    juce::uint32 getExitCode()
    {
        isRunning();
        const std::lock_guard<std::mutex> lock(stateMutex);
        return exitCode;
    }

    // Safe from another thread while the owner waits. The lock is what stops it
    // signalling an unrelated process that has reused an already-reaped pid.
    // Killing a process that never started, or has finished, is a no-op.
    bool kill()
    {
        const std::lock_guard<std::mutex> lock(stateMutex);
        return pid <= 0 || ::kill(pid, SIGKILL) == 0;
    }

private:
    bool isRunning()
    {
        const std::lock_guard<std::mutex> lock(stateMutex);
        if (pid <= 0)
            return false;

        int status = 0;
        const auto reaped = ::waitpid(pid, &status, WNOHANG);
        if (reaped == 0 || (reaped < 0 && errno == EINTR))
            return true;

        if (reaped == pid && WIFEXITED(status))
            exitCode = static_cast<juce::uint32>(WEXITSTATUS(status));
        pid = 0;   // reaped: the number may now belong to someone else
        return false;
    }

    std::mutex   stateMutex;          // guards pid and exitCode
    pid_t        pid      = 0;
    juce::uint32 exitCode = 0;
    int          outputFd = -1;       // owner thread only

    JUCE_DECLARE_NON_COPYABLE(Subprocess)
};
