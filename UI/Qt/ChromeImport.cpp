/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <AK/ByteReader.h>
#include <AK/Endian.h>
#include <AK/GenericShorthands.h>
#include <AK/HashMap.h>
#include <AK/HashTable.h>
#include <AK/JsonObject.h>
#include <AK/QuickSort.h>
#include <AK/Random.h>
#include <AK/ScopeGuard.h>
#include <AK/Utf8View.h>
#include <LibCore/DirIterator.h>
#include <LibCore/File.h>
#include <LibCore/System.h>
#include <LibFileSystem/FileSystem.h>
#include <LibURL/Parser.h>
#include <UI/Qt/BrowserImportSources.h>
#include <UI/Qt/StringUtils.h>

#include <QTemporaryDir>
#include <errno.h>
#include <sqlite3.h>
#include <sys/stat.h>

namespace Ladybird {

static constexpr i64 CHROME_UNIX_EPOCH_USEC = 11'644'473'600'000'000;
static constexpr auto INVALID_BOOKMARKS = "Invalid Chrome bookmark file"sv;
static constexpr auto UNSUPPORTED_BOOKMARKS = "Unsupported Chrome bookmark format"sv;
static constexpr auto UNREADABLE_BOOKMARKS = "Cannot read the Chrome bookmark file"sv;
static constexpr auto INVALID_SESSION = "The saved Chrome tab session is malformed."sv;
static constexpr auto UNSUPPORTED_SESSION = "Ladybird does not support this Chrome tab session format."sv;
static constexpr auto ENCRYPTED_SESSION = "Chrome encrypted the saved session."sv;
static constexpr auto UNREADABLE_SESSION = "Cannot read the Chrome tab session."sv;
static constexpr auto NO_SAVED_SESSION = "This Chrome profile has no saved tab session."sv;
static constexpr auto NO_IMPORTABLE_TABS = "The saved Chrome session has no importable tabs from regular Chrome windows."sv;
static constexpr auto INVALID_HISTORY = "Invalid Chrome history database"sv;
static constexpr auto UNREADABLE_HISTORY = "Cannot read Chrome history. Close Chrome and choose its profile again."sv;
static constexpr auto HISTORY_TOO_LARGE = "Chrome history is too large to copy for import."sv;
static constexpr auto NO_SPACE_FOR_HISTORY = "Not enough space to copy Chrome history. Free some space and try again."sv;
static constexpr auto HISTORY_SNAPSHOT_FAILED = "Could not make a temporary copy of Chrome history."sv;
static constexpr Array CHROME_SESSION_DIRECTORIES { "Sessions"sv, "Sessions_Encrypted"sv };

static ByteString child_path(StringView directory, StringView name)
{
    return ByteString::formatted("{}{}{}", directory, directory.ends_with('/') ? ""sv : "/"sv, name);
}

static bool is_access_error(Error const& error)
{
    return error.is_errno() && (error.code() == EACCES || error.code() == EPERM);
}

static bool is_source_file_error(Error const& error)
{
    return error.is_errno() && first_is_one_of(error.code(), ENOENT, ENOTDIR, ELOOP, EIO, ESTALE, EISDIR, ENXIO, EAGAIN);
}

static Error source_file_error(Error error, StringView message)
{
    if (is_source_file_error(error))
        return Error::from_string_view(message);
    return error;
}

static ErrorOr<ByteBuffer> read_import_file(StringView path, StringView error_message)
{
    using OpenMode = Core::File::OpenMode;
    auto file = Core::File::open(path, OpenMode::Read | OpenMode::Nonblocking | OpenMode::NoFollow);
    if (file.is_error())
        return source_file_error(file.release_error(), error_message);
    auto status = file.value()->stat();
    static constexpr size_t max_file_size = 128 * MiB;
    if (status.is_error())
        return source_file_error(status.release_error(), error_message);
    if (!S_ISREG(status.value().st_mode) || status.value().st_size < 0 || static_cast<u64>(status.value().st_size) > max_file_size)
        return Error::from_string_view(error_message);

    auto contents = TRY(ByteBuffer::create_uninitialized(static_cast<size_t>(status.value().st_size)));
    if (auto read = file.value()->read_until_filled(contents.bytes()); read.is_error()) {
        if (read.error().is_errno())
            return source_file_error(read.release_error(), error_message);
        return Error::from_string_view(error_message);
    }
    u8 extra_byte;
    auto extra = file.value()->read_some({ &extra_byte, 1 });
    if (extra.is_error())
        return source_file_error(extra.release_error(), error_message);
    if (!extra.value().is_empty())
        return Error::from_string_view(error_message);
    return contents;
}

static ErrorOr<JsonObject> import_bookmark(JsonObject const& source)
{
    JsonObject bookmark;
    bookmark.set("id"sv, generate_random_uuid());
    if (auto title = source.get_string("name"sv); title.has_value())
        bookmark.set("title"sv, *title);
    if (auto date = source.get_string("date_added"sv); date.has_value()) {
        if (auto microseconds = date->to_number<i64>(); microseconds.has_value() && *microseconds > CHROME_UNIX_EPOCH_USEC)
            bookmark.set("dateAdded"sv, (*microseconds - CHROME_UNIX_EPOCH_USEC) / 1000);
    }

    auto type = source.get_string("type"sv);
    if (type == "url"sv) {
        auto url = source.get_string("url"sv);
        if (!url.has_value())
            return Error::from_string_view(INVALID_BOOKMARKS);
        bookmark.set("type"sv, "bookmark"sv);
        bookmark.set("url"sv, *url);
    } else if (type == "folder"sv) {
        auto children = source.get_array("children"sv);
        if (!children.has_value())
            return Error::from_string_view(INVALID_BOOKMARKS);
        JsonArray imported_children;
        for (auto const& child : children->values()) {
            if (!child.is_object())
                return Error::from_string_view(INVALID_BOOKMARKS);
            TRY(imported_children.append(TRY(import_bookmark(child.as_object()))));
        }
        bookmark.set("type"sv, "folder"sv);
        bookmark.set("children"sv, move(imported_children));
    } else {
        return Error::from_string_view(INVALID_BOOKMARKS);
    }
    return bookmark;
}

static ErrorOr<void> import_bookmark_file(ReadonlyBytes contents, JsonArray& bookmarks)
{
    auto document = JsonValue::from_string({ reinterpret_cast<char const*>(contents.data()), contents.size() });
    if (document.is_error() && document.error().kind() != Error::Kind::StringLiteral)
        return document.release_error();
    if (document.is_error() || !document.value().is_object())
        return Error::from_string_view(INVALID_BOOKMARKS);
    auto const& object = document.value().as_object();
    if (object.get_integer<int>("version"sv) != 1)
        return Error::from_string_view(UNSUPPORTED_BOOKMARKS);
    auto roots = object.get_object("roots"sv);
    if (!roots.has_value())
        return Error::from_string_view(INVALID_BOOKMARKS);

    for (auto key : { "bookmark_bar"sv, "other"sv, "synced"sv }) {
        auto root = roots->get_object(key);
        if (!root.has_value() || root->get_string("type"sv) != "folder"sv)
            return Error::from_string_view(INVALID_BOOKMARKS);
        auto children = root->get_array("children"sv);
        if (!children.has_value())
            return Error::from_string_view(INVALID_BOOKMARKS);
        if (!children->is_empty())
            TRY(bookmarks.append(TRY(import_bookmark(*root))));
    }
    return {};
}

static ErrorOr<JsonArray> import_bookmarks(StringView profile)
{
    JsonArray bookmarks;
    for (auto name : { "Bookmarks"sv, "AccountBookmarks"sv }) {
        auto path = child_path(profile, name);
        auto status = Core::System::lstat(path);
        if (status.is_error()) {
            if (status.error().is_errno() && status.error().code() == ENOENT)
                continue;
            return source_file_error(status.release_error(), UNREADABLE_BOOKMARKS);
        }
        auto contents = TRY(read_import_file(path, UNREADABLE_BOOKMARKS));
        TRY(import_bookmark_file(contents.bytes(), bookmarks));
    }
    return bookmarks;
}

static Error history_database_error(int result)
{
    switch (result) {
    case SQLITE_NOMEM:
        return Error::from_errno(ENOMEM);
    case SQLITE_FULL:
        return Error::from_string_view(NO_SPACE_FOR_HISTORY);
    case SQLITE_BUSY:
    case SQLITE_CANTOPEN:
    case SQLITE_CORRUPT:
    case SQLITE_ERROR:
    case SQLITE_IOERR:
    case SQLITE_LOCKED:
    case SQLITE_NOTADB:
    case SQLITE_READONLY:
    case SQLITE_SCHEMA:
    case SQLITE_TOOBIG:
        return Error::from_string_view(UNREADABLE_HISTORY);
    default:
        return Error::from_string_literal("Could not query the Chrome history database.");
    }
}

static ErrorOr<StringView> history_text_column(sqlite3_stmt* statement, int column)
{
    if (sqlite3_column_type(statement, column) != SQLITE_TEXT)
        return StringView {};
    auto* text = sqlite3_column_text(statement, column);
    if (!text)
        return Error::from_errno(ENOMEM);
    return StringView { reinterpret_cast<char const*>(text), static_cast<size_t>(sqlite3_column_bytes(statement, column)) };
}

static ErrorOr<Vector<BrowserImportVisit>> read_history_database(ByteString const& path)
{
    sqlite3* database = nullptr;
    auto flags = SQLITE_OPEN_READONLY;
#ifdef SQLITE_OPEN_NOFOLLOW
    flags |= SQLITE_OPEN_NOFOLLOW;
#endif
    auto open_result = sqlite3_open_v2(path.characters(), &database, flags, nullptr);
    ScopeGuard close_database = [&] { sqlite3_close(database); };
    if (open_result != SQLITE_OK)
        return history_database_error(open_result);
    if (auto result = sqlite3_db_config(database, SQLITE_DBCONFIG_TRUSTED_SCHEMA, 0, nullptr); result != SQLITE_OK)
        return history_database_error(result);

    static constexpr auto query = R"SQL(
        SELECT urls.url, urls.title, COUNT(*), MAX(visits.visit_time)
        FROM visits JOIN urls ON urls.id = visits.url
        WHERE urls.hidden = 0 AND typeof(visits.visit_time) = 'integer' AND visits.visit_time > ?
        GROUP BY urls.id
    )SQL";
    sqlite3_stmt* statement = nullptr;
    auto prepare_result = sqlite3_prepare_v3(database, query, -1, SQLITE_PREPARE_NO_VTAB, &statement, nullptr);
    if (prepare_result == SQLITE_ERROR)
        return Error::from_string_view(INVALID_HISTORY);
    if (prepare_result != SQLITE_OK)
        return history_database_error(prepare_result);
    ScopeGuard finalize_statement = [&] { sqlite3_finalize(statement); };
    if (auto result = sqlite3_bind_int64(statement, 1, CHROME_UNIX_EPOCH_USEC); result != SQLITE_OK)
        return history_database_error(result);

    Vector<BrowserImportVisit> history;
    for (;;) {
        auto result = sqlite3_step(statement);
        if (result == SQLITE_DONE)
            return history;
        if (result != SQLITE_ROW)
            return history_database_error(result);

        auto url_bytes = TRY(history_text_column(statement, 0));
        if (url_bytes.is_empty() || url_bytes.contains('\0') || !Utf8View { url_bytes }.validate(AllowLonelySurrogates::No))
            continue;
        auto url = URL::Parser::basic_parse(url_bytes);
        if (!url.has_value())
            continue;
        auto title_bytes = TRY(history_text_column(statement, 1));
        Optional<String> title;
        if (!title_bytes.is_empty() && Utf8View { title_bytes }.validate(AllowLonelySurrogates::No))
            title = String::from_utf8_without_validation(title_bytes.bytes());
        auto visit = BrowserImportVisit::create(*url, move(title),
            UnixDateTime::from_microseconds_since_epoch(sqlite3_column_int64(statement, 3) - CHROME_UNIX_EPOCH_USEC),
            sqlite3_column_int64(statement, 2));
        if (visit.has_value())
            TRY(history.try_append(visit.release_value()));
    }
}

static ErrorOr<Optional<struct stat>> history_file_status(StringView path)
{
    auto status = Core::System::lstat(path);
    if (status.is_error()) {
        if (status.error().code() == ENOENT)
            return Optional<struct stat> {};
        return source_file_error(status.release_error(), UNREADABLE_HISTORY);
    }
    if (!S_ISREG(status.value().st_mode) || status.value().st_size < 0)
        return Error::from_string_view(UNREADABLE_HISTORY);
    return status.release_value();
}

static bool same_history_file(struct stat const& before, struct stat const& after)
{
#if defined(AK_OS_MACOS)
    auto same_times = before.st_mtimespec.tv_sec == after.st_mtimespec.tv_sec && before.st_mtimespec.tv_nsec == after.st_mtimespec.tv_nsec
        && before.st_ctimespec.tv_sec == after.st_ctimespec.tv_sec && before.st_ctimespec.tv_nsec == after.st_ctimespec.tv_nsec;
#else
    auto same_times = before.st_mtim.tv_sec == after.st_mtim.tv_sec && before.st_mtim.tv_nsec == after.st_mtim.tv_nsec
        && before.st_ctim.tv_sec == after.st_ctim.tv_sec && before.st_ctim.tv_nsec == after.st_ctim.tv_nsec;
#endif
    return same_times && before.st_dev == after.st_dev && before.st_ino == after.st_ino
        && before.st_mode == after.st_mode && before.st_size == after.st_size;
}

static ErrorOr<void> copy_history_snapshot(StringView profile, StringView destination)
{
    auto snapshot_write_error = [](Error error) {
        if (error.is_errno() && first_is_one_of(error.code(), ENOSPC, EDQUOT))
            return Error::from_string_view(NO_SPACE_FOR_HISTORY);
        if (is_access_error(error) || is_source_file_error(error))
            return Error::from_string_view(HISTORY_SNAPSHOT_FAILED);
        return error;
    };

    struct SnapshotFile {
        StringView name;
        Optional<struct stat> status {};
    };
    Array files { SnapshotFile { "History"sv }, SnapshotFile { "History-wal"sv }, SnapshotFile { "History-journal"sv } };
    static constexpr u64 maximum_snapshot_size = 512 * MiB;
    u64 total_size = 0;
    for (auto& file : files) {
        file.status = TRY(history_file_status(child_path(profile, file.name)));
        if (!file.status.has_value())
            continue;
        auto size = static_cast<u64>(file.status->st_size);
        if (size > maximum_snapshot_size - total_size)
            return Error::from_string_view(HISTORY_TOO_LARGE);
        total_size += size;
    }
    if (!files[0].status.has_value())
        return Error::from_string_view(UNREADABLE_HISTORY);

    Array<u8, 64 * KiB> buffer;
    for (auto const& file : files) {
        if (!file.status.has_value())
            continue;

        using OpenMode = Core::File::OpenMode;
        auto source = TRY(Core::File::open(child_path(profile, file.name), OpenMode::Read | OpenMode::Nonblocking | OpenMode::NoFollow));
        if (!same_history_file(*file.status, TRY(source->stat())))
            return Error::from_string_view(UNREADABLE_HISTORY);
        auto target = Core::File::open(child_path(destination, file.name), OpenMode::Write, 0600);
        if (target.is_error())
            return snapshot_write_error(target.release_error());
        auto remaining = static_cast<u64>(file.status->st_size);
        while (remaining > 0) {
            auto bytes = buffer.span().trim(min(remaining, static_cast<u64>(buffer.size())));
            if (auto read = source->read_until_filled(bytes); read.is_error()) {
                if (read.error().is_errno())
                    return read.release_error();
                return Error::from_string_view(UNREADABLE_HISTORY);
            }
            if (auto written = target.value()->write_until_depleted(bytes); written.is_error())
                return snapshot_write_error(written.release_error());
            remaining -= bytes.size();
        }
    }

    // SQLite rebuilds shared memory locally. Refuse the copy if any database or journal changed.
    for (auto const& file : files) {
        auto status = TRY(history_file_status(child_path(profile, file.name)));
        if (status.has_value() != file.status.has_value() || (status.has_value() && !same_history_file(*file.status, *status)))
            return Error::from_string_view(UNREADABLE_HISTORY);
    }
    return {};
}

static ErrorOr<Vector<BrowserImportVisit>> import_history(StringView profile)
{
    auto canonical_profile = FileSystem::real_path(profile);
    if (canonical_profile.is_error())
        return source_file_error(canonical_profile.release_error(), UNREADABLE_HISTORY);
    if (!TRY(history_file_status(child_path(canonical_profile.value(), "History"sv))).has_value())
        return Vector<BrowserImportVisit> {};

    // SQLite can create WAL sidecars even when it opens the database read-only.
    // Open only the private copy, including when the source is on the Flatpak document portal.
    QTemporaryDir snapshot;
    if (!snapshot.isValid())
        return Error::from_string_view(HISTORY_SNAPSHOT_FAILED);
    auto directory = FileSystem::real_path(ak_byte_string_from_qstring(snapshot.path()));
    if (directory.is_error())
        return Error::from_string_view(HISTORY_SNAPSHOT_FAILED);
    if (auto copied = copy_history_snapshot(canonical_profile.value(), directory.value()); copied.is_error())
        return source_file_error(copied.release_error(), UNREADABLE_HISTORY);
    return read_history_database(child_path(directory.value(), "History"sv));
}

// These identifiers and the record layouts are defined by Chromium's
// components/sessions/core/session_service_commands.cc and command_storage_backend.cc.
enum class SessionCommand : u8 {
    SetTabWindow = 0,
    SetTabIndex = 2,
    PruneNavigationFromBack = 5,
    UpdateTabNavigation = 6,
    SetSelectedNavigation = 7,
    SetWindowType = 9,
    PruneNavigationFromFront = 11,
    TabClosed = 16,
    WindowClosed = 17,
    PruneNavigationRange = 24,
    InitialStateMarker = 255,
};

struct SessionTab {
    i32 window_id { 0 };
    i32 visual_index { -1 };
    i32 selected_navigation { -1 };
    struct Navigation {
        i32 index;
        StringView url;
    };
    Vector<Navigation> navigations;

    size_t first_navigation_at_or_after(i64 index) const
    {
        size_t position = 0;
        while (position < navigations.size() && navigations[position].index < index)
            ++position;
        return position;
    }

    void prune_navigation_range(i32 index, i32 count)
    {
        i64 end_index = static_cast<i64>(index) + count;
        if (selected_navigation >= end_index)
            selected_navigation -= count;
        else if (selected_navigation >= index)
            selected_navigation = index - 1;

        auto first = first_navigation_at_or_after(index);
        auto end = first_navigation_at_or_after(end_index);
        navigations.remove(first, end - first);
        for (size_t i = first; i < navigations.size(); ++i)
            navigations[i].index -= count;
    }
};

static i32 read_session_int(ReadonlyBytes bytes, size_t offset)
{
    return static_cast<i32>(AK::convert_between_host_and_little_endian(ByteReader::load32(bytes.offset_pointer(offset))));
}

static ErrorOr<Vector<URL::URL>> parse_session(ReadonlyBytes bytes)
{
    if (bytes.size() < 8 || bytes.slice(0, 4) != "SNSS"sv.bytes())
        return Error::from_string_view(INVALID_SESSION);
    auto version = read_session_int(bytes, 4);
    if (version == 2 || version == 4 || version == 5)
        return Error::from_string_view(ENCRYPTED_SESSION);
    if (version != 3)
        return Error::from_string_view(UNSUPPORTED_SESSION);

    HashMap<i32, SessionTab> tabs;
    HashTable<i32> normal_windows;
    bool has_initial_state = false;
    bytes = bytes.slice(8);
    while (!bytes.is_empty()) {
        if (bytes.size() < 2)
            return Error::from_string_view(INVALID_SESSION);
        auto size = AK::convert_between_host_and_little_endian(ByteReader::load16(bytes.data()));
        bytes = bytes.slice(2);
        if (size == 0 || size > bytes.size())
            return Error::from_string_view(INVALID_SESSION);
        auto command = static_cast<SessionCommand>(bytes[0]);
        auto payload = bytes.slice(1, size - 1);
        bytes = bytes.slice(size);

        switch (command) {
        case SessionCommand::SetTabWindow:
        case SessionCommand::SetTabIndex:
        case SessionCommand::SetSelectedNavigation:
        case SessionCommand::SetWindowType:
        case SessionCommand::PruneNavigationFromBack:
        case SessionCommand::PruneNavigationFromFront: {
            if (payload.size() != 8)
                return Error::from_string_view(INVALID_SESSION);
            auto id = read_session_int(payload, 0);
            auto value = read_session_int(payload, 4);
            if (command == SessionCommand::SetTabWindow) {
                tabs.ensure(value).window_id = id;
            } else if (command == SessionCommand::SetTabIndex) {
                tabs.ensure(id).visual_index = value;
            } else if (command == SessionCommand::SetSelectedNavigation) {
                tabs.ensure(id).selected_navigation = value;
            } else if (command == SessionCommand::SetWindowType) {
                if (value == 0)
                    normal_windows.set(id);
                else
                    normal_windows.remove(id);
            } else if (command == SessionCommand::PruneNavigationFromBack) {
                auto& tab = tabs.ensure(id);
                auto first = tab.first_navigation_at_or_after(value);
                tab.navigations.remove(first, tab.navigations.size() - first);
            } else {
                if (value <= 0)
                    return Error::from_string_view(INVALID_SESSION);
                tabs.ensure(id).prune_navigation_range(0, value);
            }
            break;
        }
        case SessionCommand::TabClosed:
        case SessionCommand::WindowClosed:
            if (payload.size() != 16)
                return Error::from_string_view(INVALID_SESSION);
            if (command == SessionCommand::TabClosed)
                tabs.remove(read_session_int(payload, 0));
            else
                normal_windows.remove(read_session_int(payload, 0));
            break;
        case SessionCommand::PruneNavigationRange: {
            if (payload.size() != 12)
                return Error::from_string_view(INVALID_SESSION);
            auto index = read_session_int(payload, 4);
            auto count = read_session_int(payload, 8);
            if (index < 0 || count <= 0)
                return Error::from_string_view(INVALID_SESSION);
            tabs.ensure(read_session_int(payload, 0)).prune_navigation_range(index, count);
            break;
        }
        case SessionCommand::UpdateTabNavigation: {
            // Chromium's Pickle starts with the payload size, then tab ID, navigation
            // index, and length-prefixed virtual URL. Do not read any remaining fields.
            if (payload.size() < 16 || read_session_int(payload, 0) != static_cast<i32>(payload.size() - 4))
                return Error::from_string_view(INVALID_SESSION);
            auto index = read_session_int(payload, 8);
            auto url_length = read_session_int(payload, 12);
            if (index < 0 || url_length < 0 || static_cast<size_t>(url_length) > payload.size() - 16)
                return Error::from_string_view(INVALID_SESSION);
            auto& tab = tabs.ensure(read_session_int(payload, 4));
            StringView url { reinterpret_cast<char const*>(payload.offset_pointer(16)), static_cast<size_t>(url_length) };
            auto position = tab.first_navigation_at_or_after(index);
            if (position < tab.navigations.size() && tab.navigations[position].index == index)
                tab.navigations[position].url = url;
            else
                TRY(tab.navigations.try_insert(position, SessionTab::Navigation { index, url }));
            break;
        }
        case SessionCommand::InitialStateMarker:
            if (!payload.is_empty())
                return Error::from_string_view(INVALID_SESSION);
            has_initial_state = true;
            break;
        default:
            break;
        }
    }
    if (!has_initial_state)
        return Error::from_string_view(INVALID_SESSION);

    struct OpenTab {
        i32 window_id;
        i32 visual_index;
        i32 tab_id;
        URL::URL url;
    };
    Vector<OpenTab> open_tabs;
    for (auto const& [id, tab] : tabs) {
        if (tab.window_id == 0 || !normal_windows.contains(tab.window_id) || tab.navigations.is_empty())
            continue;
        // If the selected index is not persisted, Chromium uses the next entry,
        // or the last entry when no following entry exists.
        auto position = min(tab.first_navigation_at_or_after(tab.selected_navigation), tab.navigations.size() - 1);
        auto selected_url = tab.navigations[position].url;
        if (selected_url.contains('\0'))
            continue;
        auto url = URL::Parser::basic_parse(selected_url);
        if (url.has_value() && url->scheme().is_one_of("http"sv, "https"sv))
            TRY(open_tabs.try_append({ tab.window_id, tab.visual_index, id, url.release_value() }));
    }
    if (open_tabs.is_empty())
        return Error::from_string_view(NO_IMPORTABLE_TABS);

    quick_sort(open_tabs, [](auto const& a, auto const& b) {
        if (a.window_id != b.window_id)
            return a.window_id < b.window_id;
        if (a.visual_index != b.visual_index)
            return a.visual_index < b.visual_index;
        return a.tab_id < b.tab_id;
    });
    Vector<URL::URL> urls;
    TRY(urls.try_ensure_capacity(open_tabs.size()));
    for (auto& tab : open_tabs)
        urls.unchecked_append(move(tab.url));
    return urls;
}

static ErrorOr<Vector<URL::URL>> import_tabs(StringView profile)
{
    static constexpr auto prefix = "Session_"sv;
    ByteString newest_file;
    u64 newest_timestamp = 0;
    bool encrypted = false;
    for (auto directory_name : CHROME_SESSION_DIRECTORIES) {
        auto directory = child_path(profile, directory_name);
        auto status = Core::System::lstat(directory);
        if (status.is_error()) {
            if (status.error().is_errno() && status.error().code() == ENOENT)
                continue;
            return source_file_error(status.release_error(), UNREADABLE_SESSION);
        }
        if (!S_ISDIR(status.value().st_mode))
            return Error::from_string_view(UNREADABLE_SESSION);

        Core::DirIterator files(directory, Core::DirIterator::NoStat);
        while (files.has_next()) {
            auto name = files.next_path();
            if (!name.starts_with(prefix))
                continue;
            auto timestamp = name.view().substring_view(prefix.length()).to_number<u64>(TrimWhitespace::No);
            if (timestamp.has_value() && (newest_file.is_empty() || *timestamp >= newest_timestamp)) {
                newest_file = child_path(directory, name);
                newest_timestamp = *timestamp;
                encrypted = directory_name == "Sessions_Encrypted"sv;
            }
        }
        if (files.has_error())
            return source_file_error(files.error(), UNREADABLE_SESSION);
    }
    if (newest_file.is_empty())
        return Error::from_string_view(NO_SAVED_SESSION);
    if (encrypted) {
        auto status = Core::System::lstat(newest_file);
        if (status.is_error())
            return source_file_error(status.release_error(), UNREADABLE_SESSION);
        if (!S_ISREG(status.value().st_mode))
            return Error::from_string_view(UNREADABLE_SESSION);
        return Error::from_string_view(ENCRYPTED_SESSION);
    }
    auto contents = TRY(read_import_file(newest_file, UNREADABLE_SESSION));
    return parse_session(contents.bytes());
}

static ErrorOr<bool> has_chrome_profile_files(StringView profile)
{
    Optional<Error> access_error;
    auto has_marker = [&](StringView name, auto is_expected_type) -> ErrorOr<bool> {
        auto status = Core::System::lstat(child_path(profile, name));
        if (!status.is_error())
            return is_expected_type(status.value().st_mode);
        auto error = status.release_error();
        if (is_access_error(error)) {
            access_error = move(error);
        } else if (!is_source_file_error(error)) {
            return error;
        }
        return false;
    };
    for (auto name : { "Preferences"sv, "Bookmarks"sv, "AccountBookmarks"sv, "History"sv }) {
        if (TRY(has_marker(name, [](mode_t mode) { return S_ISREG(mode); })))
            return true;
    }
    for (auto name : CHROME_SESSION_DIRECTORIES) {
        if (TRY(has_marker(name, [](mode_t mode) { return S_ISDIR(mode); })))
            return true;
    }
    if (access_error.has_value())
        return access_error.release_value();
    return false;
}

ErrorOr<BrowserImportData> read_chrome_import(ByteString const& profile_path, BrowserImportOptions options)
{
    auto profile = profile_path.view();
    if (profile.is_empty() || profile.contains('\0'))
        return Error::from_string_literal("Invalid Chrome profile path");
    while (profile.length() > 1 && profile.ends_with('/'))
        profile = profile.substring_view(0, profile.length() - 1);
    auto status = Core::System::lstat(profile);
    if (status.is_error())
        return source_file_error(status.release_error(), "Cannot read the Chrome profile folder"sv);
    if (!S_ISDIR(status.value().st_mode) || !TRY(has_chrome_profile_files(profile)))
        return Error::from_string_literal("Choose a Chrome profile folder, such as Default or Profile 1.");

    BrowserImportData data;
    auto combined = (options.bookmarks && options.history) || (options.tabs && (options.bookmarks || options.history));
    Optional<Error> access_error;
    Optional<Error> store_error;
    auto read_store = [&](auto result, auto& items, StringView& unavailable, StringView warning, auto... known_failures) -> ErrorOr<void> {
        if (!result.is_error()) {
            items = result.release_value();
            return {};
        }
        auto error = result.release_error();
        if (!combined)
            return error;
        if (is_access_error(error)) {
            access_error = move(error);
        } else if (error.kind() != Error::Kind::StringLiteral || !error.string_literal().is_one_of(known_failures...)) {
            return error;
        } else if (!store_error.has_value()) {
            store_error = move(error);
        }
        unavailable = warning;
        return {};
    };
    if (options.bookmarks)
        TRY(read_store(import_bookmarks(profile), data.bookmarks, data.bookmarks_unavailable, "Cannot import bookmarks from this Chrome profile."sv,
            INVALID_BOOKMARKS, UNSUPPORTED_BOOKMARKS, UNREADABLE_BOOKMARKS));
    if (options.history)
        TRY(read_store(import_history(profile), data.history, data.history_unavailable, "Cannot import history from this Chrome profile."sv,
            INVALID_HISTORY, UNREADABLE_HISTORY, HISTORY_TOO_LARGE, NO_SPACE_FOR_HISTORY, HISTORY_SNAPSHOT_FAILED));
    if (options.tabs) {
        auto tabs = import_tabs(profile);
        if (!tabs.is_error()) {
            data.tabs = tabs.release_value();
        } else {
            auto error = tabs.release_error();
            if (combined && is_access_error(error)) {
                access_error = move(error);
                data.tabs_unavailable = UNREADABLE_SESSION;
            } else {
                auto reason = error.string_literal();
                if (error.kind() != Error::Kind::StringLiteral || !reason.is_one_of(INVALID_SESSION, UNSUPPORTED_SESSION, ENCRYPTED_SESSION, UNREADABLE_SESSION, NO_SAVED_SESSION, NO_IMPORTABLE_TABS))
                    return error;
                auto checking_for_any_data = (options.bookmarks || options.history) && data.bookmarks.is_empty() && data.history.is_empty();
                if (reason != NO_SAVED_SESSION || !checking_for_any_data)
                    data.tabs_unavailable = reason;
            }
        }
    }
    if (data.bookmarks.is_empty() && data.history.is_empty() && data.tabs.is_empty()) {
        if (access_error.has_value())
            return access_error.release_value();
        if (store_error.has_value())
            return store_error.release_value();
    }
    return data;
}

}
