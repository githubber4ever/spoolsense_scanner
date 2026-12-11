#pragma once
// The one HTTP(S) connection to Spoolman, shared by the sync task, the web
// routes and diagnostics.
//
// HTTP/1.1 keep-alive lets a burst of requests (one scan's lookups and
// writes) share one TCP or TLS handshake. reapIdle() closes the connection
// soon after a burst so an idle TLS session (~40 KB) does not hold heap, and
// a request never reuses a socket old enough to race the server's own
// keep-alive timeout (uvicorn closes idle sockets after 5 s by default).
//
// Not thread-safe by design: every method requires g_httpMutex, which
// serializes all outbound HTTP.

#include <Arduino.h>
#include <HTTPClient.h>
#include <memory>
#include "HttpBodyReader.h"
#include "HttpTransport.h"

class SpoolmanHttp {
public:
    using Body = HttpBodyReader<NetworkSocket>;

    static SpoolmanHttp& instance();

    // `path` is appended to the configured Spoolman base URL. The response
    // body is read for any status (error details), empty on transport errors.
    // Returns the HTTP status, or a negative HTTPC_ERROR_* code.
    int get(const char* path, String& response, uint32_t timeoutMs = kDefaultTimeoutMs);
    int post(const char* path, const char* json, String& response,
             uint32_t timeoutMs = kDefaultTimeoutMs);
    int patch(const char* path, const char* json, String& response,
              uint32_t timeoutMs = kDefaultTimeoutMs);

    // Streamed GET for list endpoints: on 200, read the decoded body through
    // body(). Every openStream() must be followed by closeStream().
    int openStream(const char* path, uint32_t timeoutMs = kDefaultTimeoutMs);
    Body& body() { return *body_; }
    int contentLength() const { return contentLength_; }  // -1 if not sent
    void closeStream();

    // Drop the connection now (before OTA, which needs the heap).
    void close();
    // Close the connection if it has been unused for idleMs.
    void reapIdle(uint32_t idleMs = kReapIdleMs);

    static constexpr uint32_t kDefaultTimeoutMs = 10000;
    static constexpr uint32_t kReapIdleMs = 3000;
    static constexpr uint32_t kMaxConnectMs = 5000;  // HTTPClient's default
    static constexpr uint32_t kStaleMs = 4000;       // below uvicorn's 5 s keep-alive
    static constexpr size_t kMaxDrainBytes = 16384;  // cheaper to read than to re-handshake

private:
    SpoolmanHttp() = default;

    int send(const char* method, const char* path, const char* json, uint32_t timeoutMs);
    int attempt(const char* method, const char* url, const char* json, uint32_t timeoutMs);
    int request(const char* method, const char* path, const char* json, String& response,
                uint32_t timeoutMs);
    bool ensureClient(const char* url);
    void startBody(int code, uint32_t timeoutMs);
    void endResponse(bool reusable);

    std::unique_ptr<NetworkClient> client_;
    bool clientIsTls_ = false;
    bool clientSkipsCert_ = false;
    HTTPClient http_;
    std::unique_ptr<NetworkSocket> socket_;
    std::unique_ptr<Body> body_;
    int contentLength_ = -1;
    uint32_t lastUsedMs_ = 0;
    bool idleOpen_ = false;  // a socket may be open since the last request
};
