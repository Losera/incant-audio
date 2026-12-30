// StatePersistenceTest — round-trips the P11 persisted-state blob through a real
// PluginForgeProcessor: set param values + source + prompt on processor A, serialise
// with getStateInformation(), deserialise into a fresh processor B with
// setStateInformation(), and assert the macro values, Faust source, and prompt all
// survived. This is the runnable check for the COLLABORATION.md §2 trigger-3
// persisted-state contract (see the big comment above getStateInformation() in
// PluginProcessor.cpp).
//
// Scope: this asserts the *serialisation contract*, not the restore recompile.
// Label CONTENT is not asserted (it is produced by the async compile and is timing
// dependent); the blob is asserted to carry no label node at all. A trivial passthrough is
// used as the source so the test does not depend on any particular stdlib function.
//
// Build/run:
//   cmake --build build --target StatePersistenceTest
//   ./build/StatePersistenceTest_artefacts/Debug/StatePersistenceTest

#include "../Source/PluginProcessor.h"
#include "AwaitDspReady.h"
#include <chrono>
#include <cmath>
#include <atomic>
#include <condition_variable>
#include <map>
#include <memory>
#include <thread>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <mutex>

// libfaust leaks its parser buffers on every compile (FAUST_scan_buffer, inside
// libfaust.so). Third-party and not reachable from anything this repo can free.
// Matched on the library so a leak in OUR code still fails the test.
extern "C" const char* __lsan_default_suppressions()
{
    return "leak:libfaust\n";
}

namespace
{
int failures = 0;
int checks   = 0;

void check(bool condition, const char* what)
{
    ++checks;
    std::printf("  [%s] %s\n", condition ? " OK " : "FAIL", what);
    if (! condition)
        ++failures;
}

void checkNear(float actual, float expected, const char* what)
{
    ++checks;
    const bool ok = std::fabs(actual - expected) <= 1.0e-4f;
    std::printf("  [%s] %s (got %.5f, expected %.5f)\n",
                ok ? " OK " : "FAIL", what, actual, expected);
    if (! ok)
        ++failures;
}

// Slots are declared with a 0..1 range (PluginProcessor::createParameterLayout), so
// the raw parameter value written via getParameterAsValue equals the normalised value
// read back via getParameter()->getValue() — no range conversion to reason about here.
void setSlot(PluginForgeProcessor& p, int slot, float value)
{
    p.apvts.getParameterAsValue(ParamPool::slotId(slot)).setValue(value);
}

float getSlot(PluginForgeProcessor& p, int slot)
{
    return p.apvts.getParameter(ParamPool::slotId(slot))->getValue();
}

// Loads a patch and BLOCKS until the JIT compile has succeeded.
//
// PF-022 made this necessary and the necessity is the point: loadFaustCode no
// longer commits currentFaustSource/currentPrompt synchronously. It used to write
// them before the compile was even queued, so a FAILED generate overwrote the
// source-of-record with non-compiling code and a DAW save in that window
// persisted a broken patch. The source of record is now whatever last COMPILED —
// so a test that wants to serialise it has to wait for that, exactly as a real
// save-after-generate does.
//
// Returns false on timeout rather than hanging the suite.
bool loadAndAwaitCompile(PluginForgeProcessor& p,
                         const juce::String& source,
                         const juce::String& prompt,
                         PluginForgeProcessor::LoadMode mode
                             = PluginForgeProcessor::LoadMode::Fresh,
                         const juce::String& family = {},
                         const juce::String& familySource = {},
                         int timeoutMs = 15000)
{
    std::mutex m;
    std::condition_variable cv;
    bool done = false;

    p.onFaustCompileSuccess = [&](const FaustEngine::ParamList&)
    {
        std::lock_guard<std::mutex> lock(m);
        done = true;
        cv.notify_all();
    };

    p.loadFaustCode(source, prompt, mode, family, familySource);

    std::unique_lock<std::mutex> lock(m);
    const bool ok = cv.wait_for(lock, std::chrono::milliseconds(timeoutMs),
                                [&] { return done; });
    lock.unlock();
    p.onFaustCompileSuccess = nullptr;
    return ok;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc == 2 && juce::String(argv[1]) == "--helper-path")
    {
        std::printf("%s\n", CompileProcess::besideThisBinary().getFullPathName().toRawUTF8());
        return 0;
    }

    std::printf("StatePersistenceTest\n");

    const juce::String kSource = "import(\"stdfaust.lib\");\nprocess = _;";
    const juce::String kPrompt = "a simple passthrough";

    juce::MemoryBlock blob;

    // ── Processor A: set state, serialise ────────────────────────────────────
    {
        PluginForgeProcessor a;
        setSlot(a, 0, 0.25f);
        setSlot(a, 3, 0.42f);
        setSlot(a, 63, 1.0f);

        // Await the compile: PF-022 commits the source of record on SUCCESS only.
        // Iterate so the slot values set above survive — Fresh would (correctly)
        // reset them to the patch's defaults, which is what the PF-020 block below
        // asserts separately.
        check(loadAndAwaitCompile(a, kSource, kPrompt,
                                  PluginForgeProcessor::LoadMode::Iterate,
                                  "granular_effect", "explicit"),
              "compile completed before serialising");

        // C6: prompt history is now part of the persisted state.
        a.setPromptHistory({ "a warm lowpass", "add a chorus" });

        // UiIr schema 3 (generated-plugin faces, Step 1): the per-plugin layout
        // + theme rides the blob too. Editor-pushed in the real app; set here
        // directly, the same way setPromptHistory() is.
        {
            UiIr::Layout ir;
            ir.schema = 3;
            ir.archetype = "tape-unit";
            ir.tokens = "echo-plate";
            ir.components.sampleBrowser = true;
            ir.theme.accent = "#f0a63c";
            ir.theme.knob = "pointer";
            UiIr::Section s;
            s.id = "mix";
            s.title = "MIX";
            s.controls.push_back({ "Mix", "slider", "md" });
            ir.sections.push_back(s);
            // ADR-035 A5: the layout is stamped with the key of the source it
            // describes. The editor passes juce::String(source.hashCode64());
            // here a literal stands in for it.
            a.setUiIr(ir, "src-key-abc123");
        }

        a.getStateInformation(blob);
        check(blob.getSize() > 0, "getStateInformation produced a non-empty blob");
    }

    // ── The blob is well-formed and carries the documented shape ─────────────
    {
        auto xml = juce::AudioProcessor::getXmlFromBinary(blob.getData(),
                                                          static_cast<int>(blob.getSize()));
        check(xml != nullptr, "blob parses back to XML");
        if (xml != nullptr)
        {
            auto root = juce::ValueTree::fromXml(*xml);
            check(root.getType().toString() == "PluginForgeState", "root tag is PluginForgeState");
            check((int) root.getProperty("schemaVersion", 0)
                      == PluginForgeProcessor::kStateSchemaVersion,
                  "schemaVersion matches current");
            check(root.getChildWithName("STATE").isValid(), "STATE child present");
            check(root.getProperty("generationFamily").toString() == "granular_effect",
                  "generation family is persisted");
            check(root.getProperty("familySource").toString() == "explicit",
                  "family resolution source is persisted");
            check(! root.getChildWithName("SlotLabels").isValid(),
                  "no SlotLabels node — dropped from v1 2026-07-27");
            check(root.hasProperty("uiIr"),
                  "uiIr attribute present (v3 amendment, 2026-09-01)");
            check(root.getProperty("uiIrSourceKey").toString() == "src-key-abc123",
                  "uiIrSourceKey attribute present and carries the stamped key "
                  "(ADR-035 A5, 2026-09-08)");

            // v2 (2026-08-02) added the slot -> ParamIdentity map; v3 (2026-08-12,
            // C6) adds prompt history. The count assertion is kept rather than
            // relaxed to ">= 1" -- its job is to catch a node nobody meant to add,
            // and a bound that grows whenever anything is added would stop doing
            // that job. Bump it deliberately, with the new node named, or not at
            // all.
            check(root.getChildWithName("ParamMap").isValid(),
                  "ParamMap child present (schemaVersion 2)");
            check(root.getChildWithName("PromptHistory").isValid(),
                  "PromptHistory child present (schemaVersion 3)");
            check(root.getNumChildren() == 3,
                  "STATE, ParamMap and PromptHistory are the blob's only children");

            // The §2 trigger-3 contract is a FORMAT, so it has to be reviewable as
            // one. Set PLUGINFORGE_DUMP_STATE=<path> to write the literal emitted
            // document for a human to read against the doc comment above
            // getStateInformation(). Opt-in: the normal test run writes nothing.
            if (const char* dumpPath = std::getenv("PLUGINFORGE_DUMP_STATE"))
            {
                juce::File(juce::String(dumpPath)).replaceWithText(xml->toString());
                std::printf("  [dump] persisted-state XML written to %s\n", dumpPath);
            }
        }
    }

    // ── Processor B: restore, assert round-trip ──────────────────────────────
    {
        PluginForgeProcessor b;
        b.setStateInformation(blob.getData(), static_cast<int>(blob.getSize()));

        checkNear(getSlot(b, 0),  0.25f, "macro_0 restored");
        checkNear(getSlot(b, 3),  0.42f, "macro_3 restored");
        checkNear(getSlot(b, 63), 1.0f,  "macro_63 restored");

        check(b.currentSourceForTest() == kSource, "Faust source restored");
        check(b.currentPromptForTest() == kPrompt, "prompt restored");

        const auto restoredHistory = b.promptHistoryForTest();
        check(restoredHistory.size() == 2, "prompt history: both entries restored");
        check(restoredHistory[0] == "a warm lowpass" && restoredHistory[1] == "add a chorus",
              "prompt history: order preserved");

        check(b.currentFamily() == "granular_effect", "generation family restored");
        check(b.currentFamilySource() == "explicit", "family resolution source restored");

        const auto ir = b.uiIrForTest();
        check(ir.schema == 3, "uiIr: schema 3 restored");
        check(ir.archetype == "tape-unit", "uiIr: archetype restored");
        check(ir.tokens == "echo-plate", "uiIr: tokens restored");
        check(ir.components.sampleBrowser, "uiIr: components restored");
        check(ir.theme.accent == "#f0a63c", "uiIr: theme.accent restored");
        check(ir.theme.knob == "pointer", "uiIr: theme.knob restored");
        check(ir.theme.surface == "#0c0c0c", "uiIr: unset theme token is the Ember default");
        check(ir.sections.size() == 1 && ir.sections[0].id == "mix",
              "uiIr: section restored");

        // ADR-035 A5: the source key round-trips, and uiIrForRestoredSource()
        // returns the layout ONLY for the matching key -- this is what lets the
        // editor tell a still-valid saved face from one left over from a
        // different patch, without re-running the producer on every reopen.
        check(b.uiIrSourceKeyForTest() == "src-key-abc123", "uiIr: source key restored");
        check(b.uiIrForRestoredSource("src-key-abc123").schema == 3,
              "uiIrForRestoredSource: the matching key returns the schema-3 face");
        check(b.uiIrForRestoredSource("some-other-source").schema == 0,
              "uiIrForRestoredSource: a mismatched key returns UiIr::empty()");
        check(b.uiIrForRestoredSource("").schema == 0,
              "uiIrForRestoredSource: an empty key never matches");
    }

    // ── v2 BACK-COMPAT: a blob saved before prompt history still restores ────
    // Same insurance as the v1-ParamMap case above, one schema step later: a
    // project saved under schemaVersion 2 (2026-08-02..2026-08-12) genuinely
    // has no PromptHistory node, and the correct response is an EMPTY history,
    // not an error or a crash -- there is nothing to migrate a v2 blob's
    // history into, because it never had one.
    {
        std::printf("\nv2 back-compat — a pre-history blob still restores with empty history\n");

        juce::MemoryBlock v2Blob;
        {
            PluginForgeProcessor donor;
            check(loadAndAwaitCompile(donor, kSource, kPrompt,
                                      PluginForgeProcessor::LoadMode::Iterate),
                  "v2 donor compile completed before serialising");
            // No setPromptHistory() call: this donor's blob would ALREADY lack a
            // PromptHistory node (the loop that builds it just runs zero times
            // over an empty promptHistory) -- stamping schemaVersion 2 below is
            // what makes it an honest v2 fixture rather than merely a v3 blob
            // with an empty history.
            juce::MemoryBlock current;
            donor.getStateInformation(current);
            auto xml = juce::AudioProcessor::getXmlFromBinary(
                           current.getData(), static_cast<int>(current.getSize()));
            check(xml != nullptr, "v2 donor blob parsed");
            if (xml != nullptr)
            {
                auto root = juce::ValueTree::fromXml(*xml);
                root.setProperty("schemaVersion", 2, nullptr);
                root.removeChild(root.getChildWithName("PromptHistory"), nullptr);

                check(! root.getChildWithName("PromptHistory").isValid(),
                      "the synthesised v2 blob genuinely has no PromptHistory");
                check((int) root.getProperty("schemaVersion", 0) == 2,
                      "the synthesised blob declares schemaVersion 2");

                if (auto v2Xml = root.createXml())
                    juce::AudioProcessor::copyXmlToBinary(*v2Xml, v2Blob);
            }
        }

        PluginForgeProcessor v2;
        v2.setStateInformation(v2Blob.getData(), static_cast<int>(v2Blob.getSize()));

        check(v2.currentSourceForTest() == kSource, "v2: Faust source restored");
        check(v2.promptHistoryForTest().isEmpty(),
              "v2: prompt history restores empty, not an error");
    }

    // ── ADR-035 A5 BACK-COMPAT: a blob with no uiIrSourceKey still restores ──
    // Every project saved before 2026-09-08 has a `uiIr` attribute but no
    // `uiIrSourceKey`. The correct response is an EMPTY key, which
    // uiIrForRestoredSource() treats as "no match" -- so the editor re-derives
    // and re-requests the face exactly as it did before the attribute existed.
    // No migration: the empty key IS the pre-A5 behaviour.
    {
        std::printf("\nADR-035 A5 back-compat — a pre-key blob restores with an empty key\n");

        juce::MemoryBlock preKeyBlob;
        {
            PluginForgeProcessor donor;
            check(loadAndAwaitCompile(donor, kSource, kPrompt,
                                      PluginForgeProcessor::LoadMode::Iterate),
                  "pre-key donor compile completed");
            UiIr::Layout ir;
            ir.schema = 3;
            ir.theme.accent = "#8fe3c1";
            donor.setUiIr(ir, "would-have-had-a-key");

            juce::MemoryBlock current;
            donor.getStateInformation(current);
            auto xml = juce::AudioProcessor::getXmlFromBinary(
                           current.getData(), static_cast<int>(current.getSize()));
            check(xml != nullptr, "pre-key donor blob parsed");
            if (xml != nullptr)
            {
                auto root = juce::ValueTree::fromXml(*xml);
                root.removeProperty("uiIrSourceKey", nullptr);
                check(root.hasProperty("uiIr") && ! root.hasProperty("uiIrSourceKey"),
                      "the synthesised blob has uiIr but no uiIrSourceKey");
                if (auto preKeyXml = root.createXml())
                    juce::AudioProcessor::copyXmlToBinary(*preKeyXml, preKeyBlob);
            }
        }

        PluginForgeProcessor p;
        p.setStateInformation(preKeyBlob.getData(), static_cast<int>(preKeyBlob.getSize()));
        check(p.currentSourceForTest() == kSource, "pre-key: Faust source restored");
        check(p.uiIrForTest().schema == 3, "pre-key: the face itself still restores");
        check(p.uiIrSourceKeyForTest().isEmpty(), "pre-key: the source key restores empty");
        check(p.uiIrForRestoredSource("would-have-had-a-key").schema == 0,
              "pre-key: uiIrForRestoredSource returns empty for any key -- the "
              "editor falls back to derive-then-request");
    }

    // ── v1 MIGRATION: a blob saved before the identity map still restores ────
    // THE ONE-WAY-DOOR INSURANCE. schemaVersion 2 added the slot -> ParamIdentity
    // map, and every project saved before 2026-08-02 lacks it. Those blobs are in
    // users' sessions already and cannot be re-saved retroactively, so "we will
    // handle it later" is not available -- if a v1 blob does not restore, the data
    // is gone.
    //
    // The fallback is deliberately the DO-NOTHING one: no map means an empty
    // identity seed, which makes remap() pack params in capture order -- exactly
    // the positional layout v1 values were written under. So the old arrangement
    // and the fallback are the same arrangement, and no migration code exists to
    // rot. This test is what proves that claim rather than asserting it.
    //
    // A v1 blob is synthesised here rather than checked in as a fixture, because a
    // fixture would silently keep passing if getStateInformation stopped being
    // able to produce something a reader can still parse. Built from the same
    // pieces v1 actually wrote: root tag, schemaVersion 1, faustSource, prompt,
    // and STATE -- and no ParamMap, no idScheme.
    {
        std::printf("\nv1 migration — a pre-identity blob still restores\n");

        juce::MemoryBlock v1Blob;
        {
            // Borrow a real APVTS tree by round-tripping a live processor, then
            // strip the v2 additions back off. This keeps the STATE child's exact
            // shape honest instead of hand-rolling 64 PARAM elements.
            PluginForgeProcessor donor;
            setSlot(donor, 0,  0.25f);
            setSlot(donor, 3,  0.42f);
            setSlot(donor, 63, 1.0f);

            juce::MemoryBlock current;
            donor.getStateInformation(current);
            auto xml = juce::AudioProcessor::getXmlFromBinary(
                           current.getData(), static_cast<int>(current.getSize()));
            check(xml != nullptr, "donor blob parsed");
            if (xml != nullptr)
            {
                auto root = juce::ValueTree::fromXml(*xml);
                root.setProperty("schemaVersion", 1, nullptr);
                root.setProperty("faustSource",   kSource, nullptr);
                root.setProperty("prompt",        kPrompt, nullptr);
                root.removeChild(root.getChildWithName("ParamMap"), nullptr);

                check(! root.getChildWithName("ParamMap").isValid(),
                      "the synthesised v1 blob genuinely has no ParamMap");
                check((int) root.getProperty("schemaVersion", 0) == 1,
                      "the synthesised blob declares schemaVersion 1");

                if (auto v1Xml = root.createXml())
                    juce::AudioProcessor::copyXmlToBinary(*v1Xml, v1Blob);
            }
        }

        PluginForgeProcessor v1;
        v1.setStateInformation(v1Blob.getData(), static_cast<int>(v1Blob.getSize()));

        checkNear(getSlot(v1, 0),  0.25f, "v1: macro_0 restored");
        checkNear(getSlot(v1, 3),  0.42f, "v1: macro_3 restored");
        checkNear(getSlot(v1, 63), 1.0f,  "v1: macro_63 restored");
        check(v1.currentSourceForTest() == kSource, "v1: Faust source restored");
        check(v1.currentPromptForTest() == kPrompt, "v1: prompt restored");
        check(v1.currentFamily() == "effect", "v1: family migrates to the effect default");
        check(v1.currentFamilySource() == "legacy_default", "v1: family source records migration");
    }

    // ── An UNKNOWN id scheme falls back rather than mis-mapping ──────────────
    // A future build may change the derivation rule. A blob written by it carries
    // ids this build cannot interpret, and honouring them would map saved values
    // onto whatever those strings happen to collide with under the current rule --
    // silently, and onto the wrong controls. Falling back to positional loses the
    // improvement for that one blob and cannot corrupt it.
    {
        juce::MemoryBlock futureBlob;
        {
            PluginForgeProcessor donor;
            setSlot(donor, 0, 0.25f);
            setSlot(donor, 3, 0.42f);

            juce::MemoryBlock current;
            donor.getStateInformation(current);
            auto xml = juce::AudioProcessor::getXmlFromBinary(
                           current.getData(), static_cast<int>(current.getSize()));
            if (xml != nullptr)
            {
                auto root = juce::ValueTree::fromXml(*xml);
                root.setProperty("faustSource", kSource, nullptr);
                auto mapNode = root.getChildWithName("ParamMap");
                check(mapNode.isValid(), "donor blob carried a ParamMap to corrupt");
                mapNode.setProperty("idScheme", "v99-from-the-future", nullptr);

                if (auto futureXml = root.createXml())
                    juce::AudioProcessor::copyXmlToBinary(*futureXml, futureBlob);
            }
        }

        PluginForgeProcessor f;
        f.setStateInformation(futureBlob.getData(), static_cast<int>(futureBlob.getSize()));
        checkNear(getSlot(f, 0), 0.25f, "unknown idScheme: values still restored");
        checkNear(getSlot(f, 3), 0.42f, "unknown idScheme: second value still restored");
    }

    // ── PF-099: a save at any moment after a load keeps every knob on its parameter ──
    // Hosts save whenever they like: straight after opening, before audio starts, or with a
    // patch that no longer compiles. After an Add the knobs are not in the order a fresh
    // compile would give them, so a save that loses the map hands each value to another knob.
    {
        std::printf("\nPF-099 — saving before the restored patch has compiled\n");

        const juce::String two = "process = _*(hslider(\"Zeta\",0.5,0,1,0.001)*hslider(\"Mid\",0.5,0,1,0.001));";
        const juce::String three = "process = _*(hslider(\"Zeta\",0.5,0,1,0.001)*hslider(\"Mid\",0.5,0,1,0.001)"
                                   "*hslider(\"Alpha\",0.5,0,1,0.001));";
        const auto save = [](PluginForgeProcessor& p)
        {
            juce::MemoryBlock b;
            p.getStateInformation(b);
            return b;
        };
        const auto open = [](PluginForgeProcessor& p, const juce::MemoryBlock& b)
        { p.setStateInformation(b.getData(), static_cast<int>(b.getSize())); };

        PluginForgeProcessor::SlotValues wanted;
        juce::MemoryBlock project;
        {
            PluginForgeProcessor p;
            p.prepareToPlay(48000.0, 512);
            check(loadAndAwaitCompile(p, two, "a gain")
                      && loadAndAwaitCompile(p, three, "a gain", PluginForgeProcessor::LoadMode::Iterate),
                  "a patch, then an Add that brings a new knob");
            const auto ids = p.slotIdsForTest();
            const std::map<std::string, float> positions { { "zeta", 0.9f }, { "mid", 0.1f }, { "alpha", 0.33f } };
            for (size_t i = 0; i < ids.size(); ++i)
                for (const auto& [name, value] : positions)
                    if (ids[i].find(name) != std::string::npos)
                        p.apvts.getParameter(ParamPool::slotId(static_cast<int>(i)))->setValueNotifyingHost(value);
            wanted = p.currentSlotValues();
            check(wanted.size() == 3 && ids[0].find("alpha") == std::string::npos,
                  "three knobs, not in the order a fresh compile gives them");
            project = save(p);
        }

        const auto reopened = [&](const juce::MemoryBlock& b)
        {
            PluginForgeProcessor p;
            open(p, b);
            p.prepareToPlay(48000.0, 512);
            return awaitDspReady(p, 15000) ? p.currentSlotValues() : PluginForgeProcessor::SlotValues {};
        };
        check(reopened(project) == wanted, "control: an ordinary reopen keeps all three");

        {
            PluginForgeProcessor p;
            open(p, project);
            check(reopened(save(p)) == wanted, "saved before the host started audio");
        }
        {
            // The same three knobs are live in another order, so the map to lose is a wrong
            // one, not an empty one.
            PluginForgeProcessor p;
            p.prepareToPlay(48000.0, 512);
            check(loadAndAwaitCompile(p, three, "a gain"), "another patch is playing");
            // Called inside setStateInformation, just before the compile is asked for. A save
            // after it returns would sometimes be too late to test this.
            juce::MemoryBlock during;
            p.onUiStyleChanged = [&](const juce::String&) { during = save(p); };
            open(p, project);
            check(reopened(during) == wanted, "saved while the project was still compiling");
        }
        {
            // The patch does not compile here (another Faust version, say), so nothing ever
            // rebuilds the map. The next machine must still get it.
            auto xml = juce::AudioProcessor::getXmlFromBinary(project.getData(), static_cast<int>(project.getSize()));
            xml->setAttribute("faustSource", "process = no.such;");
            juce::MemoryBlock broken;
            juce::AudioProcessor::copyXmlToBinary(*xml, broken);
            PluginForgeProcessor p;
            std::atomic<bool> failed { false };
            p.onFaustCompileFailure = [&](const juce::String&, const juce::String&) { failed = true; };
            p.prepareToPlay(48000.0, 512);
            open(p, broken);
            for (int i = 0; i < 1500 && ! failed; ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            check(failed, "the patch does not compile");
            auto again = save(p);
            xml = juce::AudioProcessor::getXmlFromBinary(again.getData(), static_cast<int>(again.getSize()));
            check(xml->getStringAttribute("faustSource") == "process = no.such;", "its source is kept");
            xml->setAttribute("faustSource", three);
            juce::AudioProcessor::copyXmlToBinary(*xml, again);
            check(reopened(again) == wanted, "and so is every knob");
        }
    }

    // ── PF-100: a project from a newer version survives being opened and saved here ──
    {
        std::printf("\nPF-100 — a project from a newer version\n");

        juce::MemoryBlock newer, saved;
        {
            PluginForgeProcessor donor;
            check(loadAndAwaitCompile(donor, kSource, kPrompt), "donor compiled");
            juce::MemoryBlock b;
            donor.getStateInformation(b);
            auto xml = juce::AudioProcessor::getXmlFromBinary(b.getData(), static_cast<int>(b.getSize()));
            xml->setAttribute("schemaVersion", 99);
            xml->setAttribute("somethingNew", "keep me");
            juce::AudioProcessor::copyXmlToBinary(*xml, newer);
        }
        const auto open = [](PluginForgeProcessor& p, const juce::MemoryBlock& b)
        { p.setStateInformation(b.getData(), static_cast<int>(b.getSize())); };

        PluginForgeProcessor p;
        open(p, newer);
        check(p.holdsNewerProject(), "the window can say why nothing plays");
        p.getStateInformation(saved);
        check(saved == newer, "saving writes the project back exactly as it came");

        PluginForgeProcessor q;
        open(q, saved);
        const char garbage[] = "not a valid blob at all";
        q.setStateInformation(garbage, (int) sizeof(garbage));
        q.getStateInformation(saved);
        check(saved == newer, "junk from the host doesn't lose it either");

        check(loadAndAwaitCompile(q, kSource, "a new patch"), "the user makes a new patch instead");
        q.getStateInformation(saved);
        check(! q.holdsNewerProject() && saved != newer, "then the new patch is what gets saved");

        // A patch the user can hear is never swapped for one that can't be opened.
        open(q, newer);
        q.getStateInformation(saved);
        check(! q.holdsNewerProject() && saved != newer, "a patch that is playing is still what gets saved");

        juce::MemoryBlock empty;
        PluginForgeProcessor().getStateInformation(empty);
        PluginForgeProcessor r;
        open(r, newer);
        open(r, empty);
        r.getStateInformation(saved);
        check(! r.holdsNewerProject() && saved != newer, "opening another project lets go of it");
    }

    // ── A restart of audio must not bring the opened project back ────────────
    // A project opened before audio starts is compiled by the first prepareToPlay. Hosts
    // call that again after a stop, and it loaded the project again, over a newer patch.
    {
        std::printf("\nAudio restarted after a new patch replaced the opened project\n");

        juce::MemoryBlock project;
        {
            PluginForgeProcessor donor;
            check(loadAndAwaitCompile(donor, kSource, kPrompt), "donor compiled");
            donor.getStateInformation(project);
        }

        PluginForgeProcessor p;
        p.setStateInformation(project.getData(), static_cast<int>(project.getSize()));
        p.prepareToPlay(48000.0, 512);
        check(awaitDspReady(p, 15000), "the project plays");

        const juce::String newer = "process = _*0.5;";
        check(loadAndAwaitCompile(p, newer, "a newer patch"), "a new patch replaces it");

        p.releaseResources();
        p.prepareToPlay(48000.0, 512);

        // The load is logged as it is asked for, so this needs no waiting.
        const auto projectLoads = [&p]
        {
            int n = 0;
            for (const auto& line : p.events.lines())
                n += line.contains(": a patch from a project") ? 1 : 0;
            return n;
        };
        check(projectLoads() == 1, "the restart does not load the project again");

        // If it did, give that compile time to take the new patch away.
        for (int i = 0; i < 1500 && projectLoads() > 1 && p.currentSourceForTest() == newer; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        check(p.currentSourceForTest() == newer, "the new patch is still the one playing");
        check(p.currentPromptForTest() == "a newer patch", "and its prompt is still the one saved");
    }

    // ── PF-103: what happens between opening a project and audio starting ────
    // The project waits for audio, and until then it must give way to what came after it.
    {
        std::printf("\nPF-103 — a project that is still waiting for audio\n");

        const juce::String projectPatch = "process = _*hslider(\"Old\",0.25,0,1,0.01);";
        const juce::String newer = "import(\"stdfaust.lib\"); process = _ : fi.lowpass(5, 900) : *(hslider(\"New\",0.5,0,1,0.01));";
        const juce::String broken = "import(\"stdfaust.lib\"); process = fi.lowpass(5, 900) : no.such;";
        juce::MemoryBlock project, empty;
        {
            PluginForgeProcessor donor;
            check(loadAndAwaitCompile(donor, projectPatch, "the project"), "donor compiled");
            donor.getStateInformation(project);
            PluginForgeProcessor().getStateInformation(empty);
        }
        const auto open = [](PluginForgeProcessor& p, const juce::MemoryBlock& b)
        { p.setStateInformation(b.getData(), static_cast<int>(b.getSize())); };
        const auto said = [](PluginForgeProcessor& p, const juce::String& what)
        {
            int n = 0;
            for (const auto& line : p.events.lines())
                n += line.contains(what) ? 1 : 0;
            return n;
        };
        // Until every load asked for has finished, and none has been asked for since.
        const auto settle = [&](PluginForgeProcessor& p)
        {
            for (int i = 0, quiet = 0; i < 1500 && quiet < 20; ++i)
            {
                const int asked = said(p, ": a new patch") + said(p, ": a patch from a project");
                quiet = said(p, " is playing") + said(p, " didn't compile") + said(p, " was dropped") == asked ? quiet + 1 : 0;
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        };

        // What the window would be told. The compile worker writes it.
        struct Told
        {
            void add(const juce::String& s) { const std::lock_guard<std::mutex> lock(m); lines.add(s); }
            juce::StringArray all() { const std::lock_guard<std::mutex> lock(m); return lines; }
            std::mutex m;
            juce::StringArray lines;
        };

        // PF-105: a patch asked for before the project was opened is older than it. The wait
        // gives the engine time to start on it, so that it isn't just replaced in the queue.
        juce::MemoryBlock future;
        {
            const auto xml = juce::AudioProcessor::getXmlFromBinary(project.getData(), (int) project.getSize());
            xml->setAttribute("schemaVersion", 99);
            juce::AudioProcessor::copyXmlToBinary(*xml, future);
        }
        for (const auto* opened : { &project, &empty, &future })
            for (const bool audio : { true, false })
            {
                PluginForgeProcessor p;
                if (audio)
                    p.prepareToPlay(48000.0, 512);
                Told told;
                p.onFaustCompileFailure = [&](const juce::String& error, const juce::String&) { told.add(error); };
                p.loadFaustCode(newer, "older than the project");
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                open(p, *opened);
                const auto here = p.currentSourceForTest();
                bool changed = false;
                for (int i = 0; i < 1000 && said(p, " was dropped") == 0 && ! changed; ++i)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    changed = p.currentSourceForTest() != here;
                }
                settle(p);
                const juce::String name = juce::String(opened == &project ? "a project" : opened == &empty ? "an empty project" : "a newer version's project")
                                        + (audio ? ", audio running" : ", before audio");
                check(! changed && said(p, " was dropped") == 1 && p.currentSourceForTest() == here,
                      ("an older patch never takes its place: " + name).toRawUTF8());
                if (opened == &project)
                    check(p.isDspReadyForTest() == audio && told.all().isEmpty(), "only the project's patch plays");
                else
                    check(! p.isDspReadyForTest() && told.all() == juce::StringArray(PluginForgeProcessor::kDroppedForProject),
                          "nothing plays, and the reason is told");
                if (opened == &future)
                    check(p.holdsNewerProject(), "and it is still kept for that version");
            }
        for (const auto* opened : { &project, &empty })
        {
            // One that fails is as old, and says nothing about the project.
            juce::String slowBroken = "import(\"stdfaust.lib\"); process = _";
            for (int i = 0; i < 40; ++i) slowBroken << " : fi.lowpass(5, " << 9000 + i << ")";
            PluginForgeProcessor p;
            p.prepareToPlay(48000.0, 512);
            Told told;
            p.onFaustCompileFailure = [&](const juce::String& error, const juce::String&) { told.add(error); };
            p.loadFaustCode(slowBroken + " : no.such;", "older and broken");
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            open(p, *opened);
            settle(p);
            check(said(p, " didn't compile") == 0 && p.lastFailedSource().isEmpty() && said(p, " was dropped") == 1
                      && told.all() == (opened == &empty ? juce::StringArray(PluginForgeProcessor::kDroppedForProject) : juce::StringArray()),
                  opened == &empty ? "an older broken patch isn't blamed on an empty project" : "nor on one with a patch");
        }
        {
            // The project comes when the older patch is already going live. The log line about
            // too many knobs is the last thing that happens before it becomes the patch to save.
            struct Hold : juce::Logger
            {
                void logMessage(const juce::String& m) override
                {
                    if (m.contains("Unreachable"))
                    {
                        reached.signal();
                        resume.wait(10000);
                    }
                }
                juce::WaitableEvent reached, resume;
            } hold;
            juce::String many = "process = _";
            for (int i = 0; i < 70; ++i) many << "*hslider(\"K" << i << "\",1,0,1,0.01)";
            PluginForgeProcessor p;
            p.prepareToPlay(48000.0, 512);
            juce::Logger::setCurrentLogger(&hold);
            p.loadFaustCode(many + ";", "many");
            const bool reached = hold.reached.wait(20000);
            open(p, empty);
            hold.resume.signal();
            settle(p);
            juce::Logger::setCurrentLogger(nullptr);
            check(reached && said(p, " is playing") == 1, "a project is opened while an older patch goes live");
            check(p.currentSourceForTest().isEmpty(), "and the older patch isn't saved in it");
        }
        {
            PluginForgeProcessor p;
            open(p, project);
            check(loadAndAwaitCompile(p, newer, "newer"), "a new patch is made before audio starts");
            p.prepareToPlay(48000.0, 512);
            settle(p);
            check(p.currentSourceForTest() == newer && p.currentPromptForTest() == "newer", "it stays when audio starts");
        }
        {
            PluginForgeProcessor p;
            open(p, project);
            p.loadFaustCode(newer, "newer");
            p.prepareToPlay(48000.0, 512);
            settle(p);
            check(p.currentSourceForTest() == newer, "also if it was still compiling then");
        }
        for (const bool wait : { true, false })
        {
            PluginForgeProcessor p;
            open(p, project);
            p.loadFaustCode(broken, "broken");
            if (wait)
                settle(p);
            p.prepareToPlay(48000.0, 512);
            settle(p);
            check(p.currentSourceForTest() == projectPatch && p.isDspReadyForTest(),
                  wait ? "if the new patch didn't compile, the project plays"
                       : "also if that was only known after audio started");
        }
        {
            PluginForgeProcessor p;
            open(p, project);
            open(p, empty);
            p.prepareToPlay(48000.0, 512);
            settle(p);
            check(p.currentSourceForTest().isEmpty() && ! p.isDspReadyForTest(), "an empty project opened after it stays empty");
        }
        {
            // The project is asked for, but waits behind a slow compile, and the broken
            // patch takes its place in the queue. The slow patch is older than the project,
            // so it never plays (PF-105).
            juce::String slow = "import(\"stdfaust.lib\"); process = _";
            for (int i = 0; i < 8; ++i) slow << " : fi.lowpass(5, " << 15000 + i << ")";
            PluginForgeProcessor p;
            p.loadFaustCode(slow + ";", "slow");
            open(p, project);
            p.prepareToPlay(44100.0, 512);   // another rate would wait for the compile
            p.loadFaustCode(broken, "broken");
            check(said(p, " is playing") == 0, "a broken patch comes while the project is in the queue");
            for (int i = 0; i < 800 && said(p, " is playing") < 1; ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            check(p.currentSourceForTest() == projectPatch && said(p, " is playing") == 1 && said(p, " was dropped") == 1,
                  "the project plays after it, too");
        }
        {
            PluginForgeProcessor p;
            p.loadFaustCode(newer, "newer");
            open(p, project);
            p.prepareToPlay(48000.0, 512);
            settle(p);
            check(p.currentSourceForTest() == projectPatch, "a project opened after a new patch replaces it, as always");
        }
    }

    // ── Corrupt / foreign blobs leave state untouched ────────────────────────
    {
        PluginForgeProcessor c;
        setSlot(c, 5, 0.7f);
        const char garbage[] = "not a valid blob at all";
        c.setStateInformation(garbage, (int) sizeof(garbage));
        checkNear(getSlot(c, 5), 0.7f, "garbage blob does not disturb existing params");
        check(c.currentSourceForTest().isEmpty(), "garbage blob does not set a source");
    }

    // ── PF-022: a FAILED compile must not poison the source of record ────────
    // This is the defect in one assertion. Load a good patch, then a broken one.
    // The retained source must still be the good one, because that is the only
    // version a restore could actually bring back — persisting the broken source
    // alongside the previous patch's labels and values was the data-loss bug.
    {
        std::printf("\nPF-022 — failed compile must not overwrite the source of record\n");
        PluginForgeProcessor p;
        check(loadAndAwaitCompile(p, kSource, kPrompt), "good patch compiled");
        check(p.currentSourceForTest() == kSource, "good source committed");

        // Deliberately uncompilable. No await: this compile never succeeds, so
        // there is no success callback to wait for — poll until the engine has
        // certainly processed it.
        const juce::String broken = "process = ;;; not faust at all";
        p.loadFaustCode(broken, "a prompt that failed");
        for (int i = 0; i < 100 && p.currentSourceForTest() != broken; ++i)
            juce::Thread::sleep(50);

        check(p.currentSourceForTest() == kSource,
              "source of record is STILL the last patch that compiled");
        check(p.currentPromptForTest() == kPrompt,
              "prompt of record is STILL the last patch that compiled");

        // And the blob written in that state must restore to something that works.
        juce::MemoryBlock afterFailure;
        p.getStateInformation(afterFailure);
        PluginForgeProcessor restored;
        restored.setStateInformation(afterFailure.getData(),
                                     static_cast<int>(afterFailure.getSize()));
        check(restored.currentSourceForTest() == kSource,
              "a save taken after a failed generate still restores the working patch");
    }

    // ── PF-020: Fresh resets mapped slots; Iterate keeps them ────────────────
    // The contamination bug: with no fresh/iterate concept, patch B's zones were
    // driven by patch A's values BY SLOT INDEX, so a knob labelled "Cutoff" in A
    // silently drove "Feedback" in B. Crucially this must hold with NO EDITOR
    // OPEN — the old reset lived in ParamGridPanel, which made "fresh" an
    // accident of whether the window happened to be showing.
    {
        std::printf("\nPF-020 — LoadMode::Fresh resets, LoadMode::Iterate preserves\n");

        // A patch with a declared default well away from both 0 and 1, so a reset
        // is distinguishable from "left alone" and from "zeroed".
        const juce::String withDefault =
            "import(\"stdfaust.lib\");\n"
            "process = _ * hslider(\"Gain\", 0.75, 0.0, 1.0, 0.01);";

        {
            PluginForgeProcessor p;
            setSlot(p, 0, 0.1f);   // stand-in for the previous patch's value
            check(loadAndAwaitCompile(p, withDefault, "fresh",
                                      PluginForgeProcessor::LoadMode::Fresh),
                  "Fresh patch compiled");
            checkNear(getSlot(p, 0), 0.75f,
                      "Fresh reset slot 0 to the patch's declared default");
        }

        // ── Iterate onto an EMPTY pool now seeds, and that is the fix ──────────
        // This block used to assert the opposite: that Iterate left the 0.1 alone.
        // The expectation changed on 2026-08-02 with identity-keyed assignment,
        // deliberately, and the old one was the weaker contract.
        //
        // Read what the setup actually says. A brand-new processor has no live
        // patch and an empty identity map; the 0.1 was poked directly into slot 0
        // and was never a value any user set on any control. "Gain" is therefore a
        // NEWCOMER, and retaining an unrelated leftover to drive it is precisely
        // the PF-020 hazard -- a knob coming up at a position that belongs to
        // nothing. Seeding it to Gain's own declared 0.75 is the correct answer.
        //
        // Iterate has NOT stopped preserving values. It preserves the value of any
        // param that RECLAIMS its slot, which is the real refine case and is
        // asserted two blocks down; what it no longer does is hand a newcomer a
        // dead value. EditorSessionTest scenario 15 covers the same split through
        // the UI, with a survivor and a newcomer in one patch.
        {
            PluginForgeProcessor p;
            setSlot(p, 0, 0.1f);
            check(loadAndAwaitCompile(p, withDefault, "iterate",
                                      PluginForgeProcessor::LoadMode::Iterate),
                  "Iterate patch compiled");
            checkNear(getSlot(p, 0), 0.75f,
                      "Iterate SEEDED a newcomer rather than inheriting an unrelated leftover");
        }

        // ── The real refine case: a survivor keeps its value ──────────────────
        // Same patch loaded twice. The second load's "Gain" has the same identity
        // as the first's, so it reclaims its slot and the user's value stands.
        // This is the half of Iterate that must NOT change, and without it the
        // block above could be satisfied by an implementation that simply always
        // seeds -- i.e. by deleting Iterate altogether.
        {
            PluginForgeProcessor p;
            check(loadAndAwaitCompile(p, withDefault, "iterate-first",
                                      PluginForgeProcessor::LoadMode::Fresh),
                  "the patch compiled once");
            setSlot(p, 0, 0.1f);   // now a value a user really did set on Gain
            check(loadAndAwaitCompile(p, withDefault, "iterate-second",
                                      PluginForgeProcessor::LoadMode::Iterate),
                  "the same patch recompiled in Iterate mode");
            checkNear(getSlot(p, 0), 0.1f,
                      "Iterate PRESERVED the value of a param that reclaimed its slot");
        }

        // Slots the new patch does NOT map must be zeroed, so a value left by a
        // longer previous patch cannot reappear if a later patch maps that index.
        {
            PluginForgeProcessor p;
            setSlot(p, 7, 0.9f);
            check(loadAndAwaitCompile(p, withDefault, "fresh",
                                      PluginForgeProcessor::LoadMode::Fresh),
                  "Fresh patch compiled (unmapped-slot case)");
            checkNear(getSlot(p, 7), 0.0f,
                      "Fresh zeroed a slot the new patch does not map");
        }
    }

    // ── The slot->label map lives in memory, NOT in the blob ─────────────────
    // <SlotLabels> was dropped from v1 on 2026-07-27: it was written on every save
    // and read by nothing. The mapping itself is not gone — it is still built by
    // the compile callback — so this asserts both halves of that split, with a
    // param-bearing patch rather than the `process = _;` used above (which
    // declares no params and so could not tell an empty map from a missing one).
    //
    // Label ORDER is libfaust's UI-traversal order, not a contract this project
    // states, so the label SET is pinned rather than a specific index→label pair.
    {
        std::printf("\nslot->label map: in memory, absent from the blob\n");

        const juce::String twoParams =
            "import(\"stdfaust.lib\");\n"
            "process = _ * hslider(\"Gain\", 0.5, 0.0, 1.0, 0.01)\n"
            "            * hslider(\"Depth\", 0.25, 0.0, 1.0, 0.01);";

        PluginForgeProcessor p;
        check(loadAndAwaitCompile(p, twoParams, "two named params",
                                  PluginForgeProcessor::LoadMode::Fresh),
              "param-bearing patch compiled");

        auto labels = p.currentLabelsForTest();
        check(labels.size() == 2, "the compile published one label per declared param");
        labels.sort(false);
        check(labels.joinIntoString(",") == "Depth,Gain",
              "the declared param labels reach the in-memory map");

        // ...and none of that leaks into the persisted format. This is the check
        // that fails if anyone re-adds the node.
        juce::MemoryBlock labelled;
        p.getStateInformation(labelled);
        auto xml = juce::AudioProcessor::getXmlFromBinary(labelled.getData(),
                                                          static_cast<int>(labelled.getSize()));
        check(xml != nullptr, "labelled blob parses back to XML");
        if (xml != nullptr)
        {
            auto root = juce::ValueTree::fromXml(*xml);
            check(! root.getChildWithName("SlotLabels").isValid(),
                  "a patch WITH params still serialises no SlotLabels node");
            check(root.getNumChildren() == 3,
                  "STATE, ParamMap and PromptHistory remain the blob's only children");

            // Deliberately NOT "the blob does not contain 'Gain'" — it does, and
            // must: faustSource carries hslider("Gain",...) verbatim, which is the
            // artifact of record. What must be absent is the LABEL markup.
            //
            // <Slot> is now expected -- it is how v2 records the identity map --
            // so this no longer asserts its absence. `label=` still must not
            // appear: the dropped <SlotLabels> node wrote human labels, whereas a
            // v2 Slot carries `id=`, a derived key. The distinction is the point.
            // A slot's DISPLAY name is still rebuilt by remap() on restore and is
            // still not persisted.
            const juce::String doc = xml->toString();
            check(! doc.contains("label="),
                  "no label attribute anywhere in the blob");
            check(doc.contains("<Slot") && doc.contains("id="),
                  "the identity map IS persisted, as Slot/id");
        }
    }

    // ── Several instances compiling at once (a project restore) ──────────────
    // A DAW reopening a project constructs every plugin instance and hands each
    // its state, so their compile workers enter libfaust together. libfaust keeps
    // its compiler state in globals; without its own process-wide lock this block
    // does not fail a check, it kills the process -- which in a DAW is the host.
    // Two instances share one source on purpose: libfaust caches factories by
    // source hash, so they also share, and separately release, one factory.
    {
        std::printf("\nconcurrent compiles across instances\n");

        constexpr int kInstances = 4, kRounds = 6;
        std::atomic<int> succeeded { 0 }, failed { 0 };

        for (int round = 0; round < kRounds; ++round)
        {
            std::vector<std::unique_ptr<PluginForgeProcessor>> instances;
            for (int i = 0; i < kInstances; ++i)
            {
                instances.push_back(std::make_unique<PluginForgeProcessor>());
                instances.back()->onFaustCompileSuccess =
                    [&](const FaustEngine::ParamList&) { ++succeeded; };
                instances.back()->onFaustCompileFailure =
                    [&](const juce::String&, const juce::String&) { ++failed; };
            }

            const int before = succeeded + failed;
            for (int i = 0; i < kInstances; ++i)
                instances[(size_t) i]->loadFaustCode(
                    "import(\"stdfaust.lib\");\nprocess = fi.lowpass(2, hslider(\"Cutoff\", "
                        + juce::String(500 + 100 * (i / 2) + 1000 * round)
                        + ", 20, 20000, 1));",
                    "restore", PluginForgeProcessor::LoadMode::Fresh);

            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
            while (succeeded + failed < before + kInstances
                   && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }

        check(failed == 0, "no compile failed while others were in flight");
        check(succeeded == kInstances * kRounds, "every instance's patch compiled");
    }

    // ── A compile that never ends, or takes the compiler down (ADR-050) ──────
    {
        std::printf("\nthe compiler hangs, crashes or is missing\n");
        using Clock = std::chrono::steady_clock;
        const juce::File helper { PF_COMPILER_FOR_TESTS };

        // 4000 oscillators through 300 filters. Without a limit it is still compiling after 25 s.
        const juce::String endless =
            "import(\"stdfaust.lib\");\n"
            "process = par(i,4000,os.osc(i+1)):>_ : seq(i,300,fi.lowpass(3,1000+i));\n";
        const juce::String playing = "process = _*hslider(\"Drive\", 0.5, 0, 1, 0.01);";

        // Loads `code` and returns what went wrong ("" for nothing).
        const auto load = [](PluginForgeProcessor& p, const juce::String& code)
        {
            std::mutex m;
            std::condition_variable cv;
            bool done = false;
            juce::String error;
            const auto report = [&](const juce::String& e)
            {
                const std::lock_guard<std::mutex> lock(m);
                error = e;
                done = true;
                cv.notify_all();
            };
            p.onFaustCompileSuccess = [&](const FaustEngine::ParamList&) { report({}); };
            p.onFaustCompileFailure = [&](const juce::String& e, const juce::String&) { report(e); };
            p.loadFaustCode(code, "stuck", PluginForgeProcessor::LoadMode::Fresh);
            std::unique_lock<std::mutex> lock(m);
            if (! cv.wait_for(lock, std::chrono::seconds(40), [&] { return done; }))
                error = "nothing was reported";
            lock.unlock();
            if (error.isEmpty() && ! awaitDspReady(p, 5000))
                error = "it never went live";
            p.onFaustCompileSuccess = nullptr;
            p.onFaustCompileFailure = nullptr;
            return error;
        };
        const auto plays = [](PluginForgeProcessor& p)
        {
            juce::AudioBuffer<float> block(2, 64);
            for (int ch = 0; ch < 2; ++ch)
                juce::FloatVectorOperations::fill(block.getWritePointer(ch), 0.5f, 64);
            juce::MidiBuffer midi;
            p.processBlock(block, midi);
            const float out = block.getSample(0, 63);
            return p.isDspReadyForTest() && out > 0.01f && out < 0.49f;   // 0.5 is the input untouched
        };

        {
            // As a person starts the installed standalone: by name, from any folder.
            const auto self = juce::File("/proc/self/exe").getLinkedTarget();
            Subprocess byName;
            byName.start({ "sh", "-c", "cd / && PATH=\"$1:$PATH\" && exec \"$2\" --helper-path", "sh",
                           self.getParentDirectory().getFullPathName(), self.getFileName() }, Subprocess::wantStdOut);
            check(byName.readAllProcessOutput().trim() == self.getSiblingFile("pluginforge-compile").getFullPathName(),
                  "the helper is looked for beside the program, not in the current folder");
            byName.waitForProcessToFinish(5000);
        }
        {
            PluginForgeProcessor p;
            p.prepareToPlay(48000.0, 64);
            p.useCompilerForTest(helper, 2000);
            check(load(p, playing).isEmpty() && plays(p) && p.compiledOutsideForTest(), "a patch plays, compiled by the helper");

            if (! p.compiledOutsideForTest())
            {
                std::printf("the rest would compile an endless patch in this process, and never end\n");
                return 1;
            }

            const auto start = Clock::now();
            const auto error = load(p, endless);
            const auto took  = Clock::now() - start;
            check(error.contains("still compiling after 2 seconds"), "a compile that never ends is stopped, and says so");
            check(took < std::chrono::seconds(6), "it is stopped at the time limit");
            check(plays(p), "the old patch plays on after it");
            check(load(p, "process = _*0.25;").isEmpty(), "the next patch compiles");
        }
        {
            auto p = std::make_unique<PluginForgeProcessor>();
            p->prepareToPlay(48000.0, 64);
            check(load(*p, playing).isEmpty(), "a patch plays before the plugin is closed");
            std::atomic<int> reports { 0 };
            p->onFaustCompileFailure = [&](const juce::String&, const juce::String&) { ++reports; };
            p->loadFaustCode(endless, "stuck", PluginForgeProcessor::LoadMode::Fresh);
            std::this_thread::sleep_for(std::chrono::milliseconds(500));

            auto start = Clock::now();
            p->prepareToPlay(96000.0, 64);
            check(Clock::now() - start < std::chrono::seconds(1), "a new sample rate doesn't wait for a compile that never ends");

            start = Clock::now();
            p.reset();
            check(Clock::now() - start < std::chrono::seconds(2), "the plugin closes during a compile that never ends");
            check(reports == 0, "and nothing is reported to a plugin that is closing");
        }

        const auto script = [](const char* body)
        {
            auto f = juce::File::createTempFile(".sh");
            f.replaceWithText(juce::String("#!/bin/sh\n") + body + "\n", false, false, "\n");
            f.setExecutePermission(true);
            return f;
        };
        const auto crashes = script(": > \"$2\"; kill -SEGV $$"), cannotRun = script("exit 127");
        const auto otherVersion = script("printf 'ok\\n0.0.0\\nnonsense' > \"$2\"");
        {
            PluginForgeProcessor p;
            p.prepareToPlay(48000.0, 64);
            check(load(p, playing).isEmpty(), "a patch plays before the compiler crashes");
            p.useCompilerForTest(crashes, 2000);
            check(load(p, "process = _*0.125;").contains("crashed"), "a compiler that crashes is reported");
            check(plays(p), "the old patch plays on after the crash");
        }
        for (const auto& [program, what] : { std::pair { juce::File("/nowhere/pluginforge-compile"), "is missing" },
                                             std::pair { cannotRun, "can't run" },
                                             std::pair { otherVersion, "belongs to another libfaust" } })
        {
            PluginForgeProcessor p;
            p.prepareToPlay(48000.0, 64);
            p.useCompilerForTest(program, 2000);
            check(load(p, playing).isEmpty() && plays(p) && ! p.compiledOutsideForTest(),
                  (juce::String("a patch still plays when the helper program ") + what).toRawUTF8());
            check(load(p, "process = nope;").contains("undefined symbol"),
                  (juce::String("a bad patch is still explained when it ") + what).toRawUTF8());
        }
        crashes.deleteFile();
        cannotRun.deleteFile();
        otherVersion.deleteFile();
    }

    std::printf(failures == 0 ? "\nAll StatePersistence checks passed.\n"
                              : "\n%d StatePersistence check(s) FAILED.\n", failures);
    // One machine-readable line for tools/health_report.py. The `checks` total is
    // the point: every harness here already carried an exact `failures` int and
    // threw the denominator away, so "0 failures" was indistinguishable from
    // "ran nothing". Format is fixed and shared by all seven harnesses.
    std::printf("PF_SUMMARY harness=%s checks=%d failures=%d\n", "StatePersistenceTest", checks, failures);
    return failures == 0 ? 0 : 1;
}
