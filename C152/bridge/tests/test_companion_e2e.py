"""Companion end-to-end routing tests (fake Seeduplex + fake brain, no network).

Covers: native reply relay, barge-in (response.cancel + tts.cancelled, not blocked behind
paced audio), brain switch companion -> hermes -> companion (session.update instructions,
pipeline path unchanged), and that no transcript/secret reaches the structured log.
"""
import asyncio, base64, json, logging, os, sys, time, unittest, uuid

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
os.environ["C152_DEVICE_TOKENS_JSON"] = json.dumps({"c152-main": "SECRET-DEVICE-TOKEN-xyz"})
os.environ["DOUBAO_API_KEY"] = "SECRET-DOUBAO-KEY"
os.environ["C152_OBS_DIR"] = "/tmp/c152-obs-test-e2e"
os.environ["C152_MEMORY_DB"] = "/tmp/c152-obs-test-e2e/mem.db"
from c152_bridge import app, obs  # noqa: E402
from c152_bridge.doubao_voice import build_instructions  # noqa: E402
import websockets  # noqa: E402

TRANSCRIPT = "我的私密转写内容ABC"
NATIVE_TEXT = "这是模型原生的私密回复XYZ"
BRAIN_REPLY = "这是大脑的私密回复QQQ"
DELTA = base64.b64encode(bytes(9600)).decode()  # 200 ms @ 24 kHz


class FakeDoubao:
    instances = []
    log_id = "fakelog"
    phase = "idle"

    def __init__(self):
        FakeDoubao.instances.append(self)
        self.q = asyncio.Queue()
        self.start_instructions = None
        self.updates = []
        self.update_tools = []
        self.tool_outputs = []
        self.start_tools = None
        self.interrupts = 0
        self.spoken = []

    async def connect(self): pass
    async def start(self, mode, instructions=None, tools=None):
        self.start_tools = tools
        self.start_instructions = instructions if instructions is not None else build_instructions(mode, False)
    async def update_instructions(self, text, tools=None):
        self.updates.append(text); self.update_tools.append(tools)
    async def send_tool_outputs(self, outputs): self.tool_outputs.append(outputs)
    async def send(self, kind, **f): pass
    async def send_audio(self, pcm): pass
    async def receive(self, continuous=False): return await self.q.get()
    async def interrupt(self):
        self.interrupts += 1
        await self.q.put({"type": "response.canceled"})
    async def speak_text(self, text):
        self.spoken.append(text)
        for _ in range(2):
            await self.q.put({"type": "response.output_audio.delta", "delta": DELTA})
        await self.q.put({"type": "response.done"})
    async def close(self): pass

    async def say(self, text):
        await self.q.put({"type": "input_audio_buffer.speech_started"})
        await self.q.put({"type": "input_audio_buffer.speech_stopped"})
        await self.q.put({"type": "conversation.item.input_audio_transcription.completed", "transcript": text})

    async def native_reply(self, n_audio, text=NATIVE_TEXT):
        await self.q.put({"type": "response.output_text.delta", "delta": text})
        for _ in range(n_audio):
            await self.q.put({"type": "response.output_audio.delta", "delta": DELTA})
        await self.q.put({"type": "response.done"})


class FakeChat:
    calls = 0
    async def stream(self, history, mode, input_mode):
        FakeChat.calls += 1
        yield BRAIN_REPLY


class Device:
    def __init__(self, ws):
        self.ws, self.msgs, self.bins, self.n = ws, [], [], 1
        self.reader = asyncio.create_task(self._read())

    async def _read(self):
        try:
            async for m in self.ws:
                if isinstance(m, str):
                    self.msgs.append(json.loads(m))
                else:
                    self.bins.append((uuid.UUID(bytes=m[1:17]).hex[:8], time.monotonic()))
        except Exception:
            pass

    def types(self): return [m["type"] for m in self.msgs]

    async def wait(self, pred, timeout=8, what=""):
        t0 = time.monotonic()
        while time.monotonic() - t0 < timeout:
            if pred(): return
            await asyncio.sleep(0.02)
        raise AssertionError(f"timeout waiting for {what}; got {self.types()}")

    async def send(self, **m):
        m.setdefault("event_id", self.n); self.n += 1
        await self.ws.send(json.dumps(m))


class CompanionE2E(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        os.environ["C152_COMPANION_E2E"] = "1"
        os.makedirs("/tmp/c152-obs-test-e2e", exist_ok=True)
        self.records = []
        outer = self

        class H(logging.Handler):
            def emit(self, r): outer.records.append(r.getMessage())

        self.h = H(); logging.getLogger("c152_bridge").addHandler(self.h)
        logging.getLogger("c152_bridge").setLevel(logging.INFO)
        obs.setup()
        FakeDoubao.instances.clear(); FakeChat.calls = 0
        app.DoubaoDuplex = FakeDoubao
        app.OpenAIChat = lambda prefix: FakeChat()
        app.DOUBAO_CONFIGURED = True
        app.VERIFIED_MODES.update({"companion": True, "hermes": True})
        app.TOKENS = app._tokens()
        for p in ("HUNYUAN", "HERMES"):
            for k in ("BASE_URL", "API_KEY", "MODEL"):
                os.environ[f"{p}_{k}"] = "x"
        app.DEVICE_HISTORY.clear()

    async def asyncTearDown(self):
        logging.getLogger("c152_bridge").removeHandler(self.h)

    async def open(self):
        self.server = await websockets.serve(app.handler, "127.0.0.1", 0)
        port = self.server.sockets[0].getsockname()[1]
        ws = await websockets.connect(f"ws://127.0.0.1:{port}/c152/v1/stream",
                                      additional_headers={"Authorization": "Bearer SECRET-DEVICE-TOKEN-xyz"})
        d = Device(ws)
        await d.send(type="session.start", protocol=1, event_id=0, device_id="c152-main", fw="t", boot_id="b1",
                     audio={"codec": "pcm_s16le", "sample_rate": 16000, "channels": 1, "frame_ms": 40})
        await d.wait(lambda: "session.ready" in d.types(), what="session.ready")
        d.sid = next(m["session_id"] for m in d.msgs if m["type"] == "session.ready")
        d.stream = str(uuid.uuid4())
        await d.send(type="listen.mode.set", session_id=d.sid, stream_id=d.stream, mode="continuous")
        await d.wait(lambda: "listen.ready" in d.types(), what="listen.ready")
        self.d = d
        self.fake = FakeDoubao.instances[0]
        return d

    async def close(self):
        await self.d.ws.close()
        self.server.close(); await self.server.wait_closed()
        await asyncio.sleep(0.2)

    async def test_native_round_and_logs(self):
        d = await self.open()
        self.assertEqual(next(m for m in d.msgs if m["type"] == "listen.ready")["voice_route"], "e2e")
        self.assertIn("日常陪伴", self.fake.start_instructions)
        self.assertNotIn("不要自行回答", self.fake.start_instructions)
        await self.fake.say(TRANSCRIPT)
        await self.fake.native_reply(3)
        await d.wait(lambda: "turn.completed" in d.types(), what="turn.completed")
        t = d.types()
        for need in ("asr.final", "assistant.text.delta", "tts.start", "tts.end", "turn.completed"):
            self.assertIn(need, t)
        self.assertEqual(FakeChat.calls, 0, "brain must not run in companion e2e")
        self.assertEqual(self.fake.interrupts, 0, "native reply must not be cancelled")
        self.assertEqual(self.fake.spoken, [])
        self.assertGreaterEqual(len(d.bins), 15)
        await self.close()
        text = "\n".join(self.records)
        self.assertIn("route=e2e", text)
        self.assertRegex(text, r"ev=round_summary .*result=ok .*route=e2e")
        for secret in ("SECRET-DEVICE-TOKEN", "SECRET-DOUBAO-KEY", TRANSCRIPT, NATIVE_TEXT, "私密"):
            self.assertNotIn(secret, text, f"leaked {secret!r}")

    async def test_barge_in_is_immediate(self):
        d = await self.open()
        await self.fake.say(TRANSCRIPT)
        # 8 s of audio, paced in real time; the provider has NOT sent response.done yet
        await self.fake.q.put({"type": "response.output_text.delta", "delta": NATIVE_TEXT})
        for _ in range(40):
            await self.fake.q.put({"type": "response.output_audio.delta", "delta": DELTA})
        await d.wait(lambda: "tts.start" in d.types(), what="tts.start")
        await asyncio.sleep(0.3)
        t0 = time.monotonic()
        await self.fake.say("等一下")
        await d.wait(lambda: "tts.cancelled" in d.types(), timeout=2, what="tts.cancelled")
        self.assertLess(time.monotonic() - t0, 1.0, "barge-in must not wait behind paced audio")
        self.assertGreaterEqual(self.fake.interrupts, 1)
        n = len(d.bins)
        await asyncio.sleep(0.5)
        self.assertLessEqual(len(d.bins) - n, 2, "audio must stop after cancel")
        # next round still works (late events of the cancelled reply were acked and dropped)
        await self.fake.native_reply(2)
        await d.wait(lambda: d.types().count("turn.completed") >= 1, what="second turn.completed")
        await self.close()

    async def test_brain_switch_roundtrip(self):
        d = await self.open()
        await d.send(type="mode.set", session_id=d.sid, mode="hermes")
        await d.wait(lambda: len(self.fake.updates) >= 1, what="session.update to pipeline")
        self.assertIn("语音输入输出层", self.fake.updates[-1])
        self.assertNotIn("日常陪伴助手", self.fake.updates[-1])
        # hermes utterance: pipeline brain + speak_text; the native answer must be cancelled
        await self.fake.say(TRANSCRIPT)
        await d.wait(lambda: "asr.final" in d.types(), what="asr.final")
        await self.fake.q.put({"type": "response.output_audio.delta", "delta": DELTA})
        await d.wait(lambda: "turn.completed" in d.types(), what="pipeline turn.completed")
        self.assertEqual(FakeChat.calls, 1)
        self.assertEqual(self.fake.spoken, [BRAIN_REPLY])
        self.assertGreaterEqual(self.fake.interrupts, 1)
        # back to companion: persona restored, native again
        await d.send(type="mode.set", session_id=d.sid, mode="companion")
        await d.wait(lambda: len(self.fake.updates) >= 2, what="session.update to e2e")
        self.assertIn("日常陪伴助手", self.fake.updates[-1])
        before = d.types().count("turn.completed")
        calls = FakeChat.calls
        await self.fake.say("你好呀")
        await self.fake.native_reply(2)
        await d.wait(lambda: d.types().count("turn.completed") > before, what="native turn.completed")
        self.assertEqual(FakeChat.calls, calls)
        await self.close()

    async def test_spoken_command_switches_and_updates(self):
        d = await self.open()
        await self.fake.say("切到hermes")
        await d.wait(lambda: "mode.updated" in d.types(), what="mode.updated")
        await self.fake.q.put({"type": "response.output_audio.delta", "delta": DELTA})  # native answer to cancel
        await d.wait(lambda: len(self.fake.updates) >= 1, what="update after spoken switch")
        self.assertIn("语音输入输出层", self.fake.updates[-1])
        await self.close()

    async def call(self, *calls):
        await self.fake.q.put({"type": "response.function_call_arguments.done", "items": [
            {"call_id": cid, "name": name, "arguments": json.dumps(args)} for cid, name, args in calls]})

    async def test_tools_declared_and_cleared_on_switch(self):
        d = await self.open()
        names = [t["name"] for t in self.fake.start_tools]
        self.assertEqual(names, ["delegate_to_hermes", "delegate_to_feiyu", "get_time", "get_weather"])
        self.assertIn("delegate_to_hermes", self.fake.start_instructions)
        await d.send(type="mode.set", session_id=d.sid, mode="hermes")
        await d.wait(lambda: self.fake.update_tools, what="update")
        self.assertEqual(self.fake.update_tools[-1], [])
        await d.send(type="mode.set", session_id=d.sid, mode="companion")
        await d.wait(lambda: len(self.fake.update_tools) >= 2, what="update2")
        self.assertEqual(len(self.fake.update_tools[-1]), 4)
        await self.close()

    async def test_tool_calls_roundtrip(self):
        d = await self.open()
        await self.fake.say("帮我查一下私密的东西")
        await self.fake.q.put({"type": "response.output_text.delta", "delta": "好，我让Hermes去办，稍等"})
        await self.fake.q.put({"type": "response.output_audio.delta", "delta": DELTA})
        await self.call(("c1", "delegate_to_hermes", {"task": "调研一下ABC"}), ("c2", "get_time", {}),
                        ("c3", "nope", {}))
        await self.fake.q.put({"type": "response.done"})
        await d.wait(lambda: self.fake.tool_outputs, what="tool outputs")
        out = dict(self.fake.tool_outputs[0])
        self.assertEqual(set(out), {"c1", "c2", "c3"})
        self.assertEqual(json.loads(out["c1"])["result"], BRAIN_REPLY)
        self.assertTrue(json.loads(out["c2"])["ok"])
        self.assertFalse(json.loads(out["c3"])["ok"])
        self.assertEqual(FakeChat.calls, 1)
        # turn stayed open; the follow-up reply completes in the same turn
        self.assertNotIn("turn.completed", d.types())
        await self.fake.native_reply(2, text="Hermes说结果是这样")
        await d.wait(lambda: "turn.completed" in d.types(), what="turn.completed")
        self.assertEqual(len({m.get("turn_id") for m in d.msgs if m["type"] in ("tts.start", "turn.completed")}), 1)
        await self.close()
        text = "\n".join(self.records)
        self.assertRegex(text, r"ev=tool .*name=delegate_to_hermes ok=1")
        self.assertRegex(text, r"ev=tool .*name=get_time ok=1")
        self.assertRegex(text, r"ev=tool .*name=unknown ok=0")
        for leak in (BRAIN_REPLY, "调研一下ABC", "私密", "Hermes说结果"):
            self.assertNotIn(leak, text)

    async def test_tool_timeout_is_graceful(self):
        from c152_bridge import tools
        class Slow:
            async def stream(self, h, m, i):
                await asyncio.sleep(30); yield "x"
        tools._timeout, saved = (lambda: 0.3), tools._timeout
        try:
            ok, text = await tools.ToolRunner({"hermes": Slow()}).run("delegate_to_hermes", {"task": "t"})
            self.assertFalse(ok); self.assertEqual(json.loads(text)["error"], "timeout")
            ok, text = await tools.ToolRunner({}).run("delegate_to_feiyu", {"task": "t"})
            self.assertFalse(ok); self.assertEqual(json.loads(text)["error"], "brain_unavailable")
        finally:
            tools._timeout = saved

    async def test_tool_ignored_outside_companion(self):
        d = await self.open()
        await d.send(type="mode.set", session_id=d.sid, mode="hermes")
        await d.wait(lambda: self.fake.updates, what="update")
        await self.call(("c9", "get_time", {}))
        await asyncio.sleep(0.3)
        self.assertEqual(self.fake.tool_outputs, [])
        await self.close()

    def test_instructions(self):
        e = build_instructions("companion", True, [{"role": "user", "content": "我叫小明"}, {"role": "assistant", "content": "你好小明"}])
        self.assertIn("不超过六十个字", e)
        self.assertIn("小明", e)
        p = build_instructions("hermes", False)
        self.assertIn("不要自行回答", p)


if __name__ == "__main__":
    unittest.main()
