# AudioSep GPU sidecar (experimental)

`server.py` is the local loopback inference process for the Play RX **AudioSep（本地 GPU·实验）** AI mode.
The main application (`src/audio/audio_audiosep.*`) auto-starts it from:

```
%APPDATA%\Play RX\audiosep\python\python.exe
%APPDATA%\Play RX\audiosep\server.py
```

The service listens on `127.0.0.1:17666` and speaks a tiny TCP protocol:

- on connect the server sends `ASEP` + little-endian uint32 protocol version `1`
- request: little-endian uint32 `N` + `N` little-endian float32 48 kHz mono samples
- response: the same `N` + `N` float32 **noise-stem estimates** (same alignment/units)
- the C++ front end averages overlapping estimates with a Hann window and subtracts them from aligned PCM

The fixed prompt is `electrical noise, static, hiss, buzz, high frequency interference`. AudioSep is a zero-shot
open-domain separator; it preserves speech well but may also separate pure tones/music. This is an experimental
high-latency mode (1 s window / 0.5 s hop; about 1 s algorithmic delay plus inference).

## Tested runtime (Windows x64, DirectML)

The tested deployment uses a private Python 3.11 runtime (not Python installed system-wide), with:

- AudioSep upstream: https://github.com/Audio-AGI/AudioSep at `944583f18b84589dc965de3ad77525c945334252` (MIT)
- checkpoint `audiosep_base_4M_steps.ckpt` and CLAP `music_speech_audioset_epoch_15_esc_89.98.pt`
  from https://huggingface.co/spaces/Audio-AGI/AudioSep (Space README declares `license: mit`;
  the CLAP checkpoint upstream `lukewys/laion_clap` is CC0-1.0; `roberta-base` is MIT)
- Python 3.11.9; torch 2.4.1; torch-directml 0.2.5.dev240914; torchaudio 2.4.1; torchvision 0.19.1;
  torchlibrosa 0.1.0; transformers 4.44.2; lightning 2.4.0; timm 1.0.9; librosa 0.10.2.post1; numpy 1.26.4
- GPU tested: AMD Radeon RX 7900 XT through DirectML; model load about 7 s, a 1 s window takes about 15–17 ms
  after warm-up. A different DirectX 12 GPU should work in principle but has not been tested in this project.
- The model files and personal venv are **not** in this git repository. They can be installed separately with
  the optional Play RX AudioSep GPU Pack.

### Compatibility patches applied to the upstream AudioSep snapshot

These are needed with the newer torch/transformers runtime and are permitted by AudioSep's MIT licence:

1. `models/CLAP/open_clip/factory.py`: `model.load_state_dict(ckpt, strict=False)` because newer transformers
   RoBERTa exposes an extra unused `position_ids` key.
2. `models/audiosep.py`: the `query_encoder` default argument is `None` and `CLAP_Encoder().eval()` is created
   lazily inside `__init__` only when none is passed (avoids loading CLAP twice: once at import time and once
   when building the model).

The runtime's Hugging Face cache is placed at `audiosep/hf_cache` (the server sets `HF_HUB_OFFLINE=1` when
present) so the service needs no network access while running.

## Hardware / deployment notes

- Windows 10/11 x64, DirectX 12 capable GPU. No separate system Python is required when using the GPU Pack.
- AudioSep mode is ignored by the RNNoise stage; it is a separate asynchronous high-latency stage
  (`AudioPipeline` -> `AudioSepStage`). While the service is not connected the CPU DSP path passes through.
- `audio_ai_mix` doubles as the subtraction strength for this mode (0 = no subtraction, 1 = full estimate).
- `audio_ai_only_normal` and the RNNoise timeout do not apply to AudioSep.

## Optional standalone GPU Pack build

`pack/` holds the small installer/launcher scripts used to build the optional **Play RX AudioSep GPU Pack**
(installed by the user separately from the main Play RX installer). It expects a `payload/` tree containing the
private `python/` runtime, AudioSep source, both checkpoints, `hf_cache/`, `server.py`, `licenses/` and the
notice files (see the GPU Pack's `THIRD-PARTY-NOTICES.md`). It uses the 7zSD installer SFX module from the
official LZMA SDK to support archives larger than 2 GB:

1. `7z a -t7z -m0=lzma2 -mx=5 -mmt=12 audiosep-pack.7z setup.cmd install.ps1 payload`
2. concatenate `7zSD.sfx` + `sfx-config.txt` + `audiosep-pack.7z` into the final `.exe` (binary concatenation)
3. `install.ps1` moves the payload to `%APPDATA%\Play RX\audiosep`, registers an HKCU uninstall entry and stops
   only the previous AudioSep sidecar on its own loopback port; `Uninstall.cmd` / `Uninstall-AudioSepGPU.ps1`
   remove the pack again. Closing Play RX before installation is recommended (the script refuses to replace a
   runtime while Play RX is running).

The GPU Pack model/runtime files are about 5.5 GB installed and are not included in the main repository or its
18 MB installer. Before distributing, retain the licence files and review the model and LGPL/MPL obligations as
described in the pack's notices.