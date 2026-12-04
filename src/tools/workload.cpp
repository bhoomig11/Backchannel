// Workload clients for the experiments: closed-loop clients, pre-fill and a final read.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <sys/resource.h>

#include "../client/client.h"
#include "../client/op_log.h"
#include "../protocol/config.h"

using namespace backchannel;
using namespace backchannel::client;
using Clock = std::chrono::steady_clock;

namespace {

struct Options {
    std::string command;
    int clients = 1;
    double get_fraction = 0.5;  // --mix update: 0.5, --mix read: 0.95
    int channels = 1000;
    double duration_s = 60;
    double rate = 0;            // per client, operations per second; 0 = no limit
    int readers = 0;            // run: the first N clients only Get
    bool log_reads = false;
    int size = 64;              // message text bytes
    int messages = 100;         // prefill: messages per channel
    std::string log_path;
};

int usage_error(const std::string &error) {
    std::fprintf(stderr,
                 "error: %s\n"
                 "usage: workload --server ID:GROUP:HOST:PORT [--server ...] COMMAND OPTIONS\n"
                 "  run         --clients N --mix update|read --channels N --duration S\n"
                 "              [--rate OPS_PER_CLIENT] [--readers N] [--log-reads]\n"
                 "              [--size BYTES] --log FILE\n"
                 "  prefill     --clients N --channels N --messages M [--size BYTES] --log FILE\n"
                 "  final-read  --clients N --channels N --log FILE\n",
                 error.c_str());
    return 2;
}

std::int64_t wall_us() {
    using namespace std::chrono;
    return duration_cast<microseconds>(system_clock::now().time_since_epoch()).count();
}

// Whole lines from many threads into one buffered file.
class LogFile {
  public:
    explicit LogFile(const std::string &path) : file_(std::fopen(path.c_str(), "w")) {
        if (file_) {
            std::setvbuf(file_, nullptr, _IOFBF, 1 << 20);
        }
    }
    ~LogFile() {
        if (file_) {
            std::fclose(file_);
        }
    }
    LogFile(const LogFile &) = delete;
    LogFile &operator=(const LogFile &) = delete;

    bool ok() const { return file_ != nullptr; }

    void write(const OpRecord &op) {
        std::string line = format_op(op);
        line.push_back('\n');
        std::lock_guard<std::mutex> lock(mutex_);
        std::fwrite(line.data(), 1, line.size(), file_);
    }

  private:
    std::FILE *file_;
    std::mutex mutex_;
};

struct Stats {
    std::vector<std::int64_t> append_us;  // latencies of ok appends
    std::vector<std::int64_t> get_us;     // latencies of ok and not_found gets
    long appends_ok = 0, appends_failed = 0, appends_unknown = 0;
    long gets_ok = 0, gets_not_found = 0, gets_failed = 0;
    long retried = 0;  // operations that needed more than one attempt
    std::size_t max_history = 0;
};

const char *name(AppendResult::Outcome outcome) {
    switch (outcome) {
    case AppendResult::Outcome::ok: return "ok";
    case AppendResult::Outcome::failed: return "failed";
    case AppendResult::Outcome::unknown: return "unknown";
    }
    return "?";
}

const char *name(GetResult::Outcome outcome) {
    switch (outcome) {
    case GetResult::Outcome::ok: return "ok";
    case GetResult::Outcome::not_found: return "not_found";
    case GetResult::Outcome::failed: return "failed";
    }
    return "?";
}

OpRecord record(OpRecord::Kind kind, std::uint64_t client_id, std::uint64_t seq,
                const std::string &channel, std::int64_t start, std::int64_t end,
                const char *outcome, int attempts) {
    OpRecord op;
    op.kind = kind;
    op.client_id = client_id;
    op.seq = seq;
    op.channel = channel;
    op.start_us = start;
    op.end_us = end;
    op.outcome = outcome;
    op.attempts = attempts;
    return op;
}

// The token (client_id, seq) names each message, so the text only fills it to size.
std::string text_for(int size) {
    return std::string(static_cast<std::size_t>(size), 'x');
}

void do_append(Client &client, int thread, const std::string &channel, const Options &options,
               LogFile &log, Stats &stats) {
    std::int64_t start = wall_us();
    AppendResult r = client.append(channel, "w" + std::to_string(thread),
                                   text_for(options.size));
    std::int64_t end = wall_us();
    log.write(record(OpRecord::Kind::append, client.client_id(), r.seq, channel, start, end,
                     name(r.outcome), r.attempts));
    stats.retried += r.attempts > 1;
    switch (r.outcome) {
    case AppendResult::Outcome::ok:
        ++stats.appends_ok;
        stats.append_us.push_back(end - start);
        break;
    case AppendResult::Outcome::failed: ++stats.appends_failed; break;
    case AppendResult::Outcome::unknown: ++stats.appends_unknown; break;
    }
}

void do_get(Client &client, const std::string &channel, bool log_tokens, LogFile &log,
            Stats &stats) {
    std::int64_t start = wall_us();
    GetResult r = client.get(channel);
    std::int64_t end = wall_us();
    OpRecord op = record(OpRecord::Kind::get, client.client_id(), r.seq, channel, start, end,
                         name(r.outcome), r.attempts);
    op.length = r.messages.size();
    if (log_tokens) {
        for (const ChatMessage &m : r.messages) {
            op.tokens.push_back({m.client_id, m.seq});
        }
    }
    log.write(op);
    stats.retried += r.attempts > 1;
    stats.max_history = std::max(stats.max_history, r.messages.size());
    switch (r.outcome) {
    case GetResult::Outcome::ok:
        ++stats.gets_ok;
        stats.get_us.push_back(end - start);
        break;
    case GetResult::Outcome::not_found:
        ++stats.gets_not_found;
        stats.get_us.push_back(end - start);
        break;
    case GetResult::Outcome::failed: ++stats.gets_failed; break;
    }
}

// Closed loop: each client sends its next request once the last one completes.
void run_client(const Config &config, int thread, const Options &options, LogFile &log,
                Stats &stats) {
    Client client(config);
    std::mt19937_64 rng(std::random_device{}() ^ client.client_id());
    std::uniform_int_distribution<int> pick_channel(0, options.channels - 1);
    std::bernoulli_distribution pick_get(thread < options.readers ? 1.0 : options.get_fraction);
    Clock::time_point deadline =
        Clock::now() + std::chrono::duration_cast<Clock::duration>(
                           std::chrono::duration<double>(options.duration_s));
    Clock::duration interval{};
    if (options.rate > 0) {
        interval = std::chrono::duration_cast<Clock::duration>(
            std::chrono::duration<double>(1.0 / options.rate));
    }
    Clock::time_point next = Clock::now();
    while (Clock::now() < deadline) {
        if (options.rate > 0) {
            std::this_thread::sleep_until(next);
            next = std::max(next + interval, Clock::now());
        }
        std::string channel = std::to_string(pick_channel(rng));
        if (pick_get(rng)) {
            do_get(client, channel, options.log_reads, log, stats);
        } else {
            do_append(client, thread, channel, options, log, stats);
        }
    }
}

// Thread t handles channels t, t + clients, t + 2 * clients, ...
void prefill_client(const Config &config, int thread, const Options &options, LogFile &log,
                    Stats &stats) {
    Client client(config);
    for (int m = 0; m < options.messages; ++m) {
        for (int c = thread; c < options.channels; c += options.clients) {
            do_append(client, thread, std::to_string(c), options, log, stats);
        }
    }
}

void final_read_client(const Config &config, int thread, const Options &options, LogFile &log,
                       Stats &stats) {
    Client client(config);
    for (int c = thread; c < options.channels; c += options.clients) {
        do_get(client, std::to_string(c), true, log, stats);
    }
}

std::int64_t percentile(std::vector<std::int64_t> &values, double p) {
    if (values.empty()) {
        return 0;
    }
    std::size_t k = static_cast<std::size_t>(p * static_cast<double>(values.size() - 1));
    std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(k),
                     values.end());
    return values[k];
}

void print_summary(const Options &options, std::vector<Stats> &all, double seconds) {
    Stats total;
    for (Stats &s : all) {
        total.append_us.insert(total.append_us.end(), s.append_us.begin(), s.append_us.end());
        total.get_us.insert(total.get_us.end(), s.get_us.begin(), s.get_us.end());
        total.appends_ok += s.appends_ok;
        total.appends_failed += s.appends_failed;
        total.appends_unknown += s.appends_unknown;
        total.gets_ok += s.gets_ok;
        total.gets_not_found += s.gets_not_found;
        total.gets_failed += s.gets_failed;
        total.retried += s.retried;
        total.max_history = std::max(total.max_history, s.max_history);
    }
    long completed = total.appends_ok + total.gets_ok + total.gets_not_found;
    std::printf("%s: %d clients, %.1f s, %ld completed ops, %.0f ops/s\n",
                options.command.c_str(), options.clients, seconds, completed,
                seconds > 0 ? static_cast<double>(completed) / seconds : 0.0);
    std::printf("  append: %ld ok, %ld failed, %ld unknown; latency p50 %.2f ms, p99 %.2f ms\n",
                total.appends_ok, total.appends_failed, total.appends_unknown,
                static_cast<double>(percentile(total.append_us, 0.50)) / 1000,
                static_cast<double>(percentile(total.append_us, 0.99)) / 1000);
    std::printf("  get:    %ld ok, %ld not_found, %ld failed; latency p50 %.2f ms, p99 %.2f ms\n",
                total.gets_ok, total.gets_not_found, total.gets_failed,
                static_cast<double>(percentile(total.get_us, 0.50)) / 1000,
                static_cast<double>(percentile(total.get_us, 0.99)) / 1000);
    std::printf("  retried ops: %ld; largest history read: %zu messages\n", total.retried,
                total.max_history);
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    double cpu = static_cast<double>(usage.ru_utime.tv_sec + usage.ru_stime.tv_sec) +
                 static_cast<double>(usage.ru_utime.tv_usec + usage.ru_stime.tv_usec) / 1e6;
    std::printf("  cpu: %.2f s on %u CPUs\n", cpu, std::thread::hardware_concurrency());
}

bool parse_options(const std::vector<std::string> &args, Options &options, std::string &error) {
    if (args.empty()) {
        error = "missing command";
        return false;
    }
    options.command = args[0];
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string &flag = args[i];
        if (flag == "--log-reads") {
            options.log_reads = true;
            continue;
        }
        if (i + 1 >= args.size()) {
            error = "missing value for " + flag;
            return false;
        }
        const std::string &value = args[++i];
        if (flag == "--clients") {
            options.clients = std::atoi(value.c_str());
        } else if (flag == "--channels") {
            options.channels = std::atoi(value.c_str());
        } else if (flag == "--duration") {
            options.duration_s = std::atof(value.c_str());
        } else if (flag == "--readers") {
            options.readers = std::atoi(value.c_str());
        } else if (flag == "--rate") {
            options.rate = std::atof(value.c_str());
        } else if (flag == "--size") {
            options.size = std::atoi(value.c_str());
        } else if (flag == "--messages") {
            options.messages = std::atoi(value.c_str());
        } else if (flag == "--log") {
            options.log_path = value;
        } else if (flag == "--mix" && value == "update") {
            options.get_fraction = 0.5;
        } else if (flag == "--mix" && value == "read") {
            options.get_fraction = 0.95;
        } else {
            error = "unknown option " + flag + " " + value;
            return false;
        }
    }
    if (options.command != "run" && options.command != "prefill" &&
        options.command != "final-read") {
        error = "unknown command " + options.command;
    } else if (options.clients < 1 || options.channels < 1 || options.messages < 0 ||
               options.duration_s <= 0 || options.rate < 0) {
        error = "--clients and --channels must be at least 1, --duration and --rate positive";
    } else if (options.readers < 0 || options.readers > options.clients) {
        error = "--readers must be 0 to --clients";
    } else if (options.size < 1 || options.size > 200) {
        error = "--size must be 1 to 200 bytes, so a record fits in 256";
    } else if (options.log_path.empty()) {
        error = "missing --log";
    }
    return error.empty();
}

} // namespace

int main(int argc, char **argv) {
    std::vector<std::string> args(argv + 1, argv + argc);
    std::vector<std::string> server_args;
    std::size_t i = 0;
    while (i + 1 < args.size() && args[i] == "--server") {
        server_args.push_back(args[i]);
        server_args.push_back(args[i + 1]);
        i += 2;
    }
    ConfigResult config = parse_config(server_args);
    if (!config.error.empty()) {
        return usage_error(config.error);
    }
    Options options;
    std::string error;
    if (!parse_options({args.begin() + static_cast<std::ptrdiff_t>(i), args.end()}, options,
                       error)) {
        return usage_error(error);
    }
    LogFile log(options.log_path);
    if (!log.ok()) {
        return usage_error("cannot open " + options.log_path);
    }

    auto body = options.command == "run"       ? run_client
                : options.command == "prefill" ? prefill_client
                                               : final_read_client;
    std::vector<Stats> stats(static_cast<std::size_t>(options.clients));
    std::vector<std::thread> threads;
    Clock::time_point start = Clock::now();
    for (int t = 0; t < options.clients; ++t) {
        threads.emplace_back(body, std::cref(config.config), t, std::cref(options), std::ref(log),
                             std::ref(stats[static_cast<std::size_t>(t)]));
    }
    for (std::thread &t : threads) {
        t.join();
    }
    double seconds = std::chrono::duration<double>(Clock::now() - start).count();
    print_summary(options, stats, seconds);

    if (options.command == "run") {
        return 0;  // failures are part of the data
    }
    for (const Stats &s : stats) {
        if (s.appends_failed || s.appends_unknown || s.gets_failed) {
            return 1;
        }
    }
    return 0;
}
