/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Endian.h>
#include <AK/JsonObject.h>
#include <AK/ScopeGuard.h>
#include <LibCore/File.h>
#include <LibTest/TestCase.h>
#include <UI/Qt/BookmarkStore.h>
#include <UI/Qt/BrowserImportSources.h>

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <sqlite3.h>

using namespace Ladybird;

static ByteString path_bytes(QString const& path)
{
    auto bytes = QFile::encodeName(path);
    return ByteString(bytes.constData(), bytes.size());
}

static ErrorOr<void> write_fixture(QString const& path, ReadonlyBytes contents)
{
    auto file = TRY(Core::File::open(path_bytes(path), Core::File::OpenMode::Write));
    return file->write_until_depleted(contents);
}

template<typename T>
static void append_integer(Vector<u8>& bytes, T value)
{
    auto little_endian_value = LittleEndian<T>(value);
    bytes.append(reinterpret_cast<u8 const*>(&little_endian_value), sizeof(value));
}

class SessionFixture {
public:
    explicit SessionFixture(i32 version = 3)
    {
        append_bytes("SNSS"sv.bytes());
        append_integer(m_bytes, version);
    }

    void command(u8 id, std::initializer_list<i32> fields)
    {
        append_integer(m_bytes, static_cast<u16>(1 + fields.size() * sizeof(i32)));
        m_bytes.append(id);
        for (auto field : fields)
            append_integer(m_bytes, field);
    }

    void tab(i32 window, i32 id, i32 visual_index, i32 selected_index)
    {
        command(0, { window, id });
        command(2, { id, visual_index });
        command(7, { id, selected_index });
    }

    void navigation(i32 tab, i32 index, StringView url)
    {
        auto padded_url_size = round_up_to_power_of_two(url.length(), 4);
        // Pickle payload: tab ID, index, URL, title, opaque page state,
        // transition, and a type mask indicating POST data.
        auto payload_size = static_cast<i32>(7 * sizeof(i32) + padded_url_size + 4);
        append_integer(m_bytes, static_cast<u16>(1 + sizeof(i32) + payload_size));
        m_bytes.append(6);
        append_integer(m_bytes, payload_size);
        append_integer(m_bytes, tab);
        append_integer(m_bytes, index);
        append_integer(m_bytes, static_cast<i32>(url.length()));
        append_bytes(url.bytes());
        for (size_t i = url.length(); i < padded_url_size; ++i)
            m_bytes.append(0);
        append_integer(m_bytes, i32 { 0 });
        append_integer(m_bytes, i32 { 4 });
        append_bytes("blob"sv.bytes());
        append_integer(m_bytes, i32 { 0 });
        append_integer(m_bytes, i32 { 1 });
    }

    ReadonlyBytes bytes() const { return m_bytes.span(); }

private:
    void append_bytes(ReadonlyBytes bytes)
    {
        m_bytes.append(bytes.data(), bytes.size());
    }

    Vector<u8> m_bytes;
};

TEST_CASE(chrome_import_replays_selected_tabs_in_visual_order)
{
    QTemporaryDir profile;
    if (!profile.isValid() || !QDir(profile.path()).mkdir("Sessions")) {
        FAIL("Could not create Chrome session fixture directory");
        return;
    }

    SessionFixture session;
    session.command(9, { 2, 0 });
    session.command(9, { 1, 0 });
    session.command(9, { 3, 1 });
    session.command(9, { 4, 0 });
    session.tab(2, 10, 0, 0);
    session.navigation(10, 0, "https://example.test/other-window"sv);
    session.tab(1, 11, 2, 3);
    session.navigation(11, 0, "https://example.test/earlier"sv);
    session.navigation(11, 1, "https://example.test/pruned-first"sv);
    session.navigation(11, 2, "https://example.test/pruned-second"sv);
    session.navigation(11, 3, "https://example.test/stale"sv);
    session.navigation(11, 3, "https://example.test/selected"sv);
    session.navigation(11, 4, "https://example.test/forward"sv);
    session.tab(1, 12, 0, 6);
    session.navigation(12, 4, "https://example.test/first"sv);
    session.navigation(12, 5, "https://example.test/pruned-from-back"sv);
    session.tab(1, 13, 1, 0);
    session.navigation(13, 0, "https://example.test/closed-tab"sv);
    session.tab(3, 14, 0, 0);
    session.navigation(14, 0, "https://example.test/popup"sv);
    session.tab(4, 15, 0, 0);
    session.navigation(15, 0, "https://example.test/closed-window"sv);
    session.tab(1, 16, 3, 1);
    session.navigation(16, 0, "https://example.test/previous-internal-tab"sv);
    session.navigation(16, 1, "chrome://settings/"sv);
    session.command(255, {});
    session.command(24, { 11, 1, 2 });
    session.command(5, { 12, 5 });
    session.command(16, { 13, 0, 0, 0 });
    session.command(17, { 4, 0, 0, 0 });

    TRY_OR_FAIL(write_fixture(profile.filePath("Sessions/Session_9"), "older"sv.bytes()));
    TRY_OR_FAIL(write_fixture(profile.filePath("Sessions/Session_10"), session.bytes()));
    auto data = TRY_OR_FAIL(read_chrome_import(path_bytes(profile.path()), { .tabs = true }));
    EXPECT(data.tabs_unavailable.is_empty());
    EXPECT_EQ(data.tabs.size(), 3u);
    if (data.tabs.size() != 3)
        return;
    EXPECT_EQ(data.tabs[0].serialize(), "https://example.test/first"sv);
    EXPECT_EQ(data.tabs[1].serialize(), "https://example.test/selected"sv);
    EXPECT_EQ(data.tabs[2].serialize(), "https://example.test/other-window"sv);
}

TEST_CASE(chrome_import_explains_why_tabs_cannot_be_imported)
{
    QTemporaryDir profile;
    if (!profile.isValid()) {
        FAIL("Could not create Chrome profile fixture directory");
        return;
    }
    auto path = path_bytes(profile.path());
    EXPECT(read_chrome_import(path, { .tabs = true }).is_error());
    auto preferences_path = profile.filePath("Preferences");
    TRY_OR_FAIL(write_fixture(preferences_path, "{}"sv.bytes()));
    EXPECT(read_chrome_import(path_bytes(preferences_path), { .tabs = true }).is_error());

    auto expect_tabs_unavailable = [&](StringView reason) {
        auto result = TRY_OR_FAIL(read_chrome_import(path, { .tabs = true }));
        EXPECT(result.tabs.is_empty());
        EXPECT_EQ(result.tabs_unavailable, reason);
    };
    expect_tabs_unavailable("This Chrome profile has no saved tab session."sv);

    auto empty = TRY_OR_FAIL(read_chrome_import(path, { .bookmarks = true, .history = true, .tabs = true }));
    EXPECT(empty.bookmarks.is_empty());
    EXPECT(empty.history.is_empty());
    EXPECT(empty.tabs.is_empty());
    EXPECT(empty.bookmarks_unavailable.is_empty());
    EXPECT(empty.history_unavailable.is_empty());
    EXPECT(empty.tabs_unavailable.is_empty());

    if (!QDir(profile.path()).mkdir("Sessions") || !QDir(profile.path()).mkdir("Sessions_Encrypted")) {
        FAIL("Could not create Chrome session fixture directories");
        return;
    }
    SessionFixture cleartext;
    cleartext.command(9, { 1, 0 });
    cleartext.tab(1, 10, 0, 0);
    cleartext.navigation(10, 0, "chrome://settings/"sv);
    cleartext.command(255, {});
    TRY_OR_FAIL(write_fixture(profile.filePath("Sessions/Session_10"), cleartext.bytes()));
    expect_tabs_unavailable("The saved Chrome session has no importable tabs from regular Chrome windows."sv);

    SessionFixture encrypted(5);
    auto encrypted_path = profile.filePath("Sessions_Encrypted/Session_11");
    TRY_OR_FAIL(write_fixture(encrypted_path, encrypted.bytes()));
    expect_tabs_unavailable("Chrome encrypted the saved session."sv);

    if (!QFile::remove(encrypted_path)) {
        FAIL("Could not remove encrypted session fixture");
        return;
    }
    SessionFixture unsupported(1);
    TRY_OR_FAIL(write_fixture(profile.filePath("Sessions/Session_11"), unsupported.bytes()));
    expect_tabs_unavailable("Ladybird does not support this Chrome tab session format."sv);

    cleartext.command(7, { 10, 0 });
    auto truncated = cleartext.bytes().slice(0, cleartext.bytes().size() - 1);
    TRY_OR_FAIL(write_fixture(profile.filePath("Sessions/Session_12"), truncated));
    expect_tabs_unavailable("The saved Chrome tab session is malformed."sv);

    if (!QDir(profile.path()).mkdir("Sessions/Session_13")) {
        FAIL("Could not create unreadable Chrome session fixture");
        return;
    }
    expect_tabs_unavailable("Cannot read the Chrome tab session."sv);
}

TEST_CASE(chrome_import_preserves_bookmark_roots_and_nested_children)
{
    QTemporaryDir profile;
    if (!profile.isValid()) {
        FAIL("Could not create Chrome profile fixture directory");
        return;
    }
    auto bookmarks = R"JSON({
        "version": 1,
        "roots": {
            "bookmark_bar": { "type": "folder", "name": "Bookmarks bar", "children": [
                { "type": "folder", "name": "Recipes", "children": [
                    { "type": "url", "name": "Café", "url": "https://example.test/coffee", "date_added": "11644473600123456" },
                    { "type": "url", "name": "Invalid address", "url": "https://" }
                ] }
            ] },
            "other": { "type": "folder", "name": "Other bookmarks", "children": [
                { "type": "folder", "name": "Empty folder", "children": [] }
            ] },
            "synced": { "type": "folder", "name": "Mobile bookmarks", "children": [] }
        }
    })JSON"sv;
    TRY_OR_FAIL(write_fixture(profile.filePath("Bookmarks"), bookmarks.bytes()));
    VERIFY(QDir(profile.path()).mkdir("Sessions_Encrypted"));
    SessionFixture encrypted(5);
    TRY_OR_FAIL(write_fixture(profile.filePath("Sessions_Encrypted/Session_11"), encrypted.bytes()));
    TRY_OR_FAIL(write_fixture(profile.filePath("History"), "not SQLite"sv.bytes()));

    auto data = TRY_OR_FAIL(read_chrome_import(path_bytes(profile.path()), { .bookmarks = true, .history = true, .tabs = true }));
    EXPECT(data.bookmarks_unavailable.is_empty());
    EXPECT(data.history.is_empty());
    EXPECT_EQ(data.history_unavailable, "Cannot import history from this Chrome profile."sv);
    EXPECT(data.tabs.is_empty());
    EXPECT_EQ(data.tabs_unavailable, "Chrome encrypted the saved session."sv);
    auto items = BookmarkStore::parse_items(data.bookmarks);
    VERIFY(items.size() == 2);
    auto const& bar = items[0].folder();
    auto const& other = items[1].folder();
    EXPECT(bar.title == "Bookmarks bar"sv);
    EXPECT(other.title == "Other bookmarks"sv);

    VERIFY(bar.children.size() == 1);
    auto const& folder = bar.children[0];
    EXPECT(folder.folder().title == "Recipes"sv);
    VERIFY(folder.folder().children.size() == 1);
    auto const& bookmark = folder.folder().children[0];
    EXPECT(bookmark.bookmark().title == "Café"sv);
    EXPECT_EQ(bookmark.bookmark().url.serialize(), "https://example.test/coffee"sv);
    EXPECT_EQ(bookmark.date_added, UnixDateTime::from_milliseconds_since_epoch(123));
    EXPECT(bookmark.id != folder.id);

    VERIFY(other.children.size() == 1);
    auto const& empty_folder = other.children[0].folder();
    EXPECT(empty_folder.title == "Empty folder"sv);
    EXPECT(empty_folder.children.is_empty());
}

TEST_CASE(chrome_import_reads_account_bookmarks_independently)
{
    QTemporaryDir profile;
    if (!profile.isValid()) {
        FAIL("Could not create Chrome profile fixture directory");
        return;
    }
    auto local_path = profile.filePath("Bookmarks");
    auto account_path = profile.filePath("AccountBookmarks");
    auto profile_path = path_bytes(profile.path());
    auto write_bookmarks = [&](QString const& path, StringView title) {
        auto contents = ByteString::formatted(R"JSON({{
            "version": 1,
            "roots": {{
                "bookmark_bar": {{ "type": "folder", "name": "Bookmarks bar", "children": [
                    {{ "type": "url", "name": "{}", "url": "https://example.test/" }}
                ] }},
                "other": {{ "type": "folder", "children": [] }},
                "synced": {{ "type": "folder", "children": [] }}
            }}
        }})JSON",
            title);
        return write_fixture(path, contents.bytes());
    };

    TRY_OR_FAIL(write_bookmarks(local_path, "Local"sv));
    TRY_OR_FAIL(write_fixture(account_path, "not JSON"sv.bytes()));
    auto malformed = read_chrome_import(profile_path, { .bookmarks = true });
    VERIFY(malformed.is_error());
    EXPECT_EQ(malformed.error().string_literal(), "Invalid Chrome bookmark file"sv);

    TRY_OR_FAIL(write_bookmarks(account_path, "Account"sv));
    auto dual = TRY_OR_FAIL(read_chrome_import(profile_path, { .bookmarks = true }));
    auto dual_items = BookmarkStore::parse_items(dual.bookmarks);
    VERIFY(dual_items.size() == 2);
    for (auto const& root : dual_items) {
        EXPECT_EQ(root.folder().title, "Bookmarks bar"sv);
        VERIFY(root.folder().children.size() == 1);
    }
    EXPECT_EQ(dual_items[0].folder().children[0].bookmark().title, "Local"sv);
    EXPECT_EQ(dual_items[1].folder().children[0].bookmark().title, "Account"sv);

    VERIFY(QFile::remove(local_path));
    auto account_only = TRY_OR_FAIL(read_chrome_import(profile_path, { .bookmarks = true }));
    auto account_items = BookmarkStore::parse_items(account_only.bookmarks);
    VERIFY(account_items.size() == 1);
    VERIFY(account_items[0].folder().children.size() == 1);
    EXPECT_EQ(account_items[0].folder().children[0].bookmark().title, "Account"sv);
}

TEST_CASE(chrome_import_aggregates_history_at_microsecond_precision)
{
    QTemporaryDir profile;
    if (!profile.isValid()) {
        FAIL("Could not create Chrome profile fixture directory");
        return;
    }
    {
        sqlite3* database = nullptr;
        auto status = sqlite3_open(path_bytes(profile.filePath("History")).characters(), &database);
        ScopeGuard close_database = [&] { sqlite3_close(database); };
        if (status != SQLITE_OK) {
            FAIL("Could not open Chrome SQLite fixture");
            return;
        }
        status = sqlite3_exec(database, R"SQL(
            CREATE TABLE urls (id INTEGER PRIMARY KEY, url TEXT, title TEXT, hidden INTEGER);
            CREATE TABLE visits (id INTEGER PRIMARY KEY, url INTEGER, visit_time INTEGER);
            INSERT INTO urls VALUES
                (1, 'https://example.test/visited#fragment', 'Latest title', 0),
                (2, 'https://example.test/hidden', 'Hidden', 1),
                (3, 'https://example.test/no-title', NULL, 0),
                (4, 'about:blank', 'Unsupported scheme', 0);
            INSERT INTO visits VALUES
                (1, 1, 11644473600123458),
                (2, 1, 11644473600123456),
                (3, 2, 11644473600123457),
                (4, 3, 11644473600123457),
                (5, 4, 11644473600123457);
        )SQL", nullptr, nullptr, nullptr);
        if (status != SQLITE_OK) {
            FAIL("Could not create Chrome SQLite fixture schema");
            return;
        }
    }
    auto data = TRY_OR_FAIL(read_chrome_import(path_bytes(profile.path()), { .history = true, .tabs = true }));
    EXPECT(data.tabs.is_empty());
    EXPECT_EQ(data.tabs_unavailable, "This Chrome profile has no saved tab session."sv);
    EXPECT_EQ(data.history.size(), 2u);
    for (auto const& visit : data.history) {
        if (visit.url() == "https://example.test/visited"sv) {
            EXPECT(visit.title == "Latest title"sv);
            EXPECT_EQ(visit.count(), 2);
            EXPECT_EQ(visit.time, UnixDateTime::from_microseconds_since_epoch(123'458));
        } else {
            EXPECT_EQ(visit.url(), "https://example.test/no-title"sv);
            EXPECT(!visit.title.has_value());
            EXPECT_EQ(visit.count(), 1);
            EXPECT_EQ(visit.time, UnixDateTime::from_microseconds_since_epoch(123'457));
        }
    }

    TRY_OR_FAIL(write_fixture(profile.filePath("Bookmarks"), "not JSON"sv.bytes()));
    auto partial = TRY_OR_FAIL(read_chrome_import(path_bytes(profile.path()), { .bookmarks = true, .history = true }));
    EXPECT(partial.bookmarks.is_empty());
    EXPECT_EQ(partial.bookmarks_unavailable, "Cannot import bookmarks from this Chrome profile."sv);
    EXPECT_EQ(partial.history.size(), 2u);
    EXPECT(partial.history_unavailable.is_empty());

    {
        sqlite3* database = nullptr;
        auto status = sqlite3_open(path_bytes(profile.filePath("History")).characters(), &database);
        ScopeGuard close_database = [&] { sqlite3_close(database); };
        VERIFY(status == SQLITE_OK);
        sqlite3_stmt* statement = nullptr;
        VERIFY(sqlite3_prepare_v2(database, "PRAGMA journal_mode=WAL", -1, &statement, nullptr) == SQLITE_OK);
        ScopeGuard finalize_statement = [&] { sqlite3_finalize(statement); };
        VERIFY(sqlite3_step(statement) == SQLITE_ROW);
        StringView journal_mode { reinterpret_cast<char const*>(sqlite3_column_text(statement, 0)), static_cast<size_t>(sqlite3_column_bytes(statement, 0)) };
        EXPECT_EQ(journal_mode, "wal"sv);
        VERIFY(sqlite3_step(statement) == SQLITE_DONE);
    }
    EXPECT(!QFile::exists(profile.filePath("History-wal")));
    EXPECT(!QFile::exists(profile.filePath("History-shm")));
    {
        auto permissions = QFile::permissions(profile.path());
        VERIFY(QFile::setPermissions(profile.path(), QFile::ReadOwner | QFile::ExeOwner));
        ScopeGuard restore_permissions = [&] { VERIFY(QFile::setPermissions(profile.path(), permissions)); };
        auto wal_data = TRY_OR_FAIL(read_chrome_import(path_bytes(profile.path()), { .history = true }));
        EXPECT(wal_data.tabs_unavailable.is_empty());
        EXPECT_EQ(wal_data.history.size(), 2u);
        EXPECT(!QFile::exists(profile.filePath("History-wal")));
        EXPECT(!QFile::exists(profile.filePath("History-shm")));
    }

    {
        sqlite3* database = nullptr;
        auto status = sqlite3_open(path_bytes(profile.filePath("History")).characters(), &database);
        ScopeGuard close_database = [&] { sqlite3_close(database); };
        VERIFY(status == SQLITE_OK);
        VERIFY(sqlite3_exec(database, "DROP TABLE visits", nullptr, nullptr, nullptr) == SQLITE_OK);
    }
    EXPECT(read_chrome_import(path_bytes(profile.path()), { .history = true, .tabs = true }).is_error());
    auto malformed = read_chrome_import(path_bytes(profile.path()), { .history = true });
    VERIFY(malformed.is_error());
    EXPECT_EQ(malformed.error().string_literal(), "Invalid Chrome history database"sv);
}
