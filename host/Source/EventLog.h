#pragma once
#include <juce_core/juce_core.h>
#include <deque>
#include <mutex>

// What the plugin did lately, for a problem report: loads, compile failures, saves,
// audio starting and stopping. In memory only. Never call it on the audio thread, since
// it locks and allocates. The user reads this text, and it never holds their request.
class EventLog
{
public:
    static constexpr size_t kKept = 50;

    void add(const juce::String& what)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        const auto now = juce::Time::getMillisecondCounter();
        // Hosts save and restart audio many times in a row, and that would push out the rest.
        if (! events.empty() && events.back().what == what)
        {
            ++events.back().times;
            events.back().at = now;
            return;
        }
        events.push_back({ now, what, 1 });
        if (events.size() > kKept)
            events.pop_front();
    }

    // Oldest first, as "12 s ago: saved (3 times)".
    juce::StringArray lines() const
    {
        const std::lock_guard<std::mutex> lock(mutex);
        const auto now = juce::Time::getMillisecondCounter();
        juce::StringArray out;
        for (const auto& e : events)
            out.add(juce::String((now - e.at) / 1000) + " s ago: " + e.what
                    + (e.times > 1 ? " (" + juce::String(e.times) + " times)" : juce::String()));
        return out;
    }

private:
    struct Event { juce::uint32 at; juce::String what; int times; };
    mutable std::mutex mutex;
    std::deque<Event>  events;
};
