#include "parallel.hpp"

namespace v3mac::parallel {
namespace {

struct Scheduler {
    void* scheduler;
    int priority;
};
struct Descriptor {
    void* scheduler;
    int priority, begin, end, threads, grain, type;
};
static_assert(sizeof(Descriptor) == 0x20);
struct Function {
    void* context;
    Body body;
};
struct Source {
    std::uint32_t line, column;
    const char *file, *function;
};

Scheduler (*primary)();
void (*describe)(Descriptor*, int begin, int end, int type, int threads, const Scheduler*);
void (*run)(const Descriptor*, Function*, void* scheduler, const char* name, std::uint32_t length, const Source*);

template<class F>
void want(std::vector<Symbol>& symbols, const char* name, F& out) { symbols.push_back({name, reinterpret_cast<void**>(&out)}); }

} // namespace

void collect(std::vector<Symbol>& symbols) {
    want(symbols, "__Z23GetPrimaryTaskSchedulerv", primary);
    want(symbols, "__ZN25CPdxParallelForDescriptorC1Eii8EJobTypeiRKNSt3__14pairIP17CPdxTaskSchedulerN8NThreads9EPriorityEEE", describe);
    want(symbols, "__ZN16NParallelForImpl18PdxParallelForImplIR15CPdxFunctionRefIFvRK9CPdxRangeI20CPdxCountingIteratorS3_NSt3__126random_access_iterator_tagEEEEEEvRK25CPdxParallelForDescriptorOT_P17CPdxTaskScheduler14CPdxStringViewRKN6PdxStd15source_locationE", run);
}

void loop(int count, Grain grain, void* context, Body body) {
    static const Source source{1, 1, "v3perf", "loop"};
    if (count <= 0) return;
    const auto scheduler = primary();
    Descriptor descriptor;
    describe(&descriptor, 0, count, static_cast<int>(grain), -1, &scheduler);
    Function function{context, body};
    run(&descriptor, &function, nullptr, "v3perf", 6, &source);
}

} // namespace v3mac::parallel
