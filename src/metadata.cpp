#include "metadata.h"
#include "image_io.h"
#include "platform.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <numeric>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using EntryList = std::vector<std::pair<std::string, std::string>>;

uint16_t readU16BE(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t readU32BE(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

uint16_t readU16(const uint8_t* p, const bool littleEndian) {
    if (littleEndian) {
        return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
    }
    return readU16BE(p);
}

uint32_t readU32(const uint8_t* p, const bool littleEndian) {
    if (littleEndian) {
        return static_cast<uint32_t>(p[0]) |
               (static_cast<uint32_t>(p[1]) << 8) |
               (static_cast<uint32_t>(p[2]) << 16) |
               (static_cast<uint32_t>(p[3]) << 24);
    }
    return readU32BE(p);
}

int32_t readS32(const uint8_t* p, const bool littleEndian) {
    return static_cast<int32_t>(readU32(p, littleEndian));
}

std::string trimNullsAndWhitespace(std::string s) {
    while (!s.empty() && (s.back() == '\0' || s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.pop_back();
    }
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\0')) {
        start++;
    }
    if (start > 0) s.erase(0, start);
    return s;
}

std::string stripNullBytes(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (const char ch : sv) {
        if (ch != '\0') out.push_back(ch);
    }
    return out;
}

std::string formatDouble(const double val, const int precision = 2) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.*f", precision, val);
    std::string s(buf);
    if (s.find('.') != std::string::npos) {
        while (!s.empty() && s.back() == '0') s.pop_back();
        if (!s.empty() && s.back() == '.') s.pop_back();
    }
    return s;
}

std::string formatWithCommas(const uint64_t value) {
    std::string raw = std::to_string(value);
    std::string out;
    out.reserve(raw.size() + raw.size() / 3);
    for (size_t i = 0; i < raw.size(); i++) {
        if (i > 0 && (raw.size() - i) % 3 == 0) out.push_back(',');
        out.push_back(raw[i]);
    }
    return out;
}

std::string formatFileSize(const uint64_t bytes) {
    const double b = static_cast<double>(bytes);
    std::string human;
    if (bytes >= 1024ull * 1024ull * 1024ull) {
        human = formatDouble(b / (1024.0 * 1024.0 * 1024.0), 2) + " GB";
    } else if (bytes >= 1024ull * 1024ull) {
        human = formatDouble(b / (1024.0 * 1024.0), 2) + " MB";
    } else if (bytes >= 1024ull) {
        human = formatDouble(b / 1024.0, 1) + " KB";
    } else {
        return formatWithCommas(bytes) + " bytes";
    }
    return human + " (" + formatWithCommas(bytes) + " bytes)";
}

// ---- EXIF / TIFF IFD Parser ----

struct ParsedMetadata {
    std::string formatDetails;
    EntryList imageEntries;
    EntryList exifEntries;
    EntryList textEntries;
    std::string xmpRaw;
};

struct ExifState {
    const uint8_t* base = nullptr;
    size_t len = 0;
    bool le = false;

    bool inBounds(const size_t offset, const size_t count) const {
        return offset <= len && count <= (len - offset);
    }

    size_t typeSize(const uint16_t type) const {
        switch (type) {
            case 1: case 2: case 6: case 7: return 1;
            case 3: case 8: return 2;
            case 4: case 9: case 11: return 4;
            case 5: case 10: case 12: return 8;
            default: return 0;
        }
    }

    bool valueOffset(const uint8_t* entry, const uint16_t type, const uint32_t count, size_t& outOffset) const {
        const size_t elem = typeSize(type);
        if (elem == 0 || count == 0 || count > 16u * 1024u * 1024u) return false;
        const size_t total = elem * static_cast<size_t>(count);
        if (total <= 4u) {
            outOffset = static_cast<size_t>((entry + 8) - base);
            return inBounds(outOffset, total);
        }
        const uint32_t ptr = readU32(entry + 8, le);
        outOffset = static_cast<size_t>(ptr);
        return inBounds(outOffset, total);
    }

    std::string readAscii(const uint8_t* entry, const uint16_t type, const uint32_t count) const {
        if (type != 2 || count == 0) return {};
        size_t off = 0;
        if (!valueOffset(entry, type, count, off)) return {};
        std::string s(reinterpret_cast<const char*>(base + off), static_cast<size_t>(count));
        return trimNullsAndWhitespace(std::move(s));
    }

    bool readInt(const uint8_t* entry, const uint16_t type, const uint32_t count, uint32_t& out) const {
        if (count == 0) return false;
        size_t off = 0;
        if (!valueOffset(entry, type, count, off)) return false;
        if (type == 3) {
            out = readU16(base + off, le);
            return true;
        }
        if (type == 4) {
            out = readU32(base + off, le);
            return true;
        }
        if (type == 1) {
            out = base[off];
            return true;
        }
        return false;
    }

    bool readRational(const uint8_t* entry, const uint16_t type, const uint32_t count,
                      const size_t index, double& out, int64_t* numOut = nullptr, int64_t* denOut = nullptr) const {
        if ((type != 5 && type != 10) || index >= count) return false;
        size_t off = 0;
        if (!valueOffset(entry, type, count, off)) return false;
        const size_t itemOff = off + index * 8u;
        if (!inBounds(itemOff, 8u)) return false;
        if (type == 5) {
            const uint32_t num = readU32(base + itemOff, le);
            const uint32_t den = readU32(base + itemOff + 4u, le);
            if (den == 0) return false;
            if (numOut) *numOut = static_cast<int64_t>(num);
            if (denOut) *denOut = static_cast<int64_t>(den);
            out = static_cast<double>(num) / static_cast<double>(den);
            return true;
        }
        const int32_t num = readS32(base + itemOff, le);
        const int32_t den = readS32(base + itemOff + 4u, le);
        if (den == 0) return false;
        if (numOut) *numOut = static_cast<int64_t>(num);
        if (denOut) *denOut = static_cast<int64_t>(den);
        out = static_cast<double>(num) / static_cast<double>(den);
        return true;
    }
};

std::string orientationLabel(const uint32_t value) {
    switch (value) {
        case 1: return "1 (Normal)";
        case 2: return "2 (Flip Horizontal)";
        case 3: return "3 (Rotate 180)";
        case 4: return "4 (Flip Vertical)";
        case 5: return "5 (Transpose)";
        case 6: return "6 (Rotate 90 CW)";
        case 7: return "7 (Transverse)";
        case 8: return "8 (Rotate 270 CW)";
        default: return std::to_string(value);
    }
}

void parseExifSubIfd(const ExifState& ex, const size_t ifdOffset, ParsedMetadata& out) {
    if (!ex.inBounds(ifdOffset, 2)) return;
    const uint16_t numEntries = readU16(ex.base + ifdOffset, ex.le);
    for (uint16_t i = 0; i < numEntries; i++) {
        const size_t entryOff = ifdOffset + 2u + static_cast<size_t>(i) * 12u;
        if (!ex.inBounds(entryOff, 12u)) break;
        const uint8_t* entry = ex.base + entryOff;
        const uint16_t tag = readU16(entry, ex.le);
        const uint16_t type = readU16(entry + 2, ex.le);
        const uint32_t count = readU32(entry + 4, ex.le);

        switch (tag) {
            case 0x829A: {  // ExposureTime
                double val = 0.0;
                int64_t num = 0, den = 0;
                if (ex.readRational(entry, type, count, 0, val, &num, &den) && val > 0.0) {
                    if (val < 1.0 && num > 0) {
                        const double inv = static_cast<double>(den) / static_cast<double>(num);
                        out.exifEntries.push_back({"Exposure", "1/" + formatDouble(inv, 0) + " s"});
                    } else {
                        out.exifEntries.push_back({"Exposure", formatDouble(val, 2) + " s"});
                    }
                }
                break;
            }
            case 0x829D: {  // FNumber
                double val = 0.0;
                if (ex.readRational(entry, type, count, 0, val) && val > 0.0) {
                    out.exifEntries.push_back({"Aperture", "f/" + formatDouble(val, 1)});
                }
                break;
            }
            case 0x8827: {  // ISOSpeedRatings
                uint32_t iso = 0;
                if (ex.readInt(entry, type, count, iso) && iso > 0) {
                    out.exifEntries.push_back({"ISO", std::to_string(iso)});
                }
                break;
            }
            case 0x9003: {  // DateTimeOriginal
                if (std::string s = ex.readAscii(entry, type, count); !s.empty()) {
                    out.exifEntries.push_back({"Date Taken", std::move(s)});
                }
                break;
            }
            case 0x9004: {  // DateTimeDigitized
                if (std::string s = ex.readAscii(entry, type, count); !s.empty()) {
                    out.exifEntries.push_back({"Date Digitized", std::move(s)});
                }
                break;
            }
            case 0x9204: {  // ExposureBiasValue
                double val = 0.0;
                if (ex.readRational(entry, type, count, 0, val)) {
                    const std::string sign = val > 0.0 ? "+" : "";
                    out.exifEntries.push_back({"Exposure Bias", sign + formatDouble(val, 2) + " EV"});
                }
                break;
            }
            case 0x9209: {  // Flash
                uint32_t fl = 0;
                if (ex.readInt(entry, type, count, fl)) {
                    out.exifEntries.push_back({"Flash", (fl & 1u) ? "Fired" : "Did not fire"});
                }
                break;
            }
            case 0x920A: {  // FocalLength
                double val = 0.0;
                if (ex.readRational(entry, type, count, 0, val) && val > 0.0) {
                    out.exifEntries.push_back({"Focal Length", formatDouble(val, 1) + " mm"});
                }
                break;
            }
            case 0xA405: {  // FocalLengthIn35mmFilm
                uint32_t fl35 = 0;
                if (ex.readInt(entry, type, count, fl35) && fl35 > 0) {
                    out.exifEntries.push_back({"35mm Equivalent", std::to_string(fl35) + " mm"});
                }
                break;
            }
            case 0xA001: {  // ColorSpace
                uint32_t cs = 0;
                if (ex.readInt(entry, type, count, cs)) {
                    if (cs == 1) out.exifEntries.push_back({"Color Space", "sRGB"});
                    else if (cs == 0xFFFF) out.exifEntries.push_back({"Color Space", "Uncalibrated"});
                    else out.exifEntries.push_back({"Color Space", std::to_string(cs)});
                }
                break;
            }
            case 0xA433: {  // LensMake
                if (std::string s = ex.readAscii(entry, type, count); !s.empty()) {
                    out.exifEntries.push_back({"Lens Make", std::move(s)});
                }
                break;
            }
            case 0xA434: {  // LensModel
                if (std::string s = ex.readAscii(entry, type, count); !s.empty()) {
                    out.exifEntries.push_back({"Lens Model", std::move(s)});
                }
                break;
            }
            case 0x9286: {  // UserComment (also used by Stable Diffusion / Automatic1111 in JPEGs)
                size_t off = 0;
                if (count > 8 && ex.valueOffset(entry, type, count, off)) {
                    const uint8_t* p = ex.base + off;
                    const size_t payloadLen = static_cast<size_t>(count) - 8u;
                    std::string decoded;
                    if (std::memcmp(p, "ASCII\0\0\0", 8) == 0) {
                        decoded = trimNullsAndWhitespace(stripNullBytes(
                                std::string_view(reinterpret_cast<const char*>(p + 8), payloadLen)));
                    } else if (std::memcmp(p, "UNICODE\0", 8) == 0) {
                        // Detect UTF-16LE vs UTF-16BE heuristically from BOM or null-byte lane.
                        bool useLe = ex.le;
                        size_t startOff = 0;
                        if (payloadLen >= 2 && p[8] == 0xFF && p[9] == 0xFE) {
                            useLe = true;
                            startOff = 2;
                        } else if (payloadLen >= 2 && p[8] == 0xFE && p[9] == 0xFF) {
                            useLe = false;
                            startOff = 2;
                        } else if (payloadLen >= 2 && p[8] == 0x00 && p[9] != 0x00) {
                            useLe = false;
                        } else if (payloadLen >= 2 && p[8] != 0x00 && p[9] == 0x00) {
                            useLe = true;
                        }
                        decoded = trimNullsAndWhitespace(
                                platform::utf16BytesToUtf8(p + 8 + startOff, payloadLen - startOff, useLe));
                    } else {
                        decoded = trimNullsAndWhitespace(stripNullBytes(
                                std::string_view(reinterpret_cast<const char*>(p), static_cast<size_t>(count))));
                    }
                    if (!decoded.empty()) {
                        out.textEntries.push_back({"EXIF UserComment", std::move(decoded)});
                    }
                }
                break;
            }
            default:
                break;
        }
    }
}

void parseGpsSubIfd(const ExifState& ex, const size_t ifdOffset, ParsedMetadata& out) {
    if (!ex.inBounds(ifdOffset, 2)) return;
    const uint16_t numEntries = readU16(ex.base + ifdOffset, ex.le);

    std::string latRef, lonRef;
    double lat = 0.0, lon = 0.0, alt = 0.0;
    bool hasLat = false, hasLon = false, hasAlt = false;
    uint32_t altRef = 0;

    for (uint16_t i = 0; i < numEntries; i++) {
        const size_t entryOff = ifdOffset + 2u + static_cast<size_t>(i) * 12u;
        if (!ex.inBounds(entryOff, 12u)) break;
        const uint8_t* entry = ex.base + entryOff;
        const uint16_t tag = readU16(entry, ex.le);
        const uint16_t type = readU16(entry + 2, ex.le);
        const uint32_t count = readU32(entry + 4, ex.le);

        if (tag == 0x0001) {
            latRef = ex.readAscii(entry, type, count);
        } else if (tag == 0x0002 && count >= 3) {
            double d = 0, m = 0, s = 0;
            if (ex.readRational(entry, type, count, 0, d) &&
                ex.readRational(entry, type, count, 1, m) &&
                ex.readRational(entry, type, count, 2, s)) {
                lat = d + m / 60.0 + s / 3600.0;
                hasLat = true;
            }
        } else if (tag == 0x0003) {
            lonRef = ex.readAscii(entry, type, count);
        } else if (tag == 0x0004 && count >= 3) {
            double d = 0, m = 0, s = 0;
            if (ex.readRational(entry, type, count, 0, d) &&
                ex.readRational(entry, type, count, 1, m) &&
                ex.readRational(entry, type, count, 2, s)) {
                lon = d + m / 60.0 + s / 3600.0;
                hasLon = true;
            }
        } else if (tag == 0x0005) {
            ex.readInt(entry, type, count, altRef);
        } else if (tag == 0x0006) {
            if (ex.readRational(entry, type, count, 0, alt)) {
                hasAlt = true;
            }
        }
    }

    if (hasLat && hasLon) {
        if (!latRef.empty() && (latRef[0] == 'S' || latRef[0] == 's')) lat = -lat;
        if (!lonRef.empty() && (lonRef[0] == 'W' || lonRef[0] == 'w')) lon = -lon;
        out.exifEntries.push_back({"GPS", formatDouble(lat, 6) + ", " + formatDouble(lon, 6)});
    }
    if (hasAlt) {
        if (altRef == 1) alt = -alt;
        out.exifEntries.push_back({"GPS Altitude", formatDouble(alt, 1) + " m"});
    }
}

void parseTiffExif(const uint8_t* data, const size_t len, ParsedMetadata& out) {
    if (data == nullptr || len < 8) return;
    bool littleEndian = false;
    if (data[0] == 'I' && data[1] == 'I') {
        littleEndian = true;
    } else if (data[0] == 'M' && data[1] == 'M') {
        littleEndian = false;
    } else {
        return;
    }
    if (readU16(data + 2, littleEndian) != 42u) return;

    const ExifState ex{data, len, littleEndian};
    const size_t ifd0Offset = static_cast<size_t>(readU32(data + 4, littleEndian));
    if (!ex.inBounds(ifd0Offset, 2)) return;

    const uint16_t numEntries = readU16(data + ifd0Offset, littleEndian);
    uint32_t exifIfdPtr = 0;
    uint32_t gpsIfdPtr = 0;
    double xRes = 0.0, yRes = 0.0;
    bool hasXRes = false, hasYRes = false;

    for (uint16_t i = 0; i < numEntries; i++) {
        const size_t entryOff = ifd0Offset + 2u + static_cast<size_t>(i) * 12u;
        if (!ex.inBounds(entryOff, 12u)) break;
        const uint8_t* entry = data + entryOff;
        const uint16_t tag = readU16(entry, littleEndian);
        const uint16_t type = readU16(entry + 2, littleEndian);
        const uint32_t count = readU32(entry + 4, littleEndian);

        switch (tag) {
            case 0x010E: {  // ImageDescription
                if (std::string s = ex.readAscii(entry, type, count); !s.empty()) {
                    out.textEntries.push_back({"EXIF Description", std::move(s)});
                }
                break;
            }
            case 0x010F: {  // Make
                if (std::string s = ex.readAscii(entry, type, count); !s.empty()) {
                    out.exifEntries.push_back({"Camera Make", std::move(s)});
                }
                break;
            }
            case 0x0110: {  // Model
                if (std::string s = ex.readAscii(entry, type, count); !s.empty()) {
                    out.exifEntries.push_back({"Camera Model", std::move(s)});
                }
                break;
            }
            case 0x0112: {  // Orientation
                uint32_t ori = 0;
                if (ex.readInt(entry, type, count, ori) && ori > 0) {
                    out.exifEntries.push_back({"Orientation", orientationLabel(ori)});
                }
                break;
            }
            case 0x011A: {  // XResolution
                hasXRes = ex.readRational(entry, type, count, 0, xRes) && xRes > 0.0;
                break;
            }
            case 0x011B: {  // YResolution
                hasYRes = ex.readRational(entry, type, count, 0, yRes) && yRes > 0.0;
                break;
            }
            case 0x0131: {  // Software
                if (std::string s = ex.readAscii(entry, type, count); !s.empty()) {
                    out.exifEntries.push_back({"Software", std::move(s)});
                }
                break;
            }
            case 0x0132: {  // DateTime
                if (std::string s = ex.readAscii(entry, type, count); !s.empty()) {
                    out.exifEntries.push_back({"EXIF DateTime", std::move(s)});
                }
                break;
            }
            case 0x013B: {  // Artist
                if (std::string s = ex.readAscii(entry, type, count); !s.empty()) {
                    out.exifEntries.push_back({"Artist", std::move(s)});
                }
                break;
            }
            case 0x8298: {  // Copyright
                if (std::string s = ex.readAscii(entry, type, count); !s.empty()) {
                    out.exifEntries.push_back({"Copyright", std::move(s)});
                }
                break;
            }
            case 0x8769: {  // ExifIFDPointer
                ex.readInt(entry, type, count, exifIfdPtr);
                break;
            }
            case 0x8825: {  // GPSInfoIFDPointer
                ex.readInt(entry, type, count, gpsIfdPtr);
                break;
            }
            default:
                break;
        }
    }

    if (hasXRes && hasYRes) {
        out.imageEntries.push_back({"DPI", formatDouble(xRes, 0) + " x " + formatDouble(yRes, 0)});
    }
    if (exifIfdPtr != 0) {
        parseExifSubIfd(ex, static_cast<size_t>(exifIfdPtr), out);
    }
    if (gpsIfdPtr != 0) {
        parseGpsSubIfd(ex, static_cast<size_t>(gpsIfdPtr), out);
    }
}

// ---- PNG Chunk Parser (seeks past IDAT for instant metadata reads) ----

void parsePngMetadata(std::ifstream& file, ParsedMetadata& out) {
    file.seekg(8, std::ios::beg);
    out.formatDetails = "PNG";

    while (file.good()) {
        uint8_t header[8];
        if (!file.read(reinterpret_cast<char*>(header), 8)) break;
        const uint32_t length = readU32BE(header);
        const std::string type(reinterpret_cast<const char*>(header + 4), 4);

        if (type == "IEND") break;

        const bool wantChunk = (type == "IHDR" || type == "pHYs" || type == "tIME" ||
                                type == "tEXt" || type == "zTXt" || type == "iTXt" || type == "eXIf");
        if (!wantChunk || length > 8u * 1024u * 1024u) {
            file.seekg(static_cast<std::streamoff>(length) + 4, std::ios::cur);
            continue;
        }

        std::vector<uint8_t> data(length);
        if (length > 0 && !file.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(length))) {
            break;
        }
        file.seekg(4, std::ios::cur);  // Skip CRC32.

        if (type == "IHDR" && data.size() >= 13) {
            const uint8_t bitDepth = data[8];
            const uint8_t colorType = data[9];
            const char* colorName = "Unknown";
            switch (colorType) {
                case 0: colorName = "Grayscale"; break;
                case 2: colorName = "RGB"; break;
                case 3: colorName = "Indexed"; break;
                case 4: colorName = "Grayscale+Alpha"; break;
                case 6: colorName = "RGBA"; break;
                default: break;
            }
            out.formatDetails = "PNG (" + std::to_string(bitDepth) + "-bit " + colorName + ")";
        } else if (type == "pHYs" && data.size() >= 9) {
            const uint32_t ppuX = readU32BE(data.data());
            const uint32_t ppuY = readU32BE(data.data() + 4);
            const uint8_t unit = data[8];
            if (unit == 1 && ppuX > 0 && ppuY > 0) {
                const int dpiX = static_cast<int>(std::lround(ppuX * 0.0254));
                const int dpiY = static_cast<int>(std::lround(ppuY * 0.0254));
                out.imageEntries.push_back({"DPI", std::to_string(dpiX) + " x " + std::to_string(dpiY)});
            }
        } else if (type == "tIME" && data.size() >= 7) {
            const uint16_t year = readU16BE(data.data());
            char buf[64];
            std::snprintf(buf, sizeof buf, "%04u-%02u-%02u %02u:%02u:%02u UTC",
                    year, data[2], data[3], data[4], data[5], data[6]);
            out.imageEntries.push_back({"PNG tIME", buf});
        } else if (type == "tEXt") {
            const auto nul = std::find(data.begin(), data.end(), 0);
            if (nul != data.end()) {
                const std::string key(reinterpret_cast<const char*>(data.data()), static_cast<size_t>(nul - data.begin()));
                const size_t valStart = static_cast<size_t>(nul - data.begin()) + 1u;
                const std::string val(reinterpret_cast<const char*>(data.data() + valStart), data.size() - valStart);
                if (!key.empty()) {
                    out.textEntries.push_back({key, trimNullsAndWhitespace(val)});
                }
            }
        } else if (type == "zTXt") {
            const auto nul = std::find(data.begin(), data.end(), 0);
            if (nul != data.end()) {
                const size_t keyLen = static_cast<size_t>(nul - data.begin());
                if (keyLen + 2u < data.size() && data[keyLen + 1u] == 0) {
                    const std::string key(reinterpret_cast<const char*>(data.data()), keyLen);
                    const size_t compStart = keyLen + 2u;
                    if (auto inflated = inflateZlibBytes(data.data() + compStart, data.size() - compStart)) {
                        out.textEntries.push_back({key, trimNullsAndWhitespace(std::move(*inflated))});
                    }
                }
            }
        } else if (type == "iTXt") {
            const auto nul1 = std::find(data.begin(), data.end(), 0);
            if (nul1 != data.end()) {
                const size_t keyLen = static_cast<size_t>(nul1 - data.begin());
                if (keyLen + 3u <= data.size()) {
                    const std::string key(reinterpret_cast<const char*>(data.data()), keyLen);
                    const uint8_t compFlag = data[keyLen + 1u];
                    const uint8_t compMethod = data[keyLen + 2u];
                    size_t pos = keyLen + 3u;
                    // Skip language tag and translated keyword (both NUL-terminated).
                    while (pos < data.size() && data[pos] != 0) pos++;
                    if (pos < data.size()) pos++;
                    while (pos < data.size() && data[pos] != 0) pos++;
                    if (pos < data.size()) pos++;
                    if (pos <= data.size()) {
                        std::string text;
                        if (compFlag == 1 && compMethod == 0) {
                            if (auto inflated = inflateZlibBytes(data.data() + pos, data.size() - pos)) {
                                text = std::move(*inflated);
                            }
                        } else if (compFlag == 0) {
                            text.assign(reinterpret_cast<const char*>(data.data() + pos), data.size() - pos);
                        }
                        if (!key.empty() && !text.empty()) {
                            if (key == "XML:com.adobe.xmp") {
                                out.xmpRaw = trimNullsAndWhitespace(std::move(text));
                            } else {
                                out.textEntries.push_back({key, trimNullsAndWhitespace(std::move(text))});
                            }
                        }
                    }
                }
            }
        } else if (type == "eXIf") {
            parseTiffExif(data.data(), data.size(), out);
        }
    }
}

// ---- JPEG Segment Parser ----

void parseJpegMetadata(std::ifstream& file, ParsedMetadata& out) {
    file.seekg(2, std::ios::beg);
    out.formatDetails = "JPEG";

    while (file.good()) {
        int b = file.get();
        if (b == EOF) break;
        if (b != 0xFF) continue;
        while (b == 0xFF) {
            b = file.get();
            if (b == EOF) return;
        }
        const uint8_t marker = static_cast<uint8_t>(b);
        if (marker == 0xD9 || marker == 0xDA) break;  // EOI or SOS (start of compressed scan)
        if (marker == 0x00 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD8)) continue;

        uint8_t lenBytes[2];
        if (!file.read(reinterpret_cast<char*>(lenBytes), 2)) break;
        const uint16_t segLen = readU16BE(lenBytes);
        if (segLen < 2) break;
        const size_t payloadLen = static_cast<size_t>(segLen) - 2u;

        const bool wantSeg = (marker == 0xE0 || marker == 0xE1 || marker == 0xFE ||
                              marker == 0xC0 || marker == 0xC1 || marker == 0xC2);
        if (!wantSeg || payloadLen > 4u * 1024u * 1024u) {
            file.seekg(static_cast<std::streamoff>(payloadLen), std::ios::cur);
            continue;
        }

        std::vector<uint8_t> data(payloadLen);
        if (payloadLen > 0 && !file.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(payloadLen))) {
            break;
        }

        if ((marker == 0xC0 || marker == 0xC1 || marker == 0xC2) && data.size() >= 6) {
            const uint8_t precision = data[0];
            const uint8_t comps = data[5];
            const char* mode = (marker == 0xC2) ? "Progressive" : "Baseline";
            const char* cs = (comps == 1) ? "Grayscale" : (comps == 3 ? "YCbCr" : (comps == 4 ? "CMYK" : "Multi"));
            out.formatDetails = "JPEG (" + std::string(mode) + ", " + std::to_string(precision) + "-bit " + cs + ")";
        } else if (marker == 0xE0 && data.size() >= 12 && std::memcmp(data.data(), "JFIF\0", 5) == 0) {
            const uint8_t units = data[7];
            const uint16_t xDen = readU16BE(data.data() + 8);
            const uint16_t yDen = readU16BE(data.data() + 10);
            if (units == 1 && xDen > 0 && yDen > 0 && out.imageEntries.empty()) {
                out.imageEntries.push_back({"DPI", std::to_string(xDen) + " x " + std::to_string(yDen)});
            } else if (units == 2 && xDen > 0 && yDen > 0 && out.imageEntries.empty()) {
                const int dpiX = static_cast<int>(std::lround(xDen * 2.54));
                const int dpiY = static_cast<int>(std::lround(yDen * 2.54));
                out.imageEntries.push_back({"DPI", std::to_string(dpiX) + " x " + std::to_string(dpiY)});
            }
        } else if (marker == 0xE1) {
            static constexpr char EXIF_HDR[6] = {'E', 'x', 'i', 'f', '\0', '\0'};
            static constexpr std::string_view XMP_HDR("http://ns.adobe.com/xap/1.0/\0", 29);
            if (data.size() > 6 && std::memcmp(data.data(), EXIF_HDR, 6) == 0) {
                parseTiffExif(data.data() + 6, data.size() - 6, out);
            } else if (data.size() > XMP_HDR.size() &&
                       std::memcmp(data.data(), XMP_HDR.data(), XMP_HDR.size()) == 0) {
                std::string xmp(
                        reinterpret_cast<const char*>(data.data() + XMP_HDR.size()),
                        data.size() - XMP_HDR.size());
                out.xmpRaw = trimNullsAndWhitespace(std::move(xmp));
            }
        } else if (marker == 0xFE && !data.empty()) {
            std::string comment = trimNullsAndWhitespace(stripNullBytes(
                    std::string_view(reinterpret_cast<const char*>(data.data()), data.size())));
            if (!comment.empty()) {
                out.textEntries.push_back({"JPEG Comment", std::move(comment)});
            }
        }
    }
}

// ---- GIF / BMP lightweight headers ----

void parseGifMetadata(std::ifstream& file, const uint8_t* sig, ParsedMetadata& out) {
    out.formatDetails = std::string(reinterpret_cast<const char*>(sig), 6);
    file.seekg(6, std::ios::beg);
    uint8_t lsd[7];
    if (!file.read(reinterpret_cast<char*>(lsd), 7)) return;
    const uint8_t packed = lsd[4];
    if (packed & 0x80u) {
        const size_t gctSize = 3u * (1u << ((packed & 0x07u) + 1u));
        file.seekg(static_cast<std::streamoff>(gctSize), std::ios::cur);
    }
    int blockGuard = 0;
    while (file.good() && blockGuard++ < 256) {
        const int intro = file.get();
        if (intro == EOF || intro == 0x3B) break;
        if (intro == 0x21) {
            const int label = file.get();
            if (label == EOF) break;
            std::string comment;
            while (file.good()) {
                const int subLen = file.get();
                if (subLen <= 0) break;
                if (label == 0xFE) {
                    std::string chunk(static_cast<size_t>(subLen), '\0');
                    if (!file.read(chunk.data(), subLen)) break;
                    comment += chunk;
                } else {
                    file.seekg(subLen, std::ios::cur);
                }
            }
            if (label == 0xFE) {
                comment = trimNullsAndWhitespace(std::move(comment));
                if (!comment.empty()) {
                    out.textEntries.push_back({"GIF Comment", std::move(comment)});
                }
            }
        } else if (intro == 0x2C) {
            break;  // Stop at first image descriptor to stay fast.
        } else {
            break;
        }
    }
}

void parseBmpMetadata(std::ifstream& file, ParsedMetadata& out) {
    file.seekg(0, std::ios::beg);
    uint8_t hdr[54];
    if (!file.read(reinterpret_cast<char*>(hdr), 54)) {
        out.formatDetails = "BMP";
        return;
    }
    const uint16_t bpp = readU16(hdr + 28, true);
    out.formatDetails = "BMP (" + std::to_string(bpp) + "-bit)";
    const int32_t xPpm = readS32(hdr + 38, true);
    const int32_t yPpm = readS32(hdr + 42, true);
    if (xPpm > 0 && yPpm > 0) {
        const int dpiX = static_cast<int>(std::lround(xPpm * 0.0254));
        const int dpiY = static_cast<int>(std::lround(yPpm * 0.0254));
        out.imageEntries.push_back({"DPI", std::to_string(dpiX) + " x " + std::to_string(dpiY)});
    }
}

void parseWebpMetadata(std::ifstream& file, ParsedMetadata& out) {
    file.seekg(12, std::ios::beg);
    out.formatDetails = "WebP";
    bool isLossless = false;
    bool isLossy = false;
    bool hasAlpha = false;
    bool hasAnim = false;
    int frameCount = 0;

    while (file.good()) {
        uint8_t hdr[8];
        if (!file.read(reinterpret_cast<char*>(hdr), 8)) break;
        const std::string fourcc(reinterpret_cast<const char*>(hdr), 4);
        const uint32_t chunkSize = readU32(hdr + 4, true);
        const uint64_t paddedSize = static_cast<uint64_t>(chunkSize) + (chunkSize & 1u);

        if (fourcc == "VP8 ") {
            isLossy = true;
            file.seekg(static_cast<std::streamoff>(paddedSize), std::ios::cur);
        } else if (fourcc == "VP8L") {
            isLossless = true;
            file.seekg(static_cast<std::streamoff>(paddedSize), std::ios::cur);
        } else if (fourcc == "VP8X" && chunkSize >= 10) {
            uint8_t flags = 0;
            if (file.read(reinterpret_cast<char*>(&flags), 1)) {
                hasAlpha = (flags & 0x10) != 0;
                hasAnim = (flags & 0x02) != 0;
            }
            file.seekg(static_cast<std::streamoff>(paddedSize - 1), std::ios::cur);
        } else if (fourcc == "ANMF") {
            frameCount++;
            file.seekg(static_cast<std::streamoff>(paddedSize), std::ios::cur);
        } else if (fourcc == "EXIF" && chunkSize > 0 && chunkSize <= 8u * 1024u * 1024u) {
            std::vector<uint8_t> data(chunkSize);
            if (file.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(chunkSize))) {
                const uint8_t* tiffPtr = data.data();
                size_t tiffLen = data.size();
                if (tiffLen > 6 && std::memcmp(tiffPtr, "Exif\0\0", 6) == 0) {
                    tiffPtr += 6;
                    tiffLen -= 6;
                }
                parseTiffExif(tiffPtr, tiffLen, out);
            }
            if ((chunkSize & 1u) != 0) file.seekg(1, std::ios::cur);
        } else if (fourcc == "XMP " && chunkSize > 0 && chunkSize <= 8u * 1024u * 1024u) {
            std::string raw(chunkSize, '\0');
            if (file.read(raw.data(), static_cast<std::streamsize>(chunkSize))) {
                out.xmpRaw = trimNullsAndWhitespace(raw);
            }
            if ((chunkSize & 1u) != 0) file.seekg(1, std::ios::cur);
        } else {
            file.seekg(static_cast<std::streamoff>(paddedSize), std::ios::cur);
        }
    }

    std::string detail = "WebP";
    std::vector<std::string> tags;
    if (hasAnim) tags.push_back("Animated");
    if (isLossless) tags.push_back("Lossless");
    else if (isLossy) tags.push_back("Lossy");
    if (hasAlpha) tags.push_back("Alpha");
    if (!tags.empty()) {
        detail += " (";
        for (size_t i = 0; i < tags.size(); i++) {
            if (i > 0) detail += ", ";
            detail += tags[i];
        }
        detail += ")";
    }
    out.formatDetails = std::move(detail);
    if (frameCount > 1) {
        out.imageEntries.push_back({"Frames", std::to_string(frameCount)});
    }
}

void appendKeyValueSection(std::ostringstream& ss, const char* title, const EntryList& entries) {
    if (entries.empty()) return;
    ss << "=== " << title << " ===\n";
    size_t maxKey = 0;
    for (const auto& [k, v] : entries) {
        if (v.find('\n') == std::string::npos && v.size() <= 120) {
            maxKey = std::max(maxKey, k.size());
        }
    }
    maxKey = std::min<size_t>(maxKey, 20);
    for (const auto& [k, v] : entries) {
        if (v.find('\n') != std::string::npos || v.size() > 120) {
            ss << "[" << k << "]\n" << v << "\n\n";
        } else {
            ss << k << ":";
            const size_t pad = (maxKey >= k.size()) ? (maxKey - k.size() + 2) : 2;
            for (size_t i = 0; i < pad; i++) ss << ' ';
            ss << v << "\n";
        }
    }
    ss << "\n";
}

}  // namespace

std::string formatImageMetadataReport(
        const std::filesystem::path& filePath, int knownWidth, int knownHeight) {
    if (filePath.empty()) {
        return "No image selected.";
    }

    const std::filesystem::path full = resolveFullPath(filePath);
    ParsedMetadata parsed;

    int width = knownWidth;
    int height = knownHeight;
    int channels = 0;
    if (width <= 0 || height <= 0) {
        probeImageDimensions(full, width, height, channels);
    }

    std::ifstream file(full, std::ios::binary);
    if (file) {
        uint8_t sig[12]{};
        file.read(reinterpret_cast<char*>(sig), sizeof(sig));
        const std::streamsize got = file.gcount();
        file.clear();

        if (got >= 8 && std::memcmp(sig, "\x89PNG\r\n\x1a\n", 8) == 0) {
            parsePngMetadata(file, parsed);
        } else if (got >= 2 && sig[0] == 0xFF && sig[1] == 0xD8) {
            parseJpegMetadata(file, parsed);
        } else if (got >= 6 && (std::memcmp(sig, "GIF87a", 6) == 0 || std::memcmp(sig, "GIF89a", 6) == 0)) {
            parseGifMetadata(file, sig, parsed);
        } else if (got >= 12 && std::memcmp(sig, "RIFF", 4) == 0 && std::memcmp(sig + 8, "WEBP", 4) == 0) {
            parseWebpMetadata(file, parsed);
        } else if (got >= 2 && sig[0] == 'B' && sig[1] == 'M') {
            parseBmpMetadata(file, parsed);
        } else if (got >= 4 && ((sig[0] == 'I' && sig[1] == 'I' && sig[2] == 42 && sig[3] == 0) ||
                                (sig[0] == 'M' && sig[1] == 'M' && sig[2] == 0 && sig[3] == 42))) {
            parsed.formatDetails = "TIFF";
            file.seekg(0, std::ios::end);
            const auto sz = file.tellg();
            if (sz > 8 && sz < 4 * 1024 * 1024) {
                std::vector<uint8_t> buf(static_cast<size_t>(sz));
                file.seekg(0, std::ios::beg);
                if (file.read(reinterpret_cast<char*>(buf.data()), sz)) {
                    parseTiffExif(buf.data(), buf.size(), parsed);
                }
            }
        }
    }

    EntryList fileEntries;
    fileEntries.push_back({"Name", utf8FromPath(full.filename())});
    fileEntries.push_back({"Path", utf8FromPath(full)});
    if (width > 0 && height > 0) {
        const double mp = (static_cast<double>(width) * static_cast<double>(height)) / 1e6;
        const int g = std::gcd(width, height);
        const int rw = g > 0 ? width / g : width;
        const int rh = g > 0 ? height / g : height;
        std::string dim = std::to_string(width) + " x " + std::to_string(height);
        dim += " (" + formatDouble(mp, 2) + " MP";
        if (rw <= 32 && rh <= 32) {
            dim += ", " + std::to_string(rw) + ":" + std::to_string(rh);
        } else {
            dim += ", " + formatDouble(static_cast<double>(width) / static_cast<double>(height), 2) + ":1";
        }
        dim += ")";
        fileEntries.push_back({"Dimensions", std::move(dim)});
    }

    std::error_code ec;
    const uint64_t sizeBytes = std::filesystem::file_size(full, ec);
    if (!ec) {
        fileEntries.push_back({"Size", formatFileSize(sizeBytes)});
    }

    if (!parsed.formatDetails.empty()) {
        fileEntries.push_back({"Format", parsed.formatDetails});
    } else if (full.has_extension()) {
        std::string ext = utf8FromPath(full.extension());
        if (!ext.empty() && ext[0] == '.') ext.erase(0, 1);
        for (char& ch : ext) {
            if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - ('a' - 'A'));
        }
        if (!ext.empty()) fileEntries.push_back({"Format", std::move(ext)});
    }

    for (auto& extra : parsed.imageEntries) {
        fileEntries.push_back(std::move(extra));
    }

    const platform::FileTimes times = platform::queryFileTimes(full);
    if (times.valid) {
        if (!times.modifiedLocalText.empty()) {
            fileEntries.push_back({"Modified", times.modifiedLocalText});
        }
        if (!times.createdLocalText.empty()) {
            fileEntries.push_back({"Created", times.createdLocalText});
        }
    }

    std::ostringstream ss;
    appendKeyValueSection(ss, "File", fileEntries);
    appendKeyValueSection(ss, "EXIF", parsed.exifEntries);
    appendKeyValueSection(ss, "Embedded Metadata", parsed.textEntries);
    if (!parsed.xmpRaw.empty()) {
        ss << "=== XMP ===\n" << parsed.xmpRaw << "\n";
    }
    if (parsed.exifEntries.empty() && parsed.textEntries.empty() && parsed.xmpRaw.empty()) {
        ss << "(No embedded EXIF, XMP, or text metadata found.)\n";
    }

    std::string report = ss.str();
    while (!report.empty() && (report.back() == '\n' || report.back() == '\r')) {
        report.pop_back();
    }
    return report;
}
