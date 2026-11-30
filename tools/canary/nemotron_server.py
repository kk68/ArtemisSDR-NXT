#!/usr/bin/env python3
"""Loopback-only NVIDIA Nemotron 3.5 ASR service for Aether Copy Assist."""

from __future__ import annotations

import io
import os
import threading

import numpy as np
import soundfile as sf
import torch
from flask import Flask, jsonify, request
from transformers import AutoModel, AutoProcessor

from ham_context import HamTranscriptContext


MODEL_ID = os.environ.get(
    "AETHER_NEMOTRON_MODEL", "nvidia/nemotron-3.5-asr-streaming-0.6b"
)
PORT = int(os.environ.get("AETHER_NEMOTRON_PORT", "17864"))

app = Flask(__name__)
inference_lock = threading.Lock()
processor = None
model = None
device = None
ham_context = HamTranscriptContext()


def load_model() -> None:
    global processor, model, device
    if not torch.cuda.is_available():
        raise RuntimeError("CUDA is unavailable; Nemotron requires an NVIDIA GPU")
    device = torch.device("cuda:0")
    processor = AutoProcessor.from_pretrained(MODEL_ID)
    model = AutoModel.from_pretrained(MODEL_ID, dtype=torch.float16).to(device).eval()


@app.get("/health")
def health():
    return jsonify({
        "status": "ready" if model is not None else "loading",
        "model": MODEL_ID,
        "cuda": torch.cuda.is_available(),
        "device": torch.cuda.get_device_name(0) if torch.cuda.is_available() else None,
    })


@app.post("/v1/audio/transcriptions")
def transcribe():
    upload = request.files.get("file")
    if upload is None:
        return jsonify({"error": "missing multipart field 'file'"}), 400

    language = request.form.get("language", "auto").strip().lower() or "auto"
    audio, sample_rate = sf.read(
        io.BytesIO(upload.read()), dtype="float32", always_2d=False
    )
    if audio.ndim > 1:
        audio = np.mean(audio, axis=1)
    if sample_rate != 16000:
        return jsonify({"error": f"expected 16000 Hz WAV, received {sample_rate} Hz"}), 400

    with inference_lock, torch.inference_mode():
        inputs = processor(
            audio=audio,
            sampling_rate=sample_rate,
            language=language,
            return_tensors="pt",
        )
        inputs = {
            key: value.to(device) if hasattr(value, "to") else value
            for key, value in inputs.items()
        }
        inputs["input_features"] = inputs["input_features"].to(torch.float16)
        generated = model.generate(**inputs, max_new_tokens=256)
        candidates = [
            text.strip()
            for text in processor.batch_decode(
                generated.sequences, skip_special_tokens=True
            )
        ]
        text, raw_selected = ham_context.choose(candidates, [0.0] * len(candidates))

    app.logger.info("Nemotron candidates=%r selected=%r", candidates, text)
    return jsonify({
        "text": text,
        "raw_text": raw_selected,
        "language": language,
    })


if __name__ == "__main__":
    load_model()
    app.run(host="127.0.0.1", port=PORT, threaded=False)
