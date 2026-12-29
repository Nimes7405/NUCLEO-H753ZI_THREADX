/**
  ******************************************************************************
  * @file    Core/Inc/tls_cert.h
  * @brief   Self-signed ECDSA P-256 certificate + key for the TLS node.
  *
  *   DEMO/TEST MATERIAL: the private key is compiled into the firmware and is
  *   not a secret. Generated with:
  *
  *     openssl ecparam -name prime256v1 -genkey -noout -out key.pem
  *     openssl req -new -x509 -key key.pem -out cert.pem -days 3650 \
  *             -subj "/CN=stm32h753-tlsnode" \
  *             -addext "subjectAltName=IP:192.168.1.220"
  *
  *   CN=stm32h753-tlsnode, SAN IP:192.168.1.220, ecdsa-with-SHA256.
  ******************************************************************************
  */

#ifndef TLS_CERT_H
#define TLS_CERT_H

/* Length includes the trailing NUL: mbedtls_x509_crt_parse() and
   mbedtls_pk_parse_key() want the PEM buffer length with the terminator. */
static const char TLS_CERT_PEM[] =
  "-----BEGIN CERTIFICATE-----\n"
  "MIIBnjCCAUSgAwIBAgIUKlVPwfuF7X9Fm5NRuWLdBBoT8NUwCgYIKoZIzj0EAwIw\n"
  "HDEaMBgGA1UEAwwRc3RtMzJoNzUzLXRsc25vZGUwHhcNMjYxMjI5MjMzNTE1WhcN\n"
  "MzYxMjI2MjMzNTE1WjAcMRowGAYDVQQDDBFzdG0zMmg3NTMtdGxzbm9kZTBZMBMG\n"
  "ByqGSM49AgEGCCqGSM49AwEHA0IABLAQnqmcdj6J3LjxMfY2YuRUq8VxrXMxjpa5\n"
  "P4raEv3424ow5AdImKncbDDt8JiAG1TMTuQ9UlIdCoqlH+vrYV+jZDBiMB0GA1Ud\n"
  "DgQWBBSw4UprJDan2wfO0XlD76vL7aDXwzAfBgNVHSMEGDAWgBSw4UprJDan2wfO\n"
  "0XlD76vL7aDXwzAPBgNVHRMBAf8EBTADAQH/MA8GA1UdEQQIMAaHBMCoAdwwCgYI\n"
  "KoZIzj0EAwIDSAAwRQIhALnaXckJqYWAAJ5n6cl8+TFf0bWSqCGLlPbeQPLmfAG/\n"
  "AiAFAxdgyd/mgvenULq+DBM1lkLI94FJT1qBUQiaejYBgQ==\n"
  "-----END CERTIFICATE-----\n";

static const char TLS_KEY_PEM[] =
  "-----BEGIN EC PRIVATE KEY-----\n"
  "MHcCAQEEIHw7qMO5omgGQy8VW7ABePPTNQjIKL95YxXBkG4JBg6noAoGCCqGSM49\n"
  "AwEHoUQDQgAEsBCeqZx2PoncuPEx9jZi5FSrxXGtczGOlrk/itoS/fjbijDkB0iY\n"
  "qdxsMO3wmIAbVMxO5D1SUh0KiqUf6+thXw==\n"
  "-----END EC PRIVATE KEY-----\n";

#define TLS_CERT_PEM_LEN  (sizeof(TLS_CERT_PEM))
#define TLS_KEY_PEM_LEN   (sizeof(TLS_KEY_PEM))

#endif /* TLS_CERT_H */
