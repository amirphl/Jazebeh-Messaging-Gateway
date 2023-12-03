#!/usr/bin/env python3
import argparse
import os
from pathlib import Path
import subprocess
import sys
import threading

ROOT = Path(__file__).resolve().parents[2]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("binary")
    parser.add_argument("mock_script")
    parser.add_argument("--sandbox", action="store_true")
    parser.add_argument("--base-url")
    parser.add_argument("--api-key-file")
    parser.add_argument("--sender")
    parser.add_argument("--recipient")
    parser.add_argument("--messages-per-second", type=int)
    parser.add_argument("--requests-per-second", type=int, default=0)
    args = parser.parse_args()
    environment = os.environ.copy()
    server = None
    thread = None
    if args.sandbox:
        required = (args.base_url, args.api_key_file, args.sender, args.recipient,
                    args.messages_per_second)
        if not all(required) or args.messages_per_second <= 0 or args.requests_per_second < 0:
            parser.error("sandbox requires base URL, key file, sender, recipient, and verified positive limits")
        environment.update({
            "JAZEBEH_TEST_CANDOO_BASE_URL": args.base_url,
            "JAZEBEH_TEST_CANDOO_API_KEY": Path(args.api_key_file).read_text().strip(),
            "JAZEBEH_TEST_CANDOO_SENDER": args.sender,
            "JAZEBEH_TEST_CANDOO_RECIPIENT": args.recipient,
            "JAZEBEH_TEST_CANDOO_MPS": str(args.messages_per_second),
            "JAZEBEH_TEST_CANDOO_RPS": str(args.requests_per_second),
            "JAZEBEH_TEST_CANDOO_SANDBOX": "true",
        })
        test_filter = ("CandooContract.ValidResponseIsCorrelatedByCustomerIdWhenReversed:"
                       "CandooContract.StatusLookupByCustomerAndMessage")
    else:
        sys.path.insert(0, str(Path(args.mock_script).parent))
        from server import make_server
        server = make_server("127.0.0.1", 0)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        environment["JAZEBEH_TEST_CANDOO_BASE_URL"] = f"http://127.0.0.1:{server.server_port}"
        test_filter = "CandooContract.*"
    try:
        subprocess.run([args.binary, "--gtest_filter=" + test_filter], env=environment, check=True)
    finally:
        if server:
            server.shutdown()
            server.server_close()
            thread.join(timeout=2)


if __name__ == "__main__":
    main()
