#!/usr/bin/env bash
set -euo pipefail

runtime_dir="${HOME}/.local/share/aethersdr/canary-runtime"
python_bin="${AETHER_NEMOTRON_PYTHON:-/usr/bin/python3}"
export HF_HOME="${HOME}/.cache/aethersdr/huggingface"

if [[ ! -x "${runtime_dir}/bin/python" ]]; then
    "${python_bin}" -m venv "${runtime_dir}"
fi

"${runtime_dir}/bin/pip" install --upgrade pip
"${runtime_dir}/bin/pip" install \
    --extra-index-url https://download.pytorch.org/whl/cu128 \
    'torch==2.11.0+cu128' 'torchaudio==2.11.0+cu128'
"${runtime_dir}/bin/pip" install \
    'git+https://github.com/huggingface/transformers.git@f62dc9bf2c90353b442a56e74391fbb8c689b55e' \
    'accelerate==1.14.0' 'soundfile==0.14.0' 'Flask==3.1.3' 'librosa==0.11.0'

"${runtime_dir}/bin/python" - <<'PY'
from huggingface_hub import snapshot_download

print("Downloading NVIDIA Nemotron 3.5 Streaming 0.6B...", flush=True)
snapshot_download("nvidia/nemotron-3.5-asr-streaming-0.6b")
PY

echo "Nemotron runtime is ready at ${runtime_dir}."
