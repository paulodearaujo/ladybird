/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

const form = document.querySelector("#browser-import-form");
const title = document.querySelector("#import-title");
const description = document.querySelector("#import-description");
const changeBrowser = document.querySelector("#change-browser");
const sourceChoices = document.querySelector("#source-choices");
const sourceButtons = [...sourceChoices.querySelectorAll("button")];
const safariOptions = document.querySelector("#safari-options");
const safariTabs = document.querySelector("#safari-tabs-help");
const safariExport = document.querySelector("#safari-export");
const readTabs = document.querySelector("#read-copied-tabs");
const chooseExport = document.querySelector("#choose-safari-export");
const tabsFeedback = document.querySelector("#safari-tabs-feedback");
const exportFeedback = document.querySelector("#safari-export-feedback");
const chromeProfileHelp = document.querySelector("#chrome-profile-help");
const changeChromeProfile = document.querySelector("#change-chrome-profile");
const options = document.querySelector("#import-options");
const feedback = document.querySelector("#import-feedback");
const feedbackDetail = document.querySelector("#import-feedback-detail");
const outcome = document.querySelector("#import-outcome");
const status = document.querySelector("#import-status");
const leave = document.querySelector("#leave-import");
const action = document.querySelector("#import-action");

const fromSettings = new URLSearchParams(location.search).get("from") === "settings";
const exitURL = fromSettings ? "about:settings#browsing" : "about:welcome";
const exitLabel = fromSettings ? "Back to settings" : "Continue setup";
const categories = {
    bookmarks: "Bookmarks",
    history: "Browsing history",
    tabs: "Open tabs",
};
const sources = new Map();
let currentSource;
let historyAllowed = false;
let request;
let waitTimer;
let result;

function show(element, visible) {
    element.classList.toggle("hidden", !visible);
}

function count(data, category) {
    if (!data) return 0;
    if (category === "bookmarks") return (data.bookmarks || 0) + (data.bookmarkFolders || 0);
    return data[category] || 0;
}

function selectedData(state) {
    const selected = {};
    for (const category of Object.keys(categories))
        selected[category] = state.choices[category] && count(state.data, category) > 0;
    return selected;
}

function update() {
    const state = sources.get(currentSource);
    const isSafari = currentSource === "safari";
    const prepared = state?.data;
    const selectingBrowser = !state && sources.size > 1;
    show(changeBrowser, !!state && sources.size > 1 && !result);
    show(sourceChoices, selectingBrowser);
    show(safariOptions, isSafari && !result);
    show(chromeProfileHelp, currentSource === "chrome" && !!state.needsHelp && !prepared && !result);
    safariExport.querySelector("summary").textContent = historyAllowed ? "Bookmarks and history" : "Bookmarks";
    const hasData = Object.keys(categories).some(category => count(prepared, category) > 0);
    show(changeChromeProfile, currentSource === "chrome" && hasData && !result);
    show(options, hasData && !result);
    options.disabled = !!request;
    for (const category of Object.keys(categories)) {
        const input = form.elements[category];
        const quantity = count(prepared, category);
        input.checked = quantity > 0 && state.choices[category];
        input.disabled = !quantity;
        show(input.closest("label"), quantity > 0);
        if (category === "bookmarks") {
            const label = prepared?.bookmarkFolders ? "Bookmarks and folders" : categories.bookmarks;
            const labelElement = input.nextElementSibling;
            if (labelElement.textContent !== label) labelElement.textContent = label;
        }
        input.parentElement.querySelector(".import-count").textContent = quantity ? quantity.toLocaleString("en-US") : "";
    }
    const showAction = !!result || (currentSource === "chrome" && !hasData) || hasData;
    show(action, showAction);
    show(leave, !result);
    leave.textContent = exitLabel;
    const selected = hasData ? selectedData(state) : {};
    action.disabled = !showAction || (hasData && !result && !Object.values(selected).some(Boolean));
    for (const button of [action, changeBrowser, changeChromeProfile, leave, readTabs, chooseExport])
        button.setAttribute("aria-disabled", String(!!request));
    if (result) action.textContent = exitLabel;
    else if (hasData && selected.tabs && !selected.bookmarks && !selected.history) {
        const quantity = prepared.tabs;
        action.textContent = `Import ${quantity.toLocaleString("en-US")} ${quantity === 1 ? "tab" : "tabs"}`;
    } else if (hasData) action.textContent = "Import selected data";
    else action.textContent = state?.needsHelp ? "Choose Chrome data folder…" : "Choose Chrome profile…";
    show(feedback, !!state?.message && !result);
    feedbackDetail.textContent = state?.message || "";
    tabsFeedback.textContent = state?.tabsMessage || "";
    exportFeedback.textContent = state?.exportMessage || "";
    show(tabsFeedback, !!tabsFeedback.textContent);
    show(exportFeedback, !!exportFeedback.textContent);

    if (result) return;
    if (selectingBrowser) {
        title.textContent = "Choose a browser";
        description.textContent = "Choose where to copy your data from.";
    } else if (state) {
        title.textContent = state.heading || `Import from ${isSafari ? "Safari" : "Chrome"}`;
        description.textContent = state.intro || "Your other browser’s data stays unchanged.";
    }
}

function chooseBrowser(source, moveFocus) {
    currentSource = source;
    const state = sources.get(source);
    safariTabs.open = !!state.tabsOpen;
    safariExport.open = !!state.exportOpen;
    update();
    if (moveFocus) title.focus({ preventScroll: true });
}

function showSources(available) {
    historyAllowed = !available.historyDisabled;
    for (const button of sourceButtons) {
        const source = button.dataset.source;
        const needsHelp = source === "chrome" && available.chromeProfile;
        const detected = available[source] || needsHelp;
        show(button, !!detected);
        if (detected)
            sources.set(source, {
                needsHelp,
                choices: { bookmarks: true, history: historyAllowed, tabs: source === "safari" },
            });
    }
    if (sources.size === 1) {
        chooseBrowser(sources.keys().next().value, false);
        return;
    }
    if (!sources.size) {
        title.textContent = available.privateWindow ? "Use a regular window to import" : "No supported browser found";
        description.textContent = available.privateWindow
            ? "Browser data import is unavailable in private windows."
            : "You can try again later from Settings.";
    }
    update();
}

function startRequest(kind, selection) {
    if (request) return;
    request = { kind, selection };
    status.textContent = "";
    update();
    if (kind === "commit") announceWait("Importing your data…");
    const message = kind === "commit" ? "commitBrowserImport" : "prepareBrowserImport";
    ladybird.sendMessage(message, { source: currentSource, ...selection });
}

function announceWait(message) {
    waitTimer = setTimeout(() => {
        status.classList.add("waiting");
        status.textContent = message;
    }, 400);
}

function endRequest() {
    const previous = request;
    request = undefined;
    clearTimeout(waitTimer);
    status.classList.remove("waiting");
    status.textContent = "";
    return previous;
}

function didPrepare(data) {
    const { kind } = endRequest();
    const state = sources.get(currentSource);
    if (data.cancelled) {
        update();
        return;
    }
    if (data.error) {
        if (kind === "tabs") {
            if (state.data) state.data.tabs = 0;
            state.tabsMessage = data.error;
            status.textContent = state.tabsMessage;
        } else if (kind === "export") {
            if (state.data) {
                state.data.bookmarks = 0;
                state.data.bookmarkFolders = 0;
                state.data.history = 0;
            }
            state.exportMessage =
                data.errorKind === "access"
                    ? "Ladybird does not have access to that file. Choose the export again to allow access."
                    : data.error;
            status.textContent = state.exportMessage;
        } else {
            state.data = undefined;
            state.heading = data.errorKind === "access" ? "Chrome access is blocked" : undefined;
            state.message =
                data.errorKind === "access"
                    ? "Ladybird does not have access to that folder. Choose your Chrome data folder to allow access, or continue without importing."
                    : data.error;
            status.textContent = state.message;
        }
        update();
        return;
    }

    state.data = data;
    if (kind === "tabs") {
        state.tabsMessage =
            data.tabs === 1
                ? "Ladybird found 1 link in what you copied."
                : `Ladybird found ${data.tabs.toLocaleString("en-US")} links in what you copied.`;
        status.textContent = state.tabsMessage;
    } else if (kind === "export") {
        state.exportMessage =
            count(data, "bookmarks") || count(data, "history")
                ? "Your export is ready to import."
                : "No bookmarks or browsing history found in this export.";
        status.textContent = state.exportMessage;
    } else {
        const hasData = Object.keys(categories).some(category => count(data, category) > 0);
        const tabsMessage = data.tabsUnavailable ? `${data.tabsUnavailable} Reopen the tabs you want in Ladybird.` : "";
        state.message = [data.bookmarksUnavailable, data.historyUnavailable, tabsMessage].filter(Boolean).join(" ");
        state.heading = hasData || state.message ? undefined : "Nothing to import from Chrome";
        if (!hasData && !state.message)
            state.message = "Ladybird found no bookmarks, browsing history, or open tabs in that folder.";
        status.textContent = state.message || "Your Chrome data is ready to import.";
    }
    update();
}

function didImport(data) {
    const { selection } = endRequest();
    if (!data.error) {
        location.replace(exitURL);
        return;
    }
    result = data;
    const importedBookmarks = count(data, "bookmarks") > 0;
    title.textContent = importedBookmarks ? "Bookmarks imported" : "Import did not complete";
    const tabsNotOpened = selection.tabs && !data.tabs;
    description.textContent = `${data.error}${tabsNotOpened ? " No tabs were opened." : ""} Your other browser’s data stays unchanged.`;
    for (const [category, label] of Object.entries(categories)) {
        if (!selection[category]) continue;
        const done = count(data, category) > 0;
        const row = document.createElement("div");
        const name = document.createElement("dt");
        const state = document.createElement("dd");
        row.className = "switch-row";
        name.textContent =
            category === "bookmarks" && data.bookmarks
                ? `${data.bookmarks.toLocaleString("en-US")} ${data.bookmarks === 1 ? "bookmark" : "bookmarks"}`
                : label;
        state.textContent = category === "tabs" ? (done ? "Opened" : "Not opened") : done ? "Imported" : "Not imported";
        row.append(name, state);
        outcome.append(row);
    }
    if (importedBookmarks) {
        const destination = document.createElement("p");
        destination.className = "import-note";
        destination.textContent = "Find your bookmarks in the Imported Bookmarks folder in the Bookmarks menu.";
        outcome.after(destination);
    }
    show(outcome, true);
    status.textContent = `${title.textContent}. ${description.textContent}`;
    update();
}

for (const button of sourceButtons) {
    button.addEventListener("click", () => chooseBrowser(button.dataset.source, true));
}
changeBrowser.addEventListener("click", () => {
    if (request) return;
    const previous = currentSource;
    const state = sources.get(previous);
    if (previous === "safari") {
        state.tabsOpen = safariTabs.open;
        state.exportOpen = safariExport.open;
    }
    currentSource = undefined;
    status.textContent = "";
    update();
    sourceButtons.find(button => button.dataset.source === previous).focus();
});
leave.addEventListener("click", () => {
    if (!request) location.replace(exitURL);
});
readTabs.addEventListener("click", () => startRequest("tabs", { bookmarks: false, history: false, tabs: true }));
chooseExport.addEventListener("click", () =>
    startRequest("export", { bookmarks: true, history: historyAllowed, tabs: false })
);
function chooseChromeProfile() {
    startRequest("chrome", { bookmarks: true, history: historyAllowed, tabs: true });
}
changeChromeProfile.addEventListener("click", chooseChromeProfile);
options.addEventListener("input", event => {
    sources.get(currentSource).choices[event.target.name] = event.target.checked;
    update();
});
form.addEventListener("submit", event => {
    event.preventDefault();
    if (request || action.disabled) return;
    if (result) {
        location.replace(exitURL);
        return;
    }
    const state = sources.get(currentSource);
    if (!state.data || !Object.keys(categories).some(category => count(state.data, category) > 0)) {
        chooseChromeProfile();
    } else {
        startRequest("commit", selectedData(state));
    }
});

document.addEventListener("WebUIMessage", event => {
    const { name, data } = event.detail;
    if (name === "browserImportSources") showSources(data);
    else if (name === "browserImportReading" && request && request.kind !== "commit")
        announceWait("Checking available data…");
    else if (name === "browserImportPrepared" && request && request.kind !== "commit") didPrepare(data);
    else if (name === "browserImportResult" && request?.kind === "commit") didImport(data);
});

function loadSources() {
    ladybird.sendMessage("loadBrowserImportSources");
}

if (typeof ladybird === "undefined") document.addEventListener("WebUILoaded", loadSources, { once: true });
else loadSources();
