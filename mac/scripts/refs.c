// Lists instructions that form one of the addresses on standard input (hexadecimal, sorted) from an
// ADRP and an ADD or a load or store behind it: refs FILE TEXT_OFFSET TEXT_SIZE BASE
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
int main(int c, char** v) {
    if (c != 5) return 2;
    const uint64_t off = strtoull(v[2], 0, 0), size = strtoull(v[3], 0, 0), base = strtoull(v[4], 0, 0);
    static uint64_t want[4096];
    int n = 0;
    unsigned long long x;
    while (n < 4096 && scanf("%llx", &x) == 1) want[n++] = x;
    const int fd = open(v[1], O_RDONLY);
    const char* map = mmap(0, off + size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (map == MAP_FAILED) return 1;
    const uint32_t* words = (const uint32_t*)(map + off);
    uint64_t page[32] = {0};
    for (uint64_t i = 0; i < size / 4; ++i) {
        const uint32_t w = words[i], imm = w >> 10 & 0xfff;
        uint64_t to = page[w >> 5 & 31];
        if ((w & 0x9f000000) == 0x90000000) {
            const int64_t pages = (int32_t)((w >> 5 & 0x7ffff) << 2 | (w >> 29 & 3)) << 11 >> 11;
            page[w & 31] = ((base + i * 4) & ~0xfffull) + pages * 4096;
            continue;
        }
        if (!to) continue;
        if ((w & 0xffc00000) == 0x91000000) to += imm;
        else if ((w & 0x3b000000) == 0x39000000) to += (uint64_t)imm << ((w >> 26 & 1) && (w >> 23 & 1) ? 4 : w >> 30);
        else continue;
        int low = 0, high = n;
        while (low < high) want[(low + high) / 2] < to ? (low = (low + high) / 2 + 1) : (high = (low + high) / 2);
        if (low < n && want[low] == to) printf("%llx %llx\n", (unsigned long long)(base + i * 4), (unsigned long long)to);
    }
}
