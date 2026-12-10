// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "coachman/Tls.h"

#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <ctime>
#include <fstream>
#include <memory>
#include <sstream>

namespace coachman {

namespace {

// The head unit's certificate is checked by the user (trust on first use), not by a CA list,
// so accept whatever it presents and expose its fingerprint instead.
int acceptAnyPeer(int, X509_STORE_CTX *)
{
    return 1;
}

X509 *peerCertificate(SSL *ssl)
{
#if OPENSSL_VERSION_NUMBER >= 0x30000000L
    return SSL_get1_peer_certificate(ssl);
#else
    return SSL_get_peer_certificate(ssl);
#endif
}

std::string bioToString(BIO *bio)
{
    char *data = nullptr;
    const long len = BIO_get_mem_data(bio, &data);
    return std::string(data, size_t(len));
}

bool readFileToString(const std::string &path, std::string &out, std::string &error)
{
    std::ifstream in(path, std::ios::in | std::ios::binary);
    if (!in) {
        error = "could not open file: " + path;
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    if (in.bad()) {
        error = "failed reading file: " + path;
        return false;
    }
    out = ss.str();
    if (out.empty()) {
        error = "file is empty: " + path;
        return false;
    }
    return true;
}

} // namespace

TlsEngine::~TlsEngine()
{
    cleanup();
}

void TlsEngine::cleanup()
{
    if (m_ssl)
        SSL_free(m_ssl); // also frees the BIOs
    if (m_ctx)
        SSL_CTX_free(m_ctx);
    m_ssl = nullptr;
    m_ctx = nullptr;
    m_in = m_out = nullptr;
    m_established = false;
}

std::string TlsEngine::lastOpenSslError()
{
    std::string msg;
    unsigned long code;
    while ((code = ERR_get_error()) != 0) {
        char buf[256];
        ERR_error_string_n(code, buf, sizeof buf);
        if (!msg.empty())
            msg += "; ";
        msg += buf;
    }
    return msg.empty() ? "unknown OpenSSL error" : msg;
}

bool TlsEngine::init(Role role, const std::string &certPem, const std::string &keyPem, std::string &error)
{
    cleanup();
    ERR_clear_error();

    m_ctx = SSL_CTX_new(TLS_method());
    if (!m_ctx) {
        error = lastOpenSslError();
        return false;
    }
    SSL_CTX_set_min_proto_version(m_ctx, TLS1_2_VERSION);
    SSL_CTX_set_max_proto_version(m_ctx, TLS1_2_VERSION);

    if (!certPem.empty()) {
        std::unique_ptr<BIO, decltype(&BIO_free)> cb(
            BIO_new_mem_buf(certPem.data(), int(certPem.size())), BIO_free);

        // Load leaf certificate
        X509 *cert = PEM_read_bio_X509(cb.get(), nullptr, nullptr, nullptr);
        if (!cert) {
            error = "could not read the certificate PEM: " + lastOpenSslError();
            cleanup();
            return false;
        }
        const int ok = SSL_CTX_use_certificate(m_ctx, cert);
        X509_free(cert);
        if (ok != 1) {
            error = lastOpenSslError();
            cleanup();
            return false;
        }

        // Load any remaining intermediate/root certificates in the PEM chain
        while (X509 *ca = PEM_read_bio_X509(cb.get(), nullptr, nullptr, nullptr)) {
            if (SSL_CTX_add_extra_chain_cert(m_ctx, ca) != 1) {
                X509_free(ca);
                error = "could not add intermediate certificate to chain: " + lastOpenSslError();
                cleanup();
                return false;
            }
            // Note: SSL_CTX_add_extra_chain_cert takes ownership of `ca` on success.
        }

        // Reaching EOF on the PEM BIO sets PEM_R_NO_START_LINE; clear it if expected.
        const unsigned long lastErr = ERR_peek_last_error();
        if (ERR_GET_LIB(lastErr) == ERR_LIB_PEM && ERR_GET_REASON(lastErr) == PEM_R_NO_START_LINE) {
            ERR_clear_error();
        } else if (lastErr != 0) {
            error = "error parsing certificate chain: " + lastOpenSslError();
            cleanup();
            return false;
        }

        // Load private key
        std::unique_ptr<BIO, decltype(&BIO_free)> kb(
            BIO_new_mem_buf(keyPem.data(), int(keyPem.size())), BIO_free);
        EVP_PKEY *key = PEM_read_bio_PrivateKey(kb.get(), nullptr, nullptr, nullptr);
        if (!key) {
            error = "could not read the private key PEM: " + lastOpenSslError();
            cleanup();
            return false;
        }
        const int kok = SSL_CTX_use_PrivateKey(m_ctx, key);
        EVP_PKEY_free(key);
        if (kok != 1 || SSL_CTX_check_private_key(m_ctx) != 1) {
            error = "certificate and private key do not match: " + lastOpenSslError();
            cleanup();
            return false;
        }
    } else if (role == Role::Server) {
        error = "a phone certificate and key are required";
        cleanup();
        return false;
    }

    if (role == Role::Server)
        SSL_CTX_set_verify(m_ctx, SSL_VERIFY_PEER, acceptAnyPeer); // ask the head unit for its cert
    else
        SSL_CTX_set_verify(m_ctx, SSL_VERIFY_NONE, nullptr);

    m_ssl = SSL_new(m_ctx);
    m_in = BIO_new(BIO_s_mem());
    m_out = BIO_new(BIO_s_mem());
    if (!m_ssl || !m_in || !m_out) {
        error = lastOpenSslError();
        if (!m_ssl) {
            BIO_free(m_in);
            BIO_free(m_out);
        }
        cleanup();
        return false;
    }
    SSL_set_bio(m_ssl, m_in, m_out);

    if (role == Role::Server)
        SSL_set_accept_state(m_ssl);
    else
        SSL_set_connect_state(m_ssl);
    return true;
}

void TlsEngine::drain(Bytes &out)
{
    uint8_t buf[4096];
    int n;
    while ((n = BIO_read(m_out, buf, sizeof buf)) > 0)
        out.insert(out.end(), buf, buf + n);
}

bool TlsEngine::handshake(const Bytes &in, Bytes &out, std::string &error)
{
    if (!m_ssl) {
        error = "TLS not initialised";
        return false;
    }
    if (!in.empty() && BIO_write(m_in, in.data(), int(in.size())) != int(in.size())) {
        error = "TLS buffer write failed";
        return false;
    }

    ERR_clear_error();
    const int r = SSL_do_handshake(m_ssl);
    drain(out);
    if (r == 1) {
        m_established = true;
        return true;
    }
    const int e = SSL_get_error(m_ssl, r);
    if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE)
        return true;

    error = "TLS handshake failed: " + lastOpenSslError();
    return false;
}

bool TlsEngine::encrypt(const Bytes &plain, Bytes &cipher)
{
    if (!m_established)
        return false;
    if (!plain.empty()) {
        ERR_clear_error();
        if (SSL_write(m_ssl, plain.data(), int(plain.size())) != int(plain.size()))
            return false;
    }
    drain(cipher);
    return true;
}

bool TlsEngine::decrypt(const Bytes &cipher, Bytes &plain)
{
    if (!m_established)
        return false;
    if (BIO_write(m_in, cipher.data(), int(cipher.size())) != int(cipher.size()))
        return false;

    uint8_t buf[16384];
    for (;;) {
        ERR_clear_error();
        const int n = SSL_read(m_ssl, buf, sizeof buf);
        if (n > 0) {
            plain.insert(plain.end(), buf, buf + n);
            continue;
        }
        const int e = SSL_get_error(m_ssl, n);
        return e == SSL_ERROR_WANT_READ || e == SSL_ERROR_ZERO_RETURN;
    }
}

std::string TlsEngine::peerFingerprint() const
{
    if (!m_ssl)
        return std::string();
    X509 *cert = peerCertificate(m_ssl);
    if (!cert)
        return std::string();
    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    X509_digest(cert, EVP_sha256(), md, &len);
    X509_free(cert);

    static const char digits[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned int i = 0; i < len; ++i) {
        if (i)
            out.push_back(':');
        out.push_back(digits[md[i] >> 4]);
        out.push_back(digits[md[i] & 0xf]);
    }
    return out;
}

std::string TlsEngine::peerSubject() const
{
    if (!m_ssl)
        return std::string();
    X509 *cert = peerCertificate(m_ssl);
    if (!cert)
        return std::string();
    std::unique_ptr<BIO, decltype(&BIO_free)> bio(BIO_new(BIO_s_mem()), BIO_free);
    X509_NAME_print_ex(bio.get(), X509_get_subject_name(cert), 0, XN_FLAG_ONELINE);
    X509_free(cert);
    return bioToString(bio.get());
}

bool loadCertificateFiles(const std::string &certPath, const std::string &keyPath,
                          std::string &certPem, std::string &keyPem, std::string &error)
{
    std::string c, k;
    if (!readFileToString(certPath, c, error))
        return false;
    if (!readFileToString(keyPath, k, error))
        return false;
    certPem = std::move(c);
    keyPem = std::move(k);
    return true;
}

bool validateCertificatePair(const std::string &certPem, const std::string &keyPem,
                             std::time_t &notAfterUtc, std::string &error)
{
    ERR_clear_error();

    std::unique_ptr<BIO, decltype(&BIO_free)> cb(
        BIO_new_mem_buf(certPem.data(), int(certPem.size())), BIO_free);
    std::unique_ptr<X509, decltype(&X509_free)> cert(
        PEM_read_bio_X509(cb.get(), nullptr, nullptr, nullptr), X509_free);
    if (!cert) {
        error = "invalid certificate PEM: " + TlsEngine::lastOpenSslError();
        return false;
    }

    std::unique_ptr<BIO, decltype(&BIO_free)> kb(
        BIO_new_mem_buf(keyPem.data(), int(keyPem.size())), BIO_free);
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(
        PEM_read_bio_PrivateKey(kb.get(), nullptr, nullptr, nullptr), EVP_PKEY_free);
    if (!key) {
        error = "invalid private key PEM: " + TlsEngine::lastOpenSslError();
        return false;
    }

    if (X509_check_private_key(cert.get(), key.get()) != 1) {
        error = "certificate and private key do not match: " + TlsEngine::lastOpenSslError();
        return false;
    }

    const ASN1_TIME *notAfter = X509_get0_notAfter(cert.get());
    std::tm tmUtc{};
    if (!notAfter || ASN1_TIME_to_tm(notAfter, &tmUtc) != 1) {
        error = "could not parse certificate expiration time";
        return false;
    }
    notAfterUtc = timegm(&tmUtc);
    return true;
}

bool generateSelfSignedCertificate(const std::string &commonName, std::string &certPem,
                                   std::string &keyPem, std::string &error)
{
    ERR_clear_error();
    EVP_PKEY *pkey = nullptr;
    {
        std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> kctx(
            EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr), EVP_PKEY_CTX_free);
        if (!kctx || EVP_PKEY_keygen_init(kctx.get()) <= 0
            || EVP_PKEY_CTX_set_rsa_keygen_bits(kctx.get(), 2048) <= 0
            || EVP_PKEY_keygen(kctx.get(), &pkey) <= 0) {
            error = "key generation failed: " + TlsEngine::lastOpenSslError();
            return false;
        }
    }
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(pkey, EVP_PKEY_free);
    std::unique_ptr<X509, decltype(&X509_free)> cert(X509_new(), X509_free);

    X509_set_version(cert.get(), 2);
    ASN1_INTEGER_set(X509_get_serialNumber(cert.get()), long(time(nullptr)));
    X509_gmtime_adj(X509_getm_notBefore(cert.get()), -24L * 3600);
    X509_gmtime_adj(X509_getm_notAfter(cert.get()), 10L * 365 * 24 * 3600);
    X509_set_pubkey(cert.get(), key.get());

    X509_NAME *name = X509_get_subject_name(cert.get());
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_UTF8,
                               reinterpret_cast<const unsigned char *>(commonName.c_str()), -1, -1, 0);
    X509_set_issuer_name(cert.get(), name);

    if (!X509_sign(cert.get(), key.get(), EVP_sha256())) {
        error = "signing failed: " + TlsEngine::lastOpenSslError();
        return false;
    }

    std::unique_ptr<BIO, decltype(&BIO_free)> cb(BIO_new(BIO_s_mem()), BIO_free);
    std::unique_ptr<BIO, decltype(&BIO_free)> kb(BIO_new(BIO_s_mem()), BIO_free);
    PEM_write_bio_X509(cb.get(), cert.get());
    PEM_write_bio_PrivateKey(kb.get(), key.get(), nullptr, nullptr, 0, nullptr, nullptr);
    certPem = bioToString(cb.get());
    keyPem = bioToString(kb.get());
    return true;
}

} // namespace coachman
