from pathlib import Path
import runpy
import unittest


verifier = runpy.run_path(str(Path(__file__).resolve().parents[1] / "scripts/check-h264-rtp-m0.py"))


class PeerVerifierTest(unittest.TestCase):
    def setUp(self):
        self.sent = [(2**32 - 2000 + index * 750) % 2**32 for index in range(120)]
        self.received = [90000 + index * 750 for index in range(120)]
        self.stats = {"sent_rtp_timestamps": self.sent, "received_rtp_timestamps": self.received}

    def test_wrap_and_independent_timestamp_bases(self):
        self.assertEqual(verifier["check_timestamps"](self.stats), 120)

    def test_missing_and_invalid_timestamps(self):
        for value in (None, [], self.sent[:-1], self.sent + [1], [True] * 120, [-1] * 120, [2**32] * 120):
            with self.subTest(value=value), self.assertRaises(ValueError):
                verifier["check_timestamps"](dict(self.stats, sent_rtp_timestamps=value))

    def test_duplicate_reordered_and_changed_intervals(self):
        for delta in (0, -1, 751):
            self.received[5] = self.received[4] + delta
            with self.subTest(delta=delta), self.assertRaises(ValueError):
                verifier["check_timestamps"](self.stats)

    def test_stream_requires_srtp_and_both_timestamp_series(self):
        single = dict(profile_level_id="640033", packetization_mode=1, level_asymmetry_allowed=1,
                      payload_type=102, srtp_cipher_suite=1, received_bytes=256)
        self.assertIsNone(verifier["check_peer_stats"](single, 256, continuous=False))
        stats = dict(single, **self.stats)
        self.assertEqual(verifier["check_peer_stats"](stats, 256, continuous=True), 120)
        for changes in ({"srtp_cipher_suite": 0}, {"received_bytes": 1}, {"received_rtp_timestamps": None},
                        {"profile_level_id": "640032"}, {"packetization_mode": True}, {"payload_type": 128}):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                verifier["check_peer_stats"](dict(stats, **changes), 256, continuous=True)


if __name__ == "__main__":
    unittest.main()
