#include "faulttwin/core/sha256.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

namespace {

using faulttwin::core::Sha256;
using faulttwin::core::sha256_file_hex;
using faulttwin::core::sha256_hex;
using faulttwin::core::to_hex;

// FIPS 180-4 / NIST CAVP vectors.
TEST(Sha256, KnownVectors) {
    EXPECT_EQ(sha256_hex(""), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    EXPECT_EQ(sha256_hex("abc"),
              "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    EXPECT_EQ(sha256_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
              "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    EXPECT_EQ(sha256_hex(std::string(1000000, 'a')),
              "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST(Sha256, IncrementalUpdatesMatchOneShot) {
    const std::string text =
        "The quick brown fox jumps over the lazy dog, again and again, "
        "crossing several 64-byte block boundaries on the way.";
    for (std::size_t split = 0; split <= text.size(); split += 7) {
        Sha256 h;
        h.update(std::string_view(text).substr(0, split));
        h.update(std::string_view(text).substr(split));
        const auto digest = h.finish();
        EXPECT_EQ(to_hex(digest), sha256_hex(text)) << split;
    }
}

TEST(Sha256, FileHashAndMissingFile) {
    const auto path = std::filesystem::temp_directory_path() / "faulttwin_sha256_test.txt";
    {
        std::ofstream out(path, std::ios::binary);
        out << "abc";
    }
    EXPECT_EQ(sha256_file_hex(path),
              std::optional<std::string>(
                  "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    std::filesystem::remove(path);
    EXPECT_FALSE(sha256_file_hex(path).has_value());
}

}  // namespace
