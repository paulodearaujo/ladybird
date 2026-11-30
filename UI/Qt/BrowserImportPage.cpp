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
#include <LibURL/Parser.h>
#include <LibWebView/HistoryStore.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/BookmarkStore.h>
#include <UI/Qt/BrowserImportPage.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/StringUtils.h>

#if defined(AK_OS_MACOS)
#    import <AppKit/AppKit.h>
#endif

#include <QFileDialog>
#include <QStandardPaths>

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

static ErrorOr<Vector<URL::URL>> parse_tab_links(StringView links)
{
    if (links.length() > 512 * KiB)
        return Error::from_string_literal("The list of links is too large. Choose fewer open tabs.");

    Vector<URL::URL> tabs;
    TRY(links.for_each_split_view('\n', SplitBehavior::Nothing, [&](StringView line) -> ErrorOr<void> {
        auto address = line.trim_whitespace();
        if (address.is_empty())
            return {};
        auto url = URL::Parser::basic_parse(address);
        if (!url.has_value() || !url->scheme().is_one_of("http"sv, "https"sv))
            return Error::from_string_literal("Use one web address per line to import open tabs.");
        TRY(tabs.try_append(url.release_value()));
        return {};
    }));
    return tabs;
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
    };
    count_bookmark_items(prepared.bookmarks, prepared.bookmark_count, prepared.bookmark_folder_count);

    HashTable<StringView> history_urls;
    for (auto const& visit : prepared.history)
        history_urls.set(visit.url().bytes_as_string_view());
    prepared.history_count = history_urls.size();
    return prepared;
}

JsonObject BrowserImportPage::PreparedImport::bookmark_summary() const
{
    JsonObject result;
    result.set("bookmarks"sv, bookmark_count);
    result.set("bookmarkFolders"sv, bookmark_folder_count);
    return result;
}

JsonObject BrowserImportPage::PreparedImport::summary() const
{
    auto result = bookmark_summary();
    result.set("history"sv, history_count);
    result.set("tabs"sv, tabs.size());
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
            sources.set("historyDisabled"sv, Application::browser_options().disable_sql_database == WebView::DisableSQLDatabase::Yes);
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
    if (m_is_private == WebView::IsPrivate::Yes) {
        send_error("Import browser data in a regular window."sv, preparing);
        return;
    }
    if (!consume_user_activation()) {
        send_error("Choose the import action again to continue."sv, preparing);
        return;
    }

    if (preparing)
        prepare_import(data);
    else
        commit_import();
}

void BrowserImportPage::prepare_import(JsonValue const& data)
{
    m_prepared.clear();
    if (!data.is_object()) {
        send_error("Choose a browser and the data to import."sv, true);
        return;
    }

    auto const& selection = data.as_object();
    auto source_name = selection.get_string("source"sv).value_or(String {});
    if (source_name != "chrome"sv && source_name != "safari"sv) {
        send_error("Choose a supported browser."sv, true);
        return;
    }
    auto source = source_name == "chrome"sv ? Source::Chrome : Source::Safari;
    auto available = source == Source::Chrome ? chrome_source_availability() != ChromeSourceAvailability::Missing : safari_is_installed();
    if (!available) {
        send_error("The selected browser is not installed."sv, true);
        return;
    }

    BrowserImportOptions options {
        .bookmarks = selection.get_bool("bookmarks"sv).value_or(false),
        .history = selection.get_bool("history"sv).value_or(false),
        .tabs = selection.get_bool("tabs"sv).value_or(false),
    };
    if (options.history && Application::browser_options().disable_sql_database == WebView::DisableSQLDatabase::Yes) {
        send_error("Browsing history storage is disabled."sv, true);
        return;
    }
    if (!options.bookmarks && !options.history && !options.tabs) {
        send_error("Select something to import."sv, true);
        return;
    }

    Vector<URL::URL> tabs;
    if (options.tabs) {
        auto links = selection.get_string("tabsText"sv).value_or(String {});
        auto parsed_tabs = parse_tab_links(links.bytes_as_string_view());
        if (parsed_tabs.is_error()) {
            did_prepare_import(parsed_tabs.release_error());
            return;
        }
        tabs = parsed_tabs.release_value();
        if (source == Source::Safari && tabs.is_empty()) {
            send_error("Paste the links to the Safari tabs you want to import."sv, true);
            return;
        }
        options.tabs = tabs.is_empty();
    }

    if (!options.bookmarks && !options.history && !options.tabs) {
        did_prepare_import(prepare_data({ .bookmarks = {}, .history = {}, .tabs = move(tabs) }));
        return;
    }

    read_source(source, options, move(tabs));
}

void BrowserImportPage::read_source(Source source, BrowserImportOptions options, Vector<URL::URL> tabs)
{
    auto chrome = source == Source::Chrome;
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
    auto* picker = new QFileDialog(Application::the().active_window_if_any(), chrome ? "Choose a Chrome profile" : "Choose a Safari export", directory);
    m_picker = picker;
    picker->setAttribute(Qt::WA_DeleteOnClose);
    picker->setFileMode(chrome ? QFileDialog::Directory : QFileDialog::ExistingFile);
    if (!chrome)
        picker->setNameFilter("Safari browsing data (*.zip)");

    m_picker_connection = QObject::connect(picker, &QDialog::finished, picker, [this, picker, read, options, tabs = move(tabs)](int result) mutable {
        m_picker.clear();
        if (result != QDialog::Accepted || picker->selectedFiles().isEmpty()) {
            JsonObject response;
            response.set("cancelled"sv, true);
            send_message("browserImportPrepared"_string, move(response));
            return;
        }

        auto path = ak_byte_string_from_qstring(picker->selectedFiles().first());
        m_reading = true;
        Threading::ThreadPool::the().submit([link = m_link, event_loop = Core::EventLoop::current_weak(), read, options, path = move(path), tabs = move(tabs)]() mutable {
            auto prepared = [&]() -> ErrorOr<PreparedImport> {
                auto data = TRY(read(path, options));
                if (!tabs.is_empty())
                    data.tabs = move(tabs);
                return prepare_data(move(data));
            }();
            if (auto loop = event_loop->take()) {
                loop->deferred_invoke([link = move(link), prepared = move(prepared)]() mutable {
                    if (link->page)
                        link->page->did_prepare_import(move(prepared));
                });
            }
        });
    });
    picker->open();
}

void BrowserImportPage::did_prepare_import(ErrorOr<PreparedImport> result)
{
    m_reading = false;
    if (result.is_error()) {
        auto error = result.release_error();
        send_error(error.kind() == Error::Kind::StringLiteral ? error.string_literal() : "Could not read the selected browsing data."sv, true);
        return;
    }

    auto prepared = result.release_value();
    auto summary = prepared.summary();
    if (!prepared.bookmarks.is_empty() || !prepared.history.is_empty() || !prepared.tabs.is_empty())
        m_prepared = move(prepared);
    send_message("browserImportPrepared"_string, move(summary));
}

void BrowserImportPage::commit_import()
{
    if (!m_prepared.has_value()) {
        send_error("Check the selected browsing data before importing."sv, false);
        return;
    }

    auto prepared = m_prepared.release_value();
    if (!prepared.bookmarks.is_empty()) {
        if (auto result = Application::bookmark_store().import_items(move(prepared.bookmarks)); result.is_error()) {
            warnln("Unable to import bookmarks: {}", result.error());
            send_error("Could not save the imported bookmarks."sv, false);
            return;
        }
    }

    if (!prepared.history.is_empty()) {
        if (auto result = Application::history_store().record_imported_visits(prepared.history.span()); result.is_error()) {
            warnln("Unable to import browsing history: {}", result.error());
            JsonObject response;
            if (prepared.bookmark_count > 0 || prepared.bookmark_folder_count > 0)
                response = prepared.bookmark_summary();
            response.set("error"sv, "Could not save the imported browsing history."_string);
            send_message("browserImportResult"_string, move(response));
            return;
        }
    }
    if (!prepared.tabs.is_empty()) {
        auto& application = Application::the();
        if (auto* window = application.active_window_if_any(); window && window->is_private() == WebView::IsPrivate::No) {
            auto deferred_tab_updates = window->tab_widget().defer_tab_updates();
            for (auto const& url : prepared.tabs)
                window->new_tab_from_url(url, Web::HTML::ActivateTab::No, BrowserWindow::TabLocation::end());
        } else {
            application.new_window(prepared.tabs);
        }
    }

    send_message("browserImportResult"_string, prepared.summary());
}

void BrowserImportPage::send_error(StringView message, bool preparing)
{
    JsonObject result;
    result.set("error"sv, MUST(String::from_utf8(message)));
    send_message(preparing ? "browserImportPrepared"_string : "browserImportResult"_string, move(result));
}

}
