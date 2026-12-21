// Al-Quran - the update kit's console platform (see self_update_ps5.cpp).
// Derived from ps5-native-app-boilerplate's self-update kit, as used by
// Prospero Store - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "app/self_update.h"

namespace alquran::self_update_console
{

// The kit's platform for this console: the helper handshake over the payload
// loader, the release download (the kit's allowlist, the offer's size as the
// limit) and the monotonic clock. The catalog-check hooks fail closed — this
// app checks for updates against GitHub releases (updater.cpp), not
// Prospero's signed catalog.
const self_update_platform *platform();

} // namespace alquran::self_update_console