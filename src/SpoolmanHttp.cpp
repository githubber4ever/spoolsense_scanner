#include "SpoolmanHttp.h"
#include "ConfigurationManager.h"

// Error and info responses are small; a response this big is not one of ours.
static constexpr size_t kMaxResponseBytes = 32768;

SpoolmanHttp& SpoolmanHttp::instance() {
    static SpoolmanHttp inst;
    return inst;
}

// The socket follows the URL's scheme and the certificate setting; a change
// to either (config saved from the web UI) starts a fresh connection.
bool SpoolmanHttp::ensureClient(const char* url) {
    const bool tls = isHttpsUrl(url);
    const bool skipCert = ConfigurationManager::getInstance().isSpoolmanCertCheckSkipped();
    if (client_ && tls == clientIsTls_ && skipCert == clientSkipsCert_) return true;
    close();
    // http_ still points at the old client until the next begin(), which
    // always comes before any other use
    client_ = makeHttpClient(tls, skipCert);
    clientIsTls_ = tls;
    clientSkipsCert_ = skipCert;
    return client_ != nullptr;
}

int SpoolmanHttp::attempt(const char* method, const char* url, const char* json, uint32_t timeoutMs) {
    if (!http_.begin(*client_, url)) return HTTPC_ERROR_CONNECTION_REFUSED;
    http_.setReuse(true);
    // Connecting never waits longer than the request may take, except for the
    // TLS handshake, which needs its floor
    const uint32_t plainConnectMs = timeoutMs < kMaxConnectMs ? timeoutMs : kMaxConnectMs;
    http_.setConnectTimeout(static_cast<int32_t>(connectTimeoutFor(url, plainConnectMs)));
    http_.setTimeout(static_cast<uint16_t>(timeoutMs));
    static const char* kResponseHeaders[] = {"Transfer-Encoding"};
    http_.collectHeaders(kResponseHeaders, 1);
    if (json != nullptr) http_.addHeader("Content-Type", "application/json");
    return http_.sendRequest(method, reinterpret_cast<uint8_t*>(const_cast<char*>(json)),
                             json != nullptr ? strlen(json) : 0);
}

int SpoolmanHttp::send(const char* method, const char* path, const char* json, uint32_t timeoutMs) {
    char url[256];
    const char* base = ConfigurationManager::getInstance().getSpoolmanURL();
    int n = snprintf(url, sizeof(url), "%s%s", base, path);
    if (n < 0 || n >= static_cast<int>(sizeof(url))) return HTTPC_ERROR_CONNECTION_REFUSED;
    if (!ensureClient(url)) return HTTPC_ERROR_CONNECTION_REFUSED;

    // Don't race the server's keep-alive timeout with an old socket
    if (client_->connected() && millis() - lastUsedMs_ >= kStaleMs) close();

    const bool reused = client_->connected();
    int code = attempt(method, url, json, timeoutMs);

    // A kept-alive socket the server has just dropped fails on first use;
    // retry once on a fresh one. Writes only when nothing reached the server.
    const bool nothingSent = code == HTTPC_ERROR_CONNECTION_REFUSED ||
                             code == HTTPC_ERROR_SEND_HEADER_FAILED;
    if (code < 0 && reused && (strcmp(method, "GET") == 0 || nothingSent)) {
        close();
        code = attempt(method, url, json, timeoutMs);
    }
    return code;
}

void SpoolmanHttp::startBody(int code, uint32_t timeoutMs) {
    contentLength_ = http_.getSize();
    HttpFraming framing;
    if (code == 204 || code == 304) {
        framing = HttpFraming::Length;
        contentLength_ = 0;
    } else if (http_.header("Transfer-Encoding").indexOf("chunked") >= 0) {
        framing = HttpFraming::Chunked;
    } else if (contentLength_ >= 0) {
        framing = HttpFraming::Length;
    } else {
        framing = HttpFraming::UntilClose;
    }
    socket_.reset(new NetworkSocket{*client_});
    body_.reset(new Body(*socket_, framing, contentLength_ > 0 ? contentLength_ : 0, timeoutMs));
}

// Keeps the socket only when this response was read to its very end, so the
// next one starts clean. HTTPClient adds its own conditions (HTTP/1.0,
// "Connection: close").
void SpoolmanHttp::endResponse(bool reusable) {
    body_.reset();
    socket_.reset();
    // Without a client, http_ may still point at a destroyed one (see
    // ensureClient); nothing is open, and end() would dereference it
    if (!client_) {
        idleOpen_ = false;
        return;
    }
    if (!reusable) http_.setReuse(false);
    http_.end();
    http_.setReuse(true);
    lastUsedMs_ = millis();
    idleOpen_ = true;
}

int SpoolmanHttp::request(const char* method, const char* path, const char* json,
                          String& response, uint32_t timeoutMs) {
    response = "";
    int code = send(method, path, json, timeoutMs);
    if (code <= 0) {
        endResponse(false);
        return code;
    }
    startBody(code, timeoutMs);
    if (contentLength_ > 0 && static_cast<size_t>(contentLength_) <= kMaxResponseBytes) {
        response.reserve(contentLength_);
    }
    char buf[256];
    size_t got;
    while ((got = body_->readBytes(buf, sizeof(buf))) > 0 &&
           response.length() + got <= kMaxResponseBytes) {
        response.concat(buf, got);
    }
    const bool complete = body_->atEnd();
    const bool reusable = complete && body_->framing() != HttpFraming::UntilClose;
    endResponse(reusable);
    // A half-read body is a transport failure, not a short answer
    return complete ? code : HTTPC_ERROR_READ_TIMEOUT;
}

int SpoolmanHttp::get(const char* path, String& response, uint32_t timeoutMs) {
    return request("GET", path, nullptr, response, timeoutMs);
}

int SpoolmanHttp::post(const char* path, const char* json, String& response, uint32_t timeoutMs) {
    return request("POST", path, json, response, timeoutMs);
}

int SpoolmanHttp::patch(const char* path, const char* json, String& response, uint32_t timeoutMs) {
    return request("PATCH", path, json, response, timeoutMs);
}

int SpoolmanHttp::openStream(const char* path, uint32_t timeoutMs) {
    int code = send("GET", path, nullptr, timeoutMs);
    if (code > 0) startBody(code, timeoutMs);
    return code;
}

// A caller that stopped early (a match half-way down the list) leaves the
// rest unread: drain it if that is cheap, otherwise drop the socket.
void SpoolmanHttp::closeStream() {
    bool reusable = false;
    if (body_) {
        reusable = body_->atEnd() || (!body_->failed() && body_->skipRest(kMaxDrainBytes));
        reusable = reusable && body_->framing() != HttpFraming::UntilClose;
    }
    endResponse(reusable);
}

void SpoolmanHttp::close() {
    body_.reset();
    socket_.reset();
    if (client_) {
        http_.setReuse(false);
        http_.end();
        http_.setReuse(true);
        client_->stop();
    }
    idleOpen_ = false;
}

void SpoolmanHttp::reapIdle(uint32_t idleMs) {
    if (!idleOpen_ || body_) return;
    if (millis() - lastUsedMs_ < idleMs) return;
    close();
}
