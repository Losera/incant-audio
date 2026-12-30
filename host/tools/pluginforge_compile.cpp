// pluginforge-compile -- compiles one patch, in a process of its own.
//
//     pluginforge-compile <patch.dsp> <answer>
//
// The plugin runs this instead of compiling inside the DAW, so that a compile that never
// ends can be stopped and one that crashes takes nothing with it (ADR-050). Nothing else
// can stop a compile: libfaust and LLVM have no way to give up, and killing a thread would
// leave their locks held.
//
// The answer is a file: "ok" or "refused", the libfaust version, then the machine code or
// the compiler's message. Without a complete answer, the plugin counts the run as a crash.
#include "../Source/PatchCompiler.h"

#include <fstream>
#include <iterator>
#include <unistd.h>

int main(int argc, char** argv)
{
    if (argc != 3)
        return 2;

    // The plugin stops this long before. If the DAW is gone, nobody would.
    ::alarm(120);

    std::ifstream in(argv[1], std::ios::binary);
    const std::string code { std::istreambuf_iterator<char>(in), {} };

    std::string error;
    llvm_dsp_factory* f = compilePatch(code, error);

    std::ofstream out(argv[2], std::ios::binary);
    out << (f ? "ok" : "refused") << '\n' << getCLibFaustVersion() << '\n'
        << (f ? writeDSPFactoryToMachine(f, "") : error);
    out.close();

    // Not `return`: LLVM's teardown has nothing left to do that the exit doesn't.
    ::_exit(out ? 0 : 2);
}
