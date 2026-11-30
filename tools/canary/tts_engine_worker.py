#!/usr/bin/env python3
"""Engine worker for the Send Assist TTS server.

One process per engine, launched by tts_server.py inside that engine's own
virtualenv (the Qwen3-TTS and Chatterbox stacks pin incompatible torch
versions). Protocol: one JSON object per line on stdin, one JSON object per
line on stdout. Audio comes back as base64 float32 little-endian mono PCM plus
its sample rate; the server resamples nothing and the client resamples to 48 k.

Requests:
  {"id": 1, "op": "ping"}
  {"id": 2, "op": "speak", "text": "...", "language": "English",
   "mode": "custom" | "design" | "clone",
   "speaker": "Ryan", "instruct": "...",
   "ref_audio": "/path.wav", "ref_text": "..."}
Replies (speak emits PCM records followed by done; ping emits one reply):
  {"id": 1, "ok": true}
  {"id": 2, "ok": true, "sr": 24000, "pcm_b64": "..."}
  {"id": 2, "ok": true, "done": true}
  {"id": 2, "ok": false, "error": "..."}
"""

from __future__ import annotations

import base64
import contextlib
import gc
import json
import os
import sys
import traceback
import time

import numpy as np

ENGINE = os.environ.get("AETHER_TTS_ENGINE", "qwen")
HF_HOME = os.environ.setdefault(
    "HF_HOME", os.path.expanduser("~/.cache/aethersdr/huggingface")
)

QWEN_MODELS = {
    "custom": os.environ.get("AETHER_TTS_QWEN_CUSTOM", "Qwen/Qwen3-TTS-12Hz-1.7B-CustomVoice"),
    "design": os.environ.get("AETHER_TTS_QWEN_DESIGN", "Qwen/Qwen3-TTS-12Hz-1.7B-VoiceDesign"),
    "clone": os.environ.get("AETHER_TTS_QWEN_BASE", "Qwen/Qwen3-TTS-12Hz-1.7B-Base"),
}


def log(msg: str) -> None:
    print(f"[tts-worker {ENGINE}] {msg}", file=sys.stderr, flush=True)


class QwenEngine:
    def __init__(self) -> None:
        import torch
        from faster_qwen3_tts import FasterQwen3TTS

        self._torch = torch
        self._cls = FasterQwen3TTS
        self._models: dict[str, object] = {}
        self._attn = os.environ.get("AETHER_TTS_ATTN", "sdpa")

    def _model(self, mode: str):
        m = self._models.get(mode)
        if m is None:
            # Static CUDA caches are sizable; retain only the active model so
            # switching to design/clone cannot accumulate three graph pools.
            self._models.clear()
            gc.collect()
            self._torch.cuda.empty_cache()
            repo = QWEN_MODELS[mode]
            log(f"loading {repo}")
            kwargs = dict(device="cuda:0", dtype=self._torch.bfloat16)
            if self._attn:
                kwargs["attn_implementation"] = self._attn
            try:
                m = self._cls.from_pretrained(repo, **kwargs)
            except Exception as e:  # attention backend unavailable: fall back
                log(f"from_pretrained with attn={self._attn} failed ({e}); retrying default")
                kwargs.pop("attn_implementation", None)
                m = self._cls.from_pretrained(repo, **kwargs)
            self._models[mode] = m
            log(f"loaded {repo}")
        return m

    def stream(self, req: dict):
        mode = req.get("mode", "custom")
        kwargs = dict(text=req["text"], language=req.get("language") or "English",
                      chunk_size=8, max_new_tokens=2048)
        model = self._model(mode)
        if mode == "custom":
            chunks = model.generate_custom_voice_streaming(
                **kwargs, speaker=req.get("speaker") or "Ryan", instruct=req.get("instruct") or "")
        elif mode == "design":
            chunks = model.generate_voice_design_streaming(**kwargs, instruct=req.get("instruct") or "")
        elif mode == "clone":
            chunks = model.generate_voice_clone_streaming(
                **kwargs, ref_audio=req["ref_audio"], ref_text=req.get("ref_text") or None,
                xvec_only=not bool(req.get("ref_text")))
        else:
            raise ValueError(f"unknown mode {mode!r}")
        for wav, sr, _ in chunks:
            yield np.asarray(wav, dtype=np.float32).reshape(-1), int(sr)

    def warmup(self):
        # Pay graph capture and codec initialization before advertising ready.
        for _ in self.stream({"text": "Ready.", "mode": "custom", "speaker": "Ryan"}):
            pass


class ChatterboxEngine:
    def __init__(self) -> None:
        from chatterbox.tts_turbo import ChatterboxTurboTTS

        log("loading ResembleAI/chatterbox-turbo")
        self._model = ChatterboxTurboTTS.from_pretrained(device="cuda")
        log("loaded chatterbox-turbo")

    def stream(self, req: dict):
        ref = req.get("ref_audio")
        if not ref:
            raise ValueError("chatterbox needs a reference clip (mode=clone)")
        wav = self._model.generate(req["text"], audio_prompt_path=ref)
        wav = wav.detach().cpu().numpy() if hasattr(wav, "detach") else np.asarray(wav)
        wav = np.asarray(wav, dtype=np.float32).reshape(-1)
        yield wav, int(self._model.sr)


def main() -> int:
    # Dependencies print banners during import and inference. stdout is the
    # JSON protocol, so keep every library message on stderr.
    with contextlib.redirect_stdout(sys.stderr):
        engine = QwenEngine() if ENGINE == "qwen" else ChatterboxEngine()
        if ENGINE == "qwen":
            engine.warmup()
    log("ready")
    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        try:
            req = json.loads(line)
        except json.JSONDecodeError as e:
            print(json.dumps({"id": None, "ok": False, "error": f"bad json: {e}"}), flush=True)
            continue
        rid = req.get("id")
        op = req.get("op")
        try:
            if op == "ping":
                print(json.dumps({"id": rid, "ok": True}), flush=True)
            elif op == "speak":
                started = time.monotonic()
                first = True
                # redirect_stdout must not cover protocol writes.
                chunks = iter(engine.stream(req))
                while True:
                    with contextlib.redirect_stdout(sys.stderr):
                        chunk = next(chunks, None)
                    if chunk is None:
                        break
                    wav, sr = chunk
                    if not wav.size:
                        continue
                    if not np.isfinite(wav).all():
                        raise ValueError("non-finite speech samples")
                    wav = np.clip(wav, -1.0, 1.0)
                    if first:
                        log(f"first audio {time.monotonic() - started:.3f}s")
                        first = False
                    # Chatterbox returns a full clip; keep protocol records
                    # bounded even for that non-streaming engine.
                    for offset in range(0, wav.size, sr):
                        pcm = wav[offset:offset + sr].astype("<f4").tobytes()
                        print(json.dumps({"id": rid, "ok": True, "sr": sr,
                            "pcm_b64": base64.b64encode(pcm).decode("ascii")}), flush=True)
                print(json.dumps({"id": rid, "ok": True, "done": True}), flush=True)
                log(f"complete {time.monotonic() - started:.3f}s")
            elif op == "quit":
                return 0
            else:
                print(json.dumps({"id": rid, "ok": False, "error": f"unknown op {op!r}"}), flush=True)
        except Exception as e:
            log(traceback.format_exc())
            print(json.dumps({"id": rid, "ok": False, "error": str(e)}), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
