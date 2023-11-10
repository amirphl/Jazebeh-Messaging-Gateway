import json
import threading
import unittest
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
            data=json.dumps({"messages": messages}).encode("utf-8"),
            headers={"Content-Type": "application/json"},
            method="POST",
        )
        with urllib.request.urlopen(request, timeout=2) as response:
            return json.load(response)

    def test_health(self):
        with urllib.request.urlopen(self.base_url + "/health", timeout=2) as response:
            self.assertEqual(response.status, 200)
            self.assertEqual(json.load(response)["status"], "pass")

    def test_submission_is_deterministic(self):
        messages = [{"customerId": "message-1", "body": "not logged"}]
        self.assertEqual(self.send(messages), self.send(messages))
        self.assertNotEqual(
            self.send(messages)["data"][0]["messageId"],
            self.send([{"customerId": "message-2", "body": "not logged"}])["data"][0]["messageId"],
        )


if __name__ == "__main__":
    unittest.main()
