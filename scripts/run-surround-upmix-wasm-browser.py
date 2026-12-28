#!/usr/bin/env python3
import base64
import json
import os
import socket
import struct
import time
import urllib.parse
import urllib.request

PAGE_URL = "http://127.0.0.1:8765/index.html"
DEBUG_URL = "http://127.0.0.1:9222"
DEADLINE_SECONDS = 110


def open_page():
    deadline = time.monotonic() + 30
    while True:
        try:
            request = urllib.request.Request(
                DEBUG_URL + "/json/new?" + urllib.parse.quote(PAGE_URL, safe=":/?&="),
                method="PUT",
            )
            with urllib.request.urlopen(request, timeout=5) as response:
                return json.load(response)["webSocketDebuggerUrl"]
        except Exception:
            if time.monotonic() >= deadline:
                raise
            time.sleep(0.25)


class DevTools:
    def __init__(self, url):
        parsed = urllib.parse.urlparse(url)
        self.socket = socket.create_connection((parsed.hostname, parsed.port), timeout=120)
        key = base64.b64encode(os.urandom(16)).decode("ascii")
        request = (
            "GET " + parsed.path + " HTTP/1.1\r\n"
            "Host: " + parsed.netloc + "\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            "Sec-WebSocket-Key: " + key + "\r\n"
            "Sec-WebSocket-Version: 13\r\n"
            "Origin: http://localhost\r\n\r\n"
        )
        self.socket.sendall(request.encode("ascii"))
        response = b""
        while b"\r\n\r\n" not in response:
            chunk = self.socket.recv(4096)
            if not chunk:
                raise RuntimeError("Chrome DevTools WebSocket closed during handshake")
            response += chunk
        if b" 101 " not in response.split(b"\r\n", 1)[0]:
            raise RuntimeError("Chrome DevTools WebSocket handshake failed: " + response.decode("latin1"))
        self.next_id = 1

    def _read_exact(self, size):
        data = bytearray()
        while len(data) < size:
            chunk = self.socket.recv(size - len(data))
            if not chunk:
                raise RuntimeError("Chrome DevTools WebSocket closed")
            data.extend(chunk)
        return bytes(data)

    def _send_frame(self, opcode, payload):
        mask = os.urandom(4)
        length = len(payload)
        if length < 126:
            header = struct.pack("!BB", 0x80 | opcode, 0x80 | length)
        elif length < 65536:
            header = struct.pack("!BBH", 0x80 | opcode, 0x80 | 126, length)
        else:
            header = struct.pack("!BBQ", 0x80 | opcode, 0x80 | 127, length)
        masked = bytes(value ^ mask[index % 4] for index, value in enumerate(payload))
        self.socket.sendall(header + mask + masked)

    def _receive_frame(self):
        first, second = self._read_exact(2)
        opcode = first & 0x0F
        length = second & 0x7F
        if length == 126:
            length = struct.unpack("!H", self._read_exact(2))[0]
        elif length == 127:
            length = struct.unpack("!Q", self._read_exact(8))[0]
        masked = (second & 0x80) != 0
        mask = self._read_exact(4) if masked else b""
        payload = self._read_exact(length)
        if masked:
            payload = bytes(value ^ mask[index % 4] for index, value in enumerate(payload))
        if opcode == 9:
            self._send_frame(10, payload)
            return self._receive_frame()
        if opcode == 8:
            raise RuntimeError("Chrome DevTools WebSocket closed")
        if opcode != 1:
            return self._receive_frame()
        return json.loads(payload.decode("utf-8"))

    def command(self, method, params=None):
        command_id = self.next_id
        self.next_id += 1
        message = {"id": command_id, "method": method, "params": params or {}}
        self._send_frame(1, json.dumps(message).encode("utf-8"))
        while True:
            response = self._receive_frame()
            if response.get("id") == command_id:
                if "error" in response:
                    raise RuntimeError(method + " failed: " + json.dumps(response["error"]))
                return response.get("result", {})

    def evaluate(self, expression):
        result = self.command(
            "Runtime.evaluate",
            {"expression": expression, "returnByValue": True, "awaitPromise": True},
        )
        if "exceptionDetails" in result:
            raise RuntimeError("Browser evaluation failed: " + json.dumps(result["exceptionDetails"]))
        return result.get("result", {}).get("value")

    def close(self):
        self.socket.close()


def main():
    websocket_url = open_page()
    devtools = DevTools(websocket_url)
    try:
        devtools.command("Page.enable")
        devtools.command("Runtime.enable")
        devtools.command("Page.navigate", {"url": PAGE_URL})
        expression = """(() => {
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
        })()"""
        deadline = time.monotonic() + DEADLINE_SECONDS
        last = None
        last_error = None
        while time.monotonic() < deadline:
            try:
                last = devtools.evaluate(expression)
                last_error = None
            except RuntimeError as error:
                last_error = str(error)
                time.sleep(0.25)
                continue
            if last and (last.get("complete") == "true" or last.get("abort") or last.get("scriptError")):
                break
            time.sleep(0.25)
        print("WASM_BROWSER_RESULT=" + json.dumps(last, sort_keys=True))
        if not last:
            raise RuntimeError("Chrome returned no harness state")
        if last.get("abort") or last.get("scriptError"):
            raise RuntimeError("The WebAssembly browser harness reported an error")
        if last.get("isolated") != "true" or not last.get("crossOriginIsolated") or not last.get("sharedArrayBuffer"):
            raise RuntimeError("Chrome did not provide an isolated SharedArrayBuffer environment")
        if last.get("runtimeInitialized") != "true":
            raise RuntimeError("Emscripten runtime did not initialize")
        if last.get("exitCode") != "0" or last.get("complete") != "true":
            raise RuntimeError("WebAssembly harness did not exit successfully before timeout")
        if "PROCESS-TIMING" not in last.get("output", ""):
            raise RuntimeError("WebAssembly harness did not emit PROCESS-TIMING diagnostics")
        if "STDERR:" in last.get("output", "") or "Aborted(" in last.get("output", ""):
            raise RuntimeError("WebAssembly harness emitted runtime errors")
        print("PASS: production Opus -> E-AC-3 processor and Surround Upmix filter executed in Chrome with WebAssembly pthreads.")
    finally:
        devtools.close()


if __name__ == "__main__":
    main()
