#!/usr/bin/env python3
import hashlib
import json
import os
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

MAX_BODY_BYTES = 1_048_576


class CandooHandler(BaseHTTPRequestHandler):
    server_version = "JazebehCandooMock/0.2"

    def log_message(self, format_string, *args):
        return

    def send_json(self, status, document):
        payload = json.dumps(document, separators=(",", ":")).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)

    def do_GET(self):
        if self.path == "/health":
            self.send_json(200, {"status": "pass"})
            return
        self.send_json(404, {"status": "not_found"})

    def do_POST(self):
        if self.path != "/api/v3.0.1/send":
            self.send_json(404, {"status": "not_found"})
            return
        try:
            length = int(self.headers.get("Content-Length", "0"))
            if length <= 0 or length > MAX_BODY_BYTES:
                self.send_json(400, {"status": "invalid_length"})
                return
            document = json.loads(self.rfile.read(length))
            messages = document.get("messages", document.get("data"))
            if not isinstance(messages, list) or not messages:
                self.send_json(400, {"status": "invalid_messages"})
                return
            if len(messages) > 100:
                self.send_json(400, {"status": "batch_too_large"})
                return
            canonical = json.dumps(messages, sort_keys=True, separators=(",", ":")).encode("utf-8")
            results = []
            for index, message in enumerate(messages):
                customer_id = str(message.get("customerId", f"mock-{index}"))
                digest = hashlib.sha256(canonical + customer_id.encode("utf-8")).hexdigest()[:24]
                results.append({"customerId": customer_id, "messageId": digest, "status": "ACCEPTED"})
            self.send_json(200, {"status": "ACCEPTED", "data": results})
        except (ValueError, TypeError, json.JSONDecodeError):
            self.send_json(400, {"status": "invalid_json"})


def make_server(host="0.0.0.0", port=8080):
    return ThreadingHTTPServer((host, port), CandooHandler)


def main():
    server = make_server(os.environ.get("HOST", "0.0.0.0"), int(os.environ.get("PORT", "8080")))
    print(json.dumps({"event": "mock started", "role": "mock-candoo"}), flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()


if __name__ == "__main__":
    main()
