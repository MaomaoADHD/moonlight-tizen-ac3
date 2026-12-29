#!/usr/bin/env python3
import json
import shutil
import sys

from selenium import webdriver
from selenium.common.exceptions import TimeoutException
from selenium.webdriver.chrome.options import Options
from selenium.webdriver.chrome.service import Service
from selenium.webdriver.support.ui import WebDriverWait

PAGE_URL = "http://127.0.0.1:8765/index.html"
DEADLINE_SECONDS = 110


def main():
    options = Options()
    options.add_argument("--headless=new")
    options.add_argument("--no-sandbox")
    options.add_argument("--disable-dev-shm-usage")
    options.add_argument("--disable-gpu")
    chrome_binary = shutil.which("chrome") or shutil.which("google-chrome")
    if chrome_binary:
        options.binary_location = chrome_binary

    driver_path = shutil.which("chromedriver")
    service = Service(executable_path=driver_path) if driver_path else Service()
    driver = webdriver.Chrome(service=service, options=options)
    try:
        driver.set_page_load_timeout(30)
        driver.set_script_timeout(DEADLINE_SECONDS)
        driver.get(PAGE_URL)

        def finished(browser):
            return browser.execute_script("""return (() => {
              const body = document.body;
              return !!body && (
                body.getAttribute('data-harness-complete') === 'true' ||
                body.getAttribute('data-abort') !== null ||
                body.getAttribute('data-script-error') !== null ||
                body.getAttribute('data-exit-code') !== null
              );
            })()""")

        try:
            WebDriverWait(driver, DEADLINE_SECONDS, poll_frequency=0.25).until(finished)
        except TimeoutException:
            pass

        state = driver.execute_script("""return (() => {
          const body = document.body;
          const output = document.getElementById('output');
          return {
            isolated: body && body.getAttribute('data-isolated'),
            runtimeInitialized: body && body.getAttribute('data-runtime-initialized'),
            scriptLoaded: body && body.getAttribute('data-script-loaded'),
            scriptError: body && body.getAttribute('data-script-error'),
            exitCode: body && body.getAttribute('data-exit-code'),
            complete: body && body.getAttribute('data-harness-complete'),
            abort: body && body.getAttribute('data-abort'),
            output: output ? output.textContent : '',
            crossOriginIsolated: window.crossOriginIsolated,
            sharedArrayBuffer: typeof SharedArrayBuffer !== 'undefined'
          };
        })()""")
        print("WASM_BROWSER_RESULT=" + json.dumps(state, sort_keys=True))

        if state.get("abort") or state.get("scriptError"):
            raise RuntimeError("The WebAssembly browser harness reported an error")
        if state.get("isolated") != "true" or not state.get("crossOriginIsolated") or not state.get("sharedArrayBuffer"):
            raise RuntimeError("Chrome did not provide an isolated SharedArrayBuffer environment")
        if state.get("runtimeInitialized") != "true" or state.get("scriptLoaded") != "true":
            raise RuntimeError("Emscripten runtime did not initialize")
        if state.get("exitCode") != "0" or state.get("complete") != "true":
            raise RuntimeError("WebAssembly harness did not exit successfully before timeout")
        if "PROCESS-TIMING" not in state.get("output", ""):
            raise RuntimeError("WebAssembly harness did not emit PROCESS-TIMING diagnostics")
        if "STDERR:" in state.get("output", "") or "Aborted(" in state.get("output", ""):
            raise RuntimeError("WebAssembly harness emitted runtime errors")
        print("PASS: production Opus -> E-AC-3 processor and Surround Upmix filter executed in Chrome with WebAssembly pthreads.")
    finally:
        driver.quit()


if __name__ == "__main__":
    try:
        main()
    except Exception as error:
        print("WASM browser harness failed: " + str(error), file=sys.stderr)
        raise
