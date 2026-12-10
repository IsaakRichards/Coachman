// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// TLS 1.2 over memory buffers. Android Auto tunnels the TLS handshake inside
// SSL_HANDSHAKE control messages, and encrypts each frame's payload as TLS
// application data. The phone is the TLS server; the head unit is the client.
#pragma once

#include "coachman/Bytes.h"

#include <ctime>
#include <string>

typedef struct ssl_ctx_st SSL_CTX;
typedef struct ssl_st SSL;
typedef struct bio_st BIO;

namespace coachman {

class TlsEngine
{
public:
    enum class Role { Server, Client };

    TlsEngine() = default;
    ~TlsEngine();
    TlsEngine(const TlsEngine &) = delete;
    TlsEngine &operator=(const TlsEngine &) = delete;

    // certPem/keyPem may be empty for a client that presents no certificate.
    bool init(Role role, const std::string &certPem, const std::string &keyPem, std::string &error);

    // Feed handshake bytes from the peer (empty to start as client); out receives bytes to send.
    bool handshake(const Bytes &in, Bytes &out, std::string &error);
    bool established() const { return m_established; }

    bool encrypt(const Bytes &plain, Bytes &cipher);
    bool decrypt(const Bytes &cipher, Bytes &plain);

    // SHA-256 fingerprint (colon-separated hex) and subject of the peer certificate, if any.
    std::string peerFingerprint() const;
    std::string peerSubject() const;

    static std::string lastOpenSslError();

private:
    void drain(Bytes &out);
    void cleanup();

    SSL_CTX *m_ctx = nullptr;
    SSL *m_ssl = nullptr;
    BIO *m_in = nullptr;  // network -> TLS
    BIO *m_out = nullptr; // TLS -> network
    bool m_established = false;
};

// Loads a PEM certificate chain and matching private key from disk.
bool loadCertificateFiles(const std::string &certPath, const std::string &keyPath,
                          std::string &certPem, std::string &keyPem, std::string &error);

// Validates that certPem and keyPem parse and match, and extracts the leaf
// certificate's notAfter expiration timestamp (UTC).
bool validateCertificatePair(const std::string &certPem, const std::string &keyPem,
                             std::time_t &notAfterUtc, std::string &error);

// Generates an RSA-2048 self-signed certificate. Fine for the test head unit and
// for trying head units that do not check the issuer; real cars need a
// certificate they trust (see README).
bool generateSelfSignedCertificate(const std::string &commonName, std::string &certPem,
                                   std::string &keyPem, std::string &error);

} // namespace coachman
