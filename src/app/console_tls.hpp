// Al-Quran - The console's TLS policy for every HTTPS fetch, in one place.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <curl/curl.h>

namespace alquran::console_tls
{

// The CURLOPT_SSL_CTX_FUNCTION value for every curl handle this app opens.
// It installs the console's certificate-validity correction and loads the
// CA bundle, which must happen here and not via CURLOPT_CAINFO: curl 8.18
// skips the bundle when CURLOPT_SSL_VERIFYPEER is off (see the callback's
// comment). `user` is the CURLOPT_SSL_CTX_DATA pointer: a const std::string
// holding the CA bundle path ("" falls back to the system store).
CURLcode ssl_ctx_callback(CURL *easy, void *ssl_ctx, void *user);

} // namespace alquran::console_tls