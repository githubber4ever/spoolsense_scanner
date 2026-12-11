#pragma once
// Outbound HTTP(S) for service URLs (Spoolman, Moonraker, PrusaLink): the
// URL's scheme picks the socket, so each service is plain or TLS on its own.
//
// An https:// connection verifies the server against the pinned roots in
// OtaRootCerts.h (Let's Encrypt ISRG X1/X2, Sectigo/USERTrust, DigiCert: the
// CAs behind most public certificates), unless that service is set to accept
// any certificate, for self-signed LAN servers.

#include <cstdint>
#include <strings.h>

inline bool isHttpsUrl(const char* url) {
    return url != nullptr && strncasecmp(url, "https://", 8) == 0;
}

// A TLS handshake on an ESP32 takes about 1-2 s; plain-HTTP timeouts tuned
// for a LAN (Moonraker's 1 s connect) would cut it off.
inline uint32_t connectTimeoutFor(const char* url, uint32_t plainMs) {
    constexpr uint32_t kTlsMinMs = 5000;
    return isHttpsUrl(url) && plainMs < kTlsMinMs ? kTlsMinMs : plainMs;
}

#ifndef NATIVE_TEST
#include <Arduino.h>
#include <NetworkClient.h>
#include <NetworkClientSecure.h>
#include <memory>
#include "OtaRootCerts.h"

inline std::unique_ptr<NetworkClient> makeHttpClient(bool tls, bool skipCertCheck) {
    if (!tls) return std::unique_ptr<NetworkClient>(new NetworkClient());
    auto* secure = new NetworkClientSecure();
    if (skipCertCheck) secure->setInsecure();
    else secure->setCACert(OTA_ROOT_CA_PEM);
    return std::unique_ptr<NetworkClient>(secure);
}

// The socket for this URL's scheme.
inline std::unique_ptr<NetworkClient> makeHttpClient(const char* url, bool skipCertCheck) {
    return makeHttpClient(isHttpsUrl(url), skipCertCheck);
}

// HttpBodyReader's socket on top of a NetworkClient. NetworkClientSecure's
// read() returns -1 while nothing has arrived, which NetworkClient::readBytes
// takes for an error, so waiting is done here by polling available().
struct NetworkSocket {
    NetworkClient& client;

    int available() { return client.available(); }
    int read(uint8_t* buf, size_t n) { return client.read(buf, n); }
    bool connected() { return client.connected(); }
    bool waitForData(uint32_t timeoutMs) {
        const uint32_t start = millis();
        while (client.available() <= 0) {
            if (!client.connected() || millis() - start >= timeoutMs) return client.available() > 0;
            delay(1);
        }
        return true;
    }
};
#endif
