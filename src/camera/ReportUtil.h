#pragma once

#include <orbis-core/Protobuf.h>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <vector>

// The pieces a clip report (ClipReport.h) is written from, shared by the
// report and each camera family's part of it: bytes as hex, a protobuf
// message without its schema, and what privacy takes out of both.

namespace camera::report {

// `n` bytes at `p` as lowercase hex, at most `cap` of them (then "…").
std::string Hex(const uint8_t *p, size_t n, size_t cap);
inline std::string Hex(const std::vector<uint8_t> &b, size_t cap)
{
    return Hex(b.data(), b.size(), cap);
}

// Bytes for a person: {"text": …} when they are printable, else
// {"size": n, "hex": the first `cap`}.
nlohmann::ordered_json BytesJson(const std::vector<uint8_t> &b, size_t cap = 64);

// A serial number as a report keeps it: its length and the first 16 hex
// digits of its SHA-256, which ties one camera's reports together without
// the number itself. (A short serial can be found again by trying them all;
// the report says so.)
nlohmann::ordered_json SerialJson(const std::string &serial);
std::string Sha256Hex(const std::string &data);

// What a family knows about a field of its protobuf metadata that the
// report mustn't show as it is.
struct ProtobufMask {
    enum Kind {
        Serial,
        Position,
        Altitude
    };
    std::vector<uint32_t> path; // field numbers from the top, {3, 4, 4}
    Kind kind = Position;
};

// A schema-less decode as JSON: an array of fields, each {"field": n, and
// one of "varint", "double" / "fixed64", "float" / "fixed32", "text",
// "message", "bytes"}. Fields on `masks` show {"masked": why} or, a
// serial, {"serial": SerialJson}; the serials met are added to `serials` so
// the report can take them out of anything else that holds them. Besides,
// any message with doubles in two neighbouring fields that look like a
// latitude and a longitude has both masked: a position in a field nobody
// has named yet.
nlohmann::ordered_json ProtobufJson(const std::vector<orbiscore::ProtobufField> &fields,
                                    const std::vector<ProtobufMask> &masks,
                                    std::vector<std::string> *serials);
// `b` decoded first; bytes that aren't a message come back as BytesJson.
nlohmann::ordered_json ProtobufJson(const std::vector<uint8_t> &b,
                                    const std::vector<ProtobufMask> &masks,
                                    std::vector<std::string> *serials);

// The file name of `path`, without its folder: reports name no folders.
std::string FileName(const std::string &path);
// `text` with every absolute path in it cut to its file name: the
// `folders` given (those of the files reported on, which may hold spaces)
// taken out first, then anything else that reads as a path.
std::string WithoutFolders(const std::string &text, const std::vector<std::string> &folders = {});

} // namespace camera::report
