/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

const countList = new Intl.ListFormat("en-US");

export function formatBrowserImportCounts({ bookmarks, bookmarkFolders, history, tabs }) {
    const labels = [
        [bookmarks, "bookmark", "bookmarks"],
        [bookmarkFolders, "bookmark folder", "bookmark folders"],
        [history, "history entry", "history entries"],
        [tabs, "open tab", "open tabs"],
    ]
        .filter(([count]) => Number.isSafeInteger(count) && count > 0)
        .map(([count, singular, plural]) => `${count.toLocaleString("en-US")} ${count === 1 ? singular : plural}`);
    return labels.length ? `${countList.format(labels)}.` : "";
}
