"""Negative controls for the readiness scorer; these do not simulate game QA."""
import copy
import importlib.util
from pathlib import Path
import unittest

spec = importlib.util.spec_from_file_location(
    "bridge_scorer", Path(__file__).resolve().parents[1] / "check-test-bridge.py")
scorer = importlib.util.module_from_spec(spec)
spec.loader.exec_module(scorer)


class ScorerTests(unittest.TestCase):
    def setUp(self):
        self.state = {"pid": 123, "test_build": True, "hooks_ready": True,
                      "isSteamInitialized": False, "frame": 1, "heartbeat_ms": 10}
        self.guard = {"pid": 123, "restricted": True, "offline_stub": 1,
                      "native_folders_checked": True}
        self.ready = {"pid": 123, "test_build": True, "hooks_ready": True,
                      "isSteamInitialized": False}

    def test_valid_evidence(self):
        scorer.validate(self.state, self.guard, self.ready, 123)

    def test_each_bad_readiness_claim_fails(self):
        cases = ((0, "pid", 999), (1, "pid", 999), (2, "pid", 999),
                 (0, "test_build", False), (0, "hooks_ready", False),
                 (0, "isSteamInitialized", True), (0, "frame", 0),
                 (0, "heartbeat_ms", -1), (1, "restricted", False),
                 (1, "offline_stub", 0), (1, "native_folders_checked", False),
                 (2, "hooks_ready", False), (2, "isSteamInitialized", True))
        for index, field, value in cases:
            with self.subTest(index=index, field=field):
                documents = copy.deepcopy([self.state, self.guard, self.ready])
                documents[index][field] = value
                with self.assertRaises(RuntimeError):
                    scorer.validate(*documents, 123)

    def test_missing_evidence_fails(self):
        with self.assertRaises(RuntimeError):
            scorer.validate({}, {}, {}, 123)

    def test_timeout_is_failure(self):
        with self.assertRaises(TimeoutError):
            scorer.poll(lambda: None, 0)

    def test_zero_is_a_measured_answer(self):
        self.assertEqual(scorer.poll(lambda: 0, 0), 0)


if __name__ == "__main__":
    unittest.main()
