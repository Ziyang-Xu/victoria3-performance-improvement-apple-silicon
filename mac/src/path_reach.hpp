#pragma once
// Decides from the destination's side that a path search must fail, see path_reach.cpp.
#include "read.hpp"
#include <array>
#include <cstdint>
#include <optional>

namespace v3mac::path_reach {

struct Node {  // NTravelNetwork::CNode, 0x30 bytes
    const void* at;
    bool operator==(const Node&) const = default;
    std::int32_t area() const { return read<std::int32_t>(at, 0x10); }
    std::int32_t degree() const { return read<std::int32_t>(at, 0x24); }
    const void* connection(std::int32_t i) const { return read<const void* const*>(at, 0x18)[i]; }
};

inline Node other_end(const void* connection, Node node) {
    const Node a{read<const void*>(connection, 0x10)}, b{read<const void*>(connection, 0x18)};
    return a == node ? b : b == node ? a : Node{nullptr};
}

// Connections of this node that are missing at their other end.
inline int one_way(Node node) {
    int count = 0;
    for (std::int32_t i = 0; i < node.degree(); ++i) {
        const Node far = other_end(node.connection(i), node);
        bool back = false;
        for (std::int32_t j = 0; far.at && j < far.degree() && !back; ++j) back = far.connection(j) == node.connection(i);
        count += !back;
    }
    return count;
}

inline std::uint8_t type_of(const void* connection) { return read<std::uint8_t>(read<const void*>(connection, 8), 4); }

// The game has a search for mixed routes (land and sea) and one that stays in one network. Both go
// over land only in the area they start from, into the area they end in, or along connections marked
// as joining areas. These are the connections they look at; whether one may be used is up to `valid`.
struct Mixed {
    Node start, goal;
    bool operator()(const void* connection, Node from, Node to) const {
        const auto type = type_of(connection);
        if (type != 1 && type != 2 && type != 8) return true;
        return goal.area() == -1 || read<std::int32_t>(connection, 0x34) || from.area() == start.area() || to.area() == goal.area();
    }
};
struct Single {
    Node start, goal;
    bool land;
    bool operator()(const void* connection, Node from, Node to) const {
        if (type_of(connection) == 6) return false;  // between land and sea
        return !land || read<std::int32_t>(connection, 0x34) || from.area() == start.area() || to.area() == goal.area();
    }
};

// Walks from the goal against the direction of travel. If that ends before it has met the start,
// no search from the start can succeed. nullopt: the start was met, or more than Limit nodes were
// found, so the game has to search. Otherwise the number of nodes the goal can be reached from.
template<std::size_t Limit, class Considered, class Valid>  // Valid: bool(connection, node it leads to)
std::optional<int> cut_off(const Considered& considered, Valid&& valid) {
    const Node start = considered.start, goal = considered.goal;
    std::array<Node, Limit> found;
    std::size_t count = 0;
    found[count++] = goal;
    for (std::size_t next = 0; next < count; ++next) {
        const Node to = found[next];
        for (std::int32_t i = 0, degree = to.degree(); i < degree; ++i) {
            const void* connection = to.connection(i);
            const Node from = other_end(connection, to);
            if (!from.at || !considered(connection, from, to)) continue;
            bool known = false;
            for (std::size_t j = 0; j < count; ++j) known |= found[j] == from;  // to the end: four at a time
            if (known || !valid(connection, to)) continue;
            if (from == start || count == Limit) return {};
            found[count++] = from;
        }
    }
    return static_cast<int>(count);
}

} // namespace v3mac::path_reach
