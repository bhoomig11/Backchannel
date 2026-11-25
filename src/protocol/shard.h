#ifndef BACKCHANNEL_SHARD_H
#define BACKCHANNEL_SHARD_H

#include <cstddef>
#include <cstdint>
#include <string>

namespace backchannel {

// 64-bit FNV-1a over the key's raw bytes. Never use std::hash for routing.
inline std::uint64_t fnv1a_64(const std::string &bytes) {
    std::uint64_t hash = 0xcbf29ce484222325ULL;
    for (unsigned char byte : bytes) {
        hash ^= byte;
        hash *= 0x100000001b3ULL;
    }
    return hash;
}

// num_groups must be > 0; the config parser guarantees it.
// Folds the high bits in first: FNV-1a's low bits mix poorly, and mod 2 would use only bit 0.
inline std::uint32_t group_for_key(const std::string &key, std::size_t num_groups) {
    std::uint64_t hash = fnv1a_64(key);
    hash ^= hash >> 32;
    return static_cast<std::uint32_t>(hash % num_groups);
}

} // namespace backchannel

#endif // BACKCHANNEL_SHARD_H
