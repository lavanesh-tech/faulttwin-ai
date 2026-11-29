#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace faulttwin::core {

/// Incremental SHA-256 (FIPS 180-4). Used for dataset manifests, so that a consumer can check
/// that the files it trains on are the files a run wrote. Not used for anything secret.
class Sha256 {
  public:
    Sha256();
    void update(std::span<const std::byte> data);
    void update(std::string_view text);
    /// Finishes the hash; the object must not be updated afterwards.
    [[nodiscard]] std::array<std::uint8_t, 32> finish();

  private:
    void block(const std::uint8_t* chunk);

    std::array<std::uint32_t, 8> state_{};
    std::array<std::uint8_t, 64> buffer_{};
    std::size_t buffered_{0};
    std::uint64_t total_bytes_{0};
};

[[nodiscard]] std::string to_hex(std::span<const std::uint8_t> bytes);
[[nodiscard]] std::string sha256_hex(std::string_view text);
/// Hash of a file's bytes; nullopt when it cannot be read.
[[nodiscard]] std::optional<std::string> sha256_file_hex(const std::filesystem::path& path);

}  // namespace faulttwin::core
