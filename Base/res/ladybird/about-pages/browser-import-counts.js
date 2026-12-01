/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

const countList = new Intl.ListFormat("en-US");

function formatCount(count, singular, plural) {
    if (!Number.isSafeInteger(count) || count <= 0) return "";
    return `${count.toLocaleString("en-US")} ${count === 1 ? singular : plural}`;
}

function bookmarkLabels(bookmarks, bookmarkFolders) {
    return [
        formatCount(bookmarks, "bookmark", "bookmarks"),
        formatCount(bookmarkFolders, "bookmark folder", "bookmark folders"),
    ];
}

export function formatBrowserImportReceipt(result) {
    if (!result) return "";

    const { bookmarks, bookmarkFolders, history, tabs } = result;
    const savedBookmarks = countList.format(bookmarkLabels(bookmarks, bookmarkFolders).filter(Boolean));
    const savedHistory = formatCount(history, "history entry", "history entries");
    const openedTabs = formatCount(tabs, "tab", "tabs");
    const destinations = [];
    if (savedBookmarks) destinations.push(`${savedBookmarks} in Imported Bookmarks.`);
    if (savedHistory) destinations.push(`${savedHistory} in History.`);
    if (openedTabs) destinations.push(`Opened ${openedTabs} in this window.`);
    return destinations.join(" ");
}
