/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

import { formatBrowserImportCounts } from "./browser-import-counts.js";

const form = document.querySelector("#browser-import-form");
const { source, bookmarks, history, tabs } = form.elements;
const options = document.querySelector("#import-options");
const safariTabsNote = document.querySelector("#safari-tabs-note");
const safariSourceNote = document.querySelector("#safari-source-note");
const chromeProfileHelp = document.querySelector("#chrome-profile-help");
const backToSetup = document.querySelector("#back-to-setup");
const editChoices = document.querySelector("#edit-import");
const action = document.querySelector("#import-action");
const status = document.querySelector("#import-status");
const feedback = document.querySelector("#import-feedback");
const feedbackTitle = document.querySelector("#import-feedback-title");
const feedbackDetail = document.querySelector("#import-feedback-detail");
const sourceName = document.querySelector("#import-source-name");
const omissions = document.querySelector("#import-omissions");
const warning = document.querySelector("#import-warning");
const warningDetail = document.querySelector("#import-warning-detail");

let phase = "choose";
let review;
let needsChromeProfileHelp = false;

function showFeedback(title, detail = "", isError = false) {
    feedbackTitle.textContent = title;
    feedbackDetail.textContent = detail;
    sourceName.textContent = "";
    omissions.textContent = "";
    warningDetail.textContent = "";
    feedback.classList.toggle("hidden", !title);
    feedback.classList.toggle("error", isError);
    warning.classList.add("hidden");
}

function updateControls() {
    const available = source.value !== "";
    const safari = source.value === "safari";
    const fromExport = bookmarks.checked || history.checked;
    const busy = phase === "reading" || phase === "importing";
    const reviewing = phase === "review" || phase === "importing";
    const showsSafariTabsHelp = safari && tabs.checked;

    options.disabled = !available || busy || reviewing;
    options.classList.toggle("hidden", !available || reviewing);
    safariTabsNote.classList.toggle("hidden", !showsSafariTabsHelp);
    if (showsSafariTabsHelp) tabs.setAttribute("aria-describedby", safariTabsNote.id);
    else tabs.removeAttribute("aria-describedby");
    safariSourceNote.classList.toggle("hidden", !safari || !fromExport);
    chromeProfileHelp.classList.toggle("hidden", safari || !needsChromeProfileHelp);
    if (safari) chromeProfileHelp.open = false;
    backToSetup.disabled = busy;
    editChoices.classList.toggle("hidden", !reviewing);
    editChoices.disabled = busy;
    action.classList.toggle("hidden", !available);
    action.disabled = !available || busy || !(fromExport || tabs.checked);

    if (reviewing) {
        if (review.tabsUnavailable) action.textContent = "Import without tabs";
        else if (!fromExport)
            action.textContent = `Import ${review.tabs.toLocaleString("en-US")} ${review.tabs === 1 ? "tab" : "tabs"}`;
        else action.textContent = "Import selected data";
    } else if (!safari) action.textContent = "Choose Chrome profile…";
    else if (fromExport) action.textContent = "Choose Safari export…";
    else action.textContent = "Review copied tabs";
}

function showSources(sources) {
    status.textContent = "";
    needsChromeProfileHelp = sources.chromeProfile === true;
    history.disabled = sources.historyDisabled === true;
    history.closest("label").classList.toggle("hidden", history.disabled);
    if (history.disabled) history.checked = false;

    const available = [];
    for (const radio of source) {
        const supported = sources[radio.value] || (radio.value === "chrome" && needsChromeProfileHelp);
        radio.disabled = !supported;
        radio.closest("label").classList.toggle("hidden", !supported);
        if (supported) available.push(radio);
    }

    if (available.length > 0) {
        available[0].checked = true;
        const singleSource = available.length === 1;
        document.querySelector("#source-choices").classList.toggle("hidden", singleSource);
        const singleSourceNote = document.querySelector("#single-source");
        singleSourceNote.classList.toggle("hidden", !singleSource);
        if (singleSource) {
            const browser = available[0].value === "safari" ? "Safari" : "Chrome";
            singleSourceNote.textContent = needsChromeProfileHelp
                ? "Ladybird cannot detect installed browsers in Flatpak. Choose a Chrome profile to import."
                : `${browser} is the only supported browser found on this device.`;
        }
    } else if (sources.privateWindow) {
        showFeedback("Import unavailable in private windows", "Open a regular Ladybird window to import browser data.");
    } else {
        showFeedback("No supported browsers found", "You can skip import and continue setup.");
    }
    updateControls();
}

function showReview(data) {
    const detail = formatBrowserImportCounts(data);
    const explanation = data.tabsUnavailable ? `${data.tabsUnavailable} Reopen the tabs you want in Ladybird.` : "";
    if (detail) {
        review = data;
        phase = "review";
        showFeedback("Ready to import", detail);

        const skipped = [];
        if (bookmarks.checked && !data.bookmarks && !data.bookmarkFolders) skipped.push("bookmarks");
        if (history.checked && !data.history) skipped.push("browsing history");
        if (skipped.length) omissions.textContent = `Not found: ${skipped.join(" or ")}.`;
        if (explanation) {
            warningDetail.textContent = explanation;
            warning.classList.remove("hidden");
        }
    } else if (explanation) {
        showFeedback("Chrome tabs couldn’t be imported", explanation, true);
    } else {
        showFeedback("Nothing to import", "No items matched your choices. Try different choices or another source.");
    }
}

function didPrepare(data) {
    phase = "choose";
    status.textContent = "";
    if (data.cancelled) {
        status.textContent = source.value === "safari" ? "No Safari export selected." : "No Chrome profile selected.";
        updateControls();
        action.focus();
        return;
    }
    if (data.error) showFeedback("Couldn’t prepare your import", data.error, true);
    else showReview(data);
    const reviewingCopiedTabs = phase === "review" && source.value === "safari" && !bookmarks.checked && !history.checked;
    sourceName.textContent = data.sourceName ?? (reviewingCopiedTabs ? "Copied Safari tabs" : "");
    updateControls();
    feedback.focus();
}

function didImport(data) {
    if (!data.error) {
        location.replace("about:welcome");
        return;
    }
    phase = "choose";
    review = undefined;
    status.textContent = "";
    const imported = formatBrowserImportCounts(data);
    showFeedback(
        imported ? "Some data wasn’t imported" : "Couldn’t import your data",
        imported ? `Imported ${imported} ${data.error}` : data.error,
        true
    );
    if (imported) bookmarks.checked = false;
    updateControls();
    feedback.focus();
}

backToSetup.addEventListener("click", () => {
    location.replace("about:welcome");
});

editChoices.addEventListener("click", () => {
    phase = "choose";
    review = undefined;
    showFeedback("");
    updateControls();
    bookmarks.focus();
});

options.addEventListener("input", () => {
    status.textContent = bookmarks.checked || history.checked || tabs.checked ? "" : "Choose at least one type of data.";
    showFeedback("");
    updateControls();
});

form.addEventListener("submit", event => {
    event.preventDefault();
    if (action.disabled) return;

    if (phase === "review") {
        phase = "importing";
        status.textContent = "Importing your choices…";
        updateControls();
        ladybird.sendMessage("commitBrowserImport");
        return;
    }

    phase = "reading";
    status.textContent = source.value === "safari" && !bookmarks.checked && !history.checked
        ? "Checking copied tabs…"
        : "Preparing your review…";
    showFeedback("");
    updateControls();
    ladybird.sendMessage("prepareBrowserImport", {
        source: source.value,
        bookmarks: bookmarks.checked,
        history: history.checked,
        tabs: tabs.checked,
    });
});

document.addEventListener("WebUIMessage", event => {
    const { name, data } = event.detail;
    if (name === "browserImportSources") showSources(data);
    else if (name === "browserImportPrepared" && phase === "reading") didPrepare(data);
    else if (name === "browserImportResult" && phase === "importing") didImport(data);
});

function loadSources() {
    ladybird.sendMessage("loadBrowserImportSources");
}

if (typeof ladybird === "undefined") document.addEventListener("WebUILoaded", loadSources, { once: true });
else loadSources();
