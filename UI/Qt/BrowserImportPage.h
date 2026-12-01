/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/NonnullRefPtr.h>
#include <UI/Qt/BookmarkStore.h>
#include <UI/Qt/BrowserImportSources.h>
#include <UI/Qt/WebUIPage.h>

#include <QMetaObject>
#include <QPointer>

class QFileDialog;

namespace Ladybird {

class BrowserWindow;

namespace Detail {
struct BrowserImportPageLink;
}

class BrowserImportPage final : public WebUIPage {
public:
    BrowserImportPage(u64, WebView::IsPrivate);
    virtual ~BrowserImportPage() override;

    static bool has_sources();
    virtual void received_message(String const& name, JsonValue const& data) override;

private:
    enum class Source {
        Chrome,
        Safari,
    };

    struct PreparedImport {
        Vector<BookmarkItem> bookmarks;
        Vector<BrowserImportVisit> history;
        Vector<URL::URL> tabs;
        StringView bookmarks_unavailable {};
        StringView history_unavailable {};
        StringView tabs_unavailable {};
        size_t bookmark_count { 0 };
        size_t bookmark_folder_count { 0 };
        size_t history_count { 0 };

        JsonObject summary() const;
    };

    static PreparedImport prepare_data(BrowserImportData);
    PreparedImport& prepared_import(Source);
    void prepare_import(BrowserWindow&, Source, BrowserImportOptions);
    void did_prepare_import(Source, ErrorOr<PreparedImport>);
    void commit_import(BrowserWindow&, Source, BrowserImportOptions);
    void send_preparation_error(StringView message, StringView kind = "selection"sv);
    void send_commit_result(JsonObject, StringView error = {});

    WebView::IsPrivate m_is_private;
    bool m_reading { false };
    NonnullRefPtr<Detail::BrowserImportPageLink> m_link;
    QPointer<QFileDialog> m_picker;
    QMetaObject::Connection m_picker_connection;
    PreparedImport m_chrome_prepared;
    PreparedImport m_safari_prepared;
};

}
