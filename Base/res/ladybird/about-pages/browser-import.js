/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

const form = document.querySelector("#browser-import-form");
const { source, bookmarks, history, tabs, pasteChromeTabs, chromeTabsText, safariTabsText } = form.elements;
const options = document.querySelector("#import-options");
const chromeTabOptions = document.querySelector("#chrome-tab-options");
const chromeTabAddresses = document.querySelector("#chrome-tab-addresses");
const safariTabAddresses = document.querySelector("#safari-tab-addresses");
const chromeSourceLabel = document.querySelector("#chrome-source-label");
const chromeSourceNote = document.querySelector("#chrome-source-note");
const safariSourceNote = document.querySelector("#safari-source-note");
const backToSetup = document.querySelector("#back-to-setup");
const action = document.querySelector("#import-action");
const feedback = document.querySelector("#import-feedback");
const feedbackTitle = document.querySelector("#import-feedback-title");
const feedbackDetail = document.querySelector("#import-feedback-detail");

const countList = new Intl.ListFormat("en-US");
let pendingAction;
let prepared = false;

function showFeedback(title, detail, isError = false) {
    feedbackTitle.textContent = title;
    feedbackDetail.textContent = detail;
    feedback.classList.toggle("error", isError);
}

function updateControls() {
    const available = source.value !== "";
    const safari = source.value === "safari";
    const needsBookmarksOrHistory = bookmarks.checked || history.checked;
    const busy = pendingAction !== undefined;
    const usesChromeSession = tabs.checked && !pasteChromeTabs.checked;

    options.disabled = !available || busy;
    options.classList.toggle("hidden", !available);
    chromeTabOptions.classList.toggle("hidden", safari || !tabs.checked);
    chromeTabAddresses.classList.toggle("hidden", !pasteChromeTabs.checked);
    safariTabAddresses.classList.toggle("hidden", !safari || !tabs.checked);
    chromeSourceNote.classList.toggle("hidden", safari || !(needsBookmarksOrHistory || usesChromeSession));
    safariSourceNote.classList.toggle("hidden", !safari || !needsBookmarksOrHistory);
    backToSetup.disabled = busy;
    action.classList.toggle("hidden", !available);
    action.disabled = !available || busy || !(needsBookmarksOrHistory || tabs.checked);
    if (pendingAction === "prepare") action.textContent = "Checking data…";
    else if (pendingAction === "commit") action.textContent = "Importing…";
    else action.textContent = prepared ? "Import data" : "Review import";
}

function showSources(sources) {
    history.disabled = sources.historyDisabled === true;
    history.closest("label").classList.toggle("hidden", history.disabled);
    if (history.disabled)
        history.checked = false;

    chromeSourceLabel.textContent = sources.chromeProfile ? "Choose a Chrome profile" : "Google Chrome";
    for (const radio of source) {
        radio.disabled = !sources[radio.value] && !(radio.value === "chrome" && sources.chromeProfile);
        radio.closest("label").classList.toggle("hidden", radio.disabled);
    }

    const firstSource = Array.from(source).find(radio => !radio.disabled);
    if (firstSource) {
        firstSource.checked = true;
        showFeedback("", "");
    } else if (sources.privateWindow) {
        showFeedback("Import unavailable in private windows", "Open a regular window to import browser data.");
    } else {
        showFeedback("No browsers found", "Ladybird did not detect a supported browser on this device.");
    }
    updateControls();
}

function summarizeCounts(data) {
    const counts = [
        [bookmarks, data.bookmarks, "bookmark", "bookmarks"],
        [bookmarks, data.bookmarkFolders || undefined, "bookmark folder", "bookmark folders"],
        [history, data.history, "history entry", "history entries"],
        [tabs, data.tabs, "open tab", "open tabs"],
    ].filter(([category, count]) => category.checked && count !== undefined);
    const labels = counts.map(
        ([, count, singular, plural]) => `${count.toLocaleString("en-US")} ${count === 1 ? singular : plural}`
    );
    return {
        hasData: counts.some(([, count]) => count > 0),
        detail: labels.length ? `${countList.format(labels)}.` : "",
    };
}

function handleResult(data) {
    const wasPreparing = pendingAction === "prepare";
    pendingAction = undefined;
    prepared = false;

    if (data.cancelled) {
        showFeedback("", "Import canceled.");
    } else if (data.error) {
        const { detail } = summarizeCounts(data);
        const title = wasPreparing ? "Could not check browser data" : "Could not import all browser data";
        showFeedback(title, !wasPreparing && detail ? `${data.error} Imported ${detail}` : data.error, true);
        if (!wasPreparing && (data.bookmarks > 0 || data.bookmarkFolders > 0)) bookmarks.checked = false;
    } else {
        const { hasData, detail } = summarizeCounts(data);
        if (wasPreparing) {
            prepared = hasData;
            if (prepared) showFeedback("Ready to import", detail);
            else showFeedback("Nothing to import", detail || "No items were found in the selected categories.");
        } else {
            showFeedback("Import complete", detail);
        }
    }

    updateControls();
    if (!wasPreparing && !data.cancelled && !data.error) backToSetup.focus();
    else action.focus();
}

backToSetup.addEventListener("click", () => {
    location.href = "about:welcome";
});

options.addEventListener("input", () => {
    prepared = false;
    showFeedback("", "");
    updateControls();
});

form.addEventListener("submit", event => {
    event.preventDefault();
    if (action.disabled) return;

    if (prepared) {
        pendingAction = "commit";
        showFeedback("", "Importing browser data…");
        updateControls();
        ladybird.sendMessage("commitBrowserImport");
        return;
    }

    let tabsText = "";
    if (tabs.checked) {
        const input = source.value === "safari" ? safariTabsText : pasteChromeTabs.checked ? chromeTabsText : null;
        if (input) {
            tabsText = input.value.trim();
            if (!tabsText) {
                showFeedback("Tab addresses required", "Paste at least one address to review this import.", true);
                input.focus();
                return;
            }
        }
    }

    pendingAction = "prepare";
    showFeedback("", "Checking browser data…");
    updateControls();
    ladybird.sendMessage("prepareBrowserImport", {
        source: source.value,
        bookmarks: bookmarks.checked,
        history: history.checked,
        tabs: tabs.checked,
        tabsText,
    });
});

document.addEventListener("WebUIMessage", event => {
    const { name, data } = event.detail;
    if (name === "browserImportSources") showSources(data);
    else if (name === "browserImportPrepared" && pendingAction === "prepare") handleResult(data);
    else if (name === "browserImportResult" && pendingAction === "commit") handleResult(data);
});

function loadSources() {
    ladybird.sendMessage("loadBrowserImportSources");
}

if (typeof ladybird === "undefined") document.addEventListener("WebUILoaded", loadSources, { once: true });
else loadSources();
