#pragma once
// CompileProcess -- compiles a patch in a separate process, with a time limit (ADR-050).
//
// Used by FaustEngine's worker thread. cancel() may come from any other thread.
#include "PatchCompiler.h"
#include "Subprocess.h"

#include <atomic>
#include <cstdlib>
#include <dlfcn.h>
#include <link.h>
#include <memory>
#include <mutex>

class CompileProcess
{
public:
    // generate.py gives the faust program 15 s to check the same patch. The slowest example
    // in this repo takes under a tenth of one.
    static constexpr int kTimeLimitMs = 20000;

    // Returns nullptr and says why in `error` when there is no patch to play.
    llvm_dsp_factory* compile(const std::string& code, std::string& error)
    {
        if (program.existsAsFile())
        {
            llvm_dsp_factory* f = nullptr;
            outside = compileOutside(code, f, error);
            if (outside)
                return f;
        }

        if (cancelled)
            return nullptr;

        // Not installed, or it can't run here. A patch that can't be stopped is better than
        // no patches at all.
        static const bool saidOnce = (juce::Logger::writeToLog(
            "PluginForge: compiling inside the host, because " + program.getFullPathName()
            + " could not be used"), true);
        juce::ignoreUnused(saidOnce);
        return compilePatch(code, error);
    }

    // Stops a running compile and refuses later ones. For good: it means the plugin closes.
    void cancel()
    {
        const std::lock_guard<std::mutex> lock(runningMutex);
        cancelled = true;
        if (running != nullptr)
            running->kill();
    }

    // Beside the plugin's own binary: inside the VST3 bundle, or next to the standalone.
    //
    // Not juce::File::currentExecutableFile: for a program started by name that is argv[0]
    // in the current folder, so it would miss the helper and could run someone else's file.
    static juce::File besideThisBinary()
    {
        static const char here = 0;
        Dl_info info {};
        link_map* loaded = nullptr;
        if (::dladdr1(&here, &info, reinterpret_cast<void**>(&loaded), RTLD_DL_LINKMAP) == 0 || loaded == nullptr)
            return {};

        // The main program has no name here. A plugin has the path the DAW opened.
        const auto path = loaded->l_name[0] == 0 ? juce::File("/proc/self/exe").getLinkedTarget().getFullPathName()
                                                 : juce::String::fromUTF8(loaded->l_name);
        return juce::File::isAbsolutePath(path) ? juce::File(path).getSiblingFile("pluginforge-compile")
                                                : juce::File();
    }

    bool wasCancelled() const { return cancelled; }

    // Whether the helper did the last compile. No compile may be in flight.
    bool lastWasOutsideForTest() const { return outside; }

    void useForTest(const juce::File& otherProgram, int otherTimeLimitMs)
    {
        program     = otherProgram;
        timeLimitMs = otherTimeLimitMs;
    }

private:
    // A private folder for the patch and the answer. mkdtemp picks a name no other plugin
    // window or DAW is using.
    struct Folder
    {
        Folder()
        {
            auto name = juce::File::getSpecialLocation(juce::File::tempDirectory)
                            .getChildFile("pluginforge-XXXXXX").getFullPathName().toStdString();
            if (::mkdtemp(name.data()) != nullptr)
                path = juce::File(juce::String::fromUTF8(name.c_str()));
        }
        ~Folder() { if (path != juce::File()) path.deleteRecursively(); }
        juce::File path;
    };

    // False: the helper couldn't do its job here, and says nothing about the patch.
    bool compileOutside(const std::string& code, llvm_dsp_factory*& f, std::string& error)
    {
        const Folder folder;
        if (folder.path == juce::File())
            return false;
        const auto patch  = folder.path.getChildFile("patch.dsp");
        const auto answer = folder.path.getChildFile("answer");
        if (! patch.replaceWithData(code.data(), code.size()))
            return false;

        Subprocess process;
        {
            // Started under the lock, so that cancel() either sees it or prevents it.
            const std::lock_guard<std::mutex> lock(runningMutex);
            if (cancelled)
                return true;
            if (! process.start({ program.getFullPathName(), patch.getFullPathName(),
                                  answer.getFullPathName() }, 0))
                return false;
            running = &process;
        }
        const bool finished = process.waitForProcessToFinish(timeLimitMs);
        if (! finished)
        {
            process.kill();
            process.waitForProcessToFinish(1000);   // or it stays behind as a zombie
        }
        {
            const std::lock_guard<std::mutex> lock(runningMutex);
            running = nullptr;
            if (cancelled)
                return true;
        }

        if (! finished)
        {
            error = "This patch was still compiling after " + std::to_string(timeLimitMs / 1000)
                  + " seconds, so it was stopped. It may be too large, or repeat something too many times.";
            return true;
        }

        // The helper creates the answer before anything else. Without one it never ran, for
        // example because a library is missing. 2 means it couldn't write the answer.
        if (! answer.existsAsFile() || process.getExitCode() == 2)
            return false;

        std::string text;
        {
            juce::MemoryBlock data;
            answer.loadFileAsData(data);
            text.assign(static_cast<const char*>(data.getData()), data.getSize());
        }
        const auto first  = text.find('\n');
        const auto second = first == std::string::npos ? first : text.find('\n', first + 1);
        if (second == std::string::npos)
        {
            error = "The Faust compiler crashed on this patch.";
            return true;
        }

        const auto body = text.substr(second + 1);
        if (text.compare(0, first, "ok") != 0)
        {
            error = body;
            return true;
        }

        // Machine code only fits the libfaust that made it. They differ when the system was
        // updated while the DAW was open.
        if (text.compare(first + 1, second - first - 1, getCLibFaustVersion()) != 0)
            return false;

        std::string ignored;
        f = readDSPFactoryFromMachine(body, "", ignored);
        return f != nullptr;
    }

    static juce::File installedProgram()
    {
       #ifdef PF_COMPILER_FOR_TESTS
        return juce::File(PF_COMPILER_FOR_TESTS);
       #else
        return besideThisBinary();
       #endif
    }

    juce::File        program     = installedProgram();
    int               timeLimitMs = kTimeLimitMs;
    bool              outside     = false;   // the compile worker writes it
    std::mutex        runningMutex;
    Subprocess*       running = nullptr;   // guarded by runningMutex
    std::atomic<bool> cancelled { false };
};
