// Measures the latency of every message of an ITCH slice from its intended arrival to
// the updated book. A handler thread parses each message at its intended time and pushes
// it into the queue. A book thread pops it, applies it to the fast book and stamps the
// clock before and after.
//
// Three modes set the intended times:
//   open       message i is due at t0 + i / rate
//   paced      message i is due at its ITCH timestamp, divided by a speed up
//   saturated  no schedule, every message goes as soon as the last one is in the queue
//
// The handler never skips a message when it is late and keeps the intended time it
// had, so waiting shows up in the response time and not in a thinner load. Service
// time is updated minus dequeued. Response time is updated minus intended, and a
// saturated run has none.
//
// The harness writes the raw stamps and a JSON record of the run. It computes no
// percentile of either time. scripts/run_latency.py starts it and adds what it knows of
// the machine to the record. docs/timing-method.md describes the method.
#include <algorithm>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <numeric>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "rob/clock.hpp"
#include "rob/fast_book.hpp"
#include "rob/locate.hpp"
#include "rob/replay.hpp"
#include "rob/spsc_queue.hpp"
#include "rob/threads.hpp"

#if __has_include("rob_revision.hpp")
#include "rob_revision.hpp"
#endif
#ifndef ROB_REVISION
#define ROB_REVISION "unknown"
#define ROB_UNCOMMITTED_CHANGES true
#endif
#ifndef ROB_BUILD_FLAGS
#define ROB_BUILD_FLAGS "unknown"
#endif
#ifndef ROB_BUILD_TYPE
#define ROB_BUILD_TYPE "unknown"
#endif

namespace {

constexpr int kNoCounter = 77;  // the processor has no counter this harness can use

struct Options {
    std::string slice, mode, clock = "tsc", samples, json;
    unsigned locate = 0, handler_cpu = 0, book_cpu = 0;
    double rate = 0, speedup = 0;
    std::uint64_t from_ns = 0, to_ns = std::numeric_limits<std::uint64_t>::max();
    std::size_t capacity = 1024;
};

[[noreturn]] void fail(const std::string& why, int code = 2) {
    std::fprintf(stderr, "latency: %s\n", why.c_str());
    std::exit(code);
}

Options parse_options(int argc, char** argv) {
    Options o;
    bool have_handler = false, have_book = false;
    for (int i = 1; i < argc; i += 2) {
        const std::string key = argv[i];
        if (i + 1 == argc) fail("no value for " + key);
        const char* v = argv[i + 1];
        const auto whole = [&] { return static_cast<std::uint64_t>(std::strtoull(v, nullptr, 10)); };
        if (key == "--slice") o.slice = v;
        else if (key == "--locate") {
            const std::optional<std::uint16_t> locate = rob::parse_locate(v);
            if (!locate) fail("--locate must be a whole number from 0 to 65535");
            o.locate = *locate;
        }
        else if (key == "--mode") o.mode = v;
        else if (key == "--rate") o.rate = std::strtod(v, nullptr);
        else if (key == "--speedup") o.speedup = std::strtod(v, nullptr);
        else if (key == "--from-ns") o.from_ns = whole();
        else if (key == "--to-ns") o.to_ns = whole();
        else if (key == "--capacity") o.capacity = static_cast<std::size_t>(whole());
        else if (key == "--handler-cpu") { o.handler_cpu = static_cast<unsigned>(whole()); have_handler = true; }
        else if (key == "--book-cpu") { o.book_cpu = static_cast<unsigned>(whole()); have_book = true; }
        else if (key == "--clock") o.clock = v;
        else if (key == "--samples") o.samples = v;
        else if (key == "--json") o.json = v;
        else fail("unknown option " + key);
    }
    if (o.slice.empty() || o.samples.empty() || o.json.empty()) fail("--slice, --samples and --json are required");
    if (o.mode != "open" && o.mode != "paced" && o.mode != "saturated")
        fail("--mode must be open, paced or saturated");
    if ((o.mode == "open") != (o.rate > 0)) fail("--rate goes with open mode and must be above 0");
    if ((o.mode == "paced") != (o.speedup > 0)) fail("--speedup goes with paced mode and must be above 0");
    if (o.clock != "tsc" && o.clock != "os") fail("--clock must be tsc or os");
    if (!std::has_single_bit(o.capacity)) fail("--capacity must be a power of two");
    if (!have_handler || !have_book || o.handler_cpu == o.book_cpu)
        fail("--handler-cpu and --book-cpu are required and must differ");
    return o;
}

struct Frame {
    std::span<const std::uint8_t> bytes;
    std::uint64_t timestamp_ns;
};

// One saved sample, four little endian 64 bit words. Stamps are clock ticks.
struct Sample {
    std::uint64_t index, intended, dequeued, updated;
};
static_assert(sizeof(Sample) == 32);

struct Element {
    rob::itch::Message message;
    std::uint64_t intended;
};

// The clock of the book core minus the clock of the handler core lies in [low, high]
// ticks. The handler stamps its clock, the book thread stamps its own, and the handler
// stamps again, so each round trip bounds the offset from both sides.
struct OffsetBounds {
    std::int64_t low = std::numeric_limits<std::int64_t>::min();
    std::int64_t high = std::numeric_limits<std::int64_t>::max();
};

// Timings of an empty block. The clock may count in larger steps than one tick, and
// `step` is the largest number that divides every timing. The smallest timing above zero
// is never shorter than a real step, even where the steps differ by a tick and `step`
// comes out as 1, so it bounds the rounding of a stamp.
struct Overhead {
    std::uint64_t min = 0, median = 0, step = 0, rounding = 0;
};

struct Run {
    std::vector<Sample> samples;
    std::uint64_t applied[3] = {};
    std::uint64_t pushes_blocked = 0;  // messages that found the queue full at least once
    std::uint64_t final_hash = 0;
    double ticks_per_ns = 0;           // over the whole run
    double schedule_ticks_per_ns = 0;  // the first estimate, which set the schedule
    std::optional<double> others_busy;  // share of the machine other processes used
    std::optional<double> handler_on_cpu, book_on_cpu;  // share of the run each thread could run
    Overhead overhead;
    OffsetBounds offset;
    bool pinned = true;
};

template <typename Clock>
Overhead empty_block() {
    std::vector<std::uint64_t> d(1000000);
    for (auto& x : d) {
        const std::uint64_t a = Clock::now();
        x = Clock::now() - a;
    }
    std::uint64_t step = 0, rounding = std::numeric_limits<std::uint64_t>::max();
    for (const std::uint64_t x : d) {
        step = std::gcd(step, x);
        if (x != 0) rounding = std::min(rounding, x);
    }
    if (step == 0) fail("the clock does not advance", 1);
    std::nth_element(d.begin(), d.begin() + static_cast<std::ptrdiff_t>(d.size() / 2), d.end());
    const std::uint64_t median = d[d.size() / 2];
    return {*std::min_element(d.begin(), d.end()), median, step, rounding};
}

// Two readings of the clock against steady_clock, taken as close together as 100 tries
// allow.
struct ClockPair {
    std::uint64_t ticks, ns;
};
template <typename Clock>
ClockPair read_pair() {
    ClockPair best{};
    std::uint64_t width = std::numeric_limits<std::uint64_t>::max();
    for (int i = 0; i < 100; ++i) {
        const std::uint64_t a = Clock::now();
        const std::uint64_t ns = rob::OsClock::now();
        const std::uint64_t b = Clock::now();
        if (b - a < width) {
            width = b - a;
            best = {a + (b - a) / 2, ns};
        }
    }
    return best;
}

// The share of the time since `before` in which this thread had its processor. The rest
// went to other programs and to interrupts. A share above 1 by more than the readings can
// explain means that the two clocks do not count in one unit here, so nothing is reported.
std::optional<double> on_cpu_since(const std::optional<rob::ThreadTime>& before) {
    const std::optional<rob::ThreadTime> now = rob::thread_time();
    if (!before || !now || now->elapsed <= before->elapsed) return std::nullopt;
    const double share =
        static_cast<double>(now->own - before->own) / static_cast<double>(now->elapsed - before->elapsed);
    if (share > 1.01) return std::nullopt;
    return std::min(1.0, share);
}

template <typename Clock>
Run measure(const Options& o, std::span<const Frame> before, std::span<const Frame> timed) {
    constexpr std::uint64_t kRounds = 100000;
    Run run;
    run.pinned = rob::pin_this_thread(o.book_cpu);
    run.samples.assign(timed.size(), Sample{});  // touches every page before the run
    // One full lap touches every slot, so the first messages meet no page fault.
    rob::SpscQueue<Element> queue(o.capacity);
    Element e{};
    while (queue.try_push(e)) {}
    while (queue.try_pop(e)) {}
    std::atomic<std::uint64_t> ping{0}, pong{0};
    std::atomic<bool> handler_ready{false}, book_ready{false}, handler_pinned{true};

    const ClockPair start = read_pair<Clock>();
    // The schedule in ticks needs the clock rate before the run, so a tenth of a second
    // goes into a first estimate. The record keeps the rate over the whole run.
    ClockPair early = start;
    while (early.ns - start.ns < 100000000) early = read_pair<Clock>();
    const double ticks_per_ns =
        static_cast<double>(early.ticks - start.ticks) / static_cast<double>(early.ns - start.ns);
    run.schedule_ticks_per_ns = ticks_per_ns;

    std::vector<std::uint64_t> due(timed.size());
    for (std::size_t i = 0; i < timed.size(); ++i) {
        double ns = 0;
        if (o.mode == "open") ns = static_cast<double>(i) * 1e9 / o.rate;
        if (o.mode == "paced") ns = static_cast<double>(timed[i].timestamp_ns - timed[0].timestamp_ns) / o.speedup;
        due[i] = static_cast<std::uint64_t>(ns * ticks_per_ns);
    }
    const bool scheduled = o.mode != "saturated";

    std::thread handler([&] {
        if (!rob::pin_this_thread(o.handler_cpu)) handler_pinned = false;
        OffsetBounds bounds;
        for (std::uint64_t i = 1; i <= kRounds; ++i) {
            const std::uint64_t a = Clock::now();
            ping.store(i, std::memory_order_release);
            std::uint64_t theirs;
            while ((theirs = pong.load(std::memory_order_acquire)) == 0) rob::spin_pause();
            const std::uint64_t b = Clock::now();
            pong.store(0, std::memory_order_release);
            bounds.low = std::max(bounds.low, static_cast<std::int64_t>(theirs - b));
            bounds.high = std::min(bounds.high, static_cast<std::int64_t>(theirs - a));
        }
        run.offset = bounds;
        handler_ready.store(true, std::memory_order_release);
        while (!book_ready.load(std::memory_order_acquire)) rob::spin_pause();

        // The loop reads only its own copies, because the book thread writes to the stack
        // frame that holds the originals.
        const std::span<const Frame> messages = timed;
        const std::span<const std::uint64_t> schedule = due;
        const bool wait = scheduled;
        const std::optional<rob::ThreadTime> begun = rob::thread_time();
        const std::uint64_t t0 = Clock::now() + static_cast<std::uint64_t>(1e6 * ticks_per_ns);
        std::uint64_t blocked = 0;
        for (std::size_t i = 0; i < messages.size(); ++i) {
            const std::uint64_t intended = wait ? t0 + schedule[i] : 0;
            if (wait)
                while (Clock::now() < intended) rob::spin_pause();
            const rob::itch::ParseResult parsed = rob::itch::parse_message(messages[i].bytes);
            if (!queue.try_emplace(parsed.message, intended)) {
                ++blocked;
                do rob::spin_pause();
                while (!queue.try_emplace(parsed.message, intended));
            }
        }
        run.handler_on_cpu = on_cpu_since(begun);
        run.pushes_blocked = blocked;
    });

    for (std::uint64_t i = 1; i <= kRounds; ++i) {
        while (ping.load(std::memory_order_acquire) != i) rob::spin_pause();
        pong.store(Clock::now(), std::memory_order_release);
        while (pong.load(std::memory_order_acquire) != 0) rob::spin_pause();
    }
    run.overhead = empty_block<Clock>();
    rob::FastBook book(static_cast<std::uint16_t>(o.locate), 1 << 16);
    for (const Frame& f : before) book.apply(rob::itch::parse_message(f.bytes).message);
    while (!handler_ready.load(std::memory_order_acquire)) rob::spin_pause();
    const std::optional<rob::ProcessorTime> used = rob::processor_time();
    const std::optional<rob::ThreadTime> begun = rob::thread_time();
    book_ready.store(true, std::memory_order_release);

    for (std::size_t i = 0; i < timed.size(); ++i) {
        while (!queue.try_pop(e)) rob::spin_pause();
        const std::uint64_t dequeued = Clock::now();
        const rob::Applied result = book.apply(e.message);
        const std::uint64_t updated = Clock::now();
        run.samples[i] = {i, e.intended, dequeued, updated};
        ++run.applied[static_cast<std::size_t>(result)];
    }
    run.book_on_cpu = on_cpu_since(begun);
    const std::optional<rob::ProcessorTime> now_used = rob::processor_time();
    handler.join();
    if (used && now_used && now_used->total > used->total) {
        const double total = now_used->total - used->total;
        const double others = total - (now_used->idle - used->idle) - (now_used->own - used->own);
        run.others_busy = std::clamp(others / total, 0.0, 1.0);
    }
    // Every stamp is rounded down to a step of the clock, which widens the bounds.
    run.offset.low -= static_cast<std::int64_t>(run.overhead.rounding);
    run.offset.high += static_cast<std::int64_t>(run.overhead.rounding);
    const ClockPair end = read_pair<Clock>();
    run.ticks_per_ns = static_cast<double>(end.ticks - start.ticks) / static_cast<double>(end.ns - start.ns);
    run.final_hash = rob::hash_state(rob::kHashStart, book.snapshot());
    run.pinned = run.pinned && handler_pinned;
    return run;
}

// What every run must satisfy whatever its speed. Returns an empty text when it does.
std::string broken_rule(const Run& run, bool scheduled) {
    const std::int64_t earliest = run.offset.low - static_cast<std::int64_t>(run.overhead.rounding);
    std::uint64_t last = 0;
    for (std::size_t i = 0; i < run.samples.size(); ++i) {
        const Sample& s = run.samples[i];
        const std::string at = " at sample " + std::to_string(i);
        if (s.index != i) return "index out of order" + at;
        if (s.dequeued < last || s.updated < s.dequeued) return "book thread clock ran backward" + at;
        // The handler sends nothing early, so only the clock offset and one step of
        // rounding can put the dequeued stamp below the intended one.
        if (scheduled && static_cast<std::int64_t>(s.dequeued - s.intended) < earliest)
            return "message taken before it was due" + at;
        last = s.updated;
    }
    return {};
}

// Builds one flat JSON object, one key to a line.
class Record {
public:
    Record() { out_ << std::boolalpha << std::setprecision(12); }
    template <typename T>
    void value(const char* key, const T& v) {
        out_ << (empty_ ? "{\n" : ",\n") << "  \"" << key << "\": " << v;
        empty_ = false;
    }
    void text(const char* key, const std::string& v) {
        std::string escaped = "\"";
        for (const char c : v) {
            if (c == '"' || c == '\\') escaped += '\\';
            escaped += c;
        }
        value(key, escaped + '"');
    }
    void share(const char* key, const std::optional<double>& v) {
        if (v) value(key, *v);
        else value(key, "null");
    }
    std::string finish() const { return out_.str() + "\n}\n"; }

private:
    std::ostringstream out_;
    bool empty_ = true;
};

std::string hex(std::uint64_t v) {
    std::ostringstream out;
    out << std::hex << std::setfill('0') << std::setw(16) << v;
    return out.str();
}

std::string compiler() {
#if defined(__clang__)
    return std::string("clang ") + __clang_version__;
#elif defined(__GNUC__)
    return std::string("gcc ") + __VERSION__;
#elif defined(_MSC_VER)
    return "cl " + std::to_string(_MSC_FULL_VER);
#else
    return "unknown";
#endif
}

// The runtime library brings the allocator. CMake passes its flag apart from the others.
std::string build_flags() {
    std::string flags = ROB_BUILD_FLAGS;
#ifdef _MSC_VER
#ifdef _DLL
    flags += " /MD";
#else
    flags += " /MT";
#endif
#ifdef _DEBUG
    flags += "d";
#endif
#endif
    return flags;
}

void add_build(Record& r) {
    r.text("git_revision", ROB_REVISION);
    r.value("uncommitted_changes", ROB_UNCOMMITTED_CHANGES);
    r.text("compiler", compiler());
    r.text("build_type", ROB_BUILD_TYPE);
    r.text("build_flags", build_flags());
}

}  // namespace

// `latency --build` prints what the harness was built from and stops.
int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--build") {
        Record r;
        add_build(r);
        std::fputs(r.finish().c_str(), stdout);
        return 0;
    }
    const Options o = parse_options(argc, argv);
    std::ifstream in(o.slice, std::ios::binary);
    if (!in) fail("cannot open " + o.slice);
    const std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

    // Every frame must parse, so the timed loop has no error to handle. The same pass
    // leaves the book the run has to end with.
    std::vector<Frame> frames;
    std::size_t first = 0;
    bool changes = false;  // whether a message in the window changes the book
    rob::FastBook expected(static_cast<std::uint16_t>(o.locate), 1 << 16);
    rob::itch::FrameReader reader(data);
    std::span<const std::uint8_t> bytes;
    rob::itch::FrameReader::Next next;
    while ((next = reader.next(bytes)) == rob::itch::FrameReader::Next::Frame) {
        const auto parsed = rob::itch::parse_message(bytes);
        if (parsed.status != rob::itch::Status::Ok || bytes.size() < 11)
            fail("frame " + std::to_string(frames.size() + 1) + " does not parse");
        const std::uint64_t timestamp = rob::itch::detail::be(bytes, 5, 6);
        if (!frames.empty() && timestamp < frames.back().timestamp_ns) fail("the timestamps run backward");
        if (timestamp >= o.to_ns) break;
        if (timestamp < o.from_ns) first = frames.size() + 1;
        frames.push_back({bytes, timestamp});
        const rob::Applied result = expected.apply(parsed.message);
        if (timestamp >= o.from_ns && result == rob::Applied::Yes) changes = true;
    }
    if (next == rob::itch::FrameReader::Next::Truncated) fail("the slice ends inside a frame");
    if (first == frames.size()) fail("no message lies in the window");
    if (!changes) fail("no message in the window changes the book, so --locate may name another stock");
    const std::span<const Frame> before(frames.data(), first);
    const std::span<const Frame> timed(frames.data() + first, frames.size() - first);

    if (o.clock == "tsc" && !rob::tsc_is_usable()) fail("this processor has no invariant TSC with rdtscp", kNoCounter);
    const std::string handler_core = rob::core_of(o.handler_cpu), book_core = rob::core_of(o.book_cpu);

    Run run;
    const char* clock_name = rob::OsClock::name;
#if ROB_HAS_TSC
    if (o.clock == "tsc") {
        clock_name = rob::TscClock::name;
        run = measure<rob::TscClock>(o, before, timed);
    } else
#endif
        run = measure<rob::OsClock>(o, before, timed);

    if (!run.pinned) fail("the system refused to pin a thread", 1);
    const bool scheduled = o.mode != "saturated";
    const std::string broken = broken_rule(run, scheduled);
    if (!broken.empty()) fail(broken, 1);
    const std::uint64_t expected_hash = rob::hash_state(rob::kHashStart, expected.snapshot());
    if (run.final_hash != expected_hash) fail("the book differs from the replay on one thread", 1);

    std::ofstream samples(o.samples, std::ios::binary);
    samples.write(reinterpret_cast<const char*>(run.samples.data()),
                  static_cast<std::streamsize>(run.samples.size() * sizeof(Sample)));
    samples.close();
    if (!samples) fail("cannot write " + o.samples, 1);

    Record r;
    r.text("mode", o.mode);
    if (o.mode == "open") r.value("rate_per_second", o.rate);
    if (o.mode == "paced") r.value("speedup", o.speedup);
    r.value("stock_locate", o.locate);
    r.value("messages", timed.size());
    // Counted from 1 in the slice. The record names its messages by number, because it is
    // published and no terms that allow republishing the Nasdaq timestamps were found.
    r.value("first_message", before.size() + 1);
    r.value("last_message", frames.size());
    r.value("queue_capacity", o.capacity);
    r.value("element_bytes", sizeof(Element));
    r.value("pushes_blocked", run.pushes_blocked);
    r.value("applied", run.applied[0]);
    r.value("ignored", run.applied[1]);
    r.value("rejected", run.applied[2]);
    r.text("final_book_hash", hex(run.final_hash));
    r.text("one_thread_book_hash", hex(expected_hash));
    r.text("clock", clock_name);
    r.value("ticks_per_ns", run.ticks_per_ns);
    r.value("schedule_ticks_per_ns", run.schedule_ticks_per_ns);
    r.value("clock_step_ticks", run.overhead.step);
    r.value("clock_rounding_ticks", run.overhead.rounding);
    r.value("timer_overhead_min_ticks", run.overhead.min);
    r.value("timer_overhead_median_ticks", run.overhead.median);
    r.value("clock_offset_low_ticks", run.offset.low);
    r.value("clock_offset_high_ticks", run.offset.high);
    r.value("handler_cpu", o.handler_cpu);
    r.value("book_cpu", o.book_cpu);
    r.text("handler_core_cpus", handler_core);
    r.text("book_core_cpus", book_core);
    if (handler_core.empty() || book_core.empty()) r.value("same_physical_core", "null");
    else r.value("same_physical_core", handler_core == book_core);
    r.share("others_busy_fraction", run.others_busy);
    r.share("handler_on_cpu_fraction", run.handler_on_cpu);
    r.share("book_on_cpu_fraction", run.book_on_cpu);
    r.text("cpu", rob::cpu_brand());
    add_build(r);
    std::ofstream json(o.json, std::ios::binary);
    json << r.finish();
    json.close();
    if (!json) fail("cannot write " + o.json, 1);
    return 0;
}
