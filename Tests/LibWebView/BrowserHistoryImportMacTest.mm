/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "UI/Qt/BrowserHistoryImportMac.h"
#include <Foundation/Foundation.h>
#include <stdio.h>

using namespace Ladybird;

static bool expect(bool condition, char const* description)
{
    if (!condition)
        fprintf(stderr, "FAIL: %s\n", description);
    return condition;
}

static NSArray* visit(NSString* url, NSString* title, int64_t time, int64_t count)
{
    return @[ url ?: NSNull.null, title ?: NSNull.null, @(time), @(count) ];
}

static bool test_safari()
{
    // The decoded History.json member of Apple's Safari export ZIP.
    auto* data = [@R"JSON({
        "metadata": {"data_type": "history", "schema_version": 1, "export_time_usec": 1722367303951213},
        "history": [
            {"url": "https://example.test/titled", "title": "Titled", "time_usec": 1722367302951213, "visits_count": 7, "latest_visit_was_load_failure": false},
            {"url": "https://example.test/failed", "time_usec": 1722367302951214, "visits_count": 2, "latest_visit_was_load_failure": true},
            {"url": "https://example.test/malformed", "time_usec": "1722367302951215", "visits_count": 4},
            {"url": "https://example.test/untitled", "time_usec": 1722367302951216, "visits_count": 3}
        ]
    })JSON" dataUsingEncoding:NSUTF8StringEncoding];

    auto* actual = [NSMutableArray array];
    auto result = read_safari_history(data, ^bool(NSString* url, NSString* title, int64_t time, int64_t count) {
        [actual addObject:visit(url, title, time, count)];
        return true;
    });
    bool ok = expect(result == HistoryImportResult::Success, "Safari accepts the documented history export envelope");
    ok &= expect(actual.count == 2
            && [actual containsObject:@[ @"https://example.test/titled", @"Titled", @1722367302951213LL, @7 ]]
            && [actual containsObject:@[ @"https://example.test/untitled", NSNull.null, @1722367302951216LL, @3 ]],
        "Safari preserves microseconds, counts, and optional titles, and skips failed and malformed rows");

    __block int calls = 0;
    result = read_safari_history(data, ^bool(NSString*, NSString*, int64_t, int64_t) {
        ++calls;
        return false;
    });
    ok &= expect(result == HistoryImportResult::Cancelled && calls == 1, "Safari stops at the first rejected visit");

    auto* invalid = [@R"JSON({
        "metadata": {"data_type": "history", "schema_version": "1", "export_time_usec": 1722367303951213},
        "history": [{"url": "https://example.test/titled", "time_usec": 1722367302951213, "visits_count": 7}]
    })JSON" dataUsingEncoding:NSUTF8StringEncoding];
    calls = 0;
    result = read_safari_history(invalid, ^bool(NSString*, NSString*, int64_t, int64_t) {
        ++calls;
        return true;
    });
    ok &= expect(result == HistoryImportResult::InvalidFormat && calls == 0, "Safari rejects a non-integer schema version");
    return ok;
}

int main()
{
    @autoreleasepool {
        return test_safari() ? 0 : 1;
    }
}
