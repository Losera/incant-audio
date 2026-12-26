#pragma once
// A stand-in for std::atomic, std::mutex, std::condition_variable and std::thread that lets
// a test choose which thread runs next, so real code can be run in every order instead of
// whichever one the machine happened to pick. SwapModelTest.cpp is the user, and says what
// is checked and what this can't see.
//
// Each modelled thread is a fiber on the one real thread, so a run is repeatable. Before
// an operation another thread could notice, explore() picks who goes next and remembers the
// choice; the next run takes the next one. Every order is tried that takes the processor
// away from a running thread at most `switches` times. Switching because a thread has to
// wait, or has finished, is free.
//
// Memory order: operations happen one at a time, so a stale value is never returned.
// Instead each thread carries a vector clock, moved only by the acquire and release the code
// really asks for, and touched() fails when two accesses to the same thing aren't ordered.
#include <ucontext.h>
#include <pthread.h>
#include <sanitizer/common_interface_defs.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace model
{
constexpr int kThreads = 3;
enum : int { kMessage = 0, kAudio = 1, kWorker = 2 };
constexpr const char* kNames[kThreads] = { "message", "audio  ", "worker " };

using Clock = std::array<unsigned, kThreads>;
inline void join(Clock& a, const Clock& b) { for (int i = 0; i < kThreads; ++i) a[i] = std::max(a[i], b[i]); }

struct Fiber
{
    ucontext_t            context {};
    std::unique_ptr<char[]> stack;
    const void*           stackLow  = nullptr;
    size_t                stackSize = 0;
    std::function<void()> body;
    std::function<bool()> wakes;        // set while blocked
    const char*           waitingFor = "";
    bool                  started = false, done = true;
    Clock                 clock {};
    const struct AtomicBase* lastRead = nullptr;
    unsigned              lastReadVersion = 0;
};

enum class Op { load, store, exchange, add, sub, lock, unlock };
constexpr const char* kOps[] = { "load", "store", "exchange", "add", "sub", "lock", "unlock" };

// What a test may watch and change. `before` runs once the thread has been chosen and just
// before the operation; `after` sees the value read or written.
struct Event
{
    int               thread;
    Op                op;
    const void*       where;
    std::memory_order order;
    long long         value;
};

struct Scheduler
{
    static constexpr size_t kStack = 512 * 1024;
    struct Choice { int taken, of; };

    Fiber fibers[kThreads];
    int   current   = kMessage;
    bool  exploring = false;
    int   switches  = 2, switchesLeft = 0;
    long  steps     = 0;

    std::vector<Choice> trail;
    size_t              at = 0;

    // An operation is worth stopping at only if another thread uses the same variable and
    // one of them writes. Which ones those are is learned: when a run finds a new one, the
    // search starts again. Keys are offsets into the object under test, so they survive
    // it being rebuilt.
    const char* base = nullptr;
    size_t      size = 0;
    struct Use { unsigned readers = 0, writers = 0; };
    std::map<long, Use> used;
    std::set<long>      shared, sharedNext;

    std::map<const void*, std::string> names;
    std::deque<std::string>            trace;
    std::function<void(const Event&)>  after;

    // For breaking the protocol on purpose. Sees a write before it happens and a read
    // before it is returned, and may change it. False drops a write.
    std::function<bool(Op, const void*, std::memory_order&, long long& read)> tamper;
    std::string                        title;

    static Scheduler& get() { static Scheduler s; return s; }

    [[noreturn]] void fail(const std::string& what)
    {
        printTrace(what.c_str());
        std::fflush(stdout);
        std::_Exit(3);
    }

    void printTrace(const char* what)
    {
        std::printf("VIOLATION in \"%s\": %s\n  the order that led there, last %zu steps:\n",
                    title.c_str(), what, trace.size());
        for (const auto& line : trace)
            std::printf("    %s\n", line.c_str());
        std::fflush(stdout);
    }

    void note(const std::string& what)
    {
        if (! exploring)
            return;
        if (trace.size() == 70)
            trace.pop_front();
        trace.push_back(std::string(kNames[current]) + "  " + what);
    }

    Fiber& me() { return fibers[current]; }

    bool runnable(int t) const
    {
        const auto& f = fibers[t];
        return ! f.done && (f.wakes == nullptr || f.wakes());
    }

    int choose(int options)
    {
        if (options == 1)
            return 0;
        if (at == trail.size())
            trail.push_back({ 0, options });
        if (trail[at].of != options)
            fail("the run is not repeatable, so the search means nothing");
        return trail[at++].taken;
    }

    // Lets somebody run: the current thread first, if it can.
    void schedule(bool free = false)
    {
        if (++steps > 200000)
            fail("still running after 200000 steps: a thread never gets where it is going");
        int options[kThreads], n = 0;
        const bool canStay = runnable(current);
        if (canStay)
            options[n++] = current;
        if (! canStay || free || (exploring && switchesLeft > 0))
            for (int t = 0; t < kThreads; ++t)
                if (t != current && runnable(t))
                    options[n++] = t;
        if (n == 0)
        {
            std::string who;
            for (int t = 0; t < kThreads; ++t)
                if (! fibers[t].done)
                    who += std::string("; ") + kNames[t] + " waits for " + fibers[t].waitingFor;
            fail("nobody can run" + who);
        }
        const int next = options[exploring ? choose(n) : 0];
        if (next == current)
            return;
        if (canStay && ! free)
            --switchesLeft;
        switchTo(next);
    }

    void block(const char* what, std::function<bool()> wakes)
    {
        me().waitingFor = what;
        me().wakes = std::move(wakes);
        schedule();
        me().wakes = nullptr;
    }

    void switchTo(int next)
    {
        auto& from = me();
        auto& to   = fibers[next];
        void* fake = nullptr;
        __sanitizer_start_switch_fiber(from.done ? nullptr : &fake, to.stackLow, to.stackSize);
        current = next;
        swapcontext(&from.context, &to.context);
        __sanitizer_finish_switch_fiber(fake, nullptr, nullptr);
    }

    static void entry()
    {
        __sanitizer_finish_switch_fiber(nullptr, nullptr, nullptr);
        auto& s = get();
        s.me().body();
        s.me().body = nullptr;
        s.me().done = true;
        s.schedule();
        std::abort();
    }

    void start(int t, std::function<void()> body)
    {
        auto& f = fibers[t];
        if (! f.done)
            fail("a second thread took the same role while the first was running");
        if (f.stack == nullptr)
            f.stack = std::make_unique<char[]>(kStack);
        f.stackLow = f.stack.get();
        f.stackSize = kStack;
        f.body  = std::move(body);
        f.wakes = nullptr;
        f.done  = false;
        join(f.clock, me().clock);
        ++me().clock[current];
        getcontext(&f.context);
        f.context.uc_stack.ss_sp   = f.stack.get();
        f.context.uc_stack.ss_size = kStack;
        f.context.uc_link          = nullptr;
        makecontext(&f.context, &Scheduler::entry, 0);
    }

    void finish(int t)
    {
        if (! fibers[t].done)
            block("a thread to end", [this, t] { return fibers[t].done; });
        join(me().clock, fibers[t].clock);
    }

    // Stop here if another thread could notice this operation.
    void point(const void* where, bool writes)
    {
        if (! exploring)
            return;
        const auto* p = static_cast<const char*>(where);
        if (p >= base && p < base + size)
        {
            const long key = p - base;
            auto& use = used[key];
            (writes ? use.writers : use.readers) |= 1u << current;
            const unsigned all = use.readers | use.writers;
            if (use.writers != 0 && (all & (all - 1)) != 0)
                sharedNext.insert(key);
            if (shared.count(key) == 0)
                return;
        }
        schedule();
    }

    void done(Op op, const void* where, std::memory_order order, long long value)
    {
        const auto name = names.find(where);
        if (name != names.end())
            note(name->second + " " + kOps[(int) op] + " -> " + std::to_string(value));
        if (after)
            after({ current, op, where, order, value });
    }

    // Runs `once` in every order. It must build the object under test, call begin(), and
    // tear it down again. Returns how many orders there were.
    long explore(const std::string& what, const std::function<void()>& once)
    {
        pthread_attr_t attr;
        void* low = nullptr;
        size_t bytes = 0;
        pthread_getattr_np(pthread_self(), &attr);
        pthread_attr_getstack(&attr, &low, &bytes);
        pthread_attr_destroy(&attr);
        fibers[kMessage].stackLow  = low;
        fibers[kMessage].stackSize = bytes;

        title = what;
        trail.clear();
        shared.clear();
        sharedNext.clear();
        used.clear();
        for (long runs = 1;; ++runs)
        {
            at = 0;
            steps = 0;
            switchesLeft = switches;
            trace.clear();
            names.clear();
            current = kMessage;
            for (auto& f : fibers)
                f.clock = {};
            for (int t = 0; t < kThreads; ++t)
                fibers[t].clock[t] = 1;
            fibers[kMessage].done = false;
            once();
            if (at != trail.size())
                fail("the run is not repeatable, so the search means nothing");

            if (sharedNext.size() != shared.size())
            {
                shared = sharedNext;
                trail.clear();
                continue;
            }
            while (! trail.empty() && trail.back().taken + 1 == trail.back().of)
                trail.pop_back();
            if (trail.empty())
                return runs;
            ++trail.back().taken;
        }
    }

    void begin(const void* object, size_t bytes)
    {
        base = static_cast<const char*>(object);
        size = bytes;
        exploring = true;
        schedule(true);
    }
    void end() { exploring = false; }
};

inline Scheduler& sched() { return Scheduler::get(); }

inline bool acquires(std::memory_order o) { return o != std::memory_order_relaxed && o != std::memory_order_release; }
inline bool releases(std::memory_order o) { return o != std::memory_order_relaxed && o != std::memory_order_acquire && o != std::memory_order_consume; }

// Who touched a plain (non-atomic) thing last, and whether that is ordered before now.
struct Touched
{
    int      thread = -1;
    unsigned clock  = 0;
    bool orderedBeforeNow() const { return thread < 0 || sched().me().clock[thread] >= clock; }
    void now() { thread = sched().current; clock = sched().me().clock[thread]; }
};

struct AtomicBase
{
    Touched  lastWrite;
    unsigned version = 0;
};

template <typename T>
class Atomic : public AtomicBase
{
public:
    Atomic() = default;
    Atomic(T v) : value(v) {}
    Atomic(const Atomic&) = delete;
    Atomic& operator=(const Atomic&) = delete;

    T load(std::memory_order order = std::memory_order_seq_cst) const
    {
        auto& s = sched();
        s.point(this, false);
        if (acquires(order))
            join(s.me().clock, released);
        s.me().lastRead = this;
        s.me().lastReadVersion = version;
        T seen = value;
        if (s.tamper)
        {
            long long n = number(seen);
            s.tamper(Op::load, this, order, n);
            if constexpr (std::is_arithmetic_v<T>)
                seen = static_cast<T>(n);
        }
        s.done(Op::load, this, order, number(seen));
        return seen;
    }
    void store(T v, std::memory_order order = std::memory_order_seq_cst)
    {
        if (! allowed(Op::store, order, number(v)))
            return;
        sched().point(this, true);
        write(v, order, false);
        sched().done(Op::store, this, order, number(v));
    }
    T exchange(T v, std::memory_order order = std::memory_order_seq_cst)
    {
        return change(Op::exchange, order, [v](T) { return v; });
    }
    T fetch_add(T n, std::memory_order order = std::memory_order_seq_cst)
    {
        return change(Op::add, order, [n](T old) { return static_cast<T>(old + n); });
    }
    T fetch_sub(T n, std::memory_order order = std::memory_order_seq_cst)
    {
        return change(Op::sub, order, [n](T old) { return static_cast<T>(old - n); });
    }
    operator T() const { return load(); }
    T operator=(T v)   { store(v); return v; }
    T operator++()     { return static_cast<T>(fetch_add(1) + 1); }

    T value {};                 // for the test to read without taking a step

private:
    bool allowed(Op op, std::memory_order& order, long long v) const
    {
        return ! sched().tamper || sched().tamper(op, this, order, v);
    }
    static long long number(T v)
    {
        if constexpr (std::is_pointer_v<T>)
            return v != nullptr ? 1 : 0;
        else
            return static_cast<long long>(v);
    }
    void write(T v, std::memory_order order, bool readModifyWrite)
    {
        auto& me = sched().me();
        if (releases(order))
        {
            if (readModifyWrite) join(released, me.clock);
            else                 released = me.clock;
        }
        else if (! readModifyWrite)
            released = {};
        lastWrite.now();
        if (releases(order))
            ++me.clock[sched().current];
        value = v;
        ++version;
    }
    template <typename Fn>
    T change(Op op, std::memory_order order, Fn&& to)
    {
        auto& s = sched();
        if (! allowed(op, order, 0))
            return value;
        s.point(this, true);
        if (acquires(order))
            join(s.me().clock, released);
        const T old = value;
        write(to(old), order, true);
        s.done(op, this, order, number(value));
        return old;
    }
    Clock released {};
};

class Mutex
{
public:
    void lock()
    {
        sched().point(this, true);
        if (owner >= 0)
            sched().block("a mutex", [this] { return owner < 0; });
        owner = sched().current;
        join(sched().me().clock, released);
        sched().done(Op::lock, this, std::memory_order_acquire, 1);
    }
    // Nobody can notice an unlock except by locking, so there is no need to stop here.
    void unlock()
    {
        released = sched().me().clock;
        ++sched().me().clock[sched().current];
        owner = -1;
        sched().done(Op::unlock, this, std::memory_order_release, 0);
    }
    int owner = -1;
private:
    Clock released {};
};

class ConditionVariable
{
public:
    template <typename Pred>
    void wait(std::unique_lock<Mutex>& lock, Pred ready)
    {
        while (! ready())
        {
            // No step between giving up the lock and waiting, as the real one promises.
            const unsigned seen = notified;
            lock.unlock();
            waiting = true;
            sched().block("a condition variable", [this, seen] { return notified != seen; });
            waiting = false;
            lock.lock();
        }
    }
    void notify_one() { ++notified; }
    void notify_all() { ++notified; }
    bool     waiting  = false;
private:
    unsigned notified = 0;
};

// The code under test starts one kind of thread, the compile worker.
class Thread
{
public:
    Thread() = default;
    template <typename Fn>
    explicit Thread(Fn&& fn) : running(true) { sched().start(kWorker, std::forward<Fn>(fn)); }
    Thread(Thread&& o) noexcept : running(std::exchange(o.running, false)) {}
    Thread& operator=(Thread&& o) noexcept { running = std::exchange(o.running, false); return *this; }
    ~Thread() { if (running) sched().fail("a running std::thread was destroyed: std::terminate"); }
    bool joinable() const { return running; }
    void join() { sched().finish(kWorker); running = false; }
private:
    bool running = false;
};

namespace this_thread_
{
// A spinning thread learns nothing until the variable it reads changes, so it waits for that.
inline void yield()
{
    auto& me = sched().me();
    if (me.lastRead == nullptr)
        return;
    const auto* watched = me.lastRead;
    const unsigned seen = me.lastReadVersion;
    sched().block("a spin loop's variable to change", [watched, seen] { return watched->version != seen; });
}
} // namespace this_thread_
} // namespace model

namespace std
{
template <typename T> using model_atomic = model::Atomic<T>;
using model_mutex              = model::Mutex;
using model_condition_variable = model::ConditionVariable;
using model_thread             = model::Thread;
namespace model_this_thread    = model::this_thread_;
} // namespace std
