// Runs a fuzz target without libFuzzer, for compilers that do not have it
// (GCC, and Clang on some platforms).
//
//   driver FILE...                      run each file once (reproduce a crash)
//   driver --runs=N [--seed=S] FILE...  N mutated inputs, starting from FILEs
//
// The mutator is deliberately simple: pick a starting file (or nothing),
// then flip, overwrite, insert, delete, duplicate and truncate a few bytes.
// It has no coverage feedback, so it is a smoke test, not a replacement for
// libFuzzer; the CI job uses the real thing.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

namespace {

bool read_file(const char* path, std::vector<std::uint8_t>& out) {
    std::FILE* f = std::fopen(path, "rb");
    if (f == nullptr) {
        return false;
    }
    std::uint8_t buf[65536];
    std::size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) {
        out.insert(out.end(), buf, buf + n);
    }
    std::fclose(f);
    return true;
}

void mutate(std::vector<std::uint8_t>& v, std::mt19937_64& rng) {
    const auto rnd = [&rng](std::size_t n) {
        return static_cast<std::size_t>(rng() % n);
    };
    const std::size_t edits = 1 + rnd(8);
    for (std::size_t e = 0; e < edits; ++e) {
        const std::size_t at = v.empty() ? 0 : rnd(v.size());
        switch (rnd(7)) {
            case 0:  // flip one bit
                if (!v.empty()) {
                    v[at] ^= static_cast<std::uint8_t>(1u << rnd(8));
                }
                break;
            case 1:  // overwrite a byte
                if (!v.empty()) {
                    v[at] = static_cast<std::uint8_t>(rng());
                }
                break;
            case 2:  // insert a random byte
                v.insert(v.begin() + static_cast<long>(at),
                         static_cast<std::uint8_t>(rng()));
                break;
            case 3:  // delete a short run
                if (!v.empty()) {
                    const std::size_t n =
                        1 + rnd(std::min<std::size_t>(8, v.size() - at));
                    v.erase(v.begin() + static_cast<long>(at),
                            v.begin() + static_cast<long>(at + n));
                }
                break;
            case 4:  // duplicate a run somewhere else
                if (!v.empty()) {
                    const std::size_t n =
                        1 + rnd(std::min<std::size_t>(48, v.size() - at));
                    const std::vector<std::uint8_t> run(
                        v.begin() + static_cast<long>(at),
                        v.begin() + static_cast<long>(at + n));
                    const std::size_t to = rnd(v.size() + 1);
                    v.insert(v.begin() + static_cast<long>(to), run.begin(), run.end());
                }
                break;
            case 5:  // truncate
                if (!v.empty()) {
                    v.resize(at);
                }
                break;
            default:  // a boundary value, where length and count bugs live
                if (!v.empty()) {
                    const std::uint8_t edge[] = {0x00, 0x01, 0x7f, 0x80, 0xff};
                    v[at] = edge[rnd(sizeof edge)];
                }
                break;
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::uint64_t runs = 0;
    std::uint64_t seed = 1;
    std::vector<std::vector<std::uint8_t>> corpus;
    for (int i = 1; i < argc; ++i) {
        if (std::strncmp(argv[i], "--runs=", 7) == 0) {
            runs = std::strtoull(argv[i] + 7, nullptr, 10);
        } else if (std::strncmp(argv[i], "--seed=", 7) == 0) {
            seed = std::strtoull(argv[i] + 7, nullptr, 10);
        } else {
            corpus.emplace_back();
            if (!read_file(argv[i], corpus.back())) {
                std::fprintf(stderr, "cannot read %s\n", argv[i]);
                return 2;
            }
        }
    }
    for (const std::vector<std::uint8_t>& input : corpus) {
        LLVMFuzzerTestOneInput(input.data(), input.size());
    }
    std::mt19937_64 rng(seed);
    for (std::uint64_t i = 0; i < runs; ++i) {
        std::vector<std::uint8_t> input;
        if (!corpus.empty() && rng() % 8 != 0) {
            input = corpus[rng() % corpus.size()];
        } else {
            input.resize(rng() % 256);
            for (std::uint8_t& b : input) {
                b = static_cast<std::uint8_t>(rng());
            }
        }
        mutate(input, rng);
        LLVMFuzzerTestOneInput(input.data(), input.size());
    }
    std::printf("%zu files and %llu mutated inputs, no failure\n", corpus.size(),
                static_cast<unsigned long long>(runs));
    return 0;
}
