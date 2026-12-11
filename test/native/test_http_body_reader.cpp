// HTTP body framing for kept-alive sockets: Content-Length, chunked (with
// extensions and trailers) and read-until-close bodies; the reader must stop
// exactly at the end of the body so the next response on the socket is intact.
#include "HttpBodyReader.h"
#include "HttpTransport.h"
#include "SpoolmanResponseParsers.h"
#include "test_helpers.h"
#include <string>

// Bytes arriving `step` at a time; once used up the peer has closed (or, with
// stallAtEnd, stays open and silent, as a kept-alive server does).
struct FakeSocket {
    std::string data;
    size_t pos = 0;
    size_t step;
    size_t arrived;
    bool stallAtEnd;

    FakeSocket(std::string d, size_t s = 1000000, bool stall = false)
        : data(std::move(d)), step(s), arrived(0), stallAtEnd(stall) {}

    int available() { return static_cast<int>(arrived - pos); }
    int read(uint8_t* buf, size_t n) {
        memcpy(buf, data.data() + pos, n);
        pos += n;
        return static_cast<int>(n);
    }
    bool waitForData(uint32_t) {
        if (arrived == pos && arrived < data.size()) {
            arrived = std::min(data.size(), arrived + step);
        }
        return available() > 0;
    }
    bool connected() { return stallAtEnd || pos < data.size(); }
    std::string rest() const { return data.substr(pos); }
};

using Reader = HttpBodyReader<FakeSocket>;

static std::string readAll(Reader& r, size_t chunk = 64) {
    std::string out;
    char buf[64];
    size_t got;
    while ((got = r.readBytes(buf, chunk)) > 0) out.append(buf, got);
    return out;
}

static const char* NEXT = "HTTP/1.1 200 OK\r\n";

static bool test_length_body_stops_at_end() {
    FakeSocket s(std::string("{\"id\":1}") + NEXT, 3, true);
    Reader r(s, HttpFraming::Length, 8, 1000);
    TEST_ASSERT(readAll(r) == "{\"id\":1}");
    TEST_ASSERT(r.atEnd());
    TEST_ASSERT(s.rest() == NEXT);
    return true;
}

static bool test_empty_length_body() {
    FakeSocket s(NEXT, 1000, true);
    Reader r(s, HttpFraming::Length, 0, 1000);
    TEST_ASSERT(readAll(r).empty());
    TEST_ASSERT(r.atEnd());
    TEST_ASSERT(s.rest() == NEXT);
    return true;
}

static bool test_chunked_body_with_extensions_and_trailer() {
    FakeSocket s(std::string("1B;name=value\r\n[{\"id\":1},{\"id\":2},{\"id\":3}\r\n"
                             "1\r\n]\r\n0\r\nX-Checksum: abc\r\n\r\n") + NEXT, 5, true);
    Reader r(s, HttpFraming::Chunked, 0, 1000);
    TEST_ASSERT(readAll(r) == "[{\"id\":1},{\"id\":2},{\"id\":3}]");
    TEST_ASSERT(r.atEnd());
    TEST_ASSERT(s.rest() == NEXT);
    return true;
}

static bool test_chunked_body_byte_by_byte() {
    FakeSocket s(std::string("4\r\nWiki\r\n5\r\npedia\r\n0\r\n\r\n") + NEXT, 1, true);
    Reader r(s, HttpFraming::Chunked, 0, 1000);
    TEST_ASSERT(readAll(r, 1) == "Wikipedia");
    TEST_ASSERT(r.atEnd());
    TEST_ASSERT(s.rest() == NEXT);
    return true;
}

static bool test_chunked_cut_off_fails() {
    FakeSocket s("a\r\n01234");  // peer closes mid-chunk
    Reader r(s, HttpFraming::Chunked, 0, 1000);
    readAll(r);
    TEST_ASSERT(r.failed());
    TEST_ASSERT(!r.atEnd());
    return true;
}

static bool test_chunked_missing_final_crlf_fails() {
    FakeSocket s("3\r\nabc\r\n0\r\n");  // closes before the empty line
    Reader r(s, HttpFraming::Chunked, 0, 1000);
    TEST_ASSERT(readAll(r) == "abc");
    TEST_ASSERT(r.failed());
    return true;
}

static bool test_bad_chunk_size_fails() {
    FakeSocket s("zz\r\nabc\r\n0\r\n\r\n");
    Reader r(s, HttpFraming::Chunked, 0, 1000);
    TEST_ASSERT(readAll(r).empty());
    TEST_ASSERT(r.failed());
    return true;
}

static bool test_chunk_without_crlf_after_data_fails() {
    FakeSocket s("3\r\nabcX0\r\n\r\n");
    Reader r(s, HttpFraming::Chunked, 0, 1000);
    readAll(r);
    TEST_ASSERT(r.failed());
    return true;
}

static bool test_until_close_reads_to_close() {
    FakeSocket s("[1,2,3]", 2);
    Reader r(s, HttpFraming::UntilClose, 0, 1000);
    TEST_ASSERT(readAll(r) == "[1,2,3]");
    TEST_ASSERT(r.atEnd());
    return true;
}

static bool test_length_body_cut_off_fails() {
    FakeSocket s("{\"id\"");
    Reader r(s, HttpFraming::Length, 8, 1000);
    readAll(r);
    TEST_ASSERT(r.failed());
    return true;
}

static bool test_skip_rest_makes_socket_reusable() {
    FakeSocket s(std::string("5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n") + NEXT, 4, true);
    Reader r(s, HttpFraming::Chunked, 0, 1000);
    char buf[3];
    TEST_ASSERT(r.readBytes(buf, 3) > 0);  // 1..3 bytes, whatever has arrived
    TEST_ASSERT(r.skipRest(1024));
    TEST_ASSERT(s.rest() == NEXT);
    return true;
}

static bool test_skip_rest_gives_up_past_limit() {
    std::string big(5000, 'x');
    FakeSocket s(big, 100, true);
    Reader r(s, HttpFraming::Length, big.size(), 1000);
    TEST_ASSERT(!r.skipRest(1024));
    return true;
}

static bool test_parser_reads_chunked_spool_list() {
    // A reverse-proxied Spoolman answering chunked, split mid-token
    FakeSocket s(std::string("10\r\n[{\"id\":4,\"extra\"\r\n"
                             "20\r\n:{\"nfc_id\":\"\\\"04AB\\\"\"},\"id2\":0}]\r\n"
                             "0\r\n\r\n") + NEXT, 3, true);
    Reader r(s, HttpFraming::Chunked, 0, 1000);
    TEST_ASSERT_EQ(spoolman_parse::findSpoolIdByNfcId(r, "04AB"), 4);
    TEST_ASSERT(r.skipRest(1024));
    TEST_ASSERT(s.rest() == NEXT);
    return true;
}

static bool test_https_detection_and_tls_timeout() {
    TEST_ASSERT(isHttpsUrl("https://spoolman.lan"));
    TEST_ASSERT(isHttpsUrl("HTTPS://spoolman.lan"));
    TEST_ASSERT(!isHttpsUrl("http://spoolman.lan"));
    TEST_ASSERT(!isHttpsUrl("httpsx"));
    TEST_ASSERT(!isHttpsUrl(nullptr));
    TEST_ASSERT_EQ(connectTimeoutFor("http://printer", 1000), (uint32_t)1000);
    TEST_ASSERT_EQ(connectTimeoutFor("https://printer", 1000), (uint32_t)5000);
    TEST_ASSERT_EQ(connectTimeoutFor("https://printer", 8000), (uint32_t)8000);
    return true;
}

int main() {
    printf("=== HTTP body reader tests ===\n");
    RUN_TEST(test_length_body_stops_at_end);
    RUN_TEST(test_empty_length_body);
    RUN_TEST(test_chunked_body_with_extensions_and_trailer);
    RUN_TEST(test_chunked_body_byte_by_byte);
    RUN_TEST(test_chunked_cut_off_fails);
    RUN_TEST(test_chunked_missing_final_crlf_fails);
    RUN_TEST(test_bad_chunk_size_fails);
    RUN_TEST(test_chunk_without_crlf_after_data_fails);
    RUN_TEST(test_until_close_reads_to_close);
    RUN_TEST(test_length_body_cut_off_fails);
    RUN_TEST(test_skip_rest_makes_socket_reusable);
    RUN_TEST(test_skip_rest_gives_up_past_limit);
    RUN_TEST(test_parser_reads_chunked_spool_list);
    RUN_TEST(test_https_detection_and_tls_timeout);
    print_test_summary();
    return _tests_failed == 0 ? 0 : 1;
}
