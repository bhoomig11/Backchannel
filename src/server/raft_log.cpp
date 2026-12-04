#include "raft_log.h"

#include <array>
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../protocol/messages.h"
#include "../protocol/wire.h"

namespace backchannel::server {

using raft::Entry;

namespace {

constexpr std::size_t kHeader = 8;        // len u32 | crc32 u32
constexpr std::size_t kStateSize = 13;    // term u64 | has_vote u8 | voted_for u32

std::uint32_t get_u32(const std::string &bytes, std::size_t pos) {
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        value = (value << 8) | static_cast<unsigned char>(bytes[pos + i]);
    }
    return value;
}

bool write_all(int fd, const std::string &bytes) {
    std::size_t done = 0;
    while (done < bytes.size()) {
        ssize_t n = ::write(fd, bytes.data() + done, bytes.size() - done);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return false;
        }
        done += static_cast<std::size_t>(n);
    }
    return true;
}

// nullopt on a read error.
std::optional<std::string> read_all(int fd) {
    std::string bytes;
    char buffer[1 << 16];
    while (true) {
        ssize_t n = ::read(fd, buffer, sizeof(buffer));
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            return std::nullopt;
        }
        if (n == 0) {
            return bytes;
        }
        bytes.append(buffer, static_cast<std::size_t>(n));
    }
}

bool fsync_dir(const std::string &dir) {
    FileDescriptor fd(::open(dir.c_str(), O_RDONLY));
    return fd.valid() && ::fsync(fd.get()) == 0;
}

std::size_t encoded_size(const Entry &entry) {
    return raft::ENTRY_OVERHEAD + entry.key.size() + entry.value.size();
}

// CRC-32 (IEEE), as in zlib.
std::uint32_t crc32(const std::string &bytes) {
    static const std::array<std::uint32_t, 256> table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            }
            t[i] = c;
        }
        return t;
    }();
    std::uint32_t crc = 0xFFFFFFFFu;
    for (char byte : bytes) {
        crc = table[(crc ^ static_cast<unsigned char>(byte)) & 0xFF] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

} // namespace

std::optional<RaftLog> RaftLog::open(const std::string &dir) {
    if (::mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) {
        std::fprintf(stderr, "raft log: cannot create %s\n", dir.c_str());
        return std::nullopt;
    }
    RaftLog log;
    log.dir_ = dir;
    if (!log.load_state() || !log.load_log() || !fsync_dir(dir)) {
        return std::nullopt;
    }
    return log;
}

bool RaftLog::load_state() {
    ::unlink((dir_ + "/raft.state.tmp").c_str());  // left by a crash during save_state
    FileDescriptor fd(::open((dir_ + "/raft.state").c_str(), O_RDONLY));
    if (!fd.valid()) {
        if (errno == ENOENT) {
            return true;  // first start: term 0, no vote
        }
        std::fprintf(stderr, "raft log: cannot open %s/raft.state\n", dir_.c_str());
        return false;
    }
    std::optional<std::string> bytes = read_all(fd.get());
    std::string data = bytes.value_or("");
    wire::Reader in(data);
    std::uint64_t term;
    bool has_vote;
    std::uint32_t vote;
    if (!bytes || !in.get(term) || !in.get_bool(has_vote) || !in.get(vote) || !in.done()) {
        std::fprintf(stderr, "raft log: %s/raft.state is corrupt\n", dir_.c_str());
        return false;
    }
    term_ = term;
    voted_for_ = has_vote ? std::optional<std::uint32_t>(vote) : std::nullopt;
    return true;
}

bool RaftLog::load_log() {
    std::string path = dir_ + "/raft.log";
    log_ = FileDescriptor(::open(path.c_str(), O_RDWR | O_CREAT | O_APPEND, 0600));
    if (!log_.valid()) {
        std::fprintf(stderr, "raft log: cannot open %s\n", path.c_str());
        return false;
    }
    std::optional<std::string> bytes = read_all(log_.get());
    if (!bytes) {
        std::fprintf(stderr, "raft log: cannot read %s\n", path.c_str());
        return false;
    }

    std::size_t pos = 0;
    while (bytes->size() - pos >= kHeader) {
        std::uint32_t len = get_u32(*bytes, pos);
        std::uint32_t crc = get_u32(*bytes, pos + 4);
        if (len > store::MAX_FRAME || bytes->size() - pos - kHeader < len) {
            break;
        }
        std::string body = bytes->substr(pos + kHeader, len);
        std::optional<Entry> entry;
        if (crc32(body) != crc || !(entry = raft::decode_entry(body))) {
            break;
        }
        offsets_.push_back(pos);
        entries_.push_back(std::move(*entry));
        pos += kHeader + len;
    }
    end_ = pos;

    if (pos < bytes->size()) {
        std::fprintf(stderr, "raft log: %s: dropped %zu bytes after entry %zu (torn or corrupt)\n",
                     path.c_str(), bytes->size() - pos, entries_.size());
        if (::ftruncate(log_.get(), static_cast<off_t>(pos)) != 0 || ::fsync(log_.get()) != 0) {
            std::fprintf(stderr, "raft log: cannot truncate %s\n", path.c_str());
            return false;
        }
    }
    return true;
}

std::uint64_t RaftLog::term_at(std::uint64_t index) const {
    return index == 0 ? 0 : at(index).term;
}

const Entry &RaftLog::at(std::uint64_t index) const {
    assert(index >= 1 && index <= last_index());
    return entries_[index - 1];
}

std::vector<Entry> RaftLog::entries_from(std::uint64_t index, std::size_t max_bytes) const {
    assert(index >= 1);
    std::vector<Entry> out;
    std::size_t bytes = 0;
    for (std::uint64_t i = index; i <= last_index(); ++i) {
        std::size_t size = encoded_size(at(i));
        if (!out.empty() && bytes + size > max_bytes) {
            break;
        }
        out.push_back(at(i));
        bytes += size;
    }
    return out;
}

bool RaftLog::append(const std::vector<Entry> &entries) {
    if (entries.empty()) {
        return true;
    }
    std::string records;
    std::vector<std::uint64_t> offsets;
    for (const Entry &entry : entries) {
        std::string body = raft::encode_entry(entry);
        offsets.push_back(end_ + records.size());
        wire::put(records, static_cast<std::uint32_t>(body.size()));
        wire::put(records, crc32(body));
        records += body;
    }
    if (!write_all(log_.get(), records) || ::fsync(log_.get()) != 0) {
        std::fprintf(stderr, "raft log: write to %s/raft.log failed\n", dir_.c_str());
        return false;
    }
    entries_.insert(entries_.end(), entries.begin(), entries.end());
    offsets_.insert(offsets_.end(), offsets.begin(), offsets.end());
    end_ += records.size();
    return true;
}

bool RaftLog::truncate_from(std::uint64_t index) {
    assert(index >= 1);
    if (index > last_index()) {
        return true;
    }
    std::uint64_t offset = offsets_[index - 1];
    if (::ftruncate(log_.get(), static_cast<off_t>(offset)) != 0 || ::fsync(log_.get()) != 0) {
        std::fprintf(stderr, "raft log: truncate of %s/raft.log failed\n", dir_.c_str());
        return false;
    }
    entries_.resize(index - 1);
    offsets_.resize(index - 1);
    end_ = offset;
    return true;
}

bool RaftLog::save_state(std::uint64_t term, std::optional<std::uint32_t> voted_for) {
    std::string bytes;
    wire::put(bytes, term);
    wire::put_bool(bytes, voted_for.has_value());
    wire::put(bytes, voted_for.value_or(0));
    assert(bytes.size() == kStateSize);

    std::string tmp = dir_ + "/raft.state.tmp";
    std::string path = dir_ + "/raft.state";
    {
        FileDescriptor fd(::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600));
        if (!fd.valid() || !write_all(fd.get(), bytes) || ::fsync(fd.get()) != 0) {
            std::fprintf(stderr, "raft log: write to %s failed\n", tmp.c_str());
            return false;
        }
    }
    if (::rename(tmp.c_str(), path.c_str()) != 0 || !fsync_dir(dir_)) {
        std::fprintf(stderr, "raft log: rename to %s failed\n", path.c_str());
        return false;
    }
    term_ = term;
    voted_for_ = voted_for;
    return true;
}

} // namespace backchannel::server
