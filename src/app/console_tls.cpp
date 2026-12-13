// Al-Quran - The console's TLS policy for every HTTPS fetch: the certificate
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// validity-window correction and the CA-bundle loading curl skips on its own.
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Moved verbatim from recitation.cpp (the recitation downloads proved the
// workaround); the update checker uses the same policy.

#include "app/console_tls.hpp"

#include "platform/ps5/system.hpp"

#include <openssl/bio.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509_vfy.h>

#include <cstring>
#include <ctime>
#include <string>

namespace alquran::console_tls
{
namespace
{

// Certificate verification callback for every download this app makes.
//
// PS5's OpenSSL 3.5.2 certificate verifier reads an internal "current time"
// that can lag weeks behind the real clock: on hardware it judged the
// everyayah.com leaf's notBefore (2026-11-18) to be in the future and
// rejected the chain with verify result 9 ("certificate is not yet valid")
// while time(), gettimeofday() and clock_gettime() all returned the correct
// epoch. X509_VERIFY_PARAM_set_time, the standard override, is ignored by
// this build (proven on host: honoured by OpenSSL 3.5.9, ignored by the
// console's 3.5.2).
//
// So the validity window is corrected here instead: when -- and only when --
// the verifier's complaint is the validity window (9 = not yet valid,
// 10 = expired), the certificate's notBefore/notAfter are re-checked against
// this process's wall clock, which is demonstrably correct. Every other
// failure (chain, trust, hostname, genuine expiry) is still rejected:
// chain + trust + hostname stay fully enforced; only the broken validity
// clock is replaced by the app's own.
// The console's OpenSSL 3.5.2 breaks certificate time handling in two
// independent ways: its validity check ignores X509_VERIFY_PARAM_set_time,
// and -- hardware-proven 2026-12-12, log capture in dev/app.log --
// X509_cmp_time reports the leaf's notBefore, Nov 18 2026, as "after" an
// explicitly supplied, correct now of Dec 12 2026 (cmp returned 1 where -1
// was due), while the app's own ::time and ASN1_TIME_print both render the
// truth. So the re-check prints the certificate's dates and parses them
// here, trusting neither the library's clock plumbing nor its comparisons.
// Format is "Mon DD HH:MM:SS YYYY GMT" for both UTCTime and GeneralizedTime
// -- what every certificate this app fetches uses.
constexpr const char *kPrintedMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                          "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

std::string printed_asn1_time(const ASN1_TIME *asn1)
{
    if (asn1 == nullptr)
        return {};
    BIO *bio = BIO_new(BIO_s_mem());
    if (bio == nullptr)
        return {};
    std::string out;
    if (ASN1_TIME_print(bio, asn1) == 1)
    {
        char *data = nullptr;
        const long len = BIO_get_mem_data(bio, &data);
        if (len > 0)
            out.assign(data, static_cast<size_t>(len));
    }
    BIO_free(bio);
    return out;
}

// Days since 1970-01-01 for a proleptic Gregorian date (Howard Hinnant's
// civil algorithm); no libc time functions involved.
long long days_from_civil(long long y, unsigned m, unsigned d)
{
    y -= m <= 2;
    const long long era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);           // [0, 399]
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1; // [0, 365]
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;          // [0, 146096]
    return era * 146097 + static_cast<long long>(doe) - 719468;
}

bool parse_printed_utc(const std::string &printed, long long *epoch)
{
    char month[4] = {0};
    int day = 0, hour = 0, minute = 0, second = 0;
    long long year = 0;
    if (std::sscanf(printed.c_str(), "%3s %d %d:%d:%d %lld", month, &day, &hour, &minute, &second,
                    &year) != 6)
        return false;
    int mon = -1;
    for (int i = 0; i < 12; ++i)
    {
        if (std::strcmp(month, kPrintedMonths[i]) == 0)
        {
            mon = i + 1;
            break;
        }
    }
    if (mon < 1 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 60 || year < 1950 ||
        year > 2100)
        return false;
    *epoch =
        days_from_civil(year, static_cast<unsigned>(mon), static_cast<unsigned>(day)) * 86400LL +
        hour * 3600 + minute * 60 + second;
    return true;
}

// True when [notBefore, notAfter] covers now. A parse failure yields false,
// i.e. reject -- fail closed.
bool validity_window_covers(const X509 *cert, long long now)
{
    long long not_before = 0, not_after = 0;
    if (!parse_printed_utc(printed_asn1_time(X509_get0_notBefore(cert)), &not_before) ||
        !parse_printed_utc(printed_asn1_time(X509_get0_notAfter(cert)), &not_after))
        return false;
    return not_before <= now && now <= not_after;
}

int an_cert_verify_cb(int ok, X509_STORE_CTX *store_ctx)
{
    if (ok != 0)
        return 1;
    const int err = X509_STORE_CTX_get_error(store_ctx);
    if (err == X509_V_ERR_CERT_NOT_YET_VALID || err == X509_V_ERR_CERT_HAS_EXPIRED)
    {
        X509 *cert = X509_STORE_CTX_get_current_cert(store_ctx);
        const long long now = static_cast<long long>(::time(nullptr));
        if (cert != nullptr && validity_window_covers(cert, now))
        {
            hui::sys::log("[tls] verify cb: overriding error %d, window covers app clock", err);
            return 1;
        }
        char subject[256] = {0};
        if (cert != nullptr)
            X509_NAME_oneline(X509_get_subject_name(cert), subject, sizeof subject);
        hui::sys::log("[tls] verify cb: rejecting error %d (%s) cert=%s now=%lld", err,
                      X509_verify_cert_error_string(err), cert != nullptr ? subject : "<null>",
                      now);
    }
    return 0;
}

// CURLOPT_SSL_CTX_FUNCTION callback for the recitation downloads.
//
// curl finishes its own SSL_CTX initialization before invoking this callback,
// so installing the verify callback here takes effect for the handshake.
// X509_VERIFY_PARAM_set_time stays as the first line defensively: the
// console's OpenSSL 3.5.2 ignores it, a fixed build honours it.
//
// The CA store must be loaded HERE, not via CURLOPT_CAINFO: curl 8.18 skips
// the bundle when CURLOPT_SSL_VERIFYPEER is off (host-reproduced with the
// same curl version -- the server-sent self-signed root then fails the chain
// with X509_V_ERR_SELF_SIGNED_CERT_IN_CHAIN, 19, and every fetch dies). The
// bundle path arrives as the CURLOPT_SSL_CTX_DATA user pointer.
} // namespace

CURLcode ssl_ctx_callback(CURL *easy, void *ssl_ctx, void *user)
{
    (void)easy;
    SSL_CTX *ctx = static_cast<SSL_CTX *>(ssl_ctx);
    if (ctx == nullptr)
        return CURLE_OK;
    X509_VERIFY_PARAM *param = SSL_CTX_get0_param(ctx);
    if (param != nullptr)
        X509_VERIFY_PARAM_set_time(param, ::time(nullptr));
    const std::string *ca_path = static_cast<const std::string *>(user);
    if (ca_path != nullptr && !ca_path->empty() &&
        SSL_CTX_load_verify_locations(ctx, ca_path->c_str(), nullptr) != 1)
        hui::sys::log("[tls] ssl ctx: CA store load failed (%s)", ca_path->c_str());
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, an_cert_verify_cb);
    return CURLE_OK;
}

} // namespace alquran::console_tls
