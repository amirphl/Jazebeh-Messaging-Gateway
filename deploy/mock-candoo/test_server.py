import json
import threading
import unittest
import urllib.error
import urllib.request

from server import make_server


class CandooMockTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = make_server("127.0.0.1", 0)
        cls.thread = threading.Thread(target=cls.server.serve_forever, daemon=True)
        cls.thread.start()
        cls.base_url = f"http://127.0.0.1:{cls.server.server_port}"

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()
        cls.server.server_close()
        cls.thread.join(timeout=2)

    def send(self, messages):
        request = urllib.request.Request(
            self.base_url + "/api/v3.0.1/send",
            data=json.dumps(messages).encode("utf-8"),
            headers={"Content-Type": "application/json", "x-api-key": "test"},
            method="POST",
        )
        with urllib.request.urlopen(request, timeout=3) as response:
            return json.load(response)

    def test_health_and_authentication(self):
        with urllib.request.urlopen(self.base_url + "/health", timeout=2) as response:
            self.assertEqual(response.status, 200)
        request = urllib.request.Request(self.base_url + "/api/v3.0.1/balance")
        with self.assertRaises(urllib.error.HTTPError) as error:
            urllib.request.urlopen(request, timeout=2)
        self.assertEqual(error.exception.code, 401)
        error.exception.close()

    def test_submission_is_deterministic_and_correlated(self):
        messages = [{"customerId": 101, "body": "not logged"}, {"customerId": 102, "body": "MOCK_REJECT"}]
        first = self.send(messages)
        second = self.send(messages)
        self.assertEqual(first, second)
        self.assertEqual(first[0]["status"], "REJECTED")
        self.assertEqual(first[1]["status"], "ACCEPTED")
        different = self.send([{"customerId": 103, "body": "not logged"}])
        self.assertNotEqual(first[1]["messageId"], different[0]["messageId"])

    def test_status_inbound_and_balance(self):
        accepted = self.send([{"customerId": 104, "body": "MOCK_DELIVERED"}])[0]
        request = urllib.request.Request(
            self.base_url + "/api/v3.0.1/get-status-customer-id", data=b"[104]",
            headers={"x-api-key": "test", "Content-Type": "application/json"}, method="POST")
        with urllib.request.urlopen(request, timeout=2) as response:
            status = json.load(response)[0]
        self.assertEqual(status["messageId"], accepted["messageId"])
        self.assertEqual(status["status"], "DELIVERED")
        request = urllib.request.Request(self.base_url + "/api/v3.0.1/balance", headers={"x-api-key": "test"})
        with urllib.request.urlopen(request, timeout=2) as response:
            self.assertEqual(json.load(response), 1000000)
        request = urllib.request.Request(self.base_url + "/api/v3.0.1/inbound-messages?page=0&size=1",
                                         headers={"x-api-key": "test"})
        with urllib.request.urlopen(request, timeout=2) as response:
            inbound = json.load(response)
        self.assertEqual(inbound["totalItems"], 2)
        self.assertEqual(len(inbound["inboundMessages"]), 1)


if __name__ == "__main__":
    unittest.main()
