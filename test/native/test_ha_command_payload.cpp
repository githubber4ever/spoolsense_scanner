// Home Assistant command payload parsing (write_tag / update_remaining):
// top-level fields only, typed numbers, empty strings count as absent.
#include "HACommandPayload.h"
#include "test_helpers.h"

static bool test_full_payload() {
    ParsedHACommandPayload p;
    TEST_ASSERT(parseHACommandPayload(
        "{\"uid\":\"04A1B2C3\",\"filament_type\":\"PLA\",\"color\":\"#FF0000\","
        "\"manufacturer\":\"Prusament\",\"initial_weight_g\":1000,\"remaining_g\":512.5,"
        "\"spoolman_id\":17}", p));
    TEST_ASSERT(p.has_uid);
    TEST_ASSERT_STR_EQ(p.uid, "04A1B2C3");
    TEST_ASSERT_STR_EQ(p.filament_type, "PLA");
    TEST_ASSERT_STR_EQ(p.color, "#FF0000");
    TEST_ASSERT_STR_EQ(p.manufacturer, "Prusament");
    TEST_ASSERT(p.has_initial_weight_g);
    TEST_ASSERT_FLOAT_NEAR(p.initial_weight_g, 1000.0f, 0.01f);
    TEST_ASSERT(p.has_remaining_g);
    TEST_ASSERT_FLOAT_NEAR(p.remaining_g, 512.5f, 0.01f);
    TEST_ASSERT(p.has_spoolman_id);
    TEST_ASSERT_EQ(p.spoolman_id, 17);
    return true;
}

static bool test_absent_fields_keep_defaults() {
    ParsedHACommandPayload p;
    TEST_ASSERT(parseHACommandPayload("{\"remaining_g\":10}", p));
    TEST_ASSERT(!p.has_uid);
    TEST_ASSERT(!p.has_spoolman_id);
    TEST_ASSERT_EQ(p.spoolman_id, -1);
    TEST_ASSERT(p.has_remaining_g);
    return true;
}

static bool test_nested_fields_are_ignored() {
    ParsedHACommandPayload p;
    TEST_ASSERT(parseHACommandPayload("{\"meta\":{\"uid\":\"NESTED\",\"remaining_g\":1},\"uid\":\"TOP\"}", p));
    TEST_ASSERT_STR_EQ(p.uid, "TOP");
    TEST_ASSERT(!p.has_remaining_g);
    return true;
}

static bool test_empty_string_counts_as_absent() {
    ParsedHACommandPayload p;
    TEST_ASSERT(parseHACommandPayload("{\"uid\":\"\",\"color\":\"\"}", p));
    TEST_ASSERT(!p.has_uid);
    TEST_ASSERT(!p.has_color);
    return true;
}

static bool test_wrong_types_are_ignored() {
    ParsedHACommandPayload p;
    TEST_ASSERT(parseHACommandPayload(
        "{\"spoolman_id\":17.0,\"remaining_g\":\"12\",\"initial_weight_g\":true}", p));
    TEST_ASSERT(!p.has_spoolman_id);
    TEST_ASSERT_EQ(p.spoolman_id, -1);
    TEST_ASSERT(!p.has_remaining_g);
    TEST_ASSERT(!p.has_initial_weight_g);
    return true;
}

static bool test_long_strings_are_truncated() {
    ParsedHACommandPayload p;
    TEST_ASSERT(parseHACommandPayload("{\"filament_type\":\"PLA-CF-SUPER-LONG-NAME\"}", p));
    TEST_ASSERT_STR_EQ(p.filament_type, "PLA-CF-SUPER-LO");
    return true;
}

static bool test_non_object_is_rejected() {
    ParsedHACommandPayload p;
    TEST_ASSERT(!parseHACommandPayload("[1,2]", p));
    TEST_ASSERT(!parseHACommandPayload("", p));
    return true;
}

int main() {
    printf("=== HA command payload tests ===\n");
    RUN_TEST(test_full_payload);
    RUN_TEST(test_absent_fields_keep_defaults);
    RUN_TEST(test_nested_fields_are_ignored);
    RUN_TEST(test_empty_string_counts_as_absent);
    RUN_TEST(test_wrong_types_are_ignored);
    RUN_TEST(test_long_strings_are_truncated);
    RUN_TEST(test_non_object_is_rejected);
    print_test_summary();
    return _tests_failed == 0 ? 0 : 1;
}
