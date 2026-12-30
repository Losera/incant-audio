#pragma once
// PatchCompiler -- turns Faust source into a program the CPU can run.
//
// Shared by the helper program, where every compile normally runs
// (tools/pluginforge_compile.cpp), and by the plugin, which compiles in its own process
// only when the helper can't run (CompileProcess.h). No JUCE, so the helper stays small.
#include <faust/dsp/llvm-dsp.h>

#include <sstream>
#include <string>

// ── No remainder by zero ────────────────────────────────────────────────────
// Faust's integer % becomes LLVM's `srem`, or `urem` once the optimiser has proved that
// nothing is negative. By 0 both are undefined
// (https://llvm.org/docs/LangRef.html#srem-instruction), and on x86 the CPU raises
// SIGFPE, which closes the whole host. So does INT_MIN srem -1. A knob that reaches 0 is
// enough, so nothing seen at the patch's defaults can rule it out.
//
// Makes every one whose divisor isn't a safe constant use 1 in place of 0 (and of -1 in
// srem, where the answer is 0 either way). % by 0 is then 0. Faust's integer / needs
// nothing, because it divides floats. Vector forms are not looked for: x86 can't divide
// integers in vectors, so LLVM leaves these scalar. Returns "" when nothing needs changing.
inline std::string withoutRemainderByZero(const std::string& ir)
{
    std::istringstream lines(ir);
    std::string out, line;
    bool changed = false;
    while (std::getline(lines, line))
    {
        //   %13 = srem i32 %tmp17, %7
        std::istringstream words(line);
        std::string result, equals, op, type, dividend;
        words >> result >> equals >> op;
        const bool isSigned = op == "srem";
        if (result[0] == '%' && equals == "=" && (isSigned || op == "urem"))
        {
            words >> type >> dividend;
            const auto from    = line.find(", ") + 2;
            const auto divisor = line.substr(from, line.find(',', from) - from);
            if (divisor[0] == '%' || divisor == "0" || (isSigned && divisor == "-1"))
            {
                const auto name = "%pf" + result.substr(1);
                out += isSigned ? "  " + name + ".a = add " + type + " " + divisor + ", 1\n"
                                    + "  " + name + ".b = icmp ult " + type + " " + name + ".a, 2\n"
                                : "  " + name + ".b = icmp eq " + type + " " + divisor + ", 0\n";
                out += "  " + name + ".c = select i1 " + name + ".b, " + type + " 1, " + type + " " + divisor + "\n";
                line.replace(from, divisor.size(), name + ".c");
                changed = true;
            }
        }
        out += line + "\n";
    }
    return changed ? out : std::string {};
}

// Returns nullptr and says why in `error` when the patch is refused. The caller owns the
// factory (deleteDSPFactory).
inline llvm_dsp_factory* compilePatch(const std::string& code, std::string& error)
{
    llvm_dsp_factory* f = createDSPFactoryFromString("dsp", code, 0, nullptr, "", error, -1);
    if (! f)
        return nullptr;

    const auto ir = withoutRemainderByZero(writeDSPFactoryToIR(f));
    if (ir.empty())
        return f;

    deleteDSPFactory(f);
    f = readDSPFactoryFromIR(ir, "", error, -1);
    if (! f)
        error = "The integer % in this patch could not be made safe: " + error;
    return f;
}
