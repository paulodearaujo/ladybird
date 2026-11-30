/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ByteBuffer.h>
#include <AK/CharacterTypes.h>
#include <AK/JsonObject.h>
#include <AK/QuickSort.h>
#include <AK/Random.h>
#include <AK/ScopeGuard.h>
#include <AK/Utf8View.h>
#include <LibURL/Parser.h>
#include <UI/Qt/BrowserHistoryImportMac.h>
#include <UI/Qt/BrowserImportSources.h>
#include <archive.h>
#include <archive_entry.h>
#include <fcntl.h>
#include <libxml/HTMLparser.h>
#include <locale.h>
#include <sys/stat.h>
#include <unistd.h>

#include <QClipboard>
#include <QGuiApplication>

namespace Ladybird {

static constexpr size_t MAX_ARCHIVE_SIZE = 128 * MiB;
static constexpr size_t MAX_ARCHIVE_ENTRIES = 1024;
static constexpr size_t MAX_MEMBER_SIZE = 64 * MiB;
static constexpr size_t MAX_EXPANDED_SIZE = 128 * MiB;
static constexpr size_t MAX_COPIED_TABS_SIZE = 512 * KiB;

ErrorOr<Vector<URL::URL>> read_safari_copied_tabs()
{
    auto too_large = Error::from_string_literal("Too many copied Safari links. Copy links from a smaller Safari tab group, then review the import again.");
    auto clipboard_text = QGuiApplication::clipboard()->text();
    if (static_cast<size_t>(clipboard_text.size()) > MAX_COPIED_TABS_SIZE)
        return too_large;
    auto utf8 = clipboard_text.toUtf8();
    StringView text { utf8.constData(), static_cast<size_t>(utf8.size()) };
    if (text.length() > MAX_COPIED_TABS_SIZE)
        return too_large;

    Vector<URL::URL> tabs;
    auto append_link = [&](StringView link) -> ErrorOr<void> {
        size_t authority_start;
        if (link.starts_with("https://"sv, CaseSensitivity::CaseInsensitive))
            authority_start = "https://"sv.length();
        else if (link.starts_with("http://"sv, CaseSensitivity::CaseInsensitive))
            authority_start = "http://"sv.length();
        else
            return {};
        if (link.length() == authority_start || link[authority_start] == '/')
            return {};

        Utf8View code_points { link };
        for (auto code_point : code_points) {
            if (is_ascii_control(code_point) || (code_point >= 0x80 && code_point <= 0x9f) || code_point == ' ' || code_point == '\\')
                return {};
        }
        if (auto url = URL::Parser::basic_parse(link); url.has_value())
            TRY(tabs.try_append(url.release_value()));
        return {};
    };

    StringView last_line;
    // Safari copies each tab as a blank-separated paragraph ending in its URL.
    TRY(text.for_each_split_view('\n', SplitBehavior::KeepEmpty, [&](StringView line) -> ErrorOr<void> {
        if (line.ends_with('\r'))
            line = line.substring_view(0, line.length() - 1);
        if (!line.trim(" \t"sv).is_empty()) {
            last_line = line;
            return {};
        }
        TRY(append_link(last_line));
        last_line = {};
        return {};
    }));
    TRY(append_link(last_line));

    if (tabs.is_empty())
        return Error::from_string_literal("Copy links from a regular Safari window, then review the import again.");
    return tabs;
}

static ErrorOr<ByteBuffer> read_member(archive& reader, archive_entry& entry, size_t& expanded_size)
{
    auto declared_size = archive_entry_size(&entry);
    if (!archive_entry_size_is_set(&entry) || declared_size < 0)
        return Error::from_string_literal("A Safari archive entry has no valid size");
    auto size = static_cast<size_t>(declared_size);
    if (size > MAX_MEMBER_SIZE || size > MAX_EXPANDED_SIZE - expanded_size)
        return Error::from_string_literal("The expanded Safari archive exceeds the import size limit");

    auto bytes = TRY(ByteBuffer::create_uninitialized(size));
    size_t offset = 0;
    while (offset < size) {
        auto nread = archive_read_data(&reader, bytes.data() + offset, size - offset);
        if (nread <= 0)
            return Error::from_string_literal("Could not read a Safari archive entry");
        offset += static_cast<size_t>(nread);
    }
    u8 extra_byte;
    if (archive_read_data(&reader, &extra_byte, sizeof(extra_byte)) != 0)
        return Error::from_string_literal("A Safari archive entry does not match its declared size");
    expanded_size += size;
    return bytes;
}

static bool has_tag(xmlNode const& node, char const* tag)
{
    return node.type == XML_ELEMENT_NODE && xmlStrEqual(node.name, reinterpret_cast<xmlChar const*>(tag));
}

static StringView xml_string_view(xmlChar const* text)
{
    if (!text)
        return {};
    return { text, static_cast<size_t>(xmlStrlen(text)) };
}

static ErrorOr<String> bookmark_title(xmlNode const& node)
{
    auto* content = xmlNodeGetContent(&node);
    ScopeGuard free_content = [&] { xmlFree(content); };
    return String::from_utf8(xml_string_view(content));
}

static ErrorOr<void> append_folder(JsonArray& items, xmlNode const*& heading, JsonArray children)
{
    JsonObject folder;
    folder.set("id"sv, generate_random_uuid());
    folder.set("type"sv, "folder"sv);
    folder.set("title"sv, TRY(bookmark_title(*heading)));
    folder.set("children"sv, move(children));
    heading = nullptr;
    return items.append(move(folder));
}

static ErrorOr<void> append_bookmarks(JsonArray& items, xmlNode const* node, xmlNode const*& heading)
{
    for (; node; node = node->next) {
        if (has_tag(*node, "dl")) {
            xmlNode const* nested_heading = nullptr;
            JsonArray children;
            auto& destination = heading ? children : items;
            TRY(append_bookmarks(destination, node->children, nested_heading));
            if (nested_heading)
                TRY(append_folder(destination, nested_heading, {}));
            if (heading)
                TRY(append_folder(items, heading, move(children)));
        } else if (has_tag(*node, "dt") || has_tag(*node, "dd") || has_tag(*node, "p")) {
            // libxml can nest adjacent entries when the export omits closing DT tags.
            TRY(append_bookmarks(items, node->children, heading));
        } else if (node->parent && has_tag(*node->parent, "dt")) {
            if (has_tag(*node, "h3")) {
                if (heading)
                    TRY(append_folder(items, heading, {}));
                heading = node;
            } else if (has_tag(*node, "a")) {
                if (heading)
                    TRY(append_folder(items, heading, {}));
                auto* href = xmlGetProp(node, reinterpret_cast<xmlChar const*>("href"));
                ScopeGuard free_href = [&] { xmlFree(href); };
                auto url = xml_string_view(href);
                if (url.is_empty())
                    continue;
                JsonObject bookmark;
                bookmark.set("id"sv, generate_random_uuid());
                bookmark.set("type"sv, "bookmark"sv);
                bookmark.set("title"sv, TRY(bookmark_title(*node)));
                bookmark.set("url"sv, TRY(String::from_utf8(url)));
                TRY(items.append(move(bookmark)));
            }
        }
    }
    return {};
}

static ErrorOr<void> read_safari_bookmarks(ReadonlyBytes bytes, JsonArray& items)
{
    if (bytes.is_empty())
        return {};
    auto* parser = htmlNewParserCtxt();
    if (!parser)
        return Error::from_string_literal("Could not allocate a Safari bookmarks parser");
    ScopeGuard free_parser = [&] { htmlFreeParserCtxt(parser); };
    parser->sax->resolveEntity = nullptr;
    parser->sax->externalSubset = nullptr;

    auto* document = htmlCtxtReadMemory(parser, reinterpret_cast<char const*>(bytes.data()), static_cast<int>(bytes.size()),
        nullptr, "UTF-8", HTML_PARSE_NONET | HTML_PARSE_NODEFDTD | HTML_PARSE_NOERROR | HTML_PARSE_NOWARNING);
    if (!document)
        return Error::from_string_literal("Could not parse Safari bookmarks");
    ScopeGuard free_document = [&] { xmlFreeDoc(document); };
    auto* doctype = xmlGetIntSubset(document);
    if (!doctype || xmlStrcasecmp(doctype->name, reinterpret_cast<xmlChar const*>("NETSCAPE-Bookmark-file-1")) != 0)
        return {};

    auto* root = xmlDocGetRootElement(document);
    for (auto* node = root ? root->children : nullptr; node; node = node->next) {
        if (!has_tag(*node, "body"))
            continue;
        xmlNode const* heading = nullptr;
        TRY(append_bookmarks(items, node->children, heading));
        if (heading)
            TRY(append_folder(items, heading, {}));
        break;
    }
    return {};
}

static Optional<StringView> utf8_view(NSString* string)
{
    if (auto const* utf8 = string.UTF8String)
        return StringView { utf8, [string lengthOfBytesUsingEncoding:NSUTF8StringEncoding] };
    return {};
}

static ErrorOr<void> append_history(ReadonlyBytes bytes, Vector<BrowserImportVisit>& history)
{
    static constexpr char unreadable_archive_data[] = "The Safari archive contains unreadable or damaged data. Export your browsing data from Safari again, then retry the import.";
    if (bytes.is_empty())
        return Error::from_string_literal(unreadable_archive_data);
    @autoreleasepool {
        auto* json = [NSData dataWithBytesNoCopy:const_cast<u8*>(bytes.data()) length:bytes.size() freeWhenDone:NO];
        auto outcome = read_safari_history(json, ^bool(NSString* url_string, NSString* title_string, i64 timestamp, i64 count) {
            auto utf8_url = utf8_view(url_string);
            if (!utf8_url.has_value())
                return true;
            auto url = URL::Parser::basic_parse(*utf8_url);
            if (!url.has_value())
                return true;
            Optional<String> title;
            if (auto utf8 = utf8_view(title_string); utf8.has_value()) {
                auto parsed_title = String::from_utf8(*utf8);
                if (parsed_title.is_error())
                    return false;
                title = parsed_title.release_value();
            }
            auto visit = BrowserImportVisit::create(*url, move(title), UnixDateTime::from_microseconds_since_epoch(timestamp), count);
            return !visit.has_value() || !history.try_append(visit.release_value()).is_error();
        });

        if (outcome == HistoryImportResult::InvalidFormat) {
            // History, cards, and extensions share the same file extension.
            id document = [NSJSONSerialization JSONObjectWithData:json options:NSJSONReadingFragmentsAllowed error:nullptr];
            if (!document)
                return Error::from_string_literal(unreadable_archive_data);
            id metadata = [document isKindOfClass:NSDictionary.class] ? document[@"metadata"] : nil;
            id type = [metadata isKindOfClass:NSDictionary.class] ? metadata[@"data_type"] : nil;
            if (![type isKindOfClass:NSString.class] || ![type isEqualToString:@"history"])
                return {};
        }
        if (outcome != HistoryImportResult::Success)
            return Error::from_string_literal("Could not import Safari history");
    }
    return {};
}

ErrorOr<BrowserImportData> read_safari_import(ByteString const& archive_path, BrowserImportOptions options)
{
    BrowserImportData data;
    if (!options.bookmarks && !options.history)
        return data;

    auto fd = open(archive_path.characters(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return Error::from_string_literal("Could not open the Safari archive");
    ScopeGuard close_file = [&] { close(fd); };
    struct stat archive_stat;
    if (fstat(fd, &archive_stat) < 0 || !S_ISREG(archive_stat.st_mode))
        return Error::from_string_literal("The Safari archive must be a regular file");
    if (archive_stat.st_size > static_cast<off_t>(MAX_ARCHIVE_SIZE))
        return Error::from_string_literal("The Safari archive exceeds the import size limit");

    // libarchive converts ZIP filenames to the current locale. Keep that conversion
    // UTF-8 for localized exports without changing the process-wide locale.
    auto archive_locale = newlocale(LC_CTYPE_MASK, "UTF-8", nullptr);
    if (!archive_locale)
        return Error::from_string_literal("Could not set the Safari archive filename encoding");
    ScopeGuard free_locale = [&] { freelocale(archive_locale); };
    auto previous_locale = uselocale(archive_locale);
    if (!previous_locale)
        return Error::from_string_literal("Could not set the Safari archive filename encoding");
    ScopeGuard restore_locale = [&] { uselocale(previous_locale); };

    auto* reader = archive_read_new();
    if (!reader)
        return Error::from_string_literal("Could not allocate a Safari archive reader");
    ScopeGuard free_reader = [&] { archive_read_free(reader); };
    if (archive_read_support_format_zip_seekable(reader) != ARCHIVE_OK
        || archive_read_set_format_option(reader, "zip", "mac-ext", nullptr) != ARCHIVE_OK
        || archive_read_open_fd(reader, fd, 64 * KiB) != ARCHIVE_OK)
        return Error::from_string_literal("Could not open the Safari ZIP archive");

    size_t entry_count = 0;
    size_t expanded_size = 0;
    for (;;) {
        archive_entry* entry = nullptr;
        auto status = archive_read_next_header(reader, &entry);
        if (status == ARCHIVE_EOF)
            break;
        if (status != ARCHIVE_OK)
            return Error::from_string_literal("Could not read the Safari ZIP archive");
        if (++entry_count > MAX_ARCHIVE_ENTRIES)
            return Error::from_string_literal("The Safari archive contains too many entries");
        if (archive_entry_filetype(entry) != AE_IFREG)
            continue;

        auto* pathname = archive_entry_pathname(entry);
        if (!pathname)
            return Error::from_string_literal("A Safari archive entry has no filename");
        StringView name { pathname, strlen(pathname) };
        if (name.starts_with("__MACOSX/"sv))
            continue;
        if (auto slash = name.find_last('/'); slash.has_value())
            name = name.substring_view(*slash + 1);
        if (name.starts_with("._"sv))
            continue;
        if (options.bookmarks && name.ends_with(".html"sv, CaseSensitivity::CaseInsensitive)) {
            auto bytes = TRY(read_member(*reader, *entry, expanded_size));
            TRY(read_safari_bookmarks(bytes, data.bookmarks));
        } else if (options.history && name.ends_with(".json"sv, CaseSensitivity::CaseInsensitive)) {
            auto bytes = TRY(read_member(*reader, *entry, expanded_size));
            TRY(append_history(bytes, data.history));
        }
    }

    // HistoryStore keeps the first title on timestamp ties and the most recent
    // nonempty title otherwise. Do not depend on the order of profiles in the ZIP.
    quick_sort(data.history, [](auto const& a, auto const& b) {
        if (a.time != b.time)
            return a.time < b.time;
        if (a.url() != b.url())
            return a.url() < b.url();
        if (a.title.has_value() != b.title.has_value())
            return !a.title.has_value();
        if (a.title != b.title)
            return *a.title < *b.title;
        return a.count() < b.count();
    });
    return data;
}

}
