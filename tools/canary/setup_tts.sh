#!/usr/bin/env bash
# Stage the Send Assist (TTS) runtimes for tts_server.py.
#
# Two Python environments, because the two engines pin incompatible torch
# stacks:
#   ~/.local/share/aethersdr/tts-qwen-runtime        Qwen3-TTS (primary)
#   ~/.local/share/aethersdr/tts-chatterbox-runtime  Chatterbox Turbo (fallback)
# The server itself (Flask + the voice library) runs from the Qwen runtime and
# talks to each engine through a worker subprocess in the engine's own venv.
#
# Model weights land in $HF_HOME (shared with the Nemotron canary).
set -euo pipefail

share_dir="${HOME}/.local/share/aethersdr"
export HF_HOME="${HOME}/.cache/aethersdr/huggingface"

pick_python() {
    for candidate in "${AETHER_TTS_PYTHON:-}" python3.12 python3.11 python3; do
        [[ -n "${candidate}" ]] || continue
        if command -v "${candidate}" >/dev/null 2>&1; then
            command -v "${candidate}"
            return
        fi
    done
    echo "no python3 found" >&2
    exit 1
}
python_bin="$(pick_python)"
echo "Using ${python_bin} ($("${python_bin}" --version))"

make_venv() {
    local dir="$1"
    if [[ ! -x "${dir}/bin/python" ]]; then
        "${python_bin}" -m venv "${dir}"
    fi
    "${dir}/bin/pip" install --upgrade pip wheel
}

# ---- Qwen3-TTS runtime (also hosts the Flask server) --------------------
qwen_dir="${share_dir}/tts-qwen-runtime"
make_venv "${qwen_dir}"
"${qwen_dir}/bin/pip" install \
    --extra-index-url https://download.pytorch.org/whl/cu128 \
    'torch==2.11.0+cu128' 'torchaudio==2.11.0+cu128'
"${qwen_dir}/bin/pip" install 'qwen-tts==0.1.1' 'faster-qwen3-tts==0.3.2' 'transformers==4.57.3' 'Flask==3.1.3' 'soundfile==0.14.0' \
    'numpy' 'huggingface_hub'

# ---- Chatterbox runtime --------------------------------------------------
cb_dir="${share_dir}/tts-chatterbox-runtime"
make_venv "${cb_dir}"
"${cb_dir}/bin/pip" install chatterbox-tts 'soundfile==0.14.0'

# ---- Weights -------------------------------------------------------------
"${qwen_dir}/bin/python" - <<'PY'
from huggingface_hub import snapshot_download
for repo in (
    "Qwen/Qwen3-TTS-12Hz-1.7B-CustomVoice",
    "Qwen/Qwen3-TTS-12Hz-1.7B-VoiceDesign",
    "Qwen/Qwen3-TTS-12Hz-1.7B-Base",
):
    print(f"Downloading {repo}...", flush=True)
    snapshot_download(repo)
PY
"${cb_dir}/bin/python" - <<'PY'
from huggingface_hub import snapshot_download
print("Downloading ResembleAI/chatterbox-turbo...", flush=True)
snapshot_download("ResembleAI/chatterbox-turbo")
PY

mkdir -p "${share_dir}/tts-voices"
echo "Send Assist TTS runtimes are ready under ${share_dir}."
