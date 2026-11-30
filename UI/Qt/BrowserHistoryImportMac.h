/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#import <Foundation/Foundation.h>

namespace Ladybird {

enum class HistoryImportResult {
    Success,
    Unreadable,
    InvalidFormat,
    Cancelled,
};

using ImportedHistoryVisitHandler = bool (^)(NSString* url, NSString* title, int64_t unix_time_usec, int64_t visit_count);

HistoryImportResult read_safari_history(NSData* json, ImportedHistoryVisitHandler);

}
