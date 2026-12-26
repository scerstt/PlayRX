# RNNoise vendored copy

- Upstream: https://github.com/xiph/rnnoise (convenience mirror of gitlab.xiph.org/xiph/rnnoise)
- Pinned commit: `70f1d256acd4b34a572f999a05c87bf00b67730d` (2025-02-22)
- Code license: BSD-3-Clause, see COPYING (copyright notices retained in each source file).
- Model: official default model archive named by the upstream `model_version` file
  `0a8755f8e2d834eff6a54714ecc7d75f9932e845df35f8b59bc52a7cfe6e8b37`:
  https://media.xiph.org/rnnoise/models/rnnoise_data-0a8755f8e2d834eff6a54714ecc7d75f9932e845df35f8b59bc52a7cfe6e8b37.tar.gz
  The archive checksum was verified by upstream `download_model.sh`.
- `weights_blob.bin` is the runtime model generated from that archive by upstream `src/write_weights.c`
  (`dump_weights_blob`). It is not downloaded or modified at runtime. SHA-256 is recorded in the Play RX
  documentation/installer verification.
- `src/rnnoise_data.c` in this directory is trimmed to `init_rnnoise()` because the build uses
  `-DUSE_WEIGHTS_FILE`; all registration/init logic is unchanged from upstream. The two generated model-source
  files (`rnnoise_data.c`, `rnnoise_data_little.c`) are otherwise not committed to keep the repo small.
- The source code is BSD-3-Clause. The upstream repository does not state a separate explicit license for the
  pretrained weights; keep this provenance notice and review the licensing before commercial redistribution.
