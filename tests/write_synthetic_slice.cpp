// Writes a synthetic slice file for the tests of the command line tools.
// Usage: write_synthetic_slice <file> <messages>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <vector>

#include "synthetic_feed.hpp"

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: write_synthetic_slice <file> <messages>\n");
        return 2;
    }
    const std::vector<std::uint8_t> data =
        synthetic::Feed(1).make(static_cast<std::size_t>(std::strtoull(argv[2], nullptr, 10)));
    std::ofstream out(argv[1], std::ios::binary);
    out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    out.close();
    if (!out) {
        std::fprintf(stderr, "cannot write %s\n", argv[1]);
        return 1;
    }
    return 0;
}
