#include "features.hpp"
#include "runtime.hpp"
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <objc/message.h>
#include <objc/runtime.h>
#include <pthread.h>

extern "C" id MTLCreateSystemDefaultDevice(void);
extern "C" id objc_initWeak(id*, id);
extern "C" id objc_loadWeakRetained(id*);
extern "C" void objc_release(id);

// Opt-in, for tests only: V3PERF_GFX_MEMORY=FILE. Remembers every texture and buffer the game asks
// Metal for and writes the ones still alive to FILE as a table, again with every report.
namespace v3mac::gfx_census {
namespace {

template<class Result, class... Args>
Result send(id object, const char* name, Args... args) {
    return reinterpret_cast<Result (*)(id, SEL, Args...)>(objc_msgSend)(object, sel_registerName(name), args...);
}

struct Entry { id object; bool texture; };  // object: a weak reference, must stay in place
std::deque<Entry> entries;
pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
const char* path;

id remember(id object, bool texture) {
    if (!object) return object;
    pthread_mutex_lock(&mutex);
    entries.push_back({nullptr, texture});
    objc_initWeak(&entries.back().object, object);
    pthread_mutex_unlock(&mutex);
    return object;
}

using Texture = id (*)(id, SEL, id);
using Buffer = id (*)(id, SEL, std::uint64_t, std::uint64_t);
Texture native_texture;
Buffer native_buffer;
id on_texture(id self, SEL name, id descriptor) { return remember(native_texture(self, name, descriptor), true); }
id on_buffer(id self, SEL name, std::uint64_t length, std::uint64_t options) { return remember(native_buffer(self, name, length, options), false); }

// Vulkan blocks the buffers live in, as seen by the game's allocator (VMA).
struct Statistics {
    std::uint32_t blocks, allocations;
    std::uint64_t block_bytes, allocation_bytes;
    std::uint32_t gaps;
    std::uint64_t smallest, largest, smallest_gap, largest_gap;
};
struct AllStatistics { Statistics types[32], heaps[16], total; };
using Create = int (*)(void* allocator, const void* buffer, const void* memory, void** out, void** allocation, void* info);
using Calculate = void (*)(void* allocator, AllStatistics*);
Create create_at, native_create;
Calculate calculate;
std::atomic<void*> allocator;
int on_create(void* self, const void* buffer, const void* memory, void** out, void** allocation, void* info) {
    allocator.store(self, std::memory_order_relaxed);
    return native_create(self, buffer, memory, out, allocation, info);
}
void report_blocks() {
    void* const self = allocator.load();
    if (!self) return;
    static AllStatistics all;
    calculate(self, &all);
    for (int i = 0; i < 32; ++i)
        if (const auto& t = all.types[i]; t.blocks)
            log("gfx_census memory type %d: blocks=%u (%llu MB) allocations=%u (%llu MB) gaps=%u largest gap=%llu MB", i, t.blocks, t.block_bytes >> 20,
                t.allocations, t.allocation_bytes >> 20, t.gaps, t.largest_gap >> 20);
}

template<class Function>
void swizzle(Class type, const char* name, Function replacement, Function& native) {
    Method method = class_getInstanceMethod(type, sel_registerName(name));
    if (!method) return log("gfx_census: no %s", name);
    native = reinterpret_cast<Function>(method_setImplementation(method, reinterpret_cast<IMP>(replacement)));
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    symbols.push_back({"_vmaCreateBuffer", reinterpret_cast<void**>(&create_at)});
    symbols.push_back({"__ZN14VmaAllocator_T19CalculateStatisticsEP18VmaTotalStatistics", reinterpret_cast<void**>(&calculate)});
    hooks.push_back({&create_at, reinterpret_cast<void*>(on_create), reinterpret_cast<void**>(&native_create)});
}

void start() {
    path = std::getenv("V3PERF_GFX_MEMORY");
    const id device = MTLCreateSystemDefaultDevice();
    if (!device) return;
    swizzle(object_getClass(device), "newTextureWithDescriptor:", on_texture, native_texture);
    swizzle(object_getClass(device), "newBufferWithLength:options:", on_buffer, native_buffer);
}

void report() {
    std::FILE* file = std::fopen(path, "w");
    if (!file) return log("gfx_census: cannot write %s (%s)", path ? path : "", std::strerror(errno));
    std::fputs("kind,bytes,width,height,depth,array,mips,format,samples,storage,usage,label\n", file);
    std::uint64_t textures = 0, buffers = 0;
    pthread_mutex_lock(&mutex);
    for (auto& entry : entries) {
        const id object = objc_loadWeakRetained(&entry.object);
        if (!object) continue;
        const auto number = [&](const char* name) { return static_cast<unsigned long long>(send<std::uint64_t>(object, name)); };
        const auto bytes = number("allocatedSize");
        const id label = send<id>(object, "label");
        const char* text = label ? send<const char*>(label, "UTF8String") : "";
        if (entry.texture) {
            textures += bytes;
            std::fprintf(file, "texture,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%s\n", bytes, number("width"), number("height"), number("depth"),
                         number("arrayLength"), number("mipmapLevelCount"), number("pixelFormat"), number("sampleCount"), number("storageMode"), number("usage"), text);
        } else {
            buffers += bytes;
            std::fprintf(file, "buffer,%llu,%llu,0,0,0,0,0,0,%llu,0,%s\n", bytes, number("length"), number("storageMode"), text);
        }
        objc_release(object);
    }
    pthread_mutex_unlock(&mutex);
    std::fclose(file);
    log("gfx_census textures=%llu MB buffers=%llu MB", static_cast<unsigned long long>(textures >> 20), static_cast<unsigned long long>(buffers >> 20));
    report_blocks();
}

} // namespace v3mac::gfx_census
