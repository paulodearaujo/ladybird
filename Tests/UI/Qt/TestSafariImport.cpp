/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ScopeGuard.h>
#include <LibTest/TestCase.h>
#include <UI/Qt/BrowserImportSources.h>
#include <UI/Qt/StringUtils.h>

#include <QClipboard>
#include <QGuiApplication>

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
