/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/AtomicRefCounted.h>
#include <AK/HashTable.h>
#include <AK/JsonObject.h>
#include <AK/Platform.h>
#include <LibCore/EventLoop.h>
#if !defined(AK_OS_MACOS)
#    include <LibFileSystem/FileSystem.h>
#    include <gio/gdesktopappinfo.h>
#endif
#include <LibThreading/ThreadPool.h>
#include <LibWebView/HistoryStore.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/BookmarkStore.h>
#include <UI/Qt/BrowserImportPage.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/RemoteView.h>
#include <UI/Qt/StringUtils.h>

#if defined(AK_OS_MACOS)
#    import <AppKit/AppKit.h>
#endif

#include <QFileDialog>
#include <QStandardPaths>

#include <errno.h>

namespace Ladybird {

namespace Detail {
struct BrowserImportPageLink : public AtomicRefCounted<BrowserImportPageLink> {
    BrowserImportPage* page { nullptr };
};
}

enum class ChromeSourceAvailability {
    Missing,
    Installed,
    ChooseProfile,
};

static ChromeSourceAvailability chrome_source_availability()
{
#if defined(AK_OS_MACOS)
    if ([NSWorkspace.sharedWorkspace URLForApplicationWithBundleIdentifier:@"com.google.Chrome"])
        return ChromeSourceAvailability::Installed;
#else
    // Flatpak does not see the host's desktop entries. Access only the profile the user chooses.
    if (FileSystem::exists("/.flatpak-info"sv))
        return ChromeSourceAvailability::ChooseProfile;

    for (auto const* id : { "google-chrome.desktop", "com.google.Chrome.desktop" }) {
        if (auto* application = g_desktop_app_info_new(id)) {
            g_object_unref(application);
            return ChromeSourceAvailability::Installed;
        }
    }
#endif
    return ChromeSourceAvailability::Missing;
}

static bool safari_is_installed()
{
#if defined(AK_OS_MACOS)
    return [NSWorkspace.sharedWorkspace URLForApplicationWithBundleIdentifier:@"com.apple.Safari"] != nil;
#else
    return false;
#endif
}

static void count_bookmark_items(Vector<BookmarkItem> const& items, size_t& bookmarks, size_t& folders)
{
    for (auto const& item : items) {
        if (item.is_bookmark()) {
            ++bookmarks;
        } else {
            ++folders;
            count_bookmark_items(item.folder().children, bookmarks, folders);
        }
    }
}

BrowserImportPage::PreparedImport BrowserImportPage::prepare_data(BrowserImportData data)
{
    PreparedImport prepared {
        .bookmarks = BookmarkStore::parse_items(data.bookmarks),
        .history = move(data.history),
        .tabs = move(data.tabs),
        .bookmarks_unavailable = data.bookmarks_unavailable,
        .history_unavailable = data.history_unavailable,
        .tabs_unavailable = data.tabs_unavailable,
    };
    count_bookmark_items(prepared.bookmarks, prepared.bookmark_count, prepared.bookmark_folder_count);

    HashTable<StringView> history_urls;
    for (auto const& visit : prepared.history)
        history_urls.set(visit.url().bytes_as_string_view());
    prepared.history_count = history_urls.size();
    return prepared;
}

JsonObject BrowserImportPage::PreparedImport::summary() const
{
    JsonObject result;
    result.set("bookmarks"sv, bookmark_count);
    result.set("bookmarkFolders"sv, bookmark_folder_count);
    result.set("history"sv, history_count);
    result.set("tabs"sv, tabs.size());
    if (!bookmarks_unavailable.is_empty())
        result.set("bookmarksUnavailable"sv, MUST(String::from_utf8(bookmarks_unavailable)));
    if (!history_unavailable.is_empty())
        result.set("historyUnavailable"sv, MUST(String::from_utf8(history_unavailable)));
    if (!tabs_unavailable.is_empty())
        result.set("tabsUnavailable"sv, MUST(String::from_utf8(tabs_unavailable)));
    return result;
}

bool BrowserImportPage::has_sources()
{
    return chrome_source_availability() != ChromeSourceAvailability::Missing || safari_is_installed();
}

BrowserImportPage::BrowserImportPage(u64 web_ui_id, WebView::IsPrivate is_private)
    : WebUIPage(web_ui_id)
    , m_is_private(is_private)
    , m_link(adopt_ref(*new Detail::BrowserImportPageLink))
{
    m_link->page = this;
}

BrowserImportPage::~BrowserImportPage()
{
    m_link->page = nullptr;
    if (!m_picker)
        return;
    QObject::disconnect(m_picker_connection);
    m_picker->reject();
}

void BrowserImportPage::received_message(String const& name, JsonValue const& data)
{
    if (name == "loadBrowserImportSources"sv) {
        JsonObject sources;
        if (m_is_private == WebView::IsPrivate::No) {
            auto chrome = chrome_source_availability();
            sources.set("chrome"sv, chrome == ChromeSourceAvailability::Installed);
            sources.set("chromeProfile"sv, chrome == ChromeSourceAvailability::ChooseProfile);
            sources.set("safari"sv, safari_is_installed());
            sources.set("historyDisabled"sv, !Application::history_store().is_persistent());
        } else {
            sources.set("privateWindow"sv, true);
        }
        send_message("browserImportSources"_string, move(sources));
        return;
    }

    auto preparing = name == "prepareBrowserImport"sv;
    if (!preparing && name != "commitBrowserImport"sv)
        return;
    if (m_reading || m_picker)
        return;
    auto reject = [&](StringView message) {
        if (preparing)
            send_preparation_error(message);
        else
            send_commit_result({}, message);
    };
    if (m_is_private == WebView::IsPrivate::Yes) {
        reject("Import browser data in a regular window."sv);
        return;
    }
    auto view_id = consume_user_activation();
    if (!view_id.has_value()) {
        reject("Choose the import action again to continue."sv);
        return;
    }
    auto* view = RemoteView::find(*view_id);
    auto* window = view ? Application::window_for_view(*view) : nullptr;
    if (!window || window->is_private() == WebView::IsPrivate::Yes) {
        reject("The import window is no longer available."sv);
        return;
    }

    if (!data.is_object()) {
        reject("Choose a browser and the data to import."sv);
        return;
    }

    auto const& selection = data.as_object();
    auto source_name = selection.get_string("source"sv);
    if (!source_name.has_value() || (*source_name != "chrome"sv && *source_name != "safari"sv)) {
        reject("Choose a supported browser."sv);
        return;
    }
    auto source = *source_name == "chrome"sv ? Source::Chrome : Source::Safari;

    BrowserImportOptions options {
        .bookmarks = selection.get_bool("bookmarks"sv).value_or(false),
        .history = selection.get_bool("history"sv).value_or(false),
        .tabs = selection.get_bool("tabs"sv).value_or(false),
    };
    if (options.history && !Application::history_store().is_persistent()) {
        reject("Browsing history storage is unavailable."sv);
        return;
    }
    if (!options.bookmarks && !options.history && !options.tabs) {
        reject("Select something to import."sv);
        return;
    }

    if (preparing)
        prepare_import(*window, source, options);
    else
        commit_import(*window, source, options);
}

BrowserImportPage::PreparedImport& BrowserImportPage::prepared_import(Source source)
{
    return source == Source::Chrome ? m_chrome_prepared : m_safari_prepared;
}

void BrowserImportPage::prepare_import(BrowserWindow& window, Source source, BrowserImportOptions options)
{
    auto chrome = source == Source::Chrome;
    auto available = chrome ? chrome_source_availability() != ChromeSourceAvailability::Missing : safari_is_installed();
    if (!available) {
        prepared_import(source) = {};
        send_preparation_error("The selected browser is not installed."sv);
        return;
    }

#if defined(AK_OS_MACOS)
    if (source == Source::Safari && options.tabs) {
        if (options.bookmarks || options.history) {
            send_preparation_error("Prepare copied Safari tabs separately from the Safari export."sv);
            return;
        }
        auto parsed_tabs = read_safari_copied_tabs();
        if (parsed_tabs.is_error()) {
            m_safari_prepared.tabs.clear();
            auto const& error = parsed_tabs.error();
            send_preparation_error(error.kind() == Error::Kind::StringLiteral ? error.string_literal() : "Could not read the copied Safari tabs."sv, "clipboard"sv);
            return;
        }
        m_safari_prepared.tabs = parsed_tabs.release_value();
        send_message("browserImportPrepared"_string, m_safari_prepared.summary());
        return;
    }
#endif
    auto read = read_chrome_import;
#if defined(AK_OS_MACOS)
    if (!chrome)
        read = read_safari_import;
#endif
    auto directory = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    if (chrome) {
#if defined(AK_OS_MACOS)
        directory = QStandardPaths::writableLocation(QStandardPaths::HomeLocation) + "/Library/Application Support/Google/Chrome";
#else
        if (chrome_source_availability() == ChromeSourceAvailability::ChooseProfile)
            directory.clear();
        else
            directory = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/google-chrome";
#endif
    }
    auto* picker = new QFileDialog(&window, chrome ? "Choose a Chrome profile" : "Choose a Safari export", directory);
    m_picker = picker;
    picker->setAttribute(Qt::WA_DeleteOnClose);
    picker->setFileMode(chrome ? QFileDialog::Directory : QFileDialog::ExistingFile);
    if (!chrome)
        picker->setNameFilter("Safari browsing data (*.zip)");

    m_picker_connection = QObject::connect(picker, &QDialog::finished, picker, [this, picker, read, options, source](int result) {
        m_picker.clear();
        auto files = picker->selectedFiles();
        if (result != QDialog::Accepted || files.isEmpty()) {
            JsonObject response;
            response.set("cancelled"sv, true);
            send_message("browserImportPrepared"_string, move(response));
            return;
        }

        if (source == Source::Chrome) {
            m_chrome_prepared = {};
        } else {
            auto tabs = move(m_safari_prepared.tabs);
            m_safari_prepared = {};
            m_safari_prepared.tabs = move(tabs);
        }
        auto const& selection = files.first();
        auto path = ak_byte_string_from_qstring(selection);
        m_reading = true;
        send_message("browserImportReading"_string, JsonObject {});
        Threading::ThreadPool::the().submit([link = m_link, event_loop = Core::EventLoop::current_weak(), read, options, source, path = move(path)]() mutable {
            auto prepared = [&]() -> ErrorOr<PreparedImport> {
                return prepare_data(TRY(read(path, options)));
            }();
            if (auto loop = event_loop->take()) {
                loop->deferred_invoke([link = move(link), source, prepared = move(prepared)]() mutable {
                    if (link->page)
                        link->page->did_prepare_import(source, move(prepared));
                });
            }
        });
    });
    picker->open();
}

void BrowserImportPage::did_prepare_import(Source source, ErrorOr<PreparedImport> result)
{
    m_reading = false;
    if (result.is_error()) {
        auto const& error = result.error();
        if (error.is_errno() && (error.code() == EACCES || error.code() == EPERM)) {
            send_preparation_error("Ladybird does not have permission to read the selected browsing data."sv, "access"sv);
        } else if (source == Source::Safari) {
            if (error.is_errno() && error.code() == EFBIG) {
                send_preparation_error("This Safari export is too large. Export bookmarks and browsing history separately, then import each file."sv);
            } else {
                warnln("Unable to read Safari export: {}", error);
                send_preparation_error("Ladybird could not read this export. Export your browsing data again in Safari, then choose the new file."sv);
            }
        } else {
            auto message = error.kind() == Error::Kind::StringLiteral ? error.string_literal() : "Could not read the selected browsing data."sv;
            send_preparation_error(message);
        }
        return;
    }

    auto& prepared = prepared_import(source);
    auto replacement = result.release_value();
    if (source == Source::Safari)
        replacement.tabs = move(prepared.tabs);
    prepared = move(replacement);
    send_message("browserImportPrepared"_string, prepared.summary());
}

void BrowserImportPage::commit_import(BrowserWindow& window, Source source, BrowserImportOptions options)
{
    auto& prepared = prepared_import(source);
    if ((options.bookmarks && prepared.bookmarks.is_empty())
        || (options.history && prepared.history.is_empty())
        || (options.tabs && prepared.tabs.is_empty())) {
        send_commit_result({}, "Check the selected browsing data before importing."sv);
        return;
    }

    JsonObject response;
    if (options.bookmarks) {
        auto bookmark_count = exchange(prepared.bookmark_count, 0);
        auto folder_count = exchange(prepared.bookmark_folder_count, 0);
        if (auto result = Application::bookmark_store().import_items(move(prepared.bookmarks)); result.is_error()) {
            warnln("Unable to import bookmarks: {}", result.error());
            send_commit_result(move(response), "Could not save the imported bookmarks."sv);
            return;
        }
        response.set("bookmarks"sv, bookmark_count);
        response.set("bookmarkFolders"sv, folder_count);
    }

    if (options.history) {
        if (auto result = Application::history_store().record_imported_visits(prepared.history.span()); result.is_error()) {
            warnln("Unable to import browsing history: {}", result.error());
            send_commit_result(move(response), "Could not save the imported browsing history."sv);
            return;
        }
        prepared.history.clear();
        response.set("history"sv, exchange(prepared.history_count, 0));
    }
    if (options.tabs) {
        auto tabs = move(prepared.tabs);
        auto deferred_tab_updates = window.tab_widget().defer_tab_updates();
        for (auto const& url : tabs)
            window.new_tab_from_url(url, Web::HTML::ActivateTab::No, BrowserWindow::TabLocation::end());
        response.set("tabs"sv, tabs.size());
    }

    send_commit_result(move(response));
}

void BrowserImportPage::send_preparation_error(StringView message, StringView kind)
{
    JsonObject result;
    result.set("error"sv, MUST(String::from_utf8(message)));
    result.set("errorKind"sv, MUST(String::from_utf8(kind)));
    send_message("browserImportPrepared"_string, move(result));
}

void BrowserImportPage::send_commit_result(JsonObject result, StringView error)
{
    if (!error.is_empty())
        result.set("error"sv, MUST(String::from_utf8(error)));
    else {
        for (auto key : { "bookmarks"sv, "bookmarkFolders"sv, "history"sv, "tabs"sv }) {
            if (!result.get_u64(key).has_value())
                result.set(key, 0);
        }
    }
    send_message("browserImportResult"_string, move(result));
}

}
