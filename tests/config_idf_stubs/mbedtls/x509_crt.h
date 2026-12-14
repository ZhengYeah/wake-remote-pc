#pragma once

#include <cstddef>

// Model parser outcomes so host tests can exercise configuration error handling.
// The device build links the ESP-IDF mbedTLS X.509 implementation.
namespace fake_x509 {
inline int parseResult = 0;
inline int ca = 1;
}
struct mbedtls_x509_crt { mbedtls_x509_crt* next; };
inline void mbedtls_x509_crt_init(mbedtls_x509_crt* crt) { crt->next = nullptr; }
inline int mbedtls_x509_crt_parse(mbedtls_x509_crt*, const unsigned char*, size_t) {
    return fake_x509::parseResult;
}
inline int mbedtls_x509_crt_get_ca_istrue(const mbedtls_x509_crt*) { return fake_x509::ca; }
inline void mbedtls_x509_crt_free(mbedtls_x509_crt*) {}
