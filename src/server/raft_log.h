#ifndef BACKCHANNEL_RAFT_LOG_H
#define BACKCHANNEL_RAFT_LOG_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "../protocol/descriptor.h"
#include "../protocol/raft_messages.h"

namespace backchannel::server {

// CRC-32 (IEEE), as in zlib.
std::uint32_t crc32(const std::string &bytes);

// The Raft log, currentTerm and votedFor, on disk in one directory:
//   raft.log    records: len u32 | crc32 u32 | encoded entry
//   raft.state  term u64 | has_vote u8 | voted_for u32, replaced by rename
// Every write is fsynced before it returns. Not thread-safe: the caller locks.
class RaftLog {
  public:
    // Loads both files, creating them if missing. A torn or corrupt record ends
    // the log: it and everything after it are cut off. nullopt if the directory
    // cannot be used or raft.state is corrupt.
    static std::optional<RaftLog> open(const std::string &dir);

    std::uint64_t last_index() const { return entries_.size(); }
    std::uint64_t term_at(std::uint64_t index) const;  // 0 for index 0
    const raft::Entry &at(std::uint64_t index) const;  // 1 <= index <= last_index()
    // Entries from index on, within max_bytes of encoding, but at least one if any.
    std::vector<raft::Entry> entries_from(std::uint64_t index, std::size_t max_bytes) const;

    std::uint64_t term() const { return term_; }
    std::optional<std::uint32_t> voted_for() const { return voted_for_; }

    // false on a write or fsync error: the disk state is unknown, so the caller must exit.
    bool append(const std::vector<raft::Entry> &entries);
    bool truncate_from(std::uint64_t index);  // drops index and later
    bool save_state(std::uint64_t term, std::optional<std::uint32_t> voted_for);

  private:
    std::string dir_;
    FileDescriptor log_;
    std::vector<raft::Entry> entries_;
    std::vector<std::uint64_t> offsets_;  // offsets_[i]: file offset of entry i + 1
    std::uint64_t end_ = 0;               // size of raft.log
    std::uint64_t term_ = 0;
    std::optional<std::uint32_t> voted_for_;

    RaftLog() = default;

    bool load_state();
    bool load_log();
};

} // namespace backchannel::server

#endif // BACKCHANNEL_RAFT_LOG_H
