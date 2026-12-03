"""Local smoke test for the structured observability events (no network, fake voice + brain).

Runs one device session through: session.start -> device.log -> continuous listen ->
speech -> ASR -> brain -> TTS -> round_summary, then asserts the log lines exist
and that no secret/transcript/audio text leaks into them.
"""
import asyncio, base64, json, logging, os, sys, unittest, uuid

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
os.environ["C152_DEVICE_TOKENS_JSON"] = json.dumps({"c152-main": "SECRET-DEVICE-TOKEN-xyz"})
os.environ["DOUBAO_API_KEY"] = "SECRET-DOUBAO-KEY"
os.environ["C152_OBS_DIR"] = "/tmp/c152-obs-test"
from c152_bridge import app, obs  # noqa: E402
import websockets  # noqa: E402

TRANSCRIPT = "我的私密转写内容ABC"
REPLY = "这是大脑的私密回复XYZ"


class FakeDoubao:
    log_id = "fakelog123"
    phase = "idle"

    def __init__(self):
        self.q = asyncio.Queue()
        self.spoken = False

    async def connect(self): pass
    async def start(self, mode, instructions=None): pass
    async def send(self, kind, **f):
        if kind == "input_audio_buffer.commit":
            pass
    async def send_audio(self, pcm):
        if not getattr(self, "_fired", False):
            self._fired = True
            await self.q.put({"type": "input_audio_buffer.speech_started"})
            await self.q.put({"type": "input_audio_buffer.speech_stopped"})
            await self.q.put({"type": "conversation.item.input_audio_transcription.completed", "transcript": TRANSCRIPT})
    async def receive(self, continuous=False): return await self.q.get()
    async def interrupt(self): pass
    async def speak_text(self, text):
        pcm = base64.b64encode(bytes(2 * 4800)).decode()  # 200 ms @ 24 kHz
        await self.q.put({"type": "response.output_audio.delta", "delta": pcm})
        await self.q.put({"type": "response.done"})
    async def close(self): pass


class FakeChat:
    async def stream(self, history, mode, input_mode):
        yield REPLY


class ObsSmoke(unittest.IsolatedAsyncioTestCase):
    def setUp(self):
        # classic ASR->brain->TTS pipeline for companion (e2e is covered in test_companion_e2e.py)
        os.environ["C152_COMPANION_E2E"] = "0"

    async def test_round(self):
        records = []

        class H(logging.Handler):
            def emit(self, r): records.append(r.getMessage())

        h = H(); logging.getLogger("c152_bridge").addHandler(h)
        logging.getLogger("c152_bridge").setLevel(logging.INFO)
        obs.setup()
        app.DoubaoDuplex = FakeDoubao
        app.OpenAIChat = lambda prefix: FakeChat()
        app.DOUBAO_CONFIGURED = True
        app.VERIFIED_MODES.update({"companion": True})
        app.TOKENS = app._tokens()
        for k in ("BASE_URL", "API_KEY", "MODEL"):
            os.environ[f"HUNYUAN_{k}"] = "x"
        async with websockets.serve(app.handler, "127.0.0.1", 0) as server:
            port = server.sockets[0].getsockname()[1]
            async with websockets.connect(f"ws://127.0.0.1:{port}/c152/v1/stream",
                    additional_headers={"Authorization": "Bearer SECRET-DEVICE-TOKEN-xyz"}) as ws:
                await ws.send(json.dumps({"type": "session.start", "protocol": 1, "event_id": 0, "device_id": "c152-main",
                    "fw": "test-fw", "boot_id": "deadbeef", "reset_reason": "poweron", "wifi_rssi": -61, "free_heap": 123456,
                    "audio": {"codec": "pcm_s16le", "sample_rate": 16000, "channels": 1, "frame_ms": 40}}))
                ready = json.loads(await ws.recv()); sid = ready["session_id"]
                n = 1
                await ws.send(json.dumps({"type": "device.log", "session_id": sid, "event_id": n, "timestamp_ms": 5000,
                    "boot_id": "deadbeef", "dropped": 2, "events": [
                        {"t": 4000, "n": 7, "m": "BUTTON_A event=pressed page=0 mic=0 bridge=1"},
                        {"t": 4500, "n": 8, "m": "BRIDGE_SETUP wifi.password=hunter2 token=ABCDEF"}]}))
                n += 1
                stream_id = str(uuid.uuid4())
                await ws.send(json.dumps({"type": "listen.mode.set", "session_id": sid, "event_id": n, "stream_id": stream_id, "mode": "continuous"}))
                got = set()
                async def pump():
                    seq = 0
                    while True:
                        hdr = bytes([1]) + uuid.UUID(stream_id).bytes + seq.to_bytes(4, "big")
                        await ws.send(hdr + bytes(1280))
                        seq += 1
                        await asyncio.sleep(0.04)
                task = asyncio.create_task(pump())
                try:
                    while "turn.completed" not in got:
                        msg = await asyncio.wait_for(ws.recv(), 10)
                        if isinstance(msg, str):
                            got.add(json.loads(msg)["type"])
                finally:
                    task.cancel()
            await asyncio.sleep(0.3)
        text = "\n".join(records)
        for needle in ("ev=ws_session", "ev=session_start", "boot=deadbeef", "ev=dev ", "up_ms=4000",
                       "ev=up ", "type=listen.mode.set", "ev=listen_voice_connected", "ev=speech_start",
                       "ev=asr_result", "ev=brain_done", "ev=down", "type=tts.start", "ev=tts_done",
                       "ev=round_summary", "result=ok", "ev=session_end", "ev=uplink_first"):
            self.assertIn(needle, text, needle)
        for secret in ("SECRET-DEVICE-TOKEN", "SECRET-DOUBAO-KEY", "hunter2", "ABCDEF", TRANSCRIPT, REPLY, "私密"):
            self.assertNotIn(secret, text, f"leaked {secret!r}")
        print("\n".join(l for l in records if "c152_bridge" not in l or True if l.startswith("ts=")))


if __name__ == "__main__":
    unittest.main()
