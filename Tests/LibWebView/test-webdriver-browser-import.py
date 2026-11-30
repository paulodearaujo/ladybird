#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import argparse
import http.server
import runpy
import subprocess
import tempfile
import threading
import time
from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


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


def check_import(port, session, urls):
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

    command("POST", "url", {"url": "about:welcome"})
    wait_for(
        lambda: query('return innerHeight > 100 && document.querySelector("#browser-import a")?.getBoundingClientRect().height > 0'),
        "The macOS onboarding page did not offer browser import",
    )
    selected_color = 'input[name="color-theme"][value="saffron"]'
    click(f"label:has({selected_color})")
    wait_for(
        lambda: query(f"return document.querySelector({selected_color!r})?.checked === true"),
        "The non-default color was not selected",
    )
    original_tab = command("GET", "window")
    before = set(command("GET", "window/handles"))
    click('#browser-import a[href="about:browser-import"]')
    wait_for(lambda: command("GET", "url") == "about:browser-import", "The original tab did not reach browser import")
    safari_card = 'label:has(input[name="source"][value="safari"])'
    wait_for(
        lambda: query(f"return document.querySelector({safari_card!r})?.getBoundingClientRect().height > 0"),
        "The Safari choice did not become visible",
    )
    click(safari_card)
    click('input[name="bookmarks"]')
    click('input[name="history"]')
    click('input[name="tabs"]')
    links = f"element/{element('#safari-tabs-text')}"
    command("POST", f"{links}/value", {"text": "not a web address"})
    click("#import-action")
    wait_for(
        lambda: "one web address per line" in (query('return document.querySelector("#import-feedback-detail")?.textContent') or ""),
        "The browser did not report invalid links during preparation",
    )
    assert set(command("GET", "window/handles")) == before, "The rejected selection opened a tab"
    command("POST", f"{links}/clear", {})
    command("POST", f"{links}/value", {"text": "\n".join(urls)})
    click("#import-action")
    wait_for(
        lambda: query('return document.querySelector("#import-feedback-title")?.textContent.trim()') == "Ready to import",
        "The browser did not prepare the selected tabs",
    )
    assert set(command("GET", "window/handles")) == before, "Preparing the import opened tabs before consent"

    click("#import-action")
    wait_for(
        lambda: query('return document.querySelector("#import-feedback-title")?.textContent.trim()') == "Import complete",
        "The browser did not confirm the tab import",
    )
    wait_for(lambda: len(set(command("GET", "window/handles")) - before) == len(urls), "The browser did not open the selected tabs")
    actual_urls = set()
    for handle in set(command("GET", "window/handles")) - before:
        command("POST", "window", {"handle": handle})
        wait_for(lambda: command("GET", "url") in urls, "An imported tab did not load a selected link")
        actual_urls.add(command("GET", "url"))
    assert actual_urls == set(urls), actual_urls
    command("POST", "window", {"handle": original_tab})
    click("#back-to-setup")
    wait_for(lambda: command("GET", "url") == "about:welcome", "The original tab did not return to setup")
    wait_for(
        lambda: query(f"return document.querySelector({selected_color!r})?.checked === true"),
        "The selected setup color was lost on return from import",
    )


def run_test(webdriver_binary):
    # This test uses the Qt frontend and needs a macOS desktop session.
    with tempfile.TemporaryDirectory() as profile, helpers["LocalHTTPServer"](("127.0.0.1", 0), TabFixture) as http:
        server_thread = threading.Thread(target=http.serve_forever, daemon=True)
        server_thread.start()
        urls = [f"http://127.0.0.1:{http.server_port}/{name}" for name in ("first", "second")]
        process, port = helpers["launch_webdriver"](webdriver_binary, "--profile-path", profile)
        session = None
        try:
            status, data, raw = helpers["request"](
                port, "POST", "/session", {"capabilities": {"alwaysMatch": {"ladybird:headless": False}}}
            )
            assert status == 200, raw
            session = data["value"]["sessionId"]
            check_import(port, session, urls)
            print("PASS: preparing import leaves tabs unchanged; confirming opens the selected tabs and preserves setup")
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
                http.shutdown()
                server_thread.join()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("webdriver_binary")
    run_test(parser.parse_args().webdriver_binary)
