#include "server/raft_log.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>
using namespace backchannel;
using namespace backchannel::server;
using raft::Entry;

static std::string read_file(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

static void write_file(const std::string &path, const std::string &bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << bytes;
}

static bool exists(const std::string &path) {
    struct stat st;
    return ::stat(path.c_str(), &st) == 0;
}

static std::string fresh_dir(const std::string &root, const std::string &name) {
    std::string dir = root + "/" + name;
    assert(::mkdir(dir.c_str(), 0700) == 0);
    return dir;
}

static Entry entry(std::uint64_t term, std::uint64_t seq, std::string value) {
    return {term, Entry::Kind::append, 0xABCDEF0123456789ULL, seq, "channel/7/msgs",
            std::move(value)};
}

static Entry noop(std::uint64_t term) {
    return {term, Entry::Kind::noop, 0, 0, "", ""};
}

static bool same(const Entry &a, const Entry &b) {
    return a.term == b.term && a.kind == b.kind && a.client_id == b.client_id &&
           a.seq_no == b.seq_no && a.key == b.key && a.value == b.value;
}

// Size of one record in raft.log.
static std::size_t record_size(const Entry &e) {
    return 8 + raft::encode_entry(e).size();
}

int main() {
    char root_template[] = "/tmp/raft_log_test.XXXXXX";
    assert(::mkdtemp(root_template));
    std::string root = root_template;

    // CRC-32 check value from the standard.
    assert(crc32("123456789") == 0xCBF43926u);
    assert(crc32("") == 0);

    // 1. A new directory: empty log, term 0, no vote. open() creates the directory.
    {
        std::string dir = root + "/new";
        auto log = RaftLog::open(dir);
        assert(log && log->last_index() == 0 && log->term_at(0) == 0);
        assert(log->term() == 0 && !log->voted_for());
        assert(exists(dir + "/raft.log"));
        assert(log->entries_from(1, 1 << 20).empty());
    }

    // 2. Appended entries survive a reopen, byte for byte.
    std::vector<Entry> three = {noop(1), entry(1, 1, std::string("a\0b", 3)), entry(2, 2, "\xff")};
    {
        std::string dir = fresh_dir(root, "append");
        {
            auto log = RaftLog::open(dir);
            assert(log && log->append({three[0]}) && log->append({three[1], three[2]}));
            assert(log->append({}));
            assert(log->last_index() == 3 && log->term_at(3) == 2 && log->term_at(1) == 1);
        }
        auto log = RaftLog::open(dir);
        assert(log && log->last_index() == 3);
        for (std::uint64_t i = 1; i <= 3; ++i) {
            assert(same(log->at(i), three[i - 1]));
        }
        std::size_t size = 0;
        for (const Entry &e : three) size += record_size(e);
        assert(read_file(dir + "/raft.log").size() == size);
    }

    // 3. Term and vote survive a reopen; no temp file is left behind.
    {
        std::string dir = fresh_dir(root, "state");
        {
            auto log = RaftLog::open(dir);
            assert(log && log->save_state(5, 2u));
            assert(log->term() == 5 && log->voted_for() == 2u);
        }
        {
            auto log = RaftLog::open(dir);
            assert(log && log->term() == 5 && log->voted_for() == 2u);
            assert(log->save_state(6, std::nullopt));
        }
        auto log = RaftLog::open(dir);
        assert(log && log->term() == 6 && !log->voted_for());
        assert(!exists(dir + "/raft.state.tmp"));
        assert(read_file(dir + "/raft.state").size() == 13);
    }

    // 4. truncate_from cuts the file; a later append and a reopen see the shorter log.
    {
        std::string dir = fresh_dir(root, "truncate");
        {
            auto log = RaftLog::open(dir);
            assert(log && log->append(three) && log->save_state(3, 1u));
            assert(log->truncate_from(4));  // past the end: no-op
            assert(log->last_index() == 3);
            assert(log->truncate_from(2) && log->last_index() == 1);
            assert(read_file(dir + "/raft.log").size() == record_size(three[0]));
            assert(log->append({entry(3, 9, "new")}));
        }
        auto log = RaftLog::open(dir);
        assert(log && log->last_index() == 2);
        assert(same(log->at(1), three[0]) && log->at(2).seq_no == 9 && log->at(2).term == 3);
        assert(log->term() == 3 && log->voted_for() == 1u);  // truncation keeps term and vote
    }

    // 5. Torn tail: a cut anywhere inside the last record drops only that record.
    {
        std::string dir = fresh_dir(root, "torn");
        {
            auto log = RaftLog::open(dir);
            assert(log && log->append(three));
        }
        std::string pristine = read_file(dir + "/raft.log");
        std::size_t last_start = pristine.size() - record_size(three[2]);
        for (std::size_t cut = last_start + 1; cut < pristine.size(); ++cut) {
            write_file(dir + "/raft.log", pristine.substr(0, cut));
            {
                auto log = RaftLog::open(dir);
                assert(log && log->last_index() == 2);
                assert(read_file(dir + "/raft.log").size() == last_start);
                assert(log->append({three[2]}));
            }
            auto log = RaftLog::open(dir);
            assert(log && log->last_index() == 3 && same(log->at(3), three[2]));
        }
        // A cut exactly at a record boundary loses nothing more.
        write_file(dir + "/raft.log", pristine.substr(0, last_start));
        auto log = RaftLog::open(dir);
        assert(log && log->last_index() == 2);
    }

    // 6. A changed byte fails the CRC. In the middle record, it ends the log there.
    {
        std::string dir = fresh_dir(root, "corrupt");
        {
            auto log = RaftLog::open(dir);
            assert(log && log->append(three));
        }
        std::string pristine = read_file(dir + "/raft.log");
        std::string bad = pristine;
        bad[bad.size() - 1] ^= 0x01;  // last byte of the last record's value
        write_file(dir + "/raft.log", bad);
        {
            auto log = RaftLog::open(dir);
            assert(log && log->last_index() == 2);
        }
        bad = pristine;
        bad[record_size(three[0]) + 8 + 10] ^= 0x01;  // inside the second record's body
        write_file(dir + "/raft.log", bad);
        {
            auto log = RaftLog::open(dir);
            assert(log && log->last_index() == 1);
            assert(read_file(dir + "/raft.log").size() == record_size(three[0]));
        }
        // A header with an impossible length is also a bad record.
        write_file(dir + "/raft.log", pristine + std::string("\xff\xff\xff\xff\0\0\0\0", 8));
        auto log = RaftLog::open(dir);
        assert(log && log->last_index() == 3);
        assert(read_file(dir + "/raft.log").size() == pristine.size());
    }

    // 7. A corrupt raft.state stops the server; a leftover temp file does not.
    {
        std::string dir = fresh_dir(root, "badstate");
        write_file(dir + "/raft.state", "short");
        assert(!RaftLog::open(dir));
        std::string bad_flag(13, '\0');
        bad_flag[8] = 2;  // has_vote must be 0 or 1
        write_file(dir + "/raft.state", bad_flag);
        assert(!RaftLog::open(dir));
        write_file(dir + "/raft.state", std::string(14, '\0'));  // trailing byte
        assert(!RaftLog::open(dir));

        std::string ok(13, '\0');
        ok[7] = 4;  // term 4, no vote
        write_file(dir + "/raft.state", ok);
        write_file(dir + "/raft.state.tmp", "garbage from a crash");
        auto log = RaftLog::open(dir);
        assert(log && log->term() == 4 && !log->voted_for());
        assert(!exists(dir + "/raft.state.tmp"));
    }

    // 8. entries_from stays within max_bytes but always returns at least one entry.
    {
        std::string dir = fresh_dir(root, "slice");
        auto log = RaftLog::open(dir);
        std::vector<Entry> five;
        for (std::uint64_t i = 1; i <= 5; ++i) five.push_back(entry(1, i, std::string(100, 'x')));
        assert(log && log->append(five));
        std::size_t one = raft::ENTRY_OVERHEAD + five[0].key.size() + 100;
        assert(log->entries_from(1, 0).size() == 1);
        assert(log->entries_from(1, one).size() == 1);
        assert(log->entries_from(1, 2 * one).size() == 2);
        assert(log->entries_from(1, 2 * one + 1).size() == 2);
        assert(log->entries_from(1, 1 << 20).size() == 5);
        auto tail = log->entries_from(4, 1 << 20);
        assert(tail.size() == 2 && tail[0].seq_no == 4);
        assert(log->entries_from(6, 1 << 20).empty());
    }

    std::string cleanup = "rm -rf '" + root + "'";
    assert(std::system(cleanup.c_str()) == 0);
    std::puts("all raft log tests passed");
}
