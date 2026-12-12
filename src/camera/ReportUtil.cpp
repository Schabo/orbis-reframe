#include "ReportUtil.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <regex>

namespace camera::report {

std::string Hex(const uint8_t *p, size_t n, size_t cap)
{
    static const char *const digits = "0123456789abcdef";
    std::string s;
    const size_t m = std::min(n, cap);
    s.reserve(m * 2 + 3);
    for (size_t i = 0; i < m; ++i) {
        s += digits[p[i] >> 4];
        s += digits[p[i] & 15];
    }
    if (n > cap)
        s += "…";
    return s;
}

nlohmann::ordered_json BytesJson(const std::vector<uint8_t> &b, size_t cap)
{
    if (orbiscore::IsPrintableText(b) && b.size() <= 4 * cap)
        return {{"text", std::string(b.begin(), b.end())}};
    return {{"size", b.size()}, {"hex", Hex(b, cap)}};
}

// SHA-256 (FIPS 180-4), for the serial's hash; nothing else here needs one.
std::string Sha256Hex(const std::string &data)
{
    static const uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4,
        0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe,
        0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f,
        0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
        0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc,
        0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
        0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116,
        0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
        0xc67178f2};
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                     0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::vector<uint8_t> m(data.begin(), data.end());
    const uint64_t bits = static_cast<uint64_t>(m.size()) * 8;
    m.push_back(0x80);
    while (m.size() % 64 != 56)
        m.push_back(0);
    for (int i = 7; i >= 0; --i)
        m.push_back(static_cast<uint8_t>(bits >> (i * 8)));
    const auto rotr = [](uint32_t x, int n) { return (x >> n) | (x << (32 - n)); };
    for (size_t off = 0; off < m.size(); off += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; ++i)
            w[i] = (uint32_t(m[off + 4 * i]) << 24) | (uint32_t(m[off + 4 * i + 1]) << 16) |
                   (uint32_t(m[off + 4 * i + 2]) << 8) | m[off + 4 * i + 3];
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const uint32_t ch = (e & f) ^ (~e & g);
            const uint32_t t1 = hh + S1 + ch + k[i] + w[i];
            const uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t t2 = S0 + maj;
            hh = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
        h[5] += f;
        h[6] += g;
        h[7] += hh;
    }
    std::array<uint8_t, 32> out;
    for (int i = 0; i < 8; ++i)
        for (int j = 0; j < 4; ++j)
            out[4 * i + j] = static_cast<uint8_t>(h[i] >> (24 - 8 * j));
    return Hex(out.data(), out.size(), out.size());
}

nlohmann::ordered_json SerialJson(const std::string &serial)
{
    return {{"length", serial.size()}, {"sha256", Sha256Hex(serial).substr(0, 16)}};
}

namespace {

double asDouble(const std::vector<uint8_t> &b)
{
    double d = 0;
    std::memcpy(&d, b.data(), 8);
    return d;
}

uint64_t asU64(const std::vector<uint8_t> &b)
{
    uint64_t v = 0;
    std::memcpy(&v, b.data(), 8);
    return v;
}

// A value a person would write down: finite, and neither a denormal nor
// beyond any measurement -- a fixed64 that is really an integer reads as
// one of those.
bool plausible(double d)
{
    const double a = std::fabs(d);
    return std::isfinite(d) && (a == 0.0 || (a > 1e-12 && a < 1e15));
}

// A value someone typed or a setting holds: at most three decimals (0.6,
// 56.8), which a measured coordinate almost never has.
bool fewDecimals(double v)
{
    const double m = v * 1000.0;
    return std::fabs(m - std::round(m)) <= 1e-6 * std::max(1.0, std::fabs(m));
}

// A latitude / longitude pair: in range, neither with few decimals (a
// setting, a whole number), not both near zero.
bool looksLikePosition(double lat, double lon)
{
    return std::fabs(lat) <= 90.0 && std::fabs(lon) <= 180.0 && !fewDecimals(lat) &&
           !fewDecimals(lon) && (std::fabs(lat) > 0.5 || std::fabs(lon) > 0.5);
}

const char *maskName(ProtobufMask::Kind k)
{
    return k == ProtobufMask::Position ? "a position" : "an altitude";
}

void collectText(const std::vector<orbiscore::ProtobufField> &fields, std::vector<std::string> *out)
{
    for (const auto &f : fields) {
        if (f.isText)
            out->emplace_back(f.bytes.begin(), f.bytes.end());
        else if (f.isMessage)
            collectText(f.message, out);
    }
}

nlohmann::ordered_json fieldsJson(const std::vector<orbiscore::ProtobufField> &fields,
                                  const std::vector<ProtobufMask> &masks,
                                  std::vector<uint32_t> &path, std::vector<std::string> *serials)
{
    // Neighbouring doubles that read as a position, by field number.
    std::vector<uint32_t> positional;
    for (const auto &a : fields)
        for (const auto &b : fields)
            if (a.wireType == 1 && b.wireType == 1 && b.number == a.number + 1 &&
                looksLikePosition(asDouble(a.bytes), asDouble(b.bytes))) {
                positional.push_back(a.number);
                positional.push_back(b.number);
            }
    nlohmann::ordered_json out = nlohmann::ordered_json::array();
    for (const auto &f : fields) {
        path.push_back(f.number);
        nlohmann::ordered_json j = {{"field", f.number}};
        const ProtobufMask *mask = nullptr;
        for (const ProtobufMask &m : masks)
            if (m.path == path)
                mask = &m;
        if (mask && mask->kind == ProtobufMask::Serial) {
            std::string text;
            if (f.wireType == 2 && !f.isMessage)
                text.assign(f.bytes.begin(), f.bytes.end());
            else if (f.isMessage) {
                std::vector<std::string> inner;
                collectText(f.message, &inner);
                for (const std::string &t : inner)
                    text += t;
                if (serials)
                    serials->insert(serials->end(), inner.begin(), inner.end());
            }
            if (serials && !text.empty())
                serials->push_back(text);
            j["serial"] = SerialJson(text);
        } else if (mask) {
            j["masked"] = maskName(mask->kind);
        } else if (std::find(positional.begin(), positional.end(), f.number) != positional.end()) {
            j["masked"] = "could be a position";
        } else if (f.wireType == 0) {
            j["varint"] = f.varint;
        } else if (f.wireType == 1) {
            if (const double d = asDouble(f.bytes); plausible(d))
                j["double"] = d;
            else
                j["fixed64"] = asU64(f.bytes);
        } else if (f.wireType == 5) {
            float x = 0;
            std::memcpy(&x, f.bytes.data(), 4);
            uint32_t u = 0;
            std::memcpy(&u, f.bytes.data(), 4);
            if (plausible(x))
                j["float"] = x;
            else
                j["fixed32"] = u;
        } else if (f.isText) {
            j["text"] = std::string(f.bytes.begin(), f.bytes.end());
        } else if (f.isMessage) {
            j["message"] = fieldsJson(f.message, masks, path, serials);
        } else {
            // Packed doubles that start like a position (a start fix).
            if (f.bytes.size() >= 16 && f.bytes.size() % 8 == 0 &&
                looksLikePosition(asDouble({f.bytes.begin(), f.bytes.begin() + 8}),
                                  asDouble({f.bytes.begin() + 8, f.bytes.begin() + 16})))
                j["masked"] = "could be a position";
            else
                j["bytes"] = BytesJson(f.bytes);
        }
        out.push_back(std::move(j));
        path.pop_back();
    }
    return out;
}

} // namespace

nlohmann::ordered_json ProtobufJson(const std::vector<orbiscore::ProtobufField> &fields,
                                    const std::vector<ProtobufMask> &masks,
                                    std::vector<std::string> *serials)
{
    std::vector<uint32_t> path;
    return fieldsJson(fields, masks, path, serials);
}

nlohmann::ordered_json ProtobufJson(const std::vector<uint8_t> &b,
                                    const std::vector<ProtobufMask> &masks,
                                    std::vector<std::string> *serials)
{
    if (const auto fields = orbiscore::DecodeProtobuf(b))
        return ProtobufJson(*fields, masks, serials);
    return BytesJson(b);
}

std::string FileName(const std::string &path)
{
    return std::filesystem::path(path).filename().string();
}

std::string WithoutFolders(const std::string &text, const std::vector<std::string> &folders)
{
    std::string s = text;
    std::vector<std::string> longestFirst = folders;
    std::sort(longestFirst.begin(), longestFirst.end(),
              [](const std::string &a, const std::string &b) { return a.size() > b.size(); });
    for (std::string f : longestFirst) {
        if (f.empty())
            continue;
        if (f.back() != '/')
            f += '/';
        for (size_t at; (at = s.find(f)) != std::string::npos;)
            s.erase(at, f.size());
    }
    // A slash-led run of names with at least one more slash: its folders.
    static const std::regex rest(R"((^|[\s"'(=:,])(/[^/\s"'():,;]+)+/)");
    return std::regex_replace(s, rest, "$1");
}

} // namespace camera::report
