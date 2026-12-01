#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

"""Run with Linux Qt under a private Xvfb display (`xvfb-run -a`); requires xdotool."""

import argparse
import http.server
import json
import os
import runpy
import sqlite3
import struct
import subprocess
import tempfile
import threading
import time
from contextlib import closing
from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))

BOOKMARK_TITLE = "Imported bookmark fixture"
BOOKMARK_URL = "https://example.test/imported"


class TabFixture(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        self.send_response(200)
        self.send_header("Content-Type", "text/html")
        self.end_headers()
        self.wfile.write(b"<!doctype html><title>Imported tab fixture</title>")

    def log_message(self, format, *args):
        pass


def wait_for(check, description):
    deadline = time.monotonic() + 8
    while not check():
        if time.monotonic() >= deadline:
            raise AssertionError(description)
        time.sleep(0.05)


def write_chrome_sessions(root, urls):
    def record(command, payload):
        return struct.pack("<HB", 1 + len(payload), command) + payload

    def fields(command, *values):
        return record(command, struct.pack(f"<{len(values)}i", *values))

    def navigation(tab, index, url):
        address = url.encode("ascii")
        # Chromium's Pickle stores a length-prefixed URL padded to four bytes.
        payload = struct.pack("<iii", tab, index, len(address)) + address + b"\0" * (-len(address) % 4)
        payload += struct.pack("<ii4sii", 0, 4, b"blob", 0, 1)
        return record(6, struct.pack("<i", len(payload)) + payload)

    session = b"SNSS" + struct.pack("<i", 3) + fields(9, 1, 0)
    for tab, url in enumerate(urls, start=1):
        session += fields(0, 1, tab) + fields(2, tab, tab - 1) + fields(7, tab, 1)
        session += navigation(tab, 0, f"{url}/previous") + navigation(tab, 1, url)
    session += fields(255)  # Initial-state marker required for an SNSS v3 session.

    readable = root / "chrome-readable"
    (readable / "Sessions").mkdir(parents=True)
    (readable / "Sessions" / "Session_10").write_bytes(session)
    return readable


def write_chrome_history(profile):
    with closing(sqlite3.connect(profile / "History")) as database:
        database.executescript("""
            CREATE TABLE urls (id INTEGER PRIMARY KEY, url TEXT, title TEXT, hidden INTEGER);
            CREATE TABLE visits (id INTEGER PRIMARY KEY, url INTEGER, visit_time INTEGER);
            INSERT INTO urls VALUES (1, 'https://example.test/visited', 'Imported history fixture', 0);
            INSERT INTO visits VALUES (1, 1, 11644473600123458);
        """)


def write_encrypted_chrome_profile(profile, *, with_bookmark=False):
    (profile / "Sessions_Encrypted").mkdir(parents=True)
    (profile / "Sessions_Encrypted" / "Session_11").write_bytes(b"SNSS" + struct.pack("<i", 5))
    if with_bookmark:
        bookmark = {"type": "url", "name": BOOKMARK_TITLE, "url": BOOKMARK_URL}
        roots = {
            "bookmark_bar": {"type": "folder", "name": "Bookmarks bar", "children": [bookmark]},
            "other": {"type": "folder", "name": "Other bookmarks", "children": []},
            "synced": {"type": "folder", "name": "Mobile bookmarks", "children": []},
        }
        (profile / "Bookmarks").write_text(json.dumps({"version": 1, "roots": roots}), encoding="utf-8")


def choose_chrome_profile(profile):
    dialog = subprocess.check_output(
        ["xdotool", "search", "--sync", "--onlyvisible", "--name", "^Choose a Chrome profile$"], text=True, timeout=8
    ).strip()
    assert dialog.isdecimal(), f"Expected one Chrome profile chooser, got {dialog!r}"
    # Use XTEST on the focused chooser, not the browser page or the desktop's active window.
    subprocess.run(
        ["xdotool", "windowfocus", "--sync", dialog, "key", "ctrl+a", "type", str(profile)],
        check=True,
        timeout=8,
    )
    subprocess.run(["xdotool", "windowfocus", "--sync", dialog, "key", "Return"], check=True, timeout=8)


def check_import(port, session, encrypted, *, readable=None, urls=()):
    def command(method, path, body=None):
        status, data, raw = helpers["request"](port, method, f"/session/{session}/{path}", body)
        assert status == 200, (path, raw)
        return data["value"]

    def query(script):
        return command("POST", "execute/sync", {"script": script, "args": []})

    def element(selector):
        return command("POST", "element", {"using": "css selector", "value": selector})["element-6066-11e4-a52e-4f735466cecf"]

    def click(selector):
        command("POST", f"element/{element(selector)}/click", {})

    def text(selector):
        return query(f"return document.querySelector({selector!r})?.textContent.trim()")

    def review_from(profile):
        wait_for(
            lambda: text("#import-action") == "Choose Chrome profile…"
            and query('return document.querySelector("#import-action:enabled") !== null'),
            "The Chrome action did not offer to choose a profile",
        )
        click("#import-action")
        choose_chrome_profile(profile)

    def check_encrypted_warning():
        wait_for(
            lambda: query("""
                const detail = document.querySelector("#import-feedback-detail");
                const message = detail?.textContent;
                return detail?.getBoundingClientRect().height > 0
                    && message.includes("Chrome encrypted")
                    && message.includes("Reopen the tabs you want in Ladybird");
            """),
            "The encrypted session did not explain how to reopen tabs in Ladybird",
        )
        assert command("GET", "url") == import_url, "The encrypted session left browser import"
        assert set(command("GET", "window/handles")) == before, "The encrypted session opened a tab"

    from_settings = readable is None
    import_url = "about:browser-import?from=settings" if from_settings else "about:browser-import"
    start_url = "about:settings#browsing" if from_settings else "about:welcome"
    entry = "#import-browser-data" if from_settings else '#browser-import a[href="about:browser-import"]'
    command("POST", "url", {"url": start_url})
    wait_for(
        lambda: query(f"return document.querySelector({entry!r})?.getBoundingClientRect().height > 0"),
        "The originating page did not offer browser import",
    )
    selected_color = 'input[name="color-theme"][value="saffron"]'
    if not from_settings:
        click(f"label:has({selected_color})")
        wait_for(
            lambda: query(f"return document.querySelector({selected_color!r})?.checked === true"),
            "The non-default color was not selected",
        )
    original_tab = command("GET", "window")
    before = set(command("GET", "window/handles"))

    click(entry)
    wait_for(lambda: command("GET", "url") == import_url, "The original tab did not reach browser import")
    wait_for(
        lambda: text("#import-title") == "Import from Chrome"
        and query('return !document.querySelector("#change-browser").getBoundingClientRect().height'),
        "The import page did not identify Chrome as the only available source",
    )
    review_from(encrypted)
    check_encrypted_warning()

    if readable is not None:
        assert text("#import-action") == "Choose Chrome profile…", "A tabs-only failure offered a commit"
        review_from(readable)
        wait_for(
            lambda: query('return document.querySelector("#change-chrome-profile").getBoundingClientRect().height > 0'),
            "The readable profile did not offer to choose another profile",
        )
        empty_profile = readable.with_name("chrome-empty")
        empty_profile.mkdir()
        click("#change-chrome-profile")
        choose_chrome_profile(empty_profile)
        wait_for(
            lambda: query('return document.querySelector(\'#import-action[aria-disabled="false"]\') !== null'),
            "Reviewing the unrecognized folder did not finish",
        )
        assert text("#import-action") == "Choose Chrome profile…", "The unrecognized folder left the previous import action"
        assert query('return !document.querySelector("#import-options").getBoundingClientRect().height'), \
            "The unrecognized folder left the previous import preview"

        review_from(readable)
        wait_for(
            lambda: query('return document.querySelector(\'input[name="tabs"]\').getBoundingClientRect().height > 0'),
            "The readable session did not offer tabs",
        )
        if query('return document.querySelector(\'input[name="history"]\').checked'):
            click('input[name="history"]')
        click('input[name="tabs"]')
        expected_receipt = "Opened 2 tabs in this window."
        expected_action = "Import 2 tabs"
    else:
        expected_receipt = "Import complete. 1 bookmark and 1 bookmark folder in Imported Bookmarks."
        expected_action = "Import selected data"

    wait_for(
        lambda: text("#import-action") == expected_action
        and query('return document.querySelector("#import-action:enabled") !== null'),
        "The browser did not show the expected commit action",
    )
    assert command("GET", "url") == import_url, "Review left browser import before consent"
    assert set(command("GET", "window/handles")) == before, "Preparing the import opened tabs before consent"
    history_option = query("""
        const input = document.querySelector('input[name="history"]');
        const label = input.closest("label");
        return {
            visible: label.getBoundingClientRect().height > 0,
            enabled: input.matches(":enabled"),
            checked: input.checked,
            count: label.querySelector(".import-count").textContent.trim(),
        };
    """)
    if from_settings:
        assert not history_option["visible"], "The import form offered history without persistent storage"
        # Confirmation must use the prepared bookmark rather than reopening or rereading the Chrome profile.
        (encrypted / "Bookmarks").unlink()
    else:
        assert history_option == {"visible": True, "enabled": True, "checked": False, "count": "1"}, history_option

    def check_receipt():
        wait_for(
            lambda: command("GET", "url") == start_url,
            "The original tab did not return to its entry point",
        )
        if from_settings:
            wait_for(lambda: text("#browser-import-description") == expected_receipt, "Settings did not show the import receipt")
        else:
            wait_for(
                lambda: query(f"""
                    const card = document.querySelector("#browser-import");
                    return card?.querySelector("#import-title")?.textContent.trim() === "Import complete"
                        && card.querySelector("#import-description")?.textContent.trim() === {expected_receipt!r}
                        && !card.querySelector("a").getBoundingClientRect().height
                        && document.querySelector({selected_color!r})?.checked === true;
                """),
                "Welcome did not show the destination of imported tabs and preserve Saffron",
            )
        assert command("GET", "window") == original_tab, "Import success did not return in the original tab"

    if readable is not None:
        def xdotool(*args):
            return subprocess.check_output(["xdotool", *args], text=True, timeout=8).strip()

        def native_window(title_pattern):
            window = xdotool("search", "--sync", "--onlyvisible", "--name", title_pattern)
            assert window.isdecimal(), f"Expected one window matching {title_pattern}, got {window!r}"
            return window

        def window_position():
            rect = command("GET", "window/rect")
            return rect["x"], rect["y"]

        origin_window = native_window("^Import browser data - Ladybird$")
        origin_position = window_position()
        xdotool("windowfocus", "--sync", origin_window, "key", "--clearmodifiers", "ctrl+n")
        wait_for(lambda: len(set(command("GET", "window/handles")) - before) == 1, "Ctrl+N did not open a second window")
        (other_tab,) = set(command("GET", "window/handles")) - before
        command("POST", "window", {"handle": other_tab})
        command("POST", "url", {"url": f"{urls[0]}/other-window"})
        other_window = native_window("^Imported tab fixture - Ladybird$")
        assert other_window != origin_window, "The competing tab did not open in a separate native window"
        geometry = dict(line.split("=", 1) for line in xdotool("getwindowgeometry", "--shell", origin_window).splitlines())
        xdotool("windowmove", "--sync", other_window, str(int(geometry["X"]) + 80), geometry["Y"])
        wait_for(lambda: window_position() != origin_position, "Both browser windows reported the same position")
        before.add(other_tab)

        xdotool("windowfocus", "--sync", other_window)
        command("POST", "window", {"handle": original_tab})
        assert xdotool("getwindowfocus") == other_window, "The competing window lost focus before confirmation"
        # WebDriver targets the origin's content without changing X11 keyboard focus.
        click("#import-action")
    else:
        click("#import-action")
    check_receipt()
    if readable is not None:
        assert xdotool("getwindowfocus") == other_window, "The confirmation changed native window focus"
    wait_for(lambda: len(set(command("GET", "window/handles")) - before) == len(urls), "The browser did not open the selected tabs")
    handles = set(command("GET", "window/handles"))
    assert before <= handles and len(handles - before) == len(urls), handles
    actual_urls = set()
    for handle in handles - before:
        command("POST", "window", {"handle": handle})
        wait_for(lambda: command("GET", "url") in urls, "An imported tab did not load a selected link")
        if readable is not None:
            assert window_position() == origin_position, f"Imported tab {handle} did not open in the originating window"
        actual_urls.add(command("GET", "url"))
    assert actual_urls == set(urls), actual_urls
    command("POST", "window", {"handle": original_tab})
    command("POST", "refresh", {})
    check_receipt()
    assert set(command("GET", "window/handles")) == handles, "Reloading setup changed the open tabs"

    if readable is None:
        command("POST", "url", {"url": "about:bookmarks"})
        command("POST", f"element/{element('#search-input')}/value", {"text": BOOKMARK_TITLE})
        wait_for(
            lambda: text(f'#rows a[href="{BOOKMARK_URL}"]') == BOOKMARK_TITLE,
            "The reviewed bookmark was not committed to Ladybird",
        )


def run_trial(webdriver_binary, env, profile, encrypted, *, readable=None, urls=(), history_available=True):
    profile.mkdir()
    if not history_available:
        # An existing non-database file forces Ladybird to use transient history storage.
        (profile / "data").mkdir()
        (profile / "data" / "History.db").write_bytes(b"Not a SQLite database." * 512)
    process, port = helpers["launch_webdriver"](webdriver_binary, "--profile-path", str(profile), "--force-cpu-painting", env=env)
    session = None
    try:
        status, data, raw = helpers["request"](
            port, "POST", "/session", {"capabilities": {"alwaysMatch": {"ladybird:headless": False}}}
        )
        assert status == 200, raw
        session = data["value"]["sessionId"]
        check_import(port, session, encrypted, readable=readable, urls=urls)
    finally:
        try:
            if session is not None:
                helpers["request"](port, "DELETE", f"/session/{session}")
        finally:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()


def run_test(webdriver_binary):
    # An isolated desktop entry exposes the Chrome source without using installed Chrome profiles.
    with tempfile.TemporaryDirectory() as tmp, helpers["LocalHTTPServer"](("127.0.0.1", 0), TabFixture) as http:
        root = Path(tmp)
        runtime = root / "runtime"
        runtime.mkdir(mode=0o700)
        data_home = root / "data"
        desktop_entries = data_home / "applications"
        desktop_entries.mkdir(parents=True)
        (desktop_entries / "google-chrome.desktop").write_text("[Desktop Entry]\nType=Application\nName=Google Chrome\nExec=/bin/true\n", encoding="utf-8")
        env = {
            **os.environ,
            "QT_QPA_PLATFORM": "xcb",
            "QT_QPA_PLATFORMTHEME": "",
            "XDG_CONFIG_HOME": str(root / "config"),
            "XDG_DATA_HOME": str(data_home),
            "XDG_RUNTIME_DIR": str(runtime),
        }
        server_thread = threading.Thread(target=http.serve_forever, daemon=True)
        server_thread.start()
        try:
            urls = [f"http://127.0.0.1:{http.server_port}/{name}" for name in ("first", "second")]
            readable = write_chrome_sessions(root, urls)
            write_chrome_history(readable)
            encrypted = root / "chrome-encrypted"
            write_encrypted_chrome_profile(encrypted)
            run_trial(webdriver_binary, env, root / "ladybird-tabs", encrypted, readable=readable, urls=urls)
            print("PASS: encrypted tabs are unavailable; confirming a readable session opens both tabs in the originating window and preserves setup")
            mixed = root / "chrome-bookmarks-and-encrypted-tabs"
            write_encrypted_chrome_profile(mixed, with_bookmark=True)
            write_chrome_history(mixed)
            run_trial(webdriver_binary, env, root / "ladybird-mixed", mixed, history_available=False)
            print("PASS: unavailable history is hidden; the prepared bookmark imports without tabs or a second chooser")
        finally:
            http.shutdown()
            server_thread.join()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("webdriver_binary")
    run_test(parser.parse_args().webdriver_binary)
