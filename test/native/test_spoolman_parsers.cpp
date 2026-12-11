// Spoolman response parsers: spool-by-nfc_id, vendor and filament lookups,
// the picker cache, created-object ids and the stale-nfc_id sweep. The rules
// pinned here (archived skipped, highest id wins, quoted nfc_id, -2 on any
// transport/parse failure so callers never create duplicates) predate the
// ArduinoJson port and must survive it.
#include "SpoolmanResponseParsers.h"
#include "test_helpers.h"
#include <string>
#include <vector>

using namespace spoolman_parse;

// A response body handed out in small pieces, the way a socket delivers it:
// readBytes() returns at most `chunk` bytes per call and 0 once it is used up.
struct Body {
    std::string text;
    size_t pos = 0;
    size_t chunk;
    explicit Body(const char* t, size_t c = 7) : text(t), chunk(c) {}
    Body& src() { return *this; }
    size_t readBytes(char* buf, size_t len) {
        size_t n = text.size() - pos;
        if (n > len) n = len;
        if (n > chunk) n = chunk;
        memcpy(buf, text.data() + pos, n);
        pos += n;
        return n;
    }
};

// --- Fixtures: trimmed Spoolman API shapes ---------------------------------

static const char* SPOOLS =
    "[{\"id\":11,\"registered\":\"2025-01-02T10:00:00\",\"first_used\":null,"
    "\"filament\":{\"id\":3,\"name\":\"PLA Silk\",\"vendor\":{\"id\":2,\"name\":\"Prusament\",\"extra\":{}},"
    "\"material\":\"PLA\",\"density\":1.24,\"diameter\":1.75,\"weight\":1000.0,"
    "\"settings_extruder_temp\":215,\"settings_bed_temp\":60,\"color_hex\":\"FF0000\","
    "\"extra\":{\"nfc_id\":\"\\\"04AABBCC\\\"\"}},"
    "\"remaining_weight\":750.5,\"archived\":false,"
    "\"extra\":{\"nfc_id\":\"\\\"04A1B2C3\\\"\",\"tag_format\":\"\\\"OpenPrintTag\\\"\"}},"
    "{\"id\":12,\"filament\":{\"id\":4,\"name\":\"PETG\",\"vendor\":null,\"material\":\"PETG\","
    "\"color_hex\":\"00FF00\"},\"remaining_weight\":100,\"archived\":true,"
    "\"extra\":{\"nfc_id\":\"\\\"04DDEEFF\\\"\"}},"
    "{\"extra\":{\"nfc_id\":\"04a1b2c3\"},\"archived\":false,\"id\":15,"
    "\"filament\":{\"id\":3,\"name\":\"PLA Silk\",\"material\":\"PLA\",\"color_hex\":\"FF0000\"}}]";

static const char* VENDORS =
    "[{\"id\":1,\"name\":\"Prusament\",\"extra\":{\"name\":\"Generic\"}},"
    "{\"id\":2,\"registered\":\"2025-01-01\",\"name\":\"Generic\",\"external_id\":null},"
    "{\"id\":3,\"name\":\"Polymaker\"}]";

static const char* FILAMENTS =
    "[{\"id\":20,\"name\":\"PLA Red\",\"material\":\"PLA\",\"color_hex\":\"#ff0000\","
    "\"vendor\":{\"id\":1,\"name\":\"PLA\"}},"
    "{\"id\":21,\"name\":\"PC-ABS\",\"material\":\"PC-ABS\",\"color_hex\":\"FF0000\"},"
    "{\"id\":22,\"vendor\":{\"name\":\"X\"},\"material\":\"pla\",\"color_hex\":\"FF0000AA\",\"name\":\"PLA Silk\"},"
    "{\"id\":23,\"name\":null,\"material\":\"PLA\",\"color_hex\":\"FF0000\"}]";

// --- Spool by nfc_id -------------------------------------------------------

static bool test_spool_ignores_filament_nfc_id() {
    Body b(SPOOLS);
    TEST_ASSERT_EQ(findSpoolIdByNfcId(b.src(), "04AABBCC"), kNotFound);  // only on the filament's extra
    return true;
}

static bool test_spool_highest_unarchived_match_wins() {
    Body b(SPOOLS);
    // 11 carries "\"04A1B2C3\"", 15 the unquoted lower-case form; 15 wins
    TEST_ASSERT_EQ(findSpoolIdByNfcId(b.src(), "04A1B2C3"), 15);
    return true;
}

static bool test_spool_archived_is_skipped() {
    Body b(SPOOLS);
    TEST_ASSERT_EQ(findSpoolIdByNfcId(b.src(), "04DDEEFF"), kNotFound);
    return true;
}

static bool test_spool_empty_list_is_not_found() {
    Body b(" [ ] ");
    TEST_ASSERT_EQ(findSpoolIdByNfcId(b.src(), "04A1B2C3"), kNotFound);
    return true;
}

static bool test_spool_truncated_list_fails() {
    std::string cut(SPOOLS);
    cut.resize(cut.size() - 40);
    Body b(cut.c_str());
    TEST_ASSERT_EQ(findSpoolIdByNfcId(b.src(), "04A1B2C3"), kFailed);
    return true;
}

static bool test_spool_cut_after_last_element_fails() {
    std::string cut(SPOOLS);
    cut.resize(cut.size() - 1);  // drop only the closing ']'
    Body b(cut.c_str());
    TEST_ASSERT_EQ(findSpoolIdByNfcId(b.src(), "04A1B2C3"), kFailed);
    return true;
}

static bool test_spool_error_object_fails() {
    Body b("{\"detail\":\"Not found\"}");
    TEST_ASSERT_EQ(findSpoolIdByNfcId(b.src(), "04A1B2C3"), kFailed);
    return true;
}

static bool test_spool_empty_body_fails() {
    Body b("");
    TEST_ASSERT_EQ(findSpoolIdByNfcId(b.src(), "04A1B2C3"), kFailed);
    return true;
}

static bool test_spool_null_extra_is_skipped() {
    Body b("[{\"id\":4,\"extra\":null,\"archived\":false},"
           "{\"id\":5,\"archived\":false,\"extra\":{\"nfc_id\":\"\\\"AA\\\"\"}}]");
    TEST_ASSERT_EQ(findSpoolIdByNfcId(b.src(), "AA"), 5);
    return true;
}

static bool test_lists_survive_any_delivery_size() {
    for (size_t chunk : {1, 2, 64, 100000}) {
        Body b(SPOOLS, chunk);
        TEST_ASSERT_EQ(findSpoolIdByNfcId(b.src(), "04A1B2C3"), 15);
    }
    return true;
}

static bool test_pretty_printed_list() {
    Body b("[\n  {\n    \"id\": 3,\n    \"name\": \"Polymaker\"\n  } ,\r\n\t{ \"id\": 4, \"name\": \"Elegoo\" }\n]\n");
    TEST_ASSERT_EQ(findVendorIdByName(b.src(), "elegoo"), 4);
    return true;
}

static bool test_non_object_element_fails() {
    Body b("[{\"id\":1,\"name\":\"A\"},2]");
    TEST_ASSERT_EQ(findVendorIdByName(b.src(), "B"), kFailed);
    return true;
}

// --- Vendor by name --------------------------------------------------------

static bool test_vendor_exact_case_insensitive_with_canonical_name() {
    Body b(VENDORS);
    char name[32] = "";
    TEST_ASSERT_EQ(findVendorIdByName(b.src(), "POLYMAKER", name, sizeof(name)), 3);
    TEST_ASSERT_STR_EQ(name, "Polymaker");
    return true;
}

static bool test_vendor_nested_name_is_ignored() {
    Body b(VENDORS);
    // vendor 1 has extra.name "Generic"; the real Generic is id 2
    TEST_ASSERT_EQ(findVendorIdByName(b.src(), "generic"), 2);
    return true;
}

static bool test_vendor_substring_is_not_a_match() {
    Body b(VENDORS);
    TEST_ASSERT_EQ(findVendorIdByName(b.src(), "Prusa"), kNotFound);
    return true;
}

static bool test_vendor_match_before_truncation_counts() {
    Body b("[{\"id\":1,\"name\":\"Prusament\"},{\"id\":2,\"na");
    TEST_ASSERT_EQ(findVendorIdByName(b.src(), "Prusament"), 1);
    return true;
}

static bool test_vendor_miss_on_truncated_list_fails() {
    Body b("[{\"id\":1,\"name\":\"Prusament\"},{\"id\":2,\"na");
    TEST_ASSERT_EQ(findVendorIdByName(b.src(), "Polymaker"), kFailed);
    return true;
}

// --- Filament --------------------------------------------------------------

static bool test_filament_exact_beats_earlier_loose() {
    Body b(FILAMENTS);
    // 20 is PLA+FF0000 but named "PLA Red"; 22 is the exact "PLA Silk"
    TEST_ASSERT_EQ(findFilamentId(b.src(), "PLA", "FF0000", "PLA Silk"), 22);
    return true;
}

static bool test_filament_loose_when_no_exact() {
    Body b(FILAMENTS);
    TEST_ASSERT_EQ(findFilamentId(b.src(), "PLA", "FF0000", "PLA Matte"), 20);
    return true;
}

static bool test_filament_bare_material_name() {
    Body b(FILAMENTS);
    // No target name: exact means unnamed or named after the material (23,
    // whose name is null; htcw_json used to read null as "null" and pick 20)
    TEST_ASSERT_EQ(findFilamentId(b.src(), "PLA", "FF0000", ""), 23);
    return true;
}

static bool test_filament_material_is_exact_not_substring() {
    Body b(FILAMENTS);
    TEST_ASSERT_EQ(findFilamentId(b.src(), "ABS", "FF0000", "ABS"), kNotFound);
    return true;
}

static bool test_filament_color_wildcard() {
    Body b(FILAMENTS);
    TEST_ASSERT_EQ(findFilamentId(b.src(), "PC-ABS", "", "PC-ABS"), 21);
    return true;
}

static bool test_filament_exact_before_truncation_counts() {
    Body b("[{\"id\":22,\"material\":\"PLA\",\"color_hex\":\"FF0000\",\"name\":\"PLA Silk\"},{\"id\":2");
    TEST_ASSERT_EQ(findFilamentId(b.src(), "PLA", "FF0000", "PLA Silk"), 22);
    return true;
}

static bool test_filament_loose_on_truncated_list_fails() {
    Body b("[{\"id\":20,\"material\":\"PLA\",\"color_hex\":\"FF0000\",\"name\":\"Red\"},{\"id\":2");
    TEST_ASSERT_EQ(findFilamentId(b.src(), "PLA", "FF0000", "PLA Silk"), kFailed);
    return true;
}

// --- Picker cache ----------------------------------------------------------

static bool test_cache_reads_all_fields() {
    Body b(SPOOLS);
    CachedSpool out[4];
    size_t n = 0;
    TEST_ASSERT(parseSpoolCache(b.src(), out, 4, n) == CacheParse::Ok);
    TEST_ASSERT_EQ(n, (size_t)3);
    TEST_ASSERT_EQ(out[0].id, 11);
    TEST_ASSERT_FLOAT_NEAR(out[0].remaining_g, 750.5f, 0.01f);
    TEST_ASSERT_STR_EQ(out[0].vendor, "Prusament");
    TEST_ASSERT_STR_EQ(out[0].name, "PLA Silk");
    TEST_ASSERT_STR_EQ(out[0].material, "PLA");
    TEST_ASSERT_STR_EQ(out[0].color_hex, "FF0000");
    TEST_ASSERT_FLOAT_NEAR(out[0].initial_g, 1000.0f, 0.01f);
    TEST_ASSERT_FLOAT_NEAR(out[0].density, 1.24f, 0.001f);
    TEST_ASSERT_FLOAT_NEAR(out[0].diameter, 1.75f, 0.001f);
    TEST_ASSERT_EQ(out[0].extruder_temp, 215);
    TEST_ASSERT_EQ(out[0].bed_temp, 60);
    // null vendor and missing fields stay zero/empty
    TEST_ASSERT_EQ(out[1].id, 12);
    TEST_ASSERT_STR_EQ(out[1].vendor, "");
    TEST_ASSERT_FLOAT_NEAR(out[1].remaining_g, 100.0f, 0.01f);
    TEST_ASSERT_FLOAT_NEAR(out[1].density, 0.0f, 0.0001f);
    TEST_ASSERT_EQ(out[2].id, 15);
    TEST_ASSERT_FLOAT_NEAR(out[2].remaining_g, 0.0f, 0.0001f);
    return true;
}

static bool test_cache_truncates_long_strings() {
    Body b("[{\"id\":1,\"filament\":{\"name\":\"An extraordinarily long filament name here\","
           "\"vendor\":{\"name\":\"A vendor with a very long name\"}}}]");
    CachedSpool out[1];
    size_t n = 0;
    TEST_ASSERT(parseSpoolCache(b.src(), out, 1, n) == CacheParse::Ok);
    TEST_ASSERT_STR_EQ(out[0].name, "An extraordinarily long filamen");
    TEST_ASSERT_STR_EQ(out[0].vendor, "A vendor with a very lo");
    return true;
}

static bool test_cache_null_name_is_empty() {
    Body b("[{\"id\":1,\"filament\":{\"name\":null,\"material\":\"PLA\",\"vendor\":{\"name\":null}}}]");
    CachedSpool out[1];
    size_t n = 0;
    TEST_ASSERT(parseSpoolCache(b.src(), out, 1, n) == CacheParse::Ok);
    TEST_ASSERT_STR_EQ(out[0].name, "");
    TEST_ASSERT_STR_EQ(out[0].vendor, "");
    TEST_ASSERT_STR_EQ(out[0].material, "PLA");
    return true;
}

static bool test_spool_matches_only_quoted_form() {
    Body b("[{\"id\":7,\"archived\":false,\"extra\":{\"nfc_id\":\"\\\"04ab\\\"\"}}]");
    TEST_ASSERT_EQ(findSpoolIdByNfcId(b.src(), "04AB"), 7);
    return true;
}

static bool test_cache_exactly_at_cap_is_ok() {
    Body b("[{\"id\":1},{\"id\":2}]");
    CachedSpool out[2];
    size_t n = 0;
    TEST_ASSERT(parseSpoolCache(b.src(), out, 2, n) == CacheParse::Ok);
    TEST_ASSERT_EQ(n, (size_t)2);
    return true;
}

static bool test_cache_over_cap() {
    Body b("[{\"id\":1},{\"id\":2},{\"id\":3}]");
    CachedSpool out[2];
    size_t n = 0;
    TEST_ASSERT(parseSpoolCache(b.src(), out, 2, n) == CacheParse::OverCap);
    return true;
}

static bool test_cache_truncated_fails() {
    Body b("[{\"id\":1},{\"id\":2,\"filament\":{\"name\":\"PL");
    CachedSpool out[4];
    size_t n = 0;
    TEST_ASSERT(parseSpoolCache(b.src(), out, 4, n) == CacheParse::Failed);
    return true;
}

// --- Created ids -----------------------------------------------------------

static bool test_created_id() {
    int id = 0;
    TEST_ASSERT(parseCreatedId("{\"id\":42,\"name\":\"x\",\"extra\":{}}", id));
    TEST_ASSERT_EQ(id, 42);
    TEST_ASSERT(!parseCreatedId("{\"name\":\"x\"}", id));
    TEST_ASSERT(!parseCreatedId("not json", id));
    return true;
}

// --- Stale nfc_id sweep ----------------------------------------------------

struct Patch { int id; std::string body; };

static bool sweep(const char* json, const char* uuid, int keep, size_t max, std::vector<Patch>& out) {
    auto onMatch = [&](int id, const JsonDocument& patch) {
        std::string s;
        serializeJson(patch, s);
        out.push_back({id, s});
    };
    Body b(json);
    return forEachStaleNfcSpool(b.src(), uuid, keep, max, onMatch);
}

static bool test_sweep_clears_other_unarchived_owners() {
    std::vector<Patch> p;
    TEST_ASSERT(sweep(SPOOLS, "04A1B2C3", 15, 8, p));
    TEST_ASSERT_EQ(p.size(), (size_t)1);
    TEST_ASSERT_EQ(p[0].id, 11);
    // other extras ride along; nfc_id and nfc_link are blanked
    TEST_ASSERT_STR_EQ(p[0].body.c_str(),
        "{\"extra\":{\"nfc_id\":\"\\\"\\\"\",\"tag_format\":\"\\\"OpenPrintTag\\\"\",\"nfc_link\":\"\\\"\\\"\"}}");
    return true;
}

static bool test_sweep_respects_bound() {
    std::vector<Patch> p;
    TEST_ASSERT(sweep("[{\"id\":1,\"extra\":{\"nfc_id\":\"A\"}},{\"id\":2,\"extra\":{\"nfc_id\":\"A\"}},"
                      "{\"id\":3,\"extra\":{\"nfc_id\":\"A\"}}]", "A", -1, 2, p));
    TEST_ASSERT_EQ(p.size(), (size_t)2);
    TEST_ASSERT_EQ(p[1].id, 2);
    return true;
}

static bool test_sweep_truncated_after_match_fails() {
    std::vector<Patch> p;
    TEST_ASSERT(!sweep("[{\"id\":1,\"extra\":{\"nfc_id\":\"A\"}},{\"id\":2,\"ext", "A", -1, 8, p));
    return true;
}

static bool test_sweep_malformed_fails() {
    std::vector<Patch> p;
    TEST_ASSERT(!sweep("[{\"id\":1,", "A", -1, 8, p));
    TEST_ASSERT_EQ(p.size(), (size_t)0);
    return true;
}

int main() {
    printf("=== Spoolman response parser tests ===\n");
    RUN_TEST(test_spool_ignores_filament_nfc_id);
    RUN_TEST(test_spool_matches_only_quoted_form);
    RUN_TEST(test_spool_highest_unarchived_match_wins);
    RUN_TEST(test_spool_archived_is_skipped);
    RUN_TEST(test_spool_empty_list_is_not_found);
    RUN_TEST(test_spool_truncated_list_fails);
    RUN_TEST(test_spool_cut_after_last_element_fails);
    RUN_TEST(test_spool_error_object_fails);
    RUN_TEST(test_spool_empty_body_fails);
    RUN_TEST(test_spool_null_extra_is_skipped);
    RUN_TEST(test_lists_survive_any_delivery_size);
    RUN_TEST(test_pretty_printed_list);
    RUN_TEST(test_non_object_element_fails);
    RUN_TEST(test_vendor_exact_case_insensitive_with_canonical_name);
    RUN_TEST(test_vendor_nested_name_is_ignored);
    RUN_TEST(test_vendor_substring_is_not_a_match);
    RUN_TEST(test_vendor_match_before_truncation_counts);
    RUN_TEST(test_vendor_miss_on_truncated_list_fails);
    RUN_TEST(test_filament_exact_beats_earlier_loose);
    RUN_TEST(test_filament_loose_when_no_exact);
    RUN_TEST(test_filament_bare_material_name);
    RUN_TEST(test_filament_material_is_exact_not_substring);
    RUN_TEST(test_filament_color_wildcard);
    RUN_TEST(test_filament_exact_before_truncation_counts);
    RUN_TEST(test_filament_loose_on_truncated_list_fails);
    RUN_TEST(test_cache_reads_all_fields);
    RUN_TEST(test_cache_truncates_long_strings);
    RUN_TEST(test_cache_null_name_is_empty);
    RUN_TEST(test_cache_exactly_at_cap_is_ok);
    RUN_TEST(test_cache_over_cap);
    RUN_TEST(test_cache_truncated_fails);
    RUN_TEST(test_created_id);
    RUN_TEST(test_sweep_clears_other_unarchived_owners);
    RUN_TEST(test_sweep_respects_bound);
    RUN_TEST(test_sweep_truncated_after_match_fails);
    RUN_TEST(test_sweep_malformed_fails);
    print_test_summary();
    return _tests_failed == 0 ? 0 : 1;
}
