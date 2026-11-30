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
        StringView tabs_unavailable {};
        size_t bookmark_count { 0 };
        size_t bookmark_folder_count { 0 };
        size_t history_count { 0 };

        JsonObject bookmark_summary() const;
        JsonObject summary() const;
    };

    static PreparedImport prepare_data(BrowserImportData);
    void prepare_import(BrowserWindow&, JsonValue const&);
    void read_source(BrowserWindow&, Source, BrowserImportOptions, Vector<URL::URL> tabs);
    void did_prepare_import(ErrorOr<PreparedImport>, String source_name = {});
    void commit_import(BrowserWindow&);
    void send_error(StringView message, bool preparing, String source_name = {});

    WebView::IsPrivate m_is_private;
    bool m_reading { false };
    NonnullRefPtr<Detail::BrowserImportPageLink> m_link;
    QPointer<QFileDialog> m_picker;
    QMetaObject::Connection m_picker_connection;
    Optional<PreparedImport> m_prepared;
};

}
