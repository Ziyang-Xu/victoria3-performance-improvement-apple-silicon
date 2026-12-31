#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <sys/mman.h>

// Memory for small pieces that are used at the same time: each thread puts what it asks for one after
// the other in a page of its own. A page can be used again once all its pieces are gone.
namespace v3mac {

class Slab {
public:
    static constexpr std::size_t kPage = 16384;
    struct Page {
        std::atomic<std::int32_t> live;  // pieces in use, and one more while a thread is filling the page
        std::atomic<std::int32_t> made;  // pieces there have been
        Page* next;
    };
    struct Cursor {  // one for each thread
        Page* page = nullptr;
        std::size_t used = 0;
    };
    static constexpr std::size_t kLargest = kPage - sizeof(Page);

    // Only takes addresses; a page gets memory when something is written to it.
    explicit Slab(std::size_t pages) {
        void* all = mmap(nullptr, (pages + 1) * kPage, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
        if (all == MAP_FAILED) return;
        next_ = begin_ = (reinterpret_cast<std::uintptr_t>(all) + kPage - 1) & ~(kPage - 1);
        end_ = begin_ + pages * kPage;
    }
    Slab(const Slab&) = delete;
    Slab& operator=(const Slab&) = delete;

    bool has(const void* piece) const { return reinterpret_cast<std::uintptr_t>(piece) - begin_ < end_ - begin_; }

    // Null if there is no room.
    void* allocate(std::size_t bytes, Cursor& cursor) {
        bytes = (bytes + 7) & ~std::size_t{7};
        if (bytes > kLargest) return nullptr;
        if (!cursor.page || cursor.used + bytes > kPage) {
            Page* const fresh = take();
            if (!fresh) return nullptr;
            if (cursor.page) let_go(cursor.page);
            fresh->live.store(1, std::memory_order_relaxed);
            fresh->made.store(0, std::memory_order_relaxed);
            cursor = {fresh, sizeof(Page)};
        }
        void* const piece = reinterpret_cast<std::uint8_t*>(cursor.page) + cursor.used;
        cursor.used += bytes;
        cursor.page->live.fetch_add(1, std::memory_order_relaxed);
        cursor.page->made.fetch_add(1, std::memory_order_relaxed);
        return piece;
    }

    // From any thread.
    void release(void* piece) { let_go(page_of(piece)); }

    // Whether most of the page around this piece is no longer used, so that the piece should move.
    bool sparse(const void* piece, const Cursor& cursor) const {
        const auto* page = page_of(piece);
        return page != cursor.page && page->live.load(std::memory_order_relaxed) * 2 < page->made.load(std::memory_order_relaxed);
    }

    std::size_t pages() const { return (next_ - begin_) / kPage; }  // that were ever used
    std::size_t free_pages() const { return free_count_; }

private:
    static Page* page_of(const void* piece) { return reinterpret_cast<Page*>(reinterpret_cast<std::uintptr_t>(piece) & ~(kPage - 1)); }
    Page* take() {
        std::lock_guard guard(lock_);
        if (free_) {
            Page* const page = free_;
            free_ = page->next;
            --free_count_;
            return page;
        }
        if (next_ >= end_) return nullptr;
        next_ += kPage;
        return reinterpret_cast<Page*>(next_ - kPage);
    }
    void let_go(Page* page) {
        if (page->live.fetch_sub(1, std::memory_order_acq_rel) != 1) return;
        std::lock_guard guard(lock_);
        page->next = free_;
        free_ = page;
        ++free_count_;
    }

    std::uintptr_t begin_ = 0, end_ = 0, next_ = 0;
    std::mutex lock_;
    Page* free_ = nullptr;
    std::size_t free_count_ = 0;
};
static_assert(sizeof(Slab::Page) == 16);

} // namespace v3mac
