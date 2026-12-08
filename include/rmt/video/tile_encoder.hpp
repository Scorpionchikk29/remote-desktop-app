#pragma once

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "rmt/video/dxgi_capturer.hpp"

namespace rdp::video {

inline constexpr std::uint32_t kDefaultTileSize = 64;

struct EncodedTile {
    std::uint16_t x = 0;
    std::uint16_t y = 0;
    std::uint16_t width = 0;
    std::uint16_t height = 0;
    std::vector<std::uint8_t> compressed_payload;
};

struct DecodedTile {
    std::uint16_t x = 0;
    std::uint16_t y = 0;
    std::uint16_t width = 0;
    std::uint16_t height = 0;
    std::vector<std::uint8_t> bgra_pixels;
};

class TileEncoder {
public:
    explicit TileEncoder(std::uint32_t tile_size = kDefaultTileSize);

    // Сброс кэша хэшей (вызывать при подключении нового клиента или смене разрешения)
    void ResetCache();

    // Кодирование изменённых тайлов кадра с помощью Zstd
    [[nodiscard]] std::expected<std::vector<EncodedTile>, std::string> EncodeFrameTiles(
        const CapturedFrame& frame,
        int zstd_compression_level = 3
    );

    // Сериализация пакета тайлов в единый бинарный буфер для отправки по сети
    [[nodiscard]] static std::vector<std::uint8_t> SerializeBatch(
        std::uint32_t screen_width,
        std::uint32_t screen_height,
        std::span<const EncodedTile> tiles
    );

    // Десериализация и распаковка пакета тайлов на стороне клиента
    [[nodiscard]] static std::expected<std::vector<DecodedTile>, std::string> DeserializeAndDecodeBatch(
        std::span<const std::uint8_t> packet_data,
        std::uint32_t& out_screen_width,
        std::uint32_t& out_screen_height
    );

private:
    [[nodiscard]] static std::uint64_t ComputeTileHash(
        std::span<const std::uint8_t> tile_bgra
    ) noexcept;

    [[nodiscard]] static std::expected<std::vector<std::uint8_t>, std::string> CompressZstd(
        std::span<const std::uint8_t> raw_data,
        int level
    );

    [[nodiscard]] static std::expected<std::vector<std::uint8_t>, std::string> DecompressZstd(
        std::span<const std::uint8_t> compressed_data,
        std::size_t expected_raw_size
    );

    std::uint32_t tile_size_ = kDefaultTileSize;
    std::unordered_map<std::uint32_t, std::uint64_t> previous_tile_hashes_;
    std::vector<std::uint8_t> scratch_tile_buffer_;
};

} // namespace rdp::video
