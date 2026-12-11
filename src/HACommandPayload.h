#pragma once
// Home Assistant command payload (write_tag / update_remaining over MQTT):
// optional top-level fields; an empty string counts as absent, numbers must be
// numbers, and spoolman_id must be an integer.

#include <ArduinoJson.h>
#include <cstdint>
#include <cstring>

struct ParsedHACommandPayload {
    char uid[32];
    char filament_type[16];
    char color[16];
    char manufacturer[64];
    float initial_weight_g;
    float remaining_g;
    int32_t spoolman_id;
    bool has_uid;
    bool has_filament_type;
    bool has_color;
    bool has_manufacturer;
    bool has_initial_weight_g;
    bool has_remaining_g;
    bool has_spoolman_id;
};

namespace ha_payload_detail {

// Copies a non-empty string field (truncated to fit); false if absent or empty.
inline bool copyString(JsonVariantConst v, char* out, size_t outSize) {
    const char* s = v.as<const char*>();
    if (!v.is<const char*>() || s[0] == '\0') return false;
    strncpy(out, s, outSize - 1);
    out[outSize - 1] = '\0';
    return true;
}

inline bool readNumber(JsonVariantConst v, float& out) {
    if (!v.is<float>()) return false;
    out = v.as<float>();
    return true;
}

}  // namespace ha_payload_detail

// False when the payload is not a JSON object.
inline bool parseHACommandPayload(const char* payload, ParsedHACommandPayload& out) {
    using namespace ha_payload_detail;
    memset(&out, 0, sizeof(out));
    out.spoolman_id = -1;

    JsonDocument doc;
    if (deserializeJson(doc, payload)) return false;
    if (!doc.is<JsonObjectConst>()) return false;

    out.has_uid = copyString(doc["uid"], out.uid, sizeof(out.uid));
    out.has_filament_type = copyString(doc["filament_type"], out.filament_type, sizeof(out.filament_type));
    out.has_color = copyString(doc["color"], out.color, sizeof(out.color));
    out.has_manufacturer = copyString(doc["manufacturer"], out.manufacturer, sizeof(out.manufacturer));
    out.has_initial_weight_g = readNumber(doc["initial_weight_g"], out.initial_weight_g);
    out.has_remaining_g = readNumber(doc["remaining_g"], out.remaining_g);
    if (doc["spoolman_id"].is<int32_t>()) {
        out.spoolman_id = doc["spoolman_id"].as<int32_t>();
        out.has_spoolman_id = true;
    }
    return true;
}
