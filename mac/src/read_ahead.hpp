#pragma once
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace v3mac::read_ahead {

// Files of the game and its mods. Saves change, logs are written, and of sound banks, music and films only
// the head is read at start-up.
inline bool wanted(std::string_view path) {
    if (path.empty() || path[0] != '/' || path.find('\n') != path.npos) return false;
    for (const std::string_view system : {"/System/", "/usr/", "/Library/", "/private/", "/var/", "/dev/", "/etc/", "/tmp/"})
        if (path.starts_with(system)) return false;
    for (const std::string_view part : {"/Library/Preferences/", "/Library/Caches/", "/save games/", "/logs/", "/crashes/", "/binaries/"})
        if (path.find(part) != path.npos) return false;
    for (const std::string_view end : {".bank", ".ogg", ".bk2", ".v3", ".log", ".sqlite"})
        if (path.ends_with(end)) return false;
    return true;
}

// The files of the last start in the order they were opened. A file is in the list again if the game came
// back to it much later. `seen` is how far this start has come.
class Files {
public:
    struct File {
        std::string_view path;
        std::int64_t bytes, before;  // before: sum of the bytes of all files ahead of it
    };
    static constexpr std::string_view kHead = "v3perf startup files 1\n";

    // Lines of bytes, tab, path. Anything unexpected leaves out that line; a wrong head, everything.
    bool read(std::string text) {
        text_ = std::move(text);
        files_.clear();
        std::string_view rest = text_;
        if (!rest.starts_with(kHead)) return false;
        rest.remove_prefix(kHead.size());
        std::int64_t sum = 0;
        while (!rest.empty()) {
            const auto end = rest.find('\n');
            if (end == rest.npos) break;  // cut off while it was written
            const auto line = rest.substr(0, end);
            rest.remove_prefix(end + 1);
            const auto tab = line.find('\t');
            if (tab == line.npos || !tab || tab > 12) continue;
            std::int64_t bytes = 0;
            bool number = true;
            for (const char c : line.substr(0, tab)) number &= c >= '0' && c <= '9', bytes = bytes * 10 + (c - '0');
            const auto path = line.substr(tab + 1);
            if (!number || !wanted(path)) continue;
            files_.push_back({path, bytes, sum});
            sum += bytes;
        }
        std::size_t size = 16;
        while (size < files_.size() * 2) size *= 2;
        slots_.assign(size, 0);
        for (std::size_t i = 0; i < files_.size(); ++i) {
            auto slot = hash(files_[i].path) & (size - 1);
            while (slots_[slot]) slot = (slot + 1) & (size - 1);
            slots_[slot] = static_cast<std::uint32_t>(i) + 1;
        }
        total_ = sum;
        seen_.store(0, std::memory_order_relaxed);
        return !files_.empty();
    }

    void opened(std::string_view path, std::uint64_t hashed) {
        if (slots_.empty()) return;
        std::size_t now = seen_.load(std::memory_order_relaxed), nearest = 0, distance = files_.size();
        for (auto slot = hashed & (slots_.size() - 1); const auto entry = slots_[slot]; slot = (slot + 1) & (slots_.size() - 1)) {
            const std::size_t i = entry - 1, far = i > now ? i - now : now - i;
            if (far < distance && files_[i].path == path) nearest = i, distance = far;
        }
        while (now < nearest && !seen_.compare_exchange_weak(now, nearest, std::memory_order_relaxed)) {}
    }

    enum class Turn { wait, take, skip };
    // Whether file i should be read now: not too far ahead of the game, and not behind it.
    Turn turn(std::size_t i, std::int64_t window) const {
        const auto seen = seen_.load(std::memory_order_relaxed);
        if (i <= seen) return seen - i > 64 ? Turn::skip : Turn::take;
        return files_[i].before - files_[seen].before > window ? Turn::wait : Turn::take;
    }

    std::size_t size() const { return files_.size(); }
    std::int64_t total() const { return total_; }
    const File& operator[](std::size_t i) const { return files_[i]; }

    std::size_t seen() const { return seen_.load(std::memory_order_relaxed); }

    static std::uint64_t hash(std::string_view s) {
        std::uint64_t h = s.size() * 0x9e3779b97f4a7c15u;
        std::size_t i = 0;
        for (; i + 8 <= s.size(); i += 8) {
            std::uint64_t word;
            std::memcpy(&word, s.data() + i, 8);
            h = (h ^ word) * 0x9fb21c651e98df25u;
            h ^= h >> 32;
        }
        for (; i < s.size(); ++i) h = (h ^ static_cast<unsigned char>(s[i])) * 0x100000001b3u;
        return h ^ h >> 29;
    }

private:
    std::string text_;
    std::vector<File> files_;
    std::vector<std::uint32_t> slots_;
    std::int64_t total_ = 0;
    std::atomic<std::size_t> seen_{0};
};

// The list for the next start. macOS forgets file contents within seconds when memory is short, so a file
// that is opened again after `kForgotten` bytes of others has to be read ahead again.
class Notes {
public:
    static constexpr std::int64_t kForgotten = 300'000'000;
    struct Entry {
        std::string path;
        std::int64_t bytes;
    };

    void opened(std::string_view path, std::uint64_t hashed, std::int64_t bytes) {
        const auto [at, fresh] = last_.try_emplace(hashed, position_);
        if (fresh || position_ - at->second > kForgotten) {
            entries_.push_back({std::string(path), bytes});
            position_ += bytes;
        }
        at->second = position_;
    }

    const std::vector<Entry>& entries() const { return entries_; }

private:
    std::unordered_map<std::uint64_t, std::int64_t> last_;
    std::vector<Entry> entries_;
    std::int64_t position_ = 0;
};

} // namespace v3mac::read_ahead
