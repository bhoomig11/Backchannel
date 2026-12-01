#include <chrono>
#include <cinttypes>
#include <cstddef>
#include <cstdio>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../client/client.h"
#include "../protocol/config.h"

using namespace backchannel;
using namespace backchannel::client;
using Clock = std::chrono::steady_clock;

static constexpr std::chrono::milliseconds kLoopInterval{200};

static int usage_error(const std::string &error) {
    std::fprintf(stderr,
                 "error: %s\n"
                 "usage: chat --server ID:GROUP:HOST:PORT [--server ...] COMMAND\n"
                 "  post <channel> <sender> <text>\n"
                 "  load <channel>\n"
                 "  loop <channel> <sender> <count>   one post every 200 ms\n",
                 error.c_str());
    return 2;
}

static const char *outcome_name(AppendResult::Outcome outcome) {
    switch (outcome) {
    case AppendResult::Outcome::ok: return "ok";
    case AppendResult::Outcome::failed: return "failed";
    case AppendResult::Outcome::unknown: return "unknown (may or may not have taken effect)";
    }
    return "?";
}

static long long elapsed_ms(Clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}

static int post(Client &client, const std::string &channel, const std::string &sender,
                const std::string &text) {
    AppendResult r = client.append(channel, sender, text);
    if (r.outcome == AppendResult::Outcome::ok) {
        std::puts("ok");
        return 0;
    }
    std::printf("%s: %s\n", outcome_name(r.outcome), r.error.c_str());
    return 1;
}

static int load(Client &client, const std::string &channel) {
    GetResult r = client.get(channel);
    switch (r.outcome) {
    case GetResult::Outcome::ok:
        for (const ChatMessage &m : r.messages) {
            std::printf("[%016" PRIx64 ":%" PRIu64 "] %s: %s\n", m.client_id, m.seq,
                        m.sender.c_str(), m.text.c_str());
        }
        return 0;
    case GetResult::Outcome::not_found:
        std::puts("no messages");
        return 0;
    case GetResult::Outcome::failed:
        break;
    }
    std::printf("failed: %s\n", r.error.c_str());
    return 1;
}

static int loop(Client &client, const std::string &channel, const std::string &sender,
                int count) {
    int failures = 0;
    for (int i = 1; i <= count; ++i) {
        Clock::time_point start = Clock::now();
        AppendResult r = client.append(channel, sender, "loop message " + std::to_string(i));
        std::printf("#%d %s %lld ms", i, outcome_name(r.outcome), elapsed_ms(start));
        if (r.outcome != AppendResult::Outcome::ok) {
            std::printf(": %s", r.error.c_str());
            ++failures;
        }
        std::printf("\n");
        std::fflush(stdout);
        std::this_thread::sleep_for(kLoopInterval);
    }
    std::printf("%d/%d ok\n", count - failures, count);
    return failures == 0 ? 0 : 1;
}

int main(int argc, char **argv) {
    std::vector<std::string> args(argv + 1, argv + argc);
    std::vector<std::string> server_args;
    std::size_t i = 0;
    while (i + 1 < args.size() && args[i] == "--server") {
        server_args.push_back(args[i]);
        server_args.push_back(args[i + 1]);
        i += 2;
    }
    std::vector<std::string> command(args.begin() + static_cast<std::ptrdiff_t>(i), args.end());

    ConfigResult result = parse_config(server_args);
    if (!result.error.empty()) {
        return usage_error(result.error);
    }
    if (command.empty()) {
        return usage_error("missing command");
    }

    Client client(std::move(result.config));
    const std::string &name = command[0];
    if (name == "post" && command.size() == 4) {
        return post(client, command[1], command[2], command[3]);
    }
    if (name == "load" && command.size() == 2) {
        return load(client, command[1]);
    }
    if (name == "loop" && command.size() == 4) {
        int count = 0;
        try {
            count = std::stoi(command[3]);
        } catch (...) {
        }
        if (count <= 0) {
            return usage_error("count must be a positive number");
        }
        return loop(client, command[1], command[2], count);
    }
    return usage_error("bad command \"" + name + "\" or wrong number of arguments");
}
