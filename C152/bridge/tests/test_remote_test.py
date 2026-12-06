from __future__ import annotations

import unittest
import shlex
from unittest import mock
from datetime import datetime, timezone

from tools.c152_remote_test import evaluate, parse_events, trigger_active_hardware_test


class RemoteDeviceCheckTests(unittest.TestCase):
    def test_active_trigger_uses_private_socket_and_validates_json(self) -> None:
        completed = mock.Mock(returncode=0, stdout='{"status":"ok"}\n', stderr="")
        with mock.patch("tools.c152_remote_test.subprocess.run", return_value=completed) as run:
            self.assertEqual(trigger_active_hardware_test("c152server"), {"status": "ok"})
        command = run.call_args.args[0]
        self.assertEqual(command[:3], ["ssh", "-o", "BatchMode=yes"])
        self.assertEqual(command[3], "c152server")
        self.assertIn("diagnostics.sock", command[4])
        self.assertIn("sudo -n python3", command[4])
        code = shlex.split(command[4].replace("sudo -n python3", "python3"))[-1]
        compile(code, "<remote-diagnostics-client>", "exec")

    def test_reports_device_health_and_fps_failure_without_voice_claim(self) -> None:
        lines = [
            "ts=2026-12-05T13:00:00+08:00 ev=dev sid=12345678 boot=abcdef12 msg=C152_BOOT_boot=abcdef12_fw=Dec_5",
            "ts=2026-12-05T13:00:01+08:00 ev=dev sid=12345678 boot=abcdef12 msg=FACE_INIT_ok=1_light=1",
            "ts=2026-12-05T13:00:02+08:00 ev=dev sid=12345678 boot=abcdef12 msg=C152_audio_ready=1_mode=duplex_candidate",
            "ts=2026-12-05T13:00:10+08:00 ev=dev sid=12345678 boot=abcdef12 msg=HB_rssi=-54_heap=100000_psram=6000000_ws=1_rdy=1_txq=0_rxq=0",
            "ts=2026-12-05T13:00:11+08:00 ev=dev sid=12345678 boot=abcdef12 msg=FACE_PERF_fps=5_render_us=43000_push_us=8000_half=1",
        ]
        events = parse_events(lines)
        now = datetime.fromisoformat("2026-12-05T13:00:20+08:00").timestamp()
        report = evaluate(events, now, True)
        by_name = {item["name"]: item["status"] for item in report["checks"]}
        self.assertEqual(by_name["设备在线/WSS"], "PASS")
        self.assertEqual(by_name["屏幕/人脸初始化"], "PASS")
        self.assertEqual(by_name["设备音频初始化"], "PASS")
        self.assertEqual(by_name["闲置动画帧率"], "FAIL")
        self.assertEqual(by_name["麦克风→大脑→语音播放"], "NOT_TESTED")

    def test_voice_roundtrip_requires_playback_metric(self) -> None:
        lines = [
            "ts=2026-12-05T13:00:00+08:00 ev=dev sid=12345678 boot=abcdef12 msg=C152_BOOT_boot=abcdef12_fw=Dec_5",
            "ts=2026-12-05T13:00:01+08:00 ev=dev sid=12345678 boot=abcdef12 msg=FACE_INIT_ok=1",
            "ts=2026-12-05T13:00:02+08:00 ev=dev sid=12345678 boot=abcdef12 msg=C152_audio_ready=1",
            "ts=2026-12-05T13:00:03+08:00 ev=dev sid=12345678 boot=abcdef12 msg=HB_ws=1_rdy=1_heap=100000_psram=6000000_txq=0_rxq=0",
            "ts=2026-12-05T13:00:04+08:00 ev=listen_voice_connected sid=12345678 stm=87654321",
            "ts=2026-12-05T13:00:05+08:00 ev=brain_route sid=12345678 rid=11223344 mode=companion",
            "ts=2026-12-05T13:00:06+08:00 ev=tts_done sid=12345678 rid=11223344 frames=2",
            "ts=2026-12-05T13:00:07+08:00 ev=dev sid=12345678 boot=abcdef12 msg=PLAY_PEAK_peak=100_rms=50",
            "ts=2026-12-05T13:00:08+08:00 ev=dev sid=12345678 boot=abcdef12 msg=FACE_PERF_fps=10_render_us=1000_push_us=100_half=1",
        ]
        now = datetime.fromisoformat("2026-12-05T13:00:20+08:00").timestamp()
        report = evaluate(parse_events(lines), now, True)
        voice = next(item for item in report["checks"] if item["name"] == "麦克风→大脑→语音播放")
        self.assertEqual(voice["status"], "PASS")


if __name__ == "__main__":
    unittest.main()
