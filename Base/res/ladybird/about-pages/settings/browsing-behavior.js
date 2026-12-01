import { formatBrowserImportReceipt } from "../browser-import-counts.js";

const enableAutoscroll = document.querySelector("#enable-autoscroll");
const enablePrimaryPaste = document.querySelector("#enable-primary-paste");
const enablePrimaryPasteGroup = document.querySelector("#enable-primary-paste-group");
const browserImportGroup = document.querySelector("#browser-import-group");
const browserImportDescription = document.querySelector("#browser-import-description");
const importBrowserData = document.querySelector("#import-browser-data");

let BROWSING_BEHAVIOR = {};

const loadFeatures = features => {
    enablePrimaryPasteGroup.classList.toggle("hidden", !features?.primaryPaste);

    if (features.browserImport) {
        const receipt = formatBrowserImportReceipt(features.browserImportResult);
        browserImportDescription.textContent = receipt
            ? `Import complete. ${receipt}`
            : "Choose what to copy from another browser.";
    }
    browserImportGroup.classList.toggle("hidden", !features.browserImport);
};

const loadSettings = settings => {
    if (!Object.hasOwn(settings, "browsingBehavior")) {
        return;
    }

    BROWSING_BEHAVIOR = settings.browsingBehavior || {};

    enableAutoscroll.checked = !!BROWSING_BEHAVIOR.enableAutoscroll;
    enablePrimaryPaste.checked = !!BROWSING_BEHAVIOR.enablePrimaryPaste;
};

function addChangeHandler(input, name) {
    input.addEventListener("change", () => {
        BROWSING_BEHAVIOR[name] = input.checked;
        ladybird.sendMessage("setBrowsingBehavior", BROWSING_BEHAVIOR);
    });
}

addChangeHandler(enableAutoscroll, "enableAutoscroll");
addChangeHandler(enablePrimaryPaste, "enablePrimaryPaste");

importBrowserData.addEventListener("click", () => {
    location.replace("about:browser-import?from=settings");
});

document.addEventListener("WebUIMessage", event => {
    if (event.detail.name === "loadFeatures") {
        loadFeatures(event.detail.data);
    } else if (event.detail.name === "loadSettings") {
        loadSettings(event.detail.data);
    }
});
