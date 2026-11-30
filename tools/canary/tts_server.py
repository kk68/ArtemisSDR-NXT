#!/usr/bin/env python3
"""Loopback-only Send Assist speech service for AetherSDR.

OpenAI-compatible surface so the client (RemoteTtsBackend) can also point at
any other /v1/audio/speech server, plus a voice library:

  GET  /health
  GET  /v1/voices                      list voice profiles
  POST /v1/audio/speech                {"input","voice","model","instructions","speed"} -> WAV
  POST /v1/voices/clone                multipart: file, name, [transcript], [engine], [style]
  POST /v1/voices/design               json: name, description, [style], [language]
  POST /v1/voices/<id>/copy            json: name, style   (styled variant of a voice)
  PATCH /v1/voices/<id>                json: name / style / description
  DELETE /v1/voices/<id>
  GET  /v1/voices/<id>/preview         fixed sample sentence, cached -> WAV

Engines run as worker subprocesses (tts_engine_worker.py) in their own venvs;
see setup_tts.sh. Voice profiles are JSON files under $AETHER_TTS_VOICES so
they survive restarts and can be copied between machines.
"""

from __future__ import annotations

import base64
from collections import OrderedDict
import io
import json
import os
import queue
import re
import subprocess
import sys
import threading
import time
import uuid
from pathlib import Path

import numpy as np
import soundfile as sf
from flask import Flask, Response, jsonify, request, stream_with_context

PORT = int(os.environ.get("AETHER_TTS_PORT", "17865"))
SHARE = Path(os.environ.get("AETHER_TTS_SHARE", Path.home() / ".local/share/aethersdr"))
VOICES_DIR = Path(os.environ.get("AETHER_TTS_VOICES", SHARE / "tts-voices"))
PREVIEW_DIR = VOICES_DIR / "previews"
HERE = Path(__file__).resolve().parent
WORKER = HERE / "tts_engine_worker.py"
RUNTIMES = {
    "qwen": Path(os.environ.get("AETHER_TTS_QWEN_PY", SHARE / "tts-qwen-runtime/bin/python")),
    "chatterbox": Path(os.environ.get("AETHER_TTS_CB_PY", SHARE / "tts-chatterbox-runtime/bin/python")),
}
PREVIEW_TEXT = os.environ.get(
    "AETHER_TTS_PREVIEW_TEXT",
    "CQ CQ CQ, this is Kilo Kilo Six Eight calling CQ and standing by.",
)

app = Flask(__name__)
app.config["MAX_CONTENT_LENGTH"] = 50 * 1024 * 1024


@app.before_request
def validate_json():
    if request.is_json:
        body = request.get_json(silent=True)
        if not isinstance(body, dict):
            return jsonify({"error": "expected a JSON object"}), 400
        for key in ("input", "voice", "model", "instructions", "response_format",
                    "name", "description", "style", "language", "transcript"):
            if key in body and (not isinstance(body[key], str) or len(body[key]) > 4000):
                return jsonify({"error": f"invalid {key}"}), 400

# Qwen3-TTS CustomVoice built-in speakers, with the upstream descriptions.
PRESETS = [
    ("Ryan", "Dynamic male voice with strong rhythmic drive", "en"),
    ("Aiden", "Sunny American male voice with a clear midrange", "en"),
    ("Uncle_Fu", "Seasoned male voice with a low, mellow timbre", "en"),
    ("Serena", "Warm, gentle young female voice", "en"),
    ("Vivian", "Bright, slightly edgy young female voice", "en"),
    ("Eric", "Lively Chengdu male voice with a slightly husky brightness", "zh"),
    ("Dylan", "Youthful Beijing male voice with a clear, natural timbre", "zh"),
    ("Ono_Anna", "Playful Japanese female voice with a light, nimble timbre", "ja"),
    ("Sohee", "Warm Korean female voice with rich emotion", "ko"),
]

# Starter designed voices: created once on first run so the picker is never
# empty. They need no reference audio; the operator can delete or edit them.
STARTER_DESIGNS = [
    ("Net Control", "Calm, mature American male radio operator in his fifties. Measured pace, "
                    "clear articulation, warm and authoritative, no hurry."),
    ("Contest Op", "Energetic American male in his thirties, fast crisp delivery, punchy and "
                   "upbeat, like a contest station running a pile-up."),
    ("Old Timer", "Gravelly older man in his seventies, slow Southern US drawl, friendly and "
                  "unhurried, been on the air for fifty years."),
    ("YL Operator", "Confident American woman in her forties, clear midrange, friendly and "
                    "professional, slightly amused."),
    ("Home Counties", "Polite British man, received pronunciation, mid-fifties, precise and "
                      "gently formal."),
    ("Late Night", "Relaxed, low, slightly tired American male voice, quiet ragchew at 2 a.m."),
]


# ---------------------------------------------------------------- workers --
class Worker:
    def __init__(self, engine: str) -> None:
        self.engine = engine
        self.lock = threading.Lock()
        self.proc: subprocess.Popen | None = None
        self.state = "stopped"
        self.error = ""
        self._next_id = 0

    def start(self) -> None:
        with self.lock:
            self._start_locked()

    def _start_locked(self) -> None:
        if self.proc is not None and self.proc.poll() is None:
            return
        py = RUNTIMES[self.engine]
        if not py.exists():
            self.state = "missing"
            self.error = f"runtime not staged: {py} (run setup_tts.sh)"
            return
        env = dict(os.environ, AETHER_TTS_ENGINE=self.engine, PYTHONUNBUFFERED="1")
        env.setdefault("HF_HOME", str(Path.home() / ".cache/aethersdr/huggingface"))
        self.state = "loading"
        self.error = ""
        self.proc = subprocess.Popen(
            [str(py), str(WORKER)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=sys.stderr, env=env, text=True, bufsize=1,
        )
        reply = self._call_locked({"op": "ping"})
        self.state = "ready" if reply.get("ok") else "error"
        if self.state == "error":
            self.error = reply.get("error", "worker failed to start")

    def _call_locked(self, req: dict) -> dict:
        assert self.proc is not None and self.proc.stdin and self.proc.stdout
        self._next_id += 1
        req = dict(req, id=self._next_id)
        try:
            self.proc.stdin.write(json.dumps(req) + "\n")
            self.proc.stdin.flush()
            replies = queue.Queue(maxsize=1)
            stream = self.proc.stdout

            def read_reply():
                try:
                    line = stream.readline(96 * 1024 * 1024)
                    reply = json.loads(line)
                    if not isinstance(reply, dict) or reply.get("id") != req["id"]:
                        raise ValueError("invalid worker reply")
                    replies.put(reply)
                except (ValueError, OSError) as error:
                    replies.put({"ok": False, "error": str(error)})

            threading.Thread(target=read_reply, daemon=True).start()
            try:
                return replies.get(timeout=180)
            except queue.Empty:
                self.proc.kill()
                self.proc.wait(timeout=10)
                self.state = "error"
                self.error = "speech worker timed out"
                return {"ok": False, "error": self.error}
        except (BrokenPipeError, OSError) as e:
            self.state = "error"
            self.error = str(e)
            return {"ok": False, "error": str(e)}

    def stream(self, req: dict):
        with self.lock:
            self._start_locked()
            if self.state != "ready":
                raise RuntimeError(self.error or f"{self.engine} worker not ready")
            self._next_id += 1
            rid = self._next_id
            proc = self.proc
            proc.stdin.write(json.dumps(dict(req, id=rid, op="speak")) + "\n")
            proc.stdin.flush()
            replies = queue.Queue()

            def read_stream():
                total = 0
                try:
                    while True:
                        line = proc.stdout.readline(2 * 1024 * 1024)
                        total += len(line)
                        if total > 64 * 1024 * 1024:
                            raise ValueError("speech stream too large")
                        reply = json.loads(line)
                        if reply.get("id") != rid:
                            raise ValueError("invalid worker stream id")
                        replies.put(reply)
                        if reply.get("done") or not reply.get("ok"):
                            break
                except (ValueError, OSError) as error:
                    proc.kill()  # Cannot reuse a desynchronized protocol.
                    replies.put({"ok": False, "error": str(error)})

            threading.Thread(target=read_stream, daemon=True).start()
            terminal = False
            deadline = time.monotonic() + 180

            def receive():
                try:
                    return replies.get(timeout=max(0, deadline - time.monotonic()))
                except queue.Empty:
                    proc.kill()
                    proc.wait(timeout=10)
                    raise RuntimeError("speech worker timed out")

            try:
                while not terminal:
                    reply = receive()
                    terminal = reply.get("done") or not reply.get("ok")
                    if not reply.get("ok"):
                        raise RuntimeError(reply.get("error", "synthesis failed"))
                    if not terminal:
                        pcm = np.frombuffer(base64.b64decode(reply["pcm_b64"], validate=True), dtype="<f4")
                        yield pcm, int(reply["sr"])
            finally:
                # A disconnected HTTP client must not leave stale replies for
                # the next request. Finish draining while holding the engine lock.
                while not terminal and proc.poll() is None:
                    reply = receive()
                    terminal = reply.get("done") or not reply.get("ok")

    def speak(self, req: dict) -> tuple[np.ndarray, int]:
        chunks = list(self.stream(req))
        if not chunks:
            raise RuntimeError("empty speech")
        return np.concatenate([pcm for pcm, _ in chunks]), chunks[0][1]


WORKERS = {name: Worker(name) for name in RUNTIMES}


# ----------------------------------------------------------------- voices --
def _slug(name: str) -> str:
    s = re.sub(r"[^a-z0-9]+", "-", name.lower()).strip("-")
    return s or uuid.uuid4().hex[:8]


def _profile_path(vid: str) -> Path:
    return VOICES_DIR / f"{vid}.json"


def _load_profiles() -> list[dict]:
    out = []
    for p in sorted(VOICES_DIR.glob("*.json")):
        try:
            out.append(json.loads(p.read_text(encoding="utf-8")))
        except (OSError, json.JSONDecodeError):
            continue
    return out


def _save_profile(prof: dict) -> None:
    VOICES_DIR.mkdir(parents=True, exist_ok=True)
    path = _profile_path(prof["id"])
    tmp = path.with_suffix("." + uuid.uuid4().hex + ".tmp")
    tmp.write_text(json.dumps(prof, indent=2), encoding="utf-8")
    tmp.replace(path)


def _preset_profiles() -> list[dict]:
    return [{
        "id": f"qwen-{name.lower()}", "name": name.replace("_", " "), "engine": "qwen",
        "kind": "preset", "speaker": name, "description": desc, "language": lang,
        "style": "", "builtin": True,
    } for name, desc, lang in PRESETS]


def _all_voices() -> dict[str, dict]:
    voices = {v["id"]: v for v in _preset_profiles()}
    for v in _load_profiles():
        voices[v["id"]] = v
    return voices


def _find_voice(vid: str) -> dict | None:
    return _all_voices().get(vid)


def _seed_starters() -> None:
    marker = VOICES_DIR / ".starters-seeded"
    if marker.exists():
        return
    VOICES_DIR.mkdir(parents=True, exist_ok=True)
    for name, desc in STARTER_DESIGNS:
        vid = "design-" + _slug(name)
        if not _profile_path(vid).exists():
            _save_profile({
                "id": vid, "name": name, "engine": "qwen", "kind": "designed",
                "description": desc, "language": "English", "style": "", "builtin": False,
                "created": time.time(),
            })
    marker.write_text("ok")


LANGUAGE_NAMES = {
    "en": "English", "zh": "Chinese", "ja": "Japanese", "ko": "Korean", "de": "German",
    "fr": "French", "ru": "Russian", "pt": "Portuguese", "es": "Spanish", "it": "Italian",
}


def _language(v: dict) -> str:
    lang = v.get("language") or "English"
    return LANGUAGE_NAMES.get(lang.lower(), lang)


def _style_text(voice: dict, instructions: str, speed: float) -> str:
    parts = [p for p in (voice.get("style", ""), instructions) if p]
    if speed >= 1.15:
        parts.append("Speak noticeably faster than normal.")
    elif speed <= 0.85:
        parts.append("Speak slowly and deliberately.")
    return " ".join(parts).strip()


def _synthesis_request(voice: dict, text: str, instructions: str = "", speed: float = 1.0,
                engine_override: str = "") -> tuple[np.ndarray, int]:
    engine = engine_override or voice.get("engine", "qwen")
    kind = voice.get("kind", "preset")
    req = {"text": text, "language": _language(voice)}
    if engine == "chatterbox":
        if kind != "cloned":
            raise RuntimeError("chatterbox only speaks cloned voices")
        req.update(mode="clone", ref_audio=voice["ref_audio"])
    elif kind == "preset":
        req.update(mode="custom", speaker=voice["speaker"],
                   instruct=_style_text(voice, instructions, speed))
    elif kind == "designed":
        desc = voice.get("description", "")
        style = _style_text(voice, instructions, speed)
        req.update(mode="design", instruct=(desc + (" " + style if style else "")).strip())
    elif kind == "cloned":
        req.update(mode="clone", ref_audio=voice["ref_audio"],
                   ref_text=voice.get("transcript", ""))
    else:
        raise RuntimeError(f"unknown voice kind {kind!r}")
    return engine, req


# Bounded in-memory cache: never persist operator text; changing voice profile,
# reference, style, speed or engine produces a different key.
SPEECH_CACHE = OrderedDict()
CACHE_LOCK = threading.Lock()
CACHE_LIMIT = 32 * 1024 * 1024


def _speech_chunks(voice, text, instructions="", speed=1.0, engine_override=""):
    engine, req = _synthesis_request(voice, text, instructions, speed, engine_override)
    reference = voice.get("ref_audio")
    stamp = Path(reference).stat().st_mtime_ns if reference else 0
    key = json.dumps([engine, voice, req, stamp], sort_keys=True)
    with CACHE_LOCK:
        cached = SPEECH_CACHE.get(key)
        if cached is not None:
            SPEECH_CACHE.move_to_end(key)
    if cached is not None:
        yield from cached
        return
    chunks = []
    size = 0
    for pcm, sr in WORKERS[engine].stream(req):
        if sr < 8000 or sr > 192000 or not np.isfinite(pcm).all():
            raise RuntimeError("invalid speech audio")
        size += pcm.nbytes
        if size > 48 * 1024 * 1024:
            raise RuntimeError("speech audio too large")
        chunks.append((pcm, sr))
        yield pcm, sr
    if chunks and size <= CACHE_LIMIT:
        with CACHE_LOCK:
            SPEECH_CACHE[key] = chunks
            while sum(p.nbytes for c in SPEECH_CACHE.values() for p, _ in c) > CACHE_LIMIT:
                SPEECH_CACHE.popitem(last=False)


def _synthesize(voice, text, instructions="", speed=1.0, engine_override=""):
    chunks = list(_speech_chunks(voice, text, instructions, speed, engine_override))
    if not chunks:
        raise RuntimeError("empty speech")
    return np.concatenate([p for p, _ in chunks]), chunks[0][1]


def _wav_bytes(pcm: np.ndarray, sr: int) -> bytes:
    buf = io.BytesIO()
    sf.write(buf, pcm, sr, format="WAV", subtype="PCM_16")
    return buf.getvalue()


def _wav_response(data: bytes) -> Response:
    return Response(data, mimetype="audio/wav")


# ----------------------------------------------------------------- routes --
@app.get("/health")
def health():
    return jsonify({
        "status": "ready",
        "engines": {name: {"state": w.state, "error": w.error} for name, w in WORKERS.items()},
        "voices": len(_all_voices()),
    })


@app.get("/v1/voices")
def list_voices():
    voices = list(_all_voices().values())
    order = {"cloned": 0, "designed": 1, "preset": 2}
    voices.sort(key=lambda v: (order.get(v.get("kind"), 9), v.get("name", "").lower()))
    public = [{k: v.get(k) for k in ("id", "name", "engine", "kind", "description",
                                     "language", "style", "builtin", "speaker")}
              for v in voices]
    return jsonify({"voices": public})


@app.post("/v1/audio/speech")
def speech():
    body = request.get_json(silent=True) or {}
    text = (body.get("input") or "").strip()
    if not text:
        return jsonify({"error": "missing 'input'"}), 400
    if len(text) > 4000:
        return jsonify({"error": "input longer than 4000 characters"}), 413
    vid = body.get("voice") or "qwen-ryan"
    voice = _find_voice(vid)
    if voice is None:
        return jsonify({"error": f"unknown voice {vid!r}"}), 404
    model = (body.get("model") or "").strip().lower()
    engine_override = model if model in RUNTIMES else ""
    try:
        speed = float(body.get("speed", 1.0))
    except (TypeError, ValueError):
        speed = 1.0
    if "application/x-ndjson" in request.headers.get("Accept", ""):
        instructions = body.get("instructions") or ""

        @stream_with_context
        def generate():
            try:
                for pcm, sr in _speech_chunks(voice, text, instructions, speed, engine_override):
                    yield json.dumps({"sr": sr, "pcm_b64": base64.b64encode(
                        np.clip(pcm, -1, 1).astype("<f4").tobytes()).decode("ascii")}) + "\n"
                yield '{"done":true}\n'
            except (RuntimeError, ValueError, OSError) as error:
                yield json.dumps({"error": str(error)}) + "\n"
        return Response(generate(), mimetype="application/x-ndjson", headers={"X-Accel-Buffering": "no"})
    t0 = time.time()
    try:
        pcm, sr = _synthesize(voice, text, body.get("instructions") or "", speed, engine_override)
    except RuntimeError as e:
        return jsonify({"error": str(e)}), 503
    app.logger.info("speech voice=%s chars=%d audio=%.2fs took=%.2fs",
                    vid, len(text), len(pcm) / sr, time.time() - t0)
    fmt = (body.get("response_format") or "wav").lower()
    if fmt == "pcm":
        resp = Response((np.clip(pcm, -1, 1) * 32767).astype("<i2").tobytes(),
                        mimetype="audio/pcm")
        resp.headers["X-Sample-Rate"] = str(sr)
        return resp
    return _wav_response(_wav_bytes(pcm, sr))


@app.post("/v1/voices/clone")
def clone_voice():
    upload = request.files.get("file")
    name = (request.form.get("name") or "").strip()
    if upload is None or not name:
        return jsonify({"error": "need multipart 'file' and 'name'"}), 400
    engine = (request.form.get("engine") or "qwen").lower()
    if engine not in RUNTIMES:
        return jsonify({"error": f"unknown engine {engine!r}"}), 400
    try:
        with sf.SoundFile(io.BytesIO(upload.read())) as reference:
            sr = reference.samplerate
            if not 8000 <= sr <= 192000 or reference.channels not in (1, 2):
                return jsonify({"error": "unsupported reference audio layout"}), 400
            audio = reference.read(sr * 30, dtype="float32", always_2d=False)
    except (RuntimeError, ValueError) as e:
        return jsonify({"error": f"could not decode audio: {e}"}), 400
    if audio.ndim > 1:
        audio = np.mean(audio, axis=1)
    if len(audio) < sr * 2:
        return jsonify({"error": "reference clip must be at least 2 seconds"}), 400
    vid = "clone-" + _slug(name)[:80] + "-" + uuid.uuid4().hex[:12]
    VOICES_DIR.mkdir(parents=True, exist_ok=True)
    ref_path = VOICES_DIR / f"{vid}.wav"
    sf.write(ref_path, audio[: sr * 30], sr, subtype="PCM_16")
    prof = {
        "id": vid, "name": name, "engine": engine, "kind": "cloned",
        "description": (request.form.get("description") or f"Cloned from {upload.filename}").strip(),
        "language": request.form.get("language") or "English",
        "style": (request.form.get("style") or "").strip(),
        "transcript": (request.form.get("transcript") or "").strip(),
        "ref_audio": str(ref_path), "builtin": False, "created": time.time(),
    }
    _save_profile(prof)
    return jsonify({"voice": prof}), 201


@app.post("/v1/voices/design")
def design_voice():
    body = request.get_json(silent=True) or {}
    name = (body.get("name") or "").strip()
    desc = (body.get("description") or "").strip()
    if not name or not desc:
        return jsonify({"error": "need 'name' and 'description'"}), 400
    vid = "design-" + _slug(name)[:80] + "-" + uuid.uuid4().hex[:12]
    prof = {
        "id": vid, "name": name, "engine": "qwen", "kind": "designed", "description": desc,
        "language": body.get("language") or "English", "style": (body.get("style") or "").strip(),
        "builtin": False, "created": time.time(),
    }
    _save_profile(prof)
    return jsonify({"voice": prof}), 201


@app.patch("/v1/voices/<vid>")
def edit_voice(vid: str):
    voice = _find_voice(vid)
    if voice is None:
        return jsonify({"error": "unknown voice"}), 404
    if voice.get("builtin"):
        return jsonify({"error": "built-in voice; create a styled copy instead"}), 400
    body = request.get_json(silent=True) or {}
    for key in ("name", "style", "description", "transcript", "language"):
        if key in body:
            voice[key] = str(body[key]).strip()
    _save_profile(voice)
    _drop_preview(vid)
    return jsonify({"voice": voice})


@app.post("/v1/voices/<vid>/copy")
def copy_voice(vid: str):
    """Styled variant: same identity, different name/style prompt."""
    voice = _find_voice(vid)
    if voice is None:
        return jsonify({"error": "unknown voice"}), 404
    body = request.get_json(silent=True) or {}
    name = (body.get("name") or f"{voice['name']} (styled)").strip()
    new = dict(voice, id=("style-" + _slug(name)[:80] + "-" + uuid.uuid4().hex[:12]), name=name,
               style=(body.get("style") or voice.get("style", "")).strip(),
               builtin=False, created=time.time())
    _save_profile(new)
    return jsonify({"voice": new}), 201


@app.delete("/v1/voices/<vid>")
def delete_voice(vid: str):
    voice = _find_voice(vid)
    if voice is None:
        return jsonify({"error": "unknown voice"}), 404
    if voice.get("builtin"):
        return jsonify({"error": "cannot delete a built-in voice"}), 400
    _profile_path(vid).unlink(missing_ok=True)
    ref = voice.get("ref_audio")
    if ref and Path(ref).parent == VOICES_DIR and not any(
            v.get("ref_audio") == ref for v in _load_profiles()):
        Path(ref).unlink(missing_ok=True)
    _drop_preview(vid)
    return jsonify({"deleted": vid})


def _drop_preview(vid: str) -> None:
    (PREVIEW_DIR / f"{vid}.wav").unlink(missing_ok=True)


@app.get("/v1/voices/<vid>/preview")
def preview_voice(vid: str):
    voice = _find_voice(vid)
    if voice is None:
        return jsonify({"error": "unknown voice"}), 404
    PREVIEW_DIR.mkdir(parents=True, exist_ok=True)
    cached = PREVIEW_DIR / f"{vid}.wav"
    if cached.exists():
        return _wav_response(cached.read_bytes())
    try:
        pcm, sr = _synthesize(voice, PREVIEW_TEXT)
    except RuntimeError as e:
        return jsonify({"error": str(e)}), 503
    data = _wav_bytes(pcm, sr)
    temporary = cached.with_suffix("." + uuid.uuid4().hex + ".tmp")
    temporary.write_bytes(data)
    temporary.replace(cached)
    return _wav_response(data)


def main() -> None:
    _seed_starters()
    # Warm the primary engine so the first over does not wait for a model load.
    if os.environ.get("AETHER_TTS_WARM", "1") == "1":
        threading.Thread(target=WORKERS["qwen"].start, daemon=True).start()
    app.run(host="127.0.0.1", port=PORT, threaded=True)


if __name__ == "__main__":
    main()
