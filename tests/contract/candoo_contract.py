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
    parser.add_argument("--archive-date", help="Provider-local YYYY-MM-DD for an existing archived message")
    parser.add_argument("--archive-customer-id", type=int)
    parser.add_argument("--archive-message-id", type=int)
    parser.add_argument("--verify-batch-100", action="store_true",
                        help="Send a real 100-message sandbox batch; may incur provider charges")
    args = parser.parse_args()
    environment = os.environ.copy()
    server = None
    thread = None
    if args.sandbox:
        required = (args.base_url, args.api_key_file, args.sender, args.recipient,
                    args.messages_per_second)
        if not all(required) or args.messages_per_second <= 0 or args.requests_per_second < 0:
            parser.error("sandbox requires base URL, key file, sender, recipient, and verified positive limits")
        if args.verify_batch_100 and args.messages_per_second < 100:
            parser.error("a real 100-message batch requires a verified messages-per-second limit of at least 100")
        environment.update({
            "JAZEBEH_TEST_CANDOO_BASE_URL": args.base_url,
            "JAZEBEH_TEST_CANDOO_API_KEY": Path(args.api_key_file).read_text().strip(),
            "JAZEBEH_TEST_CANDOO_SENDER": args.sender,
            "JAZEBEH_TEST_CANDOO_RECIPIENT": args.recipient,
            "JAZEBEH_TEST_CANDOO_MPS": str(args.messages_per_second),
            "JAZEBEH_TEST_CANDOO_RPS": str(args.requests_per_second),
            "JAZEBEH_TEST_CANDOO_SANDBOX": "true",
            # Real HTTPS round-trips exceed the mock's 200 ms timeout; use
            # realistic values for the sandbox gate.
            "JAZEBEH_TEST_CANDOO_REQUEST_TIMEOUT_MS": "10000",
            "JAZEBEH_TEST_CANDOO_CONNECT_TIMEOUT_MS": "5000",
        })
        archive_values = (args.archive_date, args.archive_customer_id, args.archive_message_id)
        if any(value is not None for value in archive_values) and not all(
                value is not None for value in archive_values):
            parser.error("archive verification requires archive date, customer ID, and message ID together")
        if all(value is not None for value in archive_values):
            environment.update({
                "JAZEBEH_TEST_CANDOO_ARCHIVE_DATE": args.archive_date,
                "JAZEBEH_TEST_CANDOO_ARCHIVE_CUSTOMER_ID": str(args.archive_customer_id),
                "JAZEBEH_TEST_CANDOO_ARCHIVE_MESSAGE_ID": str(args.archive_message_id),
            })
        test_filter = ("CandooContract.ValidResponseIsCorrelatedByCustomerIdWhenReversed:"
                       "CandooContract.StatusLookupByCustomerAndMessage:"
                       "CandooContract.RejectsUnauthorizedCredentials")
        if args.verify_batch_100:
            test_filter += ":CandooContract.AcceptsOneHundredItemsWithoutTreatingAcceptedAsDelivered"
        if all(value is not None for value in archive_values):
            test_filter += ":CandooContract.ArchivedStatusLookupUsesDocumentedPathsAndCalendarDates"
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
