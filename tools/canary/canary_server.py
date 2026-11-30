#!/usr/bin/env python3
"""Local, loopback-only NVIDIA Canary service for Aether Copy Assist."""

from __future__ import annotations

import io
import os
import threading

import numpy as np
import soundfile as sf
import torch
from flask import Flask, jsonify, request
from transformers import (
    AutoModelForSpeechSeq2Seq,
    AutoProcessor,
    WhisperForConditionalGeneration,
    WhisperProcessor,
)

from ham_context import HamTranscriptContext


MODEL_ID = os.environ.get("AETHER_CANARY_MODEL", "nvidia/canary-1b-v2")
PORT = int(os.environ.get("AETHER_CANARY_PORT", "17863"))
SUPPORTED_LANGUAGES = {
    "bg", "cs", "da", "de", "el", "en", "es", "et", "fi", "fr", "hr", "hu",
    "it", "lt", "lv", "mt", "nl", "pl", "pt", "ro", "ru", "sk", "sl", "sv", "uk",
}

app = Flask(__name__)
inference_lock = threading.Lock()
processor = None
model = None
device = None
language_processor = None
language_model = None
ham_context = HamTranscriptContext()


def load_model() -> None:
    global processor, model, device
    if not torch.cuda.is_available():
        raise RuntimeError("CUDA is unavailable; Canary requires an NVIDIA GPU in this build")
    device = torch.device("cuda:0")
    processor = AutoProcessor.from_pretrained(MODEL_ID)
    model = AutoModelForSpeechSeq2Seq.from_pretrained(
        MODEL_ID, dtype=torch.float16
    ).to(device).eval()


def prompt_for(source_language: str, target_language: str) -> str:
    messages = [{
        "role": "user",
        "content": [{
            "type": "text",
            "source_language": source_language,
            "target_language": target_language,
            "punctuation": True,
        }],
    }]
    return processor.apply_chat_template(messages, tokenize=False)


def detect_language(audio: np.ndarray, sample_rate: int) -> str:
    global language_processor, language_model
    if language_model is None:
        language_processor = WhisperProcessor.from_pretrained("openai/whisper-tiny")
        language_model = WhisperForConditionalGeneration.from_pretrained(
            "openai/whisper-tiny", dtype=torch.float16
        ).to(device).eval()
    features = language_processor(
        audio, sampling_rate=sample_rate, return_tensors="pt"
    ).input_features.to(device=device, dtype=torch.float16)
    token_id = language_model.detect_language(features)[0].item()
    token = language_processor.tokenizer.convert_ids_to_tokens(token_id)
    return token.removeprefix("<|").removesuffix("|>")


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

    source = request.form.get("language", "auto").strip().lower() or "auto"
    task = request.form.get("task", "transcribe").strip().lower()
    audio, sample_rate = sf.read(io.BytesIO(upload.read()), dtype="float32", always_2d=False)
    if audio.ndim > 1:
        audio = np.mean(audio, axis=1)
    if sample_rate != 16000:
        return jsonify({"error": f"expected 16000 Hz WAV, received {sample_rate} Hz"}), 400

    with inference_lock, torch.inference_mode():
        if source == "auto":
            source = detect_language(audio, sample_rate)
        target = request.form.get("target_language", "en" if task == "translate" else source)
        target = target.strip().lower() or source
        if source not in SUPPORTED_LANGUAGES or target not in SUPPORTED_LANGUAGES:
            return jsonify({"error": f"unsupported Canary language pair: {source}->{target}"}), 400
        # Canary v2 translates only English<->X. Reject an ambiguous request
        # rather than silently returning text in the wrong language.
        if source != target and source != "en" and target != "en":
            return jsonify({"error": "Canary translation requires English as source or target"}), 400
        inputs = processor(
            audio=audio,
            text=prompt_for(source, target),
            sampling_rate=sample_rate,
            return_tensors="pt",
        ).to(device)
        inputs["input_features"] = inputs["input_features"].to(torch.float16)
        generated = model.generate(
            **inputs,
            max_new_tokens=256,
            num_beams=1,
            return_dict_in_generate=True,
            output_scores=True,
        )
        candidates = [text.strip() for text in processor.batch_decode(
            generated.sequences, skip_special_tokens=True
        )]
        transition_scores = model.compute_transition_scores(
            generated.sequences, generated.scores, normalize_logits=True
        )
        scores = [float(transition_scores[0].mean().detach().cpu())]
        text, raw_selected = ham_context.choose(candidates, scores)
    app.logger.info("Canary candidates=%r scores=%r selected=%r", candidates, scores, text)
    return jsonify({
        "text": text,
        "raw_text": raw_selected,
        "language": source,
        "target_language": target,
    })


if __name__ == "__main__":
    load_model()
    app.run(host="127.0.0.1", port=PORT, threaded=False)
