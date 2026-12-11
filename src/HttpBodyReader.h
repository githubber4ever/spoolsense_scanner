#pragma once
// Reads one HTTP response body off a socket, removing chunked framing, and
// stops exactly at its end so a kept-alive socket can carry the next request.
//
// HTTPClient's getStreamPtr() hands out the raw socket, framing included, and
// its own decoder (writeToStream) only pushes into a Stream; pull parsers need
// this. Unlike writeToStream it also reads the chunked trailer and final CRLF,
// so nothing of this response is left for the next one to trip over.
//
// Socket needs:
//   int  available();                      bytes readable without waiting
//   int  read(uint8_t* buf, size_t n);     called with n <= available()
//   bool waitForData(uint32_t timeoutMs);  true once available() > 0
//   bool connected();                      false once closed by the peer

#include <cstddef>
#include <cstdint>

enum class HttpFraming {
    Length,      // Content-Length bytes
    Chunked,     // Transfer-Encoding: chunked
    UntilClose,  // neither: the body ends when the server closes (not reusable)
};

template <typename Socket>
class HttpBodyReader {
public:
    HttpBodyReader(Socket& socket, HttpFraming framing, size_t contentLength, uint32_t timeoutMs)
        : sock_(socket), framing_(framing), left_(contentLength), timeoutMs_(timeoutMs) {
        if (framing == HttpFraming::Chunked) state_ = State::ChunkSize;
        else if (framing == HttpFraming::Length && contentLength == 0) state_ = State::Done;
    }

    // 1..n decoded body bytes; 0 at the end of the body, or on a framing
    // error or stall (failed() tells which).
    size_t readBytes(char* out, size_t n) {
        while (n > 0) {
            switch (state_) {
                case State::Data: {
                    size_t want = n;
                    if (framing_ != HttpFraming::UntilClose && want > left_) want = left_;
                    size_t got = readRaw(out, want);
                    if (got == 0) {
                        if (framing_ == HttpFraming::UntilClose && !sock_.connected()) state_ = State::Done;
                        else state_ = State::Failed;
                        return 0;
                    }
                    if (framing_ != HttpFraming::UntilClose) {
                        left_ -= got;
                        if (left_ == 0) {
                            state_ = framing_ == HttpFraming::Chunked ? State::ChunkEnd : State::Done;
                        }
                    }
                    return got;
                }
                case State::ChunkSize:
                    if (!readChunkSize()) return 0;
                    break;
                case State::ChunkEnd:
                    if (!expectLineEnd()) return fail();
                    state_ = State::ChunkSize;
                    break;
                case State::Trailer:
                    if (!skipTrailer()) return fail();
                    state_ = State::Done;
                    break;
                case State::Done:
                case State::Failed:
                    return 0;
            }
        }
        return 0;
    }

    // Whole body read, trailer included: the socket is at the next response.
    bool atEnd() const { return state_ == State::Done; }
    bool failed() const { return state_ == State::Failed; }
    HttpFraming framing() const { return framing_; }

    // Reads and drops what is left, up to maxBytes, so a caller that stopped
    // early can still reuse the socket. True when the end was reached.
    bool skipRest(size_t maxBytes) {
        char scratch[64];
        size_t skipped = 0;
        while (skipped <= maxBytes) {
            size_t got = readBytes(scratch, sizeof(scratch));
            if (got == 0) break;
            skipped += got;
        }
        return atEnd();
    }

private:
    enum class State { Data, ChunkSize, ChunkEnd, Trailer, Done, Failed };

    static constexpr size_t kMaxLine = 256;      // chunk-size line incl. extensions
    static constexpr size_t kMaxTrailer = 4096;  // all trailer fields together

    size_t readRaw(char* buf, size_t n) {
        if (!sock_.waitForData(timeoutMs_)) return 0;
        size_t avail = static_cast<size_t>(sock_.available());
        if (n > avail) n = avail;
        int got = sock_.read(reinterpret_cast<uint8_t*>(buf), n);
        return got > 0 ? static_cast<size_t>(got) : 0;
    }

    int readByte() {
        char c;
        return readRaw(&c, 1) == 1 ? static_cast<unsigned char>(c) : -1;
    }

    size_t fail() {
        state_ = State::Failed;
        return 0;
    }

    static int hexValue(int c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    }

    // "1a;ext=x\r\n": hex size, optional extensions (ignored), CRLF.
    bool readChunkSize() {
        size_t size = 0;
        size_t digits = 0;
        bool inDigits = true;
        for (size_t len = 0; len < kMaxLine; len++) {
            int c = readByte();
            if (c < 0) return fail();
            if (c == '\n') {
                if (digits == 0) return fail();
                left_ = size;
                state_ = size == 0 ? State::Trailer : State::Data;
                return true;
            }
            int v = inDigits ? hexValue(c) : -1;
            if (v >= 0) {
                if (++digits > 7) return fail();  // > 256 MB: not a real chunk
                size = size * 16 + static_cast<size_t>(v);
            } else {
                inDigits = false;  // ';' extensions, whitespace or the '\r'
            }
        }
        return fail();
    }

    bool expectLineEnd() {
        int c = readByte();
        if (c == '\r') c = readByte();
        return c == '\n';
    }

    // Trailer fields up to the empty line that ends the message.
    bool skipTrailer() {
        size_t lineLen = 0;
        for (size_t total = 0; total < kMaxTrailer; total++) {
            int c = readByte();
            if (c < 0) return false;
            if (c == '\n') {
                if (lineLen == 0) return true;
                lineLen = 0;
            } else if (c != '\r') {
                lineLen++;
            }
        }
        return false;
    }

    Socket& sock_;
    HttpFraming framing_;
    State state_ = State::Data;
    size_t left_;  // Length: body bytes left; Chunked: bytes left in this chunk
    uint32_t timeoutMs_;
};
