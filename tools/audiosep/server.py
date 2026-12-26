#!/usr/bin/env python3
"""Play RX local GPU AudioSep sidecar.

Loopback TCP protocol:
  server -> client: b"ASEP" + little-endian uint32 protocol version (1)
  client -> server: little-endian uint32 sample count N + N little-endian float32 samples (48 kHz mono, raw PCM)
  server -> client: little-endian uint32 N + N float32 *noise estimate* (same alignment and amplitude units)

The client subtracts the returned noise estimate from its delayed input. The preset text query targets electrical
noise/static/hiss/buzz; AudioSep is a zero-shot general separator, so it will not be perfect for all non-speech sounds.
The model is loaded from the local checkpoint and runs on the local DirectML GPU; nothing is uploaded.
"""
import gc
import os
import socket
import struct
import sys
import time
import traceback

BASE = os.path.dirname(os.path.abspath(__file__))
os.chdir(BASE)
sys.path.insert(0, BASE)

# Keep the tokenizer/CLAP cache local to the sidecar when bundled. The cache is created by setup and contains the
# public roberta-base tokenizer/model that AudioSep's CLAP text encoder loads. Never contact a remote service while
# serving: if local cache is present we explicitly run offline.
_local_hf_cache = os.path.join(BASE, "hf_cache")
if os.path.isdir(_local_hf_cache):
    os.environ["HF_HOME"] = _local_hf_cache
    os.environ.setdefault("HF_HUB_OFFLINE", "1")
else:
    os.environ.setdefault("HF_ENDPOINT", "https://hf-mirror.com")
os.environ.setdefault("HF_HUB_DISABLE_SYMLINKS_WARNING", "1")

_log = open(os.path.join(BASE, "audiosep_server.log"), "a", buffering=1, encoding="utf-8")
sys.stdout = _log
sys.stderr = _log

import numpy as np
from scipy.signal import resample_poly
import torch

PROMPT = "electrical noise, static, hiss, buzz, high frequency interference"
PROTOCOL_VERSION = 1
INPUT_SCALE = 0.5       # keep the audio at the level used for the real-capture prompt evaluation
MAX_SAMPLES = 480000    # 10 s at 48 kHz; our stage uses 1 s windows


def log(*a):
    print(time.strftime("%Y-%m-%d %H:%M:%S"), *a, flush=True)


def main():
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 17666
    log("AudioSep sidecar starting", torch.__version__, "pid", os.getpid())
    import torch_directml
    if torch_directml.device_count() <= 0:
        raise RuntimeError("no DirectML GPU device is available")
    device = torch_directml.device()
    log("DirectML device", device)

    from pipeline import build_audiosep
    t0 = time.time()
    model = build_audiosep("config/audiosep_base.yaml", "checkpoint/audiosep_base_4M_steps.ckpt", torch.device("cpu"))
    model.eval()
    log("model loaded (CPU) in %.2f s" % (time.time() - t0))
    with torch.no_grad():
        cond = model.query_encoder.get_query_embed(modality="text", text=[PROMPT], device="cpu").float()
    log("prompt embedding ready", tuple(cond.shape))
    model.ss_model = model.ss_model.to(device)
    cond = cond.to(device)
    # The text encoder is no longer needed while serving; release ~0.5 GB of CPU RAM.
    model.query_encoder = None
    gc.collect()
    with torch.no_grad():
        t0 = time.time()
        _ = model.ss_model({"mixture": torch.zeros(1, 1, 32000, device=device), "condition": cond})["waveform"]
        log("DirectML warm-up %.2f s" % (time.time() - t0))

    def infer(arr):
        arr = np.asarray(arr, dtype=np.float32).reshape(-1)
        if arr.size == 0:
            return arr
        # Scale, 48k -> 32k (AudioSep checkpoint is a 32 kHz model), infer, then 32k -> 48k and undo the scale.
        x = (arr * np.float32(INPUT_SCALE)).astype(np.float32)
        x32 = resample_poly(x, 2, 3).astype(np.float32)
        with torch.no_grad():
            mix = torch.from_numpy(x32[None, None, :].copy()).to(device)
            y = model.ss_model({"mixture": mix, "condition": cond})["waveform"].cpu().numpy().reshape(-1)
        y = np.asarray(y, dtype=np.float32)
        y48 = resample_poly(y, 3, 2).astype(np.float32) * np.float32(1.0 / INPUT_SCALE)
        if y48.size < arr.size:
            y48 = np.pad(y48, (0, arr.size - y48.size))
        return y48[:arr.size].astype(np.float32)

    # Model-ready notice is sent on each client connection. Bind/listen only after loading and warm-up so a
    # successful connect from the native stage means the GPU is actually ready.
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    if os.name != "nt":
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", port))
    srv.listen(1)
    log("listening on 127.0.0.1:%d; prompt=%r" % (port, PROMPT))

    def recv_exact(conn, n):
        chunks = []
        got = 0
        while got < n:
            b = conn.recv(n - got)
            if not b:
                return None
            chunks.append(b)
            got += len(b)
        return b"".join(chunks)

    connections = 0
    try:
        while True:
            conn, addr = srv.accept()
            connections += 1
            log("client connected", connections, addr)
            try:
                conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                conn.sendall(b"ASEP" + struct.pack("<I", PROTOCOL_VERSION))
                while True:
                    h = recv_exact(conn, 4)
                    if h is None:
                        break
                    n = struct.unpack("<I", h)[0]
                    if n == 0 or n > MAX_SAMPLES:
                        log("bad request length", n)
                        break
                    raw = recv_exact(conn, n * 4)
                    if raw is None:
                        break
                    arr = np.frombuffer(raw, dtype="<f4").astype(np.float32, copy=False)
                    y = infer(arr)
                    conn.sendall(struct.pack("<I", int(y.size)) + y.astype("<f4", copy=False).tobytes())
                log("client disconnected")
            except (ConnectionError, OSError) as e:
                log("client I/O ended:", repr(e))
            finally:
                try:
                    conn.close()
                except Exception:
                    pass
    finally:
        srv.close()
        log("AudioSep sidecar stopped")


if __name__ == "__main__":
    try:
        main()
    except Exception:
        traceback.print_exc()
        log("AUDIOSEP_FATAL")
        sys.exit(1)
