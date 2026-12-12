// SPDX-License-Identifier: MIT OR Apache-2.0
#include <orbis-core/media/Mp4Box.h>

#include <algorithm>
#include <cstring>

namespace orbiscore {

namespace {

// The ISO-BMFF box at `pos`, which must end by `end`: its type, its whole
// size (a 64-bit size and "to the end" resolved) and its header's length.
// False past `end`, on a read error or a malformed size.
bool ReadBoxHeader(std::ifstream &file, int64_t pos, int64_t end, char type[4], int64_t &size,
                   int64_t &header)
{
    if (pos + 8 > end)
        return false;
    file.seekg(pos, std::ios::beg);
    uint8_t h[8];
    file.read(reinterpret_cast<char *>(h), 8);
    if (!file)
        return false;
    const uint32_t size32 = (static_cast<uint32_t>(h[0]) << 24) |
                            (static_cast<uint32_t>(h[1]) << 16) |
                            (static_cast<uint32_t>(h[2]) << 8) | h[3];
    std::memcpy(type, h + 4, 4);
    header = 8;
    if (size32 == 1) { // 64-bit extended size follows the 8-byte header
        uint8_t ext[8];
        file.read(reinterpret_cast<char *>(ext), 8);
        if (!file)
            return false;
        size = 0;
        for (uint8_t b : ext)
            size = (size << 8) | b;
        header = 16;
    } else if (size32 == 0) {
        size = end - pos; // box extends to the end
    } else {
        size = size32;
    }
    return size >= header && pos + size <= end;
}

// `n` bytes at `pos` of `file`; false on a read error.
bool ReadAt(std::ifstream &file, int64_t pos, uint8_t *out, size_t n)
{
    file.seekg(pos, std::ios::beg);
    file.read(reinterpret_cast<char *>(out), static_cast<std::streamsize>(n));
    return static_cast<bool>(file);
}

uint32_t Be32(const uint8_t *b)
{
    return (static_cast<uint32_t>(b[0]) << 24) | (static_cast<uint32_t>(b[1]) << 16) |
           (static_cast<uint32_t>(b[2]) << 8) | b[3];
}

// The frame rate of the track whose `trak` payload is [trak, trakEnd), 0
// when it isn't a video track or doesn't read.
double TrackFrameRate(std::ifstream &file, int64_t trak, int64_t trakEnd)
{
    int64_t mdia = 0, mdiaEnd = 0, box = 0, boxEnd = 0;
    if (!FindMp4Box(file, trak, trakEnd, "mdia", mdia, mdiaEnd))
        return 0;
    // hdlr: version and flags, pre_defined, then the handler type.
    uint8_t handler[4];
    if (!FindMp4Box(file, mdia, mdiaEnd, "hdlr", box, boxEnd) || boxEnd - box < 12 ||
        !ReadAt(file, box + 8, handler, 4) || std::memcmp(handler, "vide", 4) != 0)
        return 0;
    // mdhd: the timescale after the version's two times (32 or 64 bits each).
    uint8_t version = 0, scale[4];
    if (!FindMp4Box(file, mdia, mdiaEnd, "mdhd", box, boxEnd) || !ReadAt(file, box, &version, 1))
        return 0;
    const int64_t scaleAt = box + (version == 1 ? 20 : 12);
    if (scaleAt + 4 > boxEnd || !ReadAt(file, scaleAt, scale, 4))
        return 0;
    const uint32_t timescale = Be32(scale);
    int64_t minf = 0, minfEnd = 0, stbl = 0, stblEnd = 0;
    if (timescale == 0 || !FindMp4Box(file, mdia, mdiaEnd, "minf", minf, minfEnd) ||
        !FindMp4Box(file, minf, minfEnd, "stbl", stbl, stblEnd) ||
        !FindMp4Box(file, stbl, stblEnd, "stts", box, boxEnd))
        return 0;
    // stts: version and flags, the entry count, then (count, duration) pairs.
    uint8_t countBytes[4];
    if (boxEnd - box < 8 || !ReadAt(file, box + 4, countBytes, 4))
        return 0;
    const int64_t entries = std::min<int64_t>(Be32(countBytes), (boxEnd - box - 8) / 8);
    uint32_t mostCount = 0, delta = 0;
    for (int64_t i = 0; i < entries; ++i) {
        uint8_t e[8];
        if (!ReadAt(file, box + 8 + 8 * i, e, 8))
            return 0;
        if (Be32(e) > mostCount) {
            mostCount = Be32(e);
            delta = Be32(e + 4);
        }
    }
    return delta > 0 ? static_cast<double>(timescale) / delta : 0;
}

} // namespace

bool FindMp4Box(std::ifstream &file, int64_t pos, int64_t end, const char *type, int64_t &payload,
                int64_t &payloadEnd)
{
    char t[4];
    int64_t size = 0, header = 0;
    while (ReadBoxHeader(file, pos, end, t, size, header)) {
        if (std::memcmp(t, type, 4) == 0) {
            payload = pos + header;
            payloadEnd = pos + size;
            return true;
        }
        pos += size;
    }
    return false;
}

std::optional<std::vector<uint8_t>> ReadMp4UserBox(const std::string &file_path, const char *type,
                                                   size_t max_bytes)
{
    std::ifstream file(file_path, std::ios::binary);
    if (!file)
        return std::nullopt;
    file.seekg(0, std::ios::end);
    const int64_t file_size = static_cast<int64_t>(file.tellg());
    int64_t moov = 0, moov_end = 0, udta = 0, udta_end = 0, box = 0, box_end = 0;
    if (!FindMp4Box(file, 0, file_size, "moov", moov, moov_end) ||
        !FindMp4Box(file, moov, moov_end, "udta", udta, udta_end) ||
        !FindMp4Box(file, udta, udta_end, type, box, box_end))
        return std::nullopt;
    std::vector<uint8_t> bytes(
        static_cast<size_t>(std::min<int64_t>(box_end - box, static_cast<int64_t>(max_bytes))));
    file.seekg(box, std::ios::beg);
    file.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!file)
        return std::nullopt;
    return bytes;
}

double ReadMp4VideoFrameRate(const std::string &file_path)
{
    std::ifstream file(file_path, std::ios::binary);
    if (!file)
        return 0;
    file.seekg(0, std::ios::end);
    const int64_t file_size = static_cast<int64_t>(file.tellg());
    int64_t moov = 0, moov_end = 0;
    if (!FindMp4Box(file, 0, file_size, "moov", moov, moov_end))
        return 0;
    int64_t trak = 0, trak_end = 0;
    for (int64_t pos = moov; FindMp4Box(file, pos, moov_end, "trak", trak, trak_end);
         pos = trak_end)
        if (const double fps = TrackFrameRate(file, trak, trak_end); fps > 0)
            return fps;
    return 0;
}

} // namespace orbiscore
