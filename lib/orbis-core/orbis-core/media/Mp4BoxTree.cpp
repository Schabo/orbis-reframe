// SPDX-License-Identifier: MIT OR Apache-2.0
#include <orbis-core/media/Mp4BoxTree.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <map>

namespace orbiscore {

namespace {

uint32_t be32(const uint8_t *p)
{
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

// Boxes that hold only boxes.
bool isContainer(const std::string &t)
{
    static const char *const k[] = {"moov", "trak", "mdia", "minf", "stbl", "udta", "edts",
                                    "dinf", "mvex", "moof", "traf", "mfra", "tref", "sinf",
                                    "schi", "gmhd", "tapt", "wave", "ilst"};
    return std::any_of(std::begin(k), std::end(k), [&](const char *x) { return t == x; });
}

// Sample entries whose fixed fields are followed by boxes (the codec header
// `avcC` / `hvcC`, the colour `colr`, ...): how many bytes of fields.
int sampleEntryFields(const std::string &t)
{
    static const char *const visual[] = {"avc1", "avc3", "hvc1", "hev1", "av01", "vp09",
                                         "mp4v", "dvh1", "dvhe", "mjpg", "jpeg", "encv"};
    static const char *const audio[] = {"mp4a", "ac-3", "ec-3", "Opus", "fLaC",
                                        "sowt", "twos", "lpcm", "ipcm", "enca"};
    if (std::any_of(std::begin(visual), std::end(visual), [&](const char *x) { return t == x; }))
        return 78;
    if (std::any_of(std::begin(audio), std::end(audio), [&](const char *x) { return t == x; }))
        return 28;
    return -1;
}

struct Walker {
    std::ifstream &file;
    Mp4BoxTree &tree;
    size_t maxBoxes, maxSiblings, maxContent;

    bool header(int64_t pos, int64_t end, std::string &type, int64_t &size, int64_t &hdr)
    {
        if (pos + 8 > end)
            return false;
        uint8_t h[16];
        file.clear();
        file.seekg(pos);
        file.read(reinterpret_cast<char *>(h), 8);
        if (!file)
            return false;
        type.assign(reinterpret_cast<const char *>(h + 4), 4);
        const uint32_t s = be32(h);
        hdr = 8;
        if (s == 1) {
            if (pos + 16 > end)
                return false;
            file.read(reinterpret_cast<char *>(h + 8), 8);
            if (!file)
                return false;
            size = (int64_t(be32(h + 8)) << 32) | be32(h + 12);
            hdr = 16;
        } else if (s == 0) {
            size = end - pos;
        } else {
            size = s;
        }
        return size >= hdr && size <= end - pos;
    }

    // The boxes in [pos, end) at `depth`; the end of the last one read.
    int64_t walk(int64_t pos, int64_t end, int depth)
    {
        std::map<std::string, size_t> seen;     // per type, how many so far
        std::map<std::string, size_t> overflow; // index of the summary entry
        std::string type;
        int64_t size = 0, hdr = 0;
        while (header(pos, end, type, size, hdr)) {
            if (tree.boxes.size() >= maxBoxes) {
                tree.truncated = true;
                return pos;
            }
            if (++seen[type] > maxSiblings) {
                auto it = overflow.find(type);
                if (it == overflow.end()) {
                    overflow[type] = tree.boxes.size();
                    tree.boxes.push_back({type, depth, pos, size, {}, 1});
                } else {
                    tree.boxes[it->second].size += size;
                    ++tree.boxes[it->second].moreOfType;
                }
                pos += size;
                continue;
            }
            tree.boxes.push_back({type, depth, pos, size, {}, 0});
            const size_t self = tree.boxes.size() - 1;
            const int64_t body = pos + hdr;
            const int64_t boxEnd = pos + size;
            if (isContainer(type)) {
                walk(body, boxEnd, depth + 1);
            } else if (type == "meta") {
                // A full box (ISO) or, in QuickTime files, boxes right away.
                uint8_t v[8] = {};
                file.clear();
                file.seekg(body);
                file.read(reinterpret_cast<char *>(v), 8);
                const bool qt = file && std::memcmp(v + 4, "hdlr", 4) == 0;
                walk(qt ? body : body + 4, boxEnd, depth + 1);
            } else if (type == "stsd") {
                walk(body + 8, boxEnd, depth + 1); // version / flags, entry count
            } else if (const int fields = sampleEntryFields(type); fields > 0 && depth > 0) {
                walk(body + fields, boxEnd, depth + 1);
            } else if (size - hdr <= static_cast<int64_t>(maxContent)) {
                std::vector<uint8_t> c(static_cast<size_t>(size - hdr));
                file.clear();
                file.seekg(body);
                file.read(reinterpret_cast<char *>(c.data()),
                          static_cast<std::streamsize>(c.size()));
                if (file)
                    tree.boxes[self].content = std::move(c);
            }
            pos = boxEnd;
        }
        return pos;
    }
};

} // namespace

std::optional<Mp4BoxTree> ReadMp4BoxTree(const std::string &path, size_t maxBoxes,
                                         size_t maxSiblings, size_t maxContent)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
        return std::nullopt;
    file.seekg(0, std::ios::end);
    Mp4BoxTree tree;
    tree.fileSize = static_cast<int64_t>(file.tellg());
    Walker w{file, tree, maxBoxes, maxSiblings, maxContent};
    tree.boxesEnd = w.walk(0, tree.fileSize, 0);
    if (tree.boxes.empty())
        return std::nullopt;
    return tree;
}

} // namespace orbiscore
