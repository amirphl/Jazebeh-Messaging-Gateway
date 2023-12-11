#!/usr/bin/env python3
import hashlib
import json
import os
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

MAX_BODY_BYTES = 1_048_576


class CandooHandler(BaseHTTPRequestHandler):
    server_version = "JazebehCandooMock/1.0"
    store_lock = threading.Lock()
    submissions = {}
    submission_requests = 0

    def log_message(self, format_string, *args):
        return

    def send_json(self, status, document):
        payload = json.dumps(document, separators=(",", ":")).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        try:
            self.wfile.write(payload)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def authenticated(self):
        return bool(self.headers.get("x-api-key"))

    def read_json(self):
        length = int(self.headers.get("Content-Length", "0"))
        if length <= 0 or length > MAX_BODY_BYTES:
            raise ValueError("invalid content length")
        return json.loads(self.rfile.read(length))

    def do_GET(self):
        if self.path == "/health":
            self.send_json(200, {"status": "pass"})
            return
        if not self.authenticated():
            self.send_json(401, {"statusCode": 401, "message": "API key is not valid."})
            return
        parsed = urlparse(self.path)
        if parsed.path == "/__control/stats":
            with self.store_lock:
                requests = self.submission_requests
            self.send_json(200, {"submission_requests": requests})
            return
        if parsed.path == "/api/v3.0.1/balance":
            self.send_json(200, 1000000)
            return
        if parsed.path == "/api/v3.0.1/inbound-messages":
            query = parse_qs(parsed.query)
            page = int(query.get("page", ["0"])[0])
            size = min(100, int(query.get("size", ["8"])[0]))
            items = [
                {"messageId": 1, "serviceNumber": "982100009999", "mobileNumber": "989121234567",
                 "message": "inbound-one", "receivedDate": "2026-01-01T00:00:00"},
                {"messageId": 2, "serviceNumber": "982100009999", "mobileNumber": "989351234567",
                 "message": "inbound-two", "receivedDate": "2026-01-01T00:01:00"},
            ]
            start = page * size
            selected = items[start:start + size]
            self.send_json(200, {"inboundMessages": selected, "currentPage": page,
                                 "totalItems": len(items), "totalPages": (len(items) + size - 1) // size})
            return
        self.send_json(404, {"status": "not_found"})

    def do_POST(self):
        if not self.authenticated():
            self.send_json(401, {"statusCode": 401, "message": "API key is not valid."})
            return
        try:
            document = self.read_json()
        except (ValueError, TypeError, json.JSONDecodeError):
            self.send_json(400, {"status": "invalid_json"})
            return
        if self.path == "/api/v3.0.1/send":
            with self.store_lock:
                type(self).submission_requests += 1
            self.submit(document)
            return
        parsed = urlparse(self.path)
        if parsed.path == "/__control/status":
            customer_id = int(document["customerId"])
            with self.store_lock:
                provider_id, _ = self.submissions[customer_id]
                self.submissions[customer_id] = (provider_id, int(document["statusCode"]))
            self.send_json(200, {"updated": True})
            return
        status_paths = {
            "/api/v3.0.1/get-status-customer-id": "customer",
            "/api/v3.0.1/get-status": "message",
        }
        kind = status_paths.get(parsed.path)
        if parsed.path.startswith("/api/v3.0.1/get-status-archive-customer-id/"):
            kind = "customer"
        elif parsed.path.startswith("/api/v3.0.1/get-status-archive/"):
            kind = "message"
        if kind:
            self.status(document, kind)
            return
        self.send_json(404, {"status": "not_found"})

    def submit(self, messages):
        if not isinstance(messages, list) or not messages:
            self.send_json(400, {"status": "invalid_messages"})
            return
        if len(messages) > 100:
            self.send_json(400, {"status": "batch_too_large"})
            return
        recipients = [str(message.get("recipient", "")) for message in messages]
        if "989000000401" in recipients:
            self.send_json(401, {"statusCode": 401, "message": "API key is not valid."})
            return
        if "989000000400" in recipients:
            self.send_json(400, {"message": "insufficient credit"})
            return
        if "989000000429" in recipients:
            self.send_json(429, {"message": "rate limited"})
            return
        if "989000000404" in recipients:
            self.send_json(404, {"message": "not found"})
            return
        if "989000000500" in recipients:
            self.send_json(500, {"message": "temporary failure"})
            return
        results = []
        canonical = json.dumps(messages, sort_keys=True, separators=(",", ":")).encode("utf-8")
        for index, message in enumerate(messages):
            customer_id = int(message["customerId"])
            digest = hashlib.sha256(canonical + str(customer_id).encode()).hexdigest()[:15]
            provider_id = int(digest, 16)
            body = str(message.get("body", ""))
            status_code = {
                "MOCK_PENDING": 2,
                "MOCK_FAILED": 3,
                "MOCK_BLACKLISTED": 4,
                "MOCK_PROVIDER_REJECTED": 7,
                "MOCK_STATUS_OVERFLOW": 4294967297,
            }.get(body, 1)
            with self.store_lock:
                self.submissions[customer_id] = (provider_id, status_code)
            if body == "MOCK_REJECT":
                results.append({"customerId": customer_id, "status": "REJECTED", "statusCode": 400})
            else:
                results.append({"messageId": provider_id, "customerId": customer_id,
                                "status": "ACCEPTED", "statusCode": 200})
        if any(str(message.get("body", "")) == "MOCK_MISSING" for message in messages):
            results = results[1:]
        if any(str(message.get("body", "")) == "MOCK_MALFORMED" for message in messages):
            results[-1].pop("status", None)
        if any(str(message.get("body", "")) == "MOCK_BAD_ID" for message in messages):
            results[-1]["messageId"] = 0
        results.reverse()
        bodies = {str(message.get("body", "")) for message in messages}
        if "MOCK_EXTRA" in bodies:
            results.append({"messageId": 9223372036854770000, "customerId": 9223372036854770001,
                            "status": "ACCEPTED", "statusCode": 200})
        if "MOCK_WRONG_ID" in bodies:
            results[-1]["customerId"] = 9223372036854770001
        if "MOCK_DUPLICATE_CUSTOMER" in bodies:
            results.append(dict(results[0]))
        if "MOCK_DUPLICATE_PROVIDER_ID" in bodies:
            for item in results:
                item["messageId"] = results[0]["messageId"]
        if "MOCK_HTTP_201" in bodies:
            self.send_json(201, results)
            return
        if "MOCK_UNPARSEABLE" in bodies:
            self.send_response(200)
            self.send_header("Content-Length", "1")
            self.end_headers()
            self.wfile.write(b"{")
            return
        if "MOCK_LOSS" in bodies:
            self.close_connection = True
            return
        if "MOCK_TIMEOUT" in bodies:
            time.sleep(2)
        self.send_json(200, results)

    def status(self, identifiers, kind):
        if not isinstance(identifiers, list):
            self.send_json(400, {"status": "invalid_ids"})
            return
        with self.store_lock:
            snapshot = list(self.submissions.items())
        results = []
        for identifier in identifiers:
            found = None
            response_customer_id = int(identifier) if kind == "customer" else 0
            if kind == "customer":
                found = self.submissions.get(int(identifier))
            else:
                match = next((value for value in snapshot if value[1][0] == int(identifier)), None)
                found = match[1] if match else None
                response_customer_id = match[0] if match else 0
            if found is None:
                results.append({"customerId": int(identifier) if kind == "customer" else 0,
                                "messageId": int(identifier) if kind == "message" else None,
                                "status": "NOT FOUND", "statusCode": -1,
                                "receivedDate": "2026-01-01T00:02:00"})
            else:
                provider_id, status_code = found
                results.append({"messageId": provider_id, "customerId": response_customer_id,
                                "status": {-1: "NOT FOUND", 0: "ENQUEUED", 1: "DELIVERED", 2: "PENDING",
                                           3: "FAILED", 4: "BLACKLISTED", 7: "REJECTED"}.get(status_code, "UNKNOWN"),
                                "statusCode": status_code, "receivedDate": "2026-01-01T00:02:00"})
        results.reverse()
        self.send_json(200, results)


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
