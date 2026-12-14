#!/usr/bin/env python3
"""RVC voice-conversion microservice.

POST /convert   body = WAV bytes (any rate, from Piper)  ->  WAV bytes (your model's voice, OUT_SR Hz, 16-bit mono)
GET  /health    -> {"ok": bool, "loaded": bool, "error": str|None, ...}

Runs in its OWN venv (see requirements.txt) so RVC's PyTorch pins don't clash
with Whisper/Piper in the main server. Settings come from rvc/.env.
"""
import io
import math
import os
import tempfile
import threading
import wave

# Must be set BEFORE numpy/torch/faiss import. Each BLAS/OpenMP thread gets its own buffer, and
# torch + faiss + numpy each bundle a copy of the runtime, which on many-core CPUs can fail with
# "OpenBLAS: malloc failed" even with plenty of free RAM. Inference is GPU-bound; few threads are enough.
for _v in ("OPENBLAS_NUM_THREADS", "OMP_NUM_THREADS", "MKL_NUM_THREADS"):
    os.environ.setdefault(_v, "4")
os.environ.setdefault("KMP_DUPLICATE_LIB_OK", "TRUE")

from dotenv import load_dotenv

HERE = os.path.dirname(os.path.abspath(__file__))
load_dotenv(os.path.join(HERE, ".env"))

import numpy as np
from flask import Flask, Response, jsonify, request
from scipy.signal import resample_poly

MODEL_PATH = os.environ.get("RVC_MODEL_PATH", os.path.join(HERE, "model.pth"))
INDEX_PATH = os.environ.get("RVC_INDEX_PATH", os.path.join(HERE, "model.index"))
F0_METHOD = os.environ.get("RVC_F0_METHOD", "rmvpe")
PITCH_SHIFT = int(float(os.environ.get("RVC_PITCH_SHIFT", "0")))        # semitones
INDEX_RATE = float(os.environ.get("RVC_INDEX_RATE", "0.65"))
MODEL_VERSION = os.environ.get("RVC_MODEL_VERSION", "v2")               # v1 or v2 (how the model was trained)
DEVICE = os.environ.get("RVC_DEVICE", "cuda:0")                         # or "cpu"
OUT_SR = int(os.environ.get("RVC_OUT_SR", "22050"))                     # what the ESP32 plays
PORT = int(os.environ.get("RVC_PORT", "5001"))

# PyTorch >= 2.6 defaults torch.load(weights_only=True), which breaks fairseq's loading of
# hubert_base.pt. Restore the old default for this process. Only safe because every file we
# load is a local one we put there (hubert/rmvpe come from rvc-python's own download, plus your model).
import torch

_orig_torch_load = torch.load


def _torch_load_compat(*args, **kwargs):
    if kwargs.get("weights_only") is None:
        kwargs["weights_only"] = False
    return _orig_torch_load(*args, **kwargs)


torch.load = _torch_load_compat

# rvc-python re-reads the whole .index file and rebuilds its full vector array (>1 GB for this
# 618 MB index) on EVERY conversion, which fragments RAM and eventually crashes the process
# ("OpenBLAS: malloc failed"). Cache both so they are built once.
import faiss

_orig_read_index = faiss.read_index
_index_cache = {}


class _CachedIndex:
    def __init__(self, idx):
        self._idx = idx
        self._recon = None

    def __getattr__(self, name):
        return getattr(self._idx, name)

    def reconstruct_n(self, a, b):
        if self._recon is None:
            self._recon = self._idx.reconstruct_n(a, b)
        return self._recon


def _read_index_cached(path, *args, **kwargs):
    if path not in _index_cache:
        _index_cache[path] = _CachedIndex(_orig_read_index(path, *args, **kwargs))
    return _index_cache[path]


faiss.read_index = _read_index_cached

app = Flask(__name__)
lock = threading.Lock()   # one conversion at a time on the GPU
rvc = None
load_error = None


def load_model():
    global rvc, load_error
    try:
        for label, p in (("model", MODEL_PATH), ("index", INDEX_PATH)):
            if not os.path.isfile(p):
                if label == "model":
                    raise FileNotFoundError(f"RVC model not found: {p}")
                print(f"[rvc] WARN index file missing, running without it: {p}")
        from rvc_python.infer import RVCInference
        import torch

        device = DEVICE
        if device.startswith("cuda") and not torch.cuda.is_available():
            print(f"[rvc] WARN CUDA not available (torch {torch.__version__}); running on CPU, which is slow. "
                  "Reinstall a CUDA build of PyTorch.")
            device = "cpu"
        engine = RVCInference(device=device)
        index = INDEX_PATH if os.path.isfile(INDEX_PATH) else ""
        engine.load_model(MODEL_PATH, version=MODEL_VERSION, index_path=index)
        engine.set_params(
            f0method=F0_METHOD,
            f0up_key=PITCH_SHIFT,
            index_rate=INDEX_RATE if index else 0.0,
            filter_radius=3,
            resample_sr=0,
            rms_mix_rate=0.25,
            protect=0.33,
        )
        rvc = engine
        print(f"[rvc] model loaded on {device}:{os.path.basename(MODEL_PATH)} (f0={F0_METHOD}, pitch={PITCH_SHIFT}, index_rate={INDEX_RATE})")
    except Exception as e:  # keep the service up so /health can explain what's wrong
        load_error = f"{type(e).__name__}: {e}"
        print(f"[rvc] LOAD FAILED: {load_error}")


def to_wav_bytes(audio: np.ndarray, sr: int) -> bytes:
    """float/int array -> 16-bit mono WAV bytes at OUT_SR."""
    if audio.ndim > 1:
        audio = audio.mean(axis=1)
    audio = audio.astype(np.float32)
    if audio.dtype.kind == "i":
        audio /= 32768.0
    if sr != OUT_SR:
        g = math.gcd(sr, OUT_SR)
        audio = resample_poly(audio, OUT_SR // g, sr // g)
    peak = float(np.max(np.abs(audio))) if audio.size else 0.0
    if peak > 0.99:                 # avoid clipping after conversion
        audio = audio * (0.99 / peak)
    pcm = (np.clip(audio, -1.0, 1.0) * 32767).astype(np.int16)
    buf = io.BytesIO()
    with wave.open(buf, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(OUT_SR)
        w.writeframes(pcm.tobytes())
    return buf.getvalue()


@app.route("/health")
def health():
    return jsonify({
        "ok": rvc is not None,
        "loaded": rvc is not None,
        "error": load_error,
        "model": MODEL_PATH, "model_exists": os.path.isfile(MODEL_PATH),
        "index": INDEX_PATH, "index_exists": os.path.isfile(INDEX_PATH),
        "device": DEVICE, "out_sr": OUT_SR,
    })


@app.route("/convert", methods=["POST"])
def convert():
    if rvc is None:
        return jsonify({"error": load_error or "model not loaded"}), 503
    data = request.get_data()
    if not data:
        return jsonify({"error": "empty body"}), 400
    in_path = out_path = None
    try:
        with tempfile.NamedTemporaryFile(suffix=".wav", delete=False) as f:
            f.write(data)
            in_path = f.name
        out_path = in_path.replace(".wav", "_rvc.wav")
        with lock:
            # Same as rvc.infer_file(), but surfaces vc_single's swallowed exception.
            # On failure vc_single returns (traceback_text, (None, None)) instead of raising.
            info = rvc.models[rvc.current_model]
            result = rvc.vc.vc_single(
                sid=0, input_audio_path=in_path, f0_up_key=rvc.f0up_key, f0_method=rvc.f0method,
                file_index=info.get("index", ""), index_rate=rvc.index_rate,
                filter_radius=rvc.filter_radius, resample_sr=rvc.resample_sr,
                rms_mix_rate=rvc.rms_mix_rate, protect=rvc.protect, f0_file="", file_index2="",
            )
            if isinstance(result, tuple):
                raise RuntimeError(f"RVC inference failed:\n{result[0]}")
            tgt_sr = rvc.vc.tgt_sr
        return Response(to_wav_bytes(np.asarray(result), tgt_sr), mimetype="audio/wav")
    except Exception as e:
        import traceback
        traceback.print_exc()
        print(f"[rvc] convert error: {e}")
        return jsonify({"error": str(e)[-1500:]}), 500
    finally:
        import gc
        gc.collect()
        if torch.cuda.is_available():
            torch.cuda.empty_cache()
        for p in (in_path, out_path):
            if p and os.path.exists(p):
                try:
                    os.remove(p)
                except OSError:
                    pass


if __name__ == "__main__":
    load_model()
    print(f"[rvc] listening on http://127.0.0.1:{PORT}  (health: /health)")
    app.run(host="127.0.0.1", port=PORT, debug=False)   # localhost only: main server is on the same PC
