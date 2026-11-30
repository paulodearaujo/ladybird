/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonObject.h>
#include <AK/ScopeGuard.h>
#include <LibTest/TestCase.h>
#include <UI/Qt/BrowserImportSources.h>
#include <UI/Qt/StringUtils.h>
#include <archive.h>
#include <archive_entry.h>
#include <locale.h>

#include <QClipboard>
#include <QFile>
#include <QGuiApplication>
#include <QTemporaryDir>

using namespace Ladybird;

static ErrorOr<Vector<URL::URL>> read_fixture(StringView text)
{
    VERIFY(QGuiApplication::platformName() == QStringLiteral("offscreen"));
    auto* clipboard = QGuiApplication::clipboard();
    clipboard->clear();
    ScopeGuard clear_clipboard = [&] { clipboard->clear(); };
    clipboard->setText(qstring_from_ak_string(text));
    return read_safari_copied_tabs();
}

TEST_CASE(safari_copied_tabs_plain_text)
{
    auto tabs = MUST(read_fixture(
        "Café — Menu\n"
        "https://menu.example/today\n"
        "\n"
        "https://not-a-tab.example/title\n"
        "http://news.example/article\n"
        "\n"
        "Café — Menu\n"
        "https://menu.example/today"sv));

    Vector<String> urls;
    for (auto const& tab : tabs)
        urls.append(tab.serialize());
    EXPECT_EQ(urls, (Vector<String> { "https://menu.example/today"_string, "http://news.example/article"_string, "https://menu.example/today"_string }));
}

TEST_CASE(safari_copied_tabs_crlf_and_invalid_blocks)
{
    auto tabs = MUST(read_fixture(
        "\r\n"
        "Title on one line\r\n"
        "and another\r\n"
        "HTTPS://first.example/path\r\n"
        " \t\r\n"
        "https://not-a-tab.example/title\r\n"
        "file:///Users/example/private.html\r\n"
        "\r\n"
        "https://invalid\t.example/\r\n"
        "\r\n"
        "https://[invalid]/\r\n"
        "\r\n"
        "https:///missing-authority.example/\r\n"
        "\r\n"
        "https://invalid.example/\xC2\x85suffix\r\n"
        "\r\n"
        "https://last.example/path\r\n"sv));

    Vector<String> urls;
    for (auto const& tab : tabs)
        urls.append(tab.serialize());
    EXPECT_EQ(urls, (Vector<String> { "https://first.example/path"_string, "https://last.example/path"_string }));
}

TEST_CASE(safari_copied_tabs_no_usable_urls)
{
    auto result = read_fixture(
        "https://not-a-tab.example/title\n"
        "javascript:void(0)\n"
        "\n"
        "https://\n"
        "\n"
        "ordinary text"sv);
    EXPECT(result.is_error());
    if (result.is_error())
        EXPECT_EQ(result.error().string_literal(), "Copy links from a regular Safari window, then review the import again."sv);
}

TEST_CASE(safari_copied_tabs_size_limit)
{
    auto links = "\n\nhttps://example.test/\n"sv;
    // A two-byte title character makes the oversized fixture fit the UTF-16
    // limit, but not the UTF-8 limit.
    auto padding = ByteString::repeated('a', 512 * KiB - 1 - links.length());
    auto above_limit = ByteString::formatted("é{}{}", padding, links);
    EXPECT_EQ(MUST(read_fixture(above_limit.substring_view(0, 512 * KiB))).size(), 1u);
    auto result = read_fixture(above_limit.view());
    EXPECT(result.is_error());
    if (result.is_error())
        EXPECT(result.error().string_literal().contains("Copy links from a smaller Safari tab group"sv));
}

static ByteString write_safari_archive(QTemporaryDir const& directory, StringView json)
{
    VERIFY(directory.isValid());
    auto encoded_path = QFile::encodeName(directory.filePath(QStringLiteral("Safari.zip")));
    ByteString path(encoded_path.constData(), encoded_path.size());

    auto locale = newlocale(LC_CTYPE_MASK, "UTF-8", nullptr);
    VERIFY(locale);
    ScopeGuard free_locale = [&] { freelocale(locale); };
    auto previous_locale = uselocale(locale);
    VERIFY(previous_locale);
    ScopeGuard restore_locale = [&] { uselocale(previous_locale); };

    auto* writer = archive_write_new();
    VERIFY(writer);
    ScopeGuard free_writer = [&] { archive_write_free(writer); };
    VERIFY(archive_write_set_format_zip(writer) == ARCHIVE_OK);
    VERIFY(archive_write_open_filename(writer, path.characters()) == ARCHIVE_OK);
    auto add_member = [&](char const* name, StringView contents) {
        auto* entry = archive_entry_new();
        VERIFY(entry);
        ScopeGuard free_entry = [&] { archive_entry_free(entry); };
        archive_entry_set_pathname(entry, name);
        archive_entry_set_filetype(entry, AE_IFREG);
        archive_entry_set_perm(entry, 0644);
        archive_entry_set_size(entry, contents.length());
        VERIFY(archive_write_header(writer, entry) == ARCHIVE_OK);
        if (!contents.is_empty())
            VERIFY(archive_write_data(writer, contents.characters_without_null_termination(), contents.length()) == static_cast<la_ssize_t>(contents.length()));
        VERIFY(archive_write_finish_entry(writer) == ARCHIVE_OK);
    };
    add_member("Bookmarks.html", "<!DOCTYPE NETSCAPE-Bookmark-file-1><html><body><dl><dt><a href=\"https://example.test/\">Example</a></dt></dl></body></html>"sv);
    add_member("Données de navigation.json", json);
    VERIFY(archive_write_close(writer) == ARCHIVE_OK);
    return path;
}

TEST_CASE(safari_archive_rejects_unreadable_json_only_when_importing_history)
{
    for (auto json : { R"({"metadata":{"data_type":)"sv, ""sv }) {
        QTemporaryDir directory;
        auto path = write_safari_archive(directory, json);

        auto result = read_safari_import(path, { .bookmarks = true, .history = true });
        EXPECT(result.is_error());
        if (result.is_error())
            EXPECT_EQ(result.error().string_literal(), "The Safari archive contains unreadable or damaged data. Export your browsing data from Safari again, then retry the import."sv);

        auto data = MUST(read_safari_import(path, { .bookmarks = true }));
        EXPECT_EQ(data.bookmarks.size(), 1u);
        if (data.bookmarks.size() == 1)
            EXPECT_EQ(data.bookmarks.at(0).as_object().get_string("url"sv).value(), "https://example.test/"sv);
        EXPECT(data.history.is_empty());
    }
}

TEST_CASE(safari_archive_ignores_valid_non_history_json)
{
    QTemporaryDir directory;
    auto path = write_safari_archive(directory, R"({"metadata":{"data_type":"extensions","schema_version":1},"extensions":[]})"sv);

    auto data = MUST(read_safari_import(path, { .bookmarks = true, .history = true }));
    EXPECT_EQ(data.bookmarks.size(), 1u);
    EXPECT(data.history.is_empty());
}
