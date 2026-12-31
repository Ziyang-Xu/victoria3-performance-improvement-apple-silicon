// Samples the stacks of several threads from inside the game; threads.py builds, loads and reads it.
//   THREADS_OUT    file to write
//   THREADS_ONLY   names, separated by commas; "*Session" matches any with that in it
//   THREADS_US     microseconds between rounds (2000)
//   THREADS_AFTER  milliseconds until the first one (0)
// Each thread is suspended for a few microseconds, walked by its frame pointers, and resumed. Nothing is
// allocated or printed meanwhile: it may hold any lock. Another thread writes the rows.
//   T <number> <name>    a thread    A <address> <symbol>    an address outside the game
//   S <ms> <thread> <address>...     one stack, innermost first; g: in the game, at its link address
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/qos.h>
#include <time.h>
#include <unistd.h>

enum { kRows = 1 << 16, kDepth = 63, kThreads = 24, kSeen = 1 << 18 };
typedef struct { double ms; int thread, depth; uint64_t pc[kDepth]; } Row;
typedef struct { char want[48]; mach_port_t port; uint64_t low, top; } Target;

static Row rows[kRows];
static _Atomic long taken, written;
static Target targets[kThreads];
static int count;
static uint64_t slide, seen[kSeen];
static const uint64_t kBegin = 0x100000000, kEnd = 0x108000000, kNoSignature = 0x7fffffffffff;

static uint64_t now(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
static long setting(const char* name, long otherwise) { const char* v = getenv(name); return v ? atol(v) : otherwise; }

static void name_once(FILE* out, uint64_t pc) {
    uint64_t at = pc * 0x9e3779b97f4a7c15ull >> 46;
    while (seen[at] && seen[at] != pc) at = (at + 1) & (kSeen - 1);
    if (seen[at]) return;
    seen[at] = pc;
    Dl_info info;
    if (dladdr((void*)pc, &info) && info.dli_sname) fprintf(out, "A\t%llx\t%s\n", pc, info.dli_sname);
}

static void* write_rows(void* unused) {
    pthread_setname_np("threads-write");
    FILE* out = fopen(getenv("THREADS_OUT"), "w");
    if (!out) return NULL;
    for (int i = 0; i < count; ++i) fprintf(out, "T\t%d\t%s\n", i, targets[i].want);
    for (;; usleep(50000), fflush(out))
        for (; written < taken; ++written) {
            const Row* row = &rows[written % kRows];
            for (int i = 0; i < row->depth; ++i)
                if (row->pc[i] - slide - kBegin >= kEnd - kBegin) name_once(out, row->pc[i]);
            fprintf(out, "S\t%.2f\t%d", row->ms, row->thread);
            for (int i = 0; i < row->depth; ++i) {
                const uint64_t link = row->pc[i] - slide;
                const int game = link - kBegin < kEnd - kBegin;
                fprintf(out, "\t%c%llx", game ? 'g' : 'x', game ? link : row->pc[i]);
            }
            fputc('\n', out);
        }
}

static void take(int which, uint64_t start) {
    Target* t = &targets[which];
    Row* row = &rows[taken % kRows];
    if (thread_suspend(t->port)) { t->port = 0; return; }  // it has ended
    row->ms = (now() - start) / 1e6, row->thread = which, row->depth = 0;
    arm_thread_state64_t state;
    mach_msg_type_number_t size = ARM_THREAD_STATE64_COUNT;
    if (!thread_get_state(t->port, ARM_THREAD_STATE64, (thread_state_t)&state, &size)) {
        row->pc[row->depth++] = arm_thread_state64_get_pc(state);
        row->pc[row->depth++] = arm_thread_state64_get_lr(state) & kNoSignature;  // may repeat the next one or be stale
        uint64_t frame = arm_thread_state64_get_fp(state);
        while (frame >= t->low && frame + 16 <= t->top && !(frame & 7) && row->depth < kDepth) {
            const uint64_t* const saved = (const uint64_t*)frame;
            if (!saved[1]) break;
            row->pc[row->depth++] = saved[1] & kNoSignature;
            if (saved[0] <= frame) break;
            frame = saved[0];
        }
    }
    thread_resume(t->port);
    ++taken;
}

static int matches(const char* name, const char* want) { return *want == '*' ? strstr(name, want + 1) != NULL : !strcmp(name, want); }

static void find_threads(void) {
    thread_act_array_t all;
    mach_msg_type_number_t n;
    if (task_threads(mach_task_self(), &all, &n)) return;
    for (unsigned i = 0; i < n; ++i) {
        char name[64] = "";
        const pthread_t thread = pthread_from_mach_thread_np(all[i]);
        if (!thread || pthread_getname_np(thread, name, sizeof name) || !*name) continue;
        for (int t = 0; t < count; ++t) {
            if (targets[t].port || !matches(name, targets[t].want)) continue;
            targets[t].top = (uint64_t)pthread_get_stackaddr_np(thread);
            targets[t].low = targets[t].top - pthread_get_stacksize_np(thread);
            targets[t].port = all[i];
        }
    }
}

static void* sample(void* unused) {
    pthread_setname_np("threads-sample");
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    const uint64_t start = now(), after = (uint64_t)setting("THREADS_AFTER", 0) * 1000000, step = (uint64_t)setting("THREADS_US", 2000) * 1000;
    while (now() - start < after) usleep(50000);
    pthread_t writer;
    pthread_create(&writer, NULL, write_rows, NULL);
    for (uint64_t next = now(), looked = 0;; next += step) {
        const uint64_t before = now();
        if (next > before) usleep((useconds_t)((next - before) / 1000)); else next = before;
        if (now() - looked > 200000000) looked = now(), find_threads();
        for (int t = 0; t < count; ++t)
            if (targets[t].port && taken - written < kRows) take(t, start);
    }
}

__attribute__((constructor)) static void begin(void) {
    if (!getenv("THREADS_OUT") || !getenv("THREADS_ONLY")) return;
    char* list = strdup(getenv("THREADS_ONLY"));
    for (char* name; (name = strsep(&list, ",")) && count < kThreads; ++count) strlcpy(targets[count].want, name, sizeof targets[count].want);
    for (uint32_t i = 0; i < _dyld_image_count(); ++i)  // image 0 is an inserted library, not the game
        if (_dyld_get_image_header(i)->filetype == MH_EXECUTE) slide = (uint64_t)_dyld_get_image_vmaddr_slide(i);
    pthread_t thread;
    pthread_create(&thread, NULL, sample, NULL);
}
