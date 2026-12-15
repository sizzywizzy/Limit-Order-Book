// Writes a synthetic ITCH 5.0 file: random order flow run through this
// repository's engine and published the way an exchange would publish it.
//
//   itch_synth --out=FILE [--orders=N] [--seed=S] [--symbol=SYM]
//
// It exists so the reader and the replay can be run and tested without the
// NASDAQ sample file. It says nothing about real markets: see
// feed/itch_synth.hpp.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "../feed/itch_synth.hpp"

int main(int argc, char** argv) {
    obfeed::SynthConfig cfg;
    cfg.operations = 1000000;
    std::string out;
    bool ok = true;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const auto value = [&a](const char* key) -> const char* {
            const std::size_t n = std::strlen(key);
            return a.compare(0, n, key) == 0 ? a.c_str() + n : nullptr;
        };
        if (const char* v = value("--out=")) {
            out = v;
        } else if (const char* v2 = value("--orders=")) {
            cfg.operations = std::strtoull(v2, nullptr, 10);
        } else if (const char* v3 = value("--seed=")) {
            cfg.seed = std::strtoull(v3, nullptr, 10);
        } else if (const char* v4 = value("--symbol=")) {
            cfg.symbol = v4;
        } else {
            ok = false;
        }
    }
    if (!ok || out.empty() || cfg.operations == 0 || cfg.symbol.empty() ||
        cfg.symbol.size() > 8) {
        std::fprintf(stderr,
                     "usage: itch_synth --out=FILE [--orders=N] [--seed=S] "
                     "[--symbol=SYM]\n");
        return 2;
    }

    std::vector<obfeed::itch::Byte> bytes;
    const obfeed::SynthSummary s = obfeed::synthesize(cfg, bytes);
    std::FILE* f = std::fopen(out.c_str(), "wb");
    if (f == nullptr || std::fwrite(bytes.data(), 1, bytes.size(), f) != bytes.size() ||
        std::fclose(f) != 0) {
        std::fprintf(stderr, "cannot write %s\n", out.c_str());
        return 1;
    }
    std::printf("symbol=%s seed=%llu operations=%zu\n", cfg.symbol.c_str(),
                static_cast<unsigned long long>(cfg.seed), cfg.operations);
    std::printf(
        "messages=%llu bytes=%zu adds=%llu executions=%llu cancels=%llu "
        "deletes=%llu replaces=%llu resting_at_end=%zu\n",
        static_cast<unsigned long long>(s.messages), bytes.size(),
        static_cast<unsigned long long>(s.adds),
        static_cast<unsigned long long>(s.executions),
        static_cast<unsigned long long>(s.cancels),
        static_cast<unsigned long long>(s.deletes),
        static_cast<unsigned long long>(s.replaces), s.resting_at_end);
    return 0;
}
