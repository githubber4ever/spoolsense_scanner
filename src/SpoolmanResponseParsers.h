#pragma once
// Parsers for Spoolman API responses.
//
// List endpoints (spools, vendors, filaments) are read one array element at a
// time, so memory stays bounded by one filtered element however many entries
// the server has. Every list parser fails closed: a cut-off, malformed or
// non-list body yields kFailed, never "not found", because callers create on
// not-found and creating on a failed lookup mints duplicates (#218 family).
//
// A body Source is anything with `size_t readBytes(char* buf, size_t len)`
// that returns 1..len bytes, or 0 once the body has ended or stalled.

#include <ArduinoJson.h>
#include <cstring>
#include <strings.h>
#include "SpoolCacheJson.h"

namespace spoolman_parse {

constexpr int kNotFound = -1;
constexpr int kFailed = -2;

// Walks a top-level JSON array of objects: next() parses the following
// element into `element` (through `filter`) and returns false at the closing
// ']' or on any error; complete() tells the two apart. Also the byte reader
// ArduinoJson pulls from, so it can hand the element's opening '{' back.
template <typename Source>
class ArrayElementReader {
public:
    explicit ArrayElementReader(Source& body) : body_(body) {}

    bool next(JsonDocument& element, const JsonDocument& filter) {
        if (state_ == State::Done || state_ == State::Failed) return false;
        int c = nextToken();
        if (state_ == State::Start) {
            if (c != '[') return fail();
            c = nextToken();
            if (c == ']') return finish();
            state_ = State::InArray;
        } else {
            if (c == ']') return finish();
            if (c != ',') return fail();
            c = nextToken();
        }
        if (c != '{') return fail();
        unread(c);
        if (deserializeJson(element, *this, DeserializationOption::Filter(filter))) return fail();
        return true;
    }

    bool complete() const { return state_ == State::Done; }

    // ArduinoJson reader interface
    int read() {
        if (pos_ == len_ && !refill()) return -1;
        return static_cast<unsigned char>(buf_[pos_++]);
    }
    size_t readBytes(char* out, size_t n) {
        size_t done = 0;
        while (done < n) {
            int c = read();
            if (c < 0) break;
            out[done++] = static_cast<char>(c);
        }
        return done;
    }

private:
    enum class State { Start, InArray, Done, Failed };

    bool refill() {
        pos_ = 0;
        len_ = body_.readBytes(buf_, sizeof(buf_));
        return len_ > 0;
    }
    int nextToken() {
        int c;
        do { c = read(); } while (c == ' ' || c == '\n' || c == '\r' || c == '\t');
        return c;
    }
    void unread(int c) { buf_[--pos_] = static_cast<char>(c); }  // c was the last byte read
    bool finish() { state_ = State::Done; return false; }
    bool fail() { state_ = State::Failed; return false; }

    Source& body_;
    State state_ = State::Start;
    char buf_[64];
    size_t pos_ = 0;
    size_t len_ = 0;
};

// --- Field helpers ----------------------------------------------------------

inline void copyString(JsonVariantConst v, char* out, size_t outSize) {
    const char* s = v.is<const char*>() ? v.as<const char*>() : "";
    strncpy(out, s, outSize - 1);
    out[outSize - 1] = '\0';
}

inline const char* stringOr(JsonVariantConst v, const char* fallback) {
    return v.is<const char*>() ? v.as<const char*>() : fallback;
}

// Integers and reals both count (Spoolman may send 215 or 215.0)
inline int intOr(JsonVariantConst v, int fallback) {
    return v.is<float>() ? v.as<int>() : fallback;
}

inline float floatOr(JsonVariantConst v, float fallback) {
    return v.is<float>() ? v.as<float>() : fallback;
}

// Spoolman stores extra values JSON-encoded, so nfc_id is "\"UID\""; older
// spools carry the bare UID. Both match, case-insensitively.
inline bool nfcIdMatches(const char* stored, const char* uid) {
    size_t n = strlen(uid);
    if (strcasecmp(stored, uid) == 0) return true;
    return strlen(stored) == n + 2 && stored[0] == '"' && stored[n + 1] == '"' &&
           strncasecmp(stored + 1, uid, n) == 0;
}

// --- Single objects ---------------------------------------------------------

// The id of a created vendor/filament/spool from its POST response.
inline bool parseCreatedId(const char* jsonText, int& outId) {
    outId = -1;
    JsonDocument filter;
    filter["id"] = true;
    JsonDocument doc;
    if (deserializeJson(doc, jsonText, DeserializationOption::Filter(filter))) return false;
    outId = intOr(doc["id"], -1);
    return doc["id"].is<float>();
}

// --- Lists ------------------------------------------------------------------

// Highest unarchived spool whose extra.nfc_id is this UID.
// Returns its id, kNotFound, or kFailed.
template <typename Source>
int findSpoolIdByNfcId(Source& body, const char* uid) {
    JsonDocument filter;
    filter["id"] = true;
    filter["archived"] = true;
    filter["extra"]["nfc_id"] = true;

    ArrayElementReader<Source> list(body);
    JsonDocument spool;
    int best = kNotFound;
    while (list.next(spool, filter)) {
        if (spool["archived"] | false) continue;
        int id = intOr(spool["id"], -1);
        if (id > best && nfcIdMatches(stringOr(spool["extra"]["nfc_id"], ""), uid)) best = id;
    }
    return list.complete() ? best : kFailed;
}

// Vendor with exactly this name (case-insensitive; Spoolman's ?name= filter
// matches substrings, so the exact match is ours). Copies the stored name to
// outName on a match. A match counts even if the rest of the list is cut off.
template <typename Source>
int findVendorIdByName(Source& body, const char* name, char* outName = nullptr,
                       size_t outNameSize = 0) {
    JsonDocument filter;
    filter["id"] = true;
    filter["name"] = true;

    ArrayElementReader<Source> list(body);
    JsonDocument vendor;
    while (list.next(vendor, filter)) {
        int id = intOr(vendor["id"], -1);
        const char* vendorName = stringOr(vendor["name"], "");
        if (id < 0 || vendorName[0] == '\0' || strcasecmp(vendorName, name) != 0) continue;
        if (outName != nullptr && outNameSize > 0) copyString(vendor["name"], outName, outNameSize);
        return id;
    }
    return list.complete() ? kNotFound : kFailed;
}

// Filament for a tag, in two tiers (#218 dedup): the first exact
// material + color + name match wins at once; otherwise the first
// material + color match. Material is compared whole (Spoolman's ?material=
// filter matches "PC-ABS" for "ABS"); color on RGB only, since color_hex may
// carry alpha; an empty target color matches any. With no target name, an
// unnamed filament or one named after its material is exact.
template <typename Source>
int findFilamentId(Source& body, const char* material, const char* colorHex,
                   const char* name) {
    JsonDocument filter;
    filter["id"] = true;
    filter["material"] = true;
    filter["color_hex"] = true;
    filter["name"] = true;

    ArrayElementReader<Source> list(body);
    JsonDocument filament;
    int looseId = -1;
    while (list.next(filament, filter)) {
        int id = intOr(filament["id"], -1);
        const char* curMaterial = stringOr(filament["material"], "");
        const char* curColor = stringOr(filament["color_hex"], "");
        const char* curName = stringOr(filament["name"], "");
        if (curColor[0] == '#') curColor++;

        bool sameMaterial = curMaterial[0] != '\0' && strcasecmp(curMaterial, material) == 0;
        bool sameColor = colorHex[0] == '\0' ||
                         (strlen(curColor) >= 6 && strncasecmp(curColor, colorHex, 6) == 0);
        if (id < 0 || !sameMaterial || !sameColor) continue;

        if (looseId < 0) looseId = id;
        bool exact = name[0] != '\0'
            ? strcasecmp(curName[0] != '\0' ? curName : curMaterial, name) == 0
            : curName[0] == '\0' || strcasecmp(curName, curMaterial) == 0;
        if (exact) return id;
    }
    if (!list.complete()) return kFailed;
    return looseId >= 0 ? looseId : kNotFound;
}

enum class CacheParse { Ok, OverCap, Failed };

// The spool picker cache: one CachedSpool per list element, at most `cap`.
// OverCap as soon as one more element follows a full cache.
template <typename Source>
CacheParse parseSpoolCache(Source& body, CachedSpool* out, size_t cap, size_t& countOut) {
    JsonDocument filter;
    filter["id"] = true;
    filter["remaining_weight"] = true;
    JsonObject f = filter["filament"].to<JsonObject>();
    for (const char* key : {"name", "material", "color_hex", "weight", "density", "diameter",
                            "settings_extruder_temp", "settings_bed_temp"}) {
        f[key] = true;
    }
    f["vendor"]["name"] = true;

    ArrayElementReader<Source> list(body);
    JsonDocument spool;
    size_t count = 0;
    while (list.next(spool, filter)) {
        if (count >= cap) return CacheParse::OverCap;
        CachedSpool& c = out[count++];
        memset(&c, 0, sizeof(c));
        JsonVariantConst fil = spool["filament"];
        c.id = intOr(spool["id"], 0);
        c.remaining_g = floatOr(spool["remaining_weight"], 0.0f);
        copyString(fil["vendor"]["name"], c.vendor, sizeof(c.vendor));
        copyString(fil["name"], c.name, sizeof(c.name));
        copyString(fil["material"], c.material, sizeof(c.material));
        copyString(fil["color_hex"], c.color_hex, sizeof(c.color_hex));
        c.initial_g = floatOr(fil["weight"], 0.0f);
        c.density = floatOr(fil["density"], 0.0f);
        c.diameter = floatOr(fil["diameter"], 0.0f);
        c.extruder_temp = static_cast<uint16_t>(intOr(fil["settings_extruder_temp"], 0));
        c.bed_temp = static_cast<uint16_t>(intOr(fil["settings_bed_temp"], 0));
    }
    if (!list.complete()) return CacheParse::Failed;
    countOut = count;
    return CacheParse::Ok;
}

// Spools other than keepSpoolId that still carry this tag's nfc_id (#218:
// re-linking a tag used to leave the UID on the old spool). For each, up to
// maxMatches, onMatch(id, patch) gets the PATCH body: the whole extra map
// (Spoolman replaces extra wholesale) with nfc_id and nfc_link blanked.
// Returns false if the list was cut short; callers must then discard the
// matches, as a partial list is not a complete picture.
template <typename Source, typename OnMatch>
bool forEachStaleNfcSpool(Source& body, const char* uid, int keepSpoolId, size_t maxMatches,
                          OnMatch onMatch) {
    JsonDocument filter;
    filter["id"] = true;
    filter["archived"] = true;
    filter["extra"] = true;

    ArrayElementReader<Source> list(body);
    JsonDocument spool;
    size_t matched = 0;
    while (matched < maxMatches && list.next(spool, filter)) {
        if (spool["archived"] | false) continue;
        int id = intOr(spool["id"], -1);
        if (id < 0 || id == keepSpoolId) continue;
        if (!nfcIdMatches(stringOr(spool["extra"]["nfc_id"], ""), uid)) continue;

        JsonDocument patch;
        JsonObject extra = patch["extra"].to<JsonObject>();
        for (JsonPairConst kv : spool["extra"].as<JsonObjectConst>()) extra[kv.key()] = kv.value();
        extra["nfc_id"] = "\"\"";
        extra["nfc_link"] = "\"\"";  // the durable link moved with the tag
        if (patch.overflowed()) continue;
        onMatch(id, static_cast<const JsonDocument&>(patch));
        matched++;
    }
    return matched >= maxMatches || list.complete();
}

}  // namespace spoolman_parse
