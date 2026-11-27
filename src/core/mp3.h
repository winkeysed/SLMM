#pragma once

// Длительность MP3 без MCI. Драйвер mpegvideo считает её как «размер файла,
// делённый на битрейт первого кадра», и не читает заголовок Xing/Info, поэтому
// VBR-треки в плеере оказываются в несколько раз длиннее настоящих. Здесь
// длительность берётся из этого заголовка, из VBRI или из точного подсчёта
// кадров. Код не зависит от Windows и проверяется на синтетических буферах.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string_view>

namespace slmm {

namespace mp3_detail {

// Битрейты Layer III, кбит/с. Нулевой и последний индексы зарезервированы.
inline constexpr int kBitratesMpeg1[16] = {0,  32,  40,  48,  56,  64,  80,  96,
                                           112, 128, 160, 192, 224, 256, 320, 0};
inline constexpr int kBitratesMpeg2[16] = {0, 8,  16,  24,  32,  40,  48,  56,
                                           64, 80, 96, 112, 128, 144, 160, 0};

// Строки: MPEG-1, MPEG-2, MPEG-2.5.
inline constexpr int kSampleRates[3][3] = {{44100, 48000, 32000},
                                           {22050, 24000, 16000},
                                           {11025, 12000, 8000}};

struct Frame {
    bool mpeg1 = false;
    bool mono = false;
    int bitrate = 0;
    int sampleRate = 0;
    int samples = 0;  // сэмплов в кадре
    int length = 0;   // байтов в кадре
};

inline std::uint32_t bigEndian32(const unsigned char* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}

// Размер ID3v2 хранится по 7 бит на байт.
inline std::uint32_t syncSafe32(const unsigned char* p) {
    return (static_cast<std::uint32_t>(p[0] & 0x7F) << 21) |
           (static_cast<std::uint32_t>(p[1] & 0x7F) << 14) |
           (static_cast<std::uint32_t>(p[2] & 0x7F) << 7) |
           static_cast<std::uint32_t>(p[3] & 0x7F);
}

// Заголовок кадра MPEG Layer III. Другие слои и зарезервированные поля не
// разбираются: файл с расширением .mp3 должен быть именно Layer III.
inline bool parseFrame(std::string_view bytes, std::size_t offset, Frame& frame) {
    if (offset + 4 > bytes.size()) return false;
    const auto* p = reinterpret_cast<const unsigned char*>(bytes.data() + offset);
    if (p[0] != 0xFF || (p[1] & 0xE0) != 0xE0) return false;

    const int versionBits = (p[1] >> 3) & 0x03;
    const int layerBits = (p[1] >> 1) & 0x03;
    if (versionBits == 1 || layerBits != 1) return false;

    const int bitrateIndex = (p[2] >> 4) & 0x0F;
    const int sampleRateIndex = (p[2] >> 2) & 0x03;
    const int padding = (p[2] >> 1) & 0x01;
    if (bitrateIndex == 0 || bitrateIndex == 15 || sampleRateIndex == 3) return false;

    const bool mpeg1 = versionBits == 3;
    const int versionRow = mpeg1 ? 0 : (versionBits == 2 ? 1 : 2);
    const int bitrate = (mpeg1 ? kBitratesMpeg1[bitrateIndex] : kBitratesMpeg2[bitrateIndex]) * 1000;
    const int sampleRate = kSampleRates[versionRow][sampleRateIndex];
    const int samples = mpeg1 ? 1152 : 576;

    frame.mpeg1 = mpeg1;
    frame.mono = ((p[3] >> 6) & 0x03) == 3;
    frame.bitrate = bitrate;
    frame.sampleRate = sampleRate;
    frame.samples = samples;
    frame.length = samples / 8 * bitrate / sampleRate + padding;
    return frame.length > 4;
}

inline bool skipId3v2(std::string_view bytes, std::size_t& offset) {
    while (offset + 10 <= bytes.size() && bytes.compare(offset, 3, "ID3") == 0) {
        const auto* p = reinterpret_cast<const unsigned char*>(bytes.data() + offset);
        // Старшие биты версии и размера по стандарту нулевые; 0xFF — мусор.
        if (p[3] == 0xFF || p[4] == 0xFF) return false;
        const std::uint64_t size = syncSafe32(p + 6);
        const bool footer = (p[5] & 0x10) != 0;
        const std::uint64_t total = 10 + size + (footer ? 10 : 0);
        if (total > bytes.size() - offset) return false;
        offset += static_cast<std::size_t>(total);
    }
    return true;
}

// Следующий кадр должен начинаться сразу за текущим: это отсекает случайные
// байты 0xFF в обложке или тексте песни. У последнего кадра проверять нечего.
inline bool nextFrameMatches(std::string_view bytes, std::size_t offset, const Frame& frame) {
    const std::size_t next = offset + static_cast<std::size_t>(frame.length);
    if (next + 4 > bytes.size()) return true;
    Frame following;
    if (parseFrame(bytes, next, following)) return true;
    // За последним кадром может идти ID3v1 или APE-тег.
    return bytes.size() - next <= 128;
}

inline std::size_t findFirstFrame(std::string_view bytes, std::size_t offset, Frame& frame) {
    const std::size_t searchEnd = std::min(bytes.size(), offset + (1u << 20));
    for (std::size_t pos = offset; pos + 4 <= searchEnd; ++pos) {
        Frame candidate;
        if (!parseFrame(bytes, pos, candidate)) continue;
        if (!nextFrameMatches(bytes, pos, candidate)) continue;
        frame = candidate;
        return pos;
    }
    return static_cast<std::size_t>(-1);
}

inline bool vbrFrameCount(std::string_view bytes, std::size_t start, const Frame& frame,
                          std::uint64_t& count) {
    const std::size_t sideInfo = frame.mpeg1 ? (frame.mono ? 17 : 32) : (frame.mono ? 9 : 17);
    const std::size_t xing = start + 4 + sideInfo;
    if (xing + 12 <= bytes.size()) {
        const auto* p = reinterpret_cast<const unsigned char*>(bytes.data() + xing);
        if (std::memcmp(p, "Xing", 4) == 0 || std::memcmp(p, "Info", 4) == 0) {
            const std::uint32_t flags = bigEndian32(p + 4);
            if ((flags & 0x01) != 0) {
                const std::uint32_t frames = bigEndian32(p + 8);
                if (frames > 0) {
                    count = frames;
                    return true;
                }
            }
        }
    }

    // VBRI от Fraunhofer: «VBRI», версия, задержка, качество, байты, кадры.
    const std::size_t vbri = start + 4 + 32;
    if (vbri + 18 <= bytes.size() &&
        std::memcmp(bytes.data() + vbri, "VBRI", 4) == 0) {
        const std::uint32_t frames =
            bigEndian32(reinterpret_cast<const unsigned char*>(bytes.data() + vbri + 14));
        if (frames > 0) {
            count = frames;
            return true;
        }
    }
    return false;
}

// Запасной путь для файла без Xing/VBRI: считаем все кадры подряд.
inline std::uint64_t scanFrameCount(std::string_view bytes, std::size_t start) {
    std::uint64_t count = 0;
    std::size_t pos = start;
    while (pos + 4 <= bytes.size()) {
        Frame frame;
        if (!parseFrame(bytes, pos, frame)) break;
        ++count;
        pos += static_cast<std::size_t>(frame.length);
    }
    return count;
}

inline int durationMs(std::uint64_t frames, const Frame& frame) {
    if (frame.sampleRate <= 0) return -1;
    const std::uint64_t numerator = frames * static_cast<std::uint64_t>(frame.samples) * 1000 +
                                    static_cast<std::uint64_t>(frame.sampleRate) / 2;
    const std::uint64_t milliseconds = numerator / static_cast<std::uint64_t>(frame.sampleRate);
    if (milliseconds > static_cast<std::uint64_t>(std::numeric_limits<int>::max())) return -1;
    return static_cast<int>(milliseconds);
}

}  // namespace mp3_detail

// Длительность MP3 в миллисекундах или -1, если файл не похож на MP3 Layer III.
inline int mp3DurationMs(std::string_view bytes) {
    std::size_t offset = 0;
    if (!mp3_detail::skipId3v2(bytes, offset)) return -1;

    mp3_detail::Frame first;
    const std::size_t start = mp3_detail::findFirstFrame(bytes, offset, first);
    if (start == static_cast<std::size_t>(-1)) return -1;

    std::uint64_t frames = 0;
    if (mp3_detail::vbrFrameCount(bytes, start, first, frames)) {
        return mp3_detail::durationMs(frames, first);
    }

    frames = mp3_detail::scanFrameCount(bytes, start);
    return frames == 0 ? -1 : mp3_detail::durationMs(frames, first);
}

}  // namespace slmm
