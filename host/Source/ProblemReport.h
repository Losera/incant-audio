#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include "PluginProcessor.h"

// The file behind "Report a problem". The sheet writes it (ReportPanel.h), and
// `tools/replay_report.sh` plays it back (host/tests/ReportReplay.h). It is plain JSON,
// because the user reads all of it before saving. Nothing sends it anywhere.
//
// Each thing is in it once: the code and the request are taken out of the saved project,
// and put back by projectState(). The prompt history is dropped, because no replay needs it.
namespace ProblemReport
{
constexpr int kVersion = 1;

// Lines, so the file stays readable. Joining them gives back the exact text.
inline juce::var toLines(const juce::String& text)
{
    juce::Array<juce::var> lines;
    for (int from = 0;;)
    {
        const int end = text.indexOfChar(from, '\n');
        lines.add(text.substring(from, end < 0 ? text.length() : end));
        if (end < 0)
            return lines;
        from = end + 1;
    }
}

inline juce::String fromLines(const juce::var& lines)
{
    juce::StringArray text;
    if (const auto* all = lines.getArray())
        for (const auto& line : *all)
            text.add(line.toString());
    return text.joinIntoString("\n");
}

// The home folder names the user, and an error can quote a key.
inline juce::String withoutPrivateParts(juce::String text)
{
    const auto home = juce::File::getSpecialLocation(juce::File::userHomeDirectory).getFullPathName();
    if (home.length() > 1)
        text = text.replace(home, "~");
    for (const auto* prefix : { "sk-", "gsk_", "AIza" })
        for (int at = 0; (at = text.indexOf(at, prefix)) >= 0;)
        {
            int end = at;
            while (juce::CharacterFunctions::isLetterOrDigit(text[end]) || text[end] == '-' || text[end] == '_')
                ++end;
            const bool wordStart = at == 0 || ! juce::CharacterFunctions::isLetterOrDigit(text[at - 1]);
            if (wordStart && end - at >= 20)
                text = text.replaceSection(at, end - at, "[key removed]");
            else
                at = end;
        }
    return text;
}

inline juce::var collect(PluginForgeProcessor& p, const juce::String& whatHappened, const juce::String& errorShown)
{
    const auto put = [](juce::DynamicObject& o, const char* name, const juce::var& v) { o.setProperty(name, v); };

    auto* app = new juce::DynamicObject();
    put(*app, "version", p.appVersion());
    put(*app, "kind", PF_IS_SYNTH ? "instrument" : "effect");
    put(*app, "faust", FaustEngine::libraryVersion());
    put(*app, "host", juce::PluginHostType().getHostDescription());
    put(*app, "format", juce::AudioProcessor::getWrapperTypeDescription(p.wrapperType));
    put(*app, "system", juce::SystemStats::getOperatingSystemName());

    auto* audio = new juce::DynamicObject();
    put(*audio, "sample_rate", p.getSampleRate());
    put(*audio, "block_size", p.getBlockSize());
    put(*audio, "inputs", p.getTotalNumInputChannels());
    put(*audio, "outputs", p.getTotalNumOutputChannels());
    put(*audio, "muted", ! p.isOutputMuted() ? "no"
                         : p.outputTrip() == OutputGuard::Trip::NonFinite ? "the patch produced invalid audio"
                                                                          : "the patch ran away to full scale");

    juce::MemoryBlock state;
    p.writeState(state);
    juce::String code, prompt, project;
    if (auto xml = juce::AudioProcessor::getXmlFromBinary(state.getData(), static_cast<int>(state.getSize())))
    {
        code   = xml->getStringAttribute("faustSource");
        prompt = xml->getStringAttribute("prompt");
        xml->removeAttribute("faustSource");
        xml->removeAttribute("prompt");
        if (auto* history = xml->getChildByName("PromptHistory"))
            xml->removeChildElement(history, true);
        project = xml->toString().trimEnd();
    }

    auto* root = new juce::DynamicObject();
    put(*root, "incant_problem_report", kVersion);
    put(*root, "what_happened", toLines(whatHappened));
    put(*root, "saved_on", juce::Time::getCurrentTime().formatted("%Y-%m-%d"));
    put(*root, "app", app);
    put(*root, "audio", audio);
    put(*root, "error_shown", toLines(withoutPrivateParts(errorShown)));
    put(*root, "recent", p.events.lines());
    put(*root, "request", toLines(prompt));
    put(*root, "code", toLines(code));
    const auto failed = p.lastFailedSource();
    put(*root, "code_that_failed", failed.isEmpty() ? juce::var(juce::Array<juce::var>()) : toLines(failed));
    put(*root, "project", toLines(project));
    return root;
}

// The saved project again, as a host would hand it over. Empty if the report has none.
inline juce::MemoryBlock projectState(const juce::var& report)
{
    juce::MemoryBlock state;
    if (auto xml = juce::parseXML(fromLines(report["project"])))
    {
        xml->setAttribute("faustSource", fromLines(report["code"]));
        xml->setAttribute("prompt", fromLines(report["request"]));
        juce::AudioProcessor::copyXmlToBinary(*xml, state);
    }
    return state;
}
}
