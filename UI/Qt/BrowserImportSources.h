/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Error.h>
#include <AK/JsonArray.h>
#include <AK/Platform.h>
#include <AK/StringView.h>
#include <AK/Vector.h>
#include <LibURL/URL.h>
#include <LibWebView/HistoryStore.h>

namespace Ladybird {

struct BrowserImportOptions {
    bool bookmarks { false };
    bool history { false };
    bool tabs { false };
};

using BrowserImportVisit = WebView::ImportedHistoryVisit;

struct BrowserImportData {
    JsonArray bookmarks;
    Vector<BrowserImportVisit> history;
    Vector<URL::URL> tabs;
    StringView bookmarks_unavailable {};
    StringView history_unavailable {};
    StringView tabs_unavailable {};
};

ErrorOr<BrowserImportData> read_chrome_import(ByteString const& profile_path, BrowserImportOptions);
#if defined(AK_OS_MACOS)
ErrorOr<BrowserImportData> read_safari_import(ByteString const& archive_path, BrowserImportOptions);
ErrorOr<Vector<URL::URL>> read_safari_copied_tabs();
#endif

}
