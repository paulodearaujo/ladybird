/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/BrowserHistoryImportMac.h>

namespace Ladybird {

static NSDictionary* dictionary(id value)
{
    return [value isKindOfClass:NSDictionary.class] ? value : nil;
}

static NSString* string(id value)
{
    return [value isKindOfClass:NSString.class] ? value : nil;
}

static NSNumber* integer(id value)
{
    if (![value isKindOfClass:NSNumber.class] || CFGetTypeID((__bridge CFTypeRef)value) == CFBooleanGetTypeID())
        return nil;
    return CFNumberIsFloatType((__bridge CFNumberRef)value) ? nil : value;
}

HistoryImportResult read_safari_history(NSData* json, ImportedHistoryVisitHandler handler)
{
    if (!json)
        return HistoryImportResult::Unreadable;

    auto* document = dictionary([NSJSONSerialization JSONObjectWithData:json options:0 error:nullptr]);
    auto* metadata = dictionary(document[@"metadata"]);
    id visits = document[@"history"];
    if (![string(metadata[@"data_type"]) isEqualToString:@"history"]
        || integer(metadata[@"schema_version"]).longLongValue < 1
        || ![visits isKindOfClass:NSArray.class])
        return HistoryImportResult::InvalidFormat;

    for (id value in visits) {
        auto* visit = dictionary(value);
        auto* url = string(visit[@"url"]);
        auto time = integer(visit[@"time_usec"]).longLongValue;
        auto count = integer(visit[@"visits_count"]).longLongValue;
        if (url.length == 0 || time <= 0 || count < 1 || visit[@"latest_visit_was_load_failure"] == (__bridge id)kCFBooleanTrue)
            continue;
        if (!handler(url, string(visit[@"title"]), time, count))
            return HistoryImportResult::Cancelled;
    }

    return HistoryImportResult::Success;
}

}
