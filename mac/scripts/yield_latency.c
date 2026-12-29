// How long a waiting thread is away when it yields on macOS while N other threads compute.
// sched_yield drops the caller to the lowest priority for up to 10 ms; thread_switch without a
// depression does not. See mac/src/yield.cpp. Usage: cc -O2 -o y yield_latency.c && ./y 9
#include <mach/mach.h>
#include <mach/thread_switch.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

enum { kCalls = 400000 };
static const double kSeconds = 2.5;
static atomic_int stop;
static double took[kCalls];

static double now(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e3; }  // microseconds
static int ascending(const void* a, const void* b) {
    const double x = *(const double*)a, y = *(const double*)b;
    return (x > y) - (x < y);
}
static void* compute(void* unused) {
    volatile double x = 1;
    while (!atomic_load_explicit(&stop, memory_order_relaxed))
        for (int i = 0; i < 1000; i++) x = x * 1.0000001 + 1e-9;
    return unused;
}

static void measure(const char* name, int depress, int busy) {
    const double begin = now();
    int n = 0, stalls = 0;
    double stalled = 0;
    while (n < kCalls && now() - begin < kSeconds * 1e6) {
        const double start = now();
        if (depress) sched_yield();
        else thread_switch(MACH_PORT_NULL, SWITCH_OPTION_NONE, 0);
        took[n++] = now() - start;
        for (volatile int i = 0; i < 200; i++) {}
    }
    const double all = now() - begin;
    qsort(took, n, sizeof *took, ascending);
    for (int i = 0; i < n; i++)
        if (took[i] > 1000) stalls++, stalled += took[i];
    printf("%2d busy  %-14s median %.1f us, worst %.1f ms, over 1 ms: %d calls, %.0f%% of the time\n", busy, name,
           took[n / 2], took[n - 1] / 1e3, stalls, 100 * stalled / all);
}

int main(int count, char** arguments) {
    const int busy = count > 1 ? atoi(arguments[1]) : 9;
    for (int i = 0; i < busy; i++) {
        pthread_t thread;
        pthread_create(&thread, 0, compute, 0);
    }
    measure("sched_yield", 1, busy);
    measure("thread_switch", 0, busy);
    atomic_store(&stop, 1);
    return 0;
}
