# 本地定制：模拟图传音频独立线程

本分支（`local/analog-audio`）在 PlayRX 原有视频链之外加了一条 **只服务模拟图传的音频线**：从视频
DSP 的基带输出抽头，独立线程里做 6.0/6.5 MHz 声音副载波的带通、FM 鉴别和 48 kHz 降采样，再经过
确定性后处理（脉冲限幅、电流声/弱信号门控）、可选本地 RNNoise、漂移控制、PCM 环形缓冲，最后由 miniaudio 播放。**默认关闭**，原有视频行为不变。

## 1. 怎么打开

网页界面：**Settings → 音频**（整张音频设置卡和指标已中文化）。

| 设置 | 值 | 说明 |
|---|---|---|
| `audio_feed` | `0`（默认，关闭）/ `1..8` | 选择哪个 feed 的模拟图传播音；一次只播一个 feed。HDZero 没有 FM 声音副载波，选了也不会启动模拟音频 |
| `audio_carrier` | `"6.5"`（默认）/ `"6.0"` | 声音副载波频率，单位 MHz。大多数 5.8 GHz 模拟 VTX 用 6.5；部分用 6.0 |
| `audio_volume` | `0..100`（默认 70） | 软件音量。解调输出先按 50 kHz 峰值频偏归一到 1.0，再乘该音量 |
| `audio_pulse`, `audio_gate`, `audio_gate_sidechain` | 默认 `true` | 脉冲限幅、弱信号/高频噪声门、载波/视频旁链开关 |
| `audio_ai` | `"off"`（默认）/ `"rnnoise"` / `"audiosep"` | 本地 AI 后级；关闭 / RNNoise（语音，10 ms，同线程）/ AudioSep（开放域，GPU，高延迟，实验）。GTCRN 选项已按要求移除，旧配置里的 gtcrn 会被忽略并回落为 off |
| `audio_ai_mix` | `0..1`（默认 1） | RNNoise 干湿比；AudioSep 模式下作为电流噪声估计的减除强度（0 不减、1 全减；建议 0.7 起步） |
| 其余 `audio_pulse_*`, `audio_gate_*`, `audio_fade_ms`, `audio_ai_*` | UI「Advanced DSP thresholds」 | 全部实时生效并写入 settings；UI 有「Reset audio processing defaults」 |

这三个键也保存在 PlayRX 的 `playrx_settings.cfg` 里（和原设置文件在一起）。不打开网页也可以退出程序后
直接改这三行再启动。开关下一拍（状态轮询）生效，不需要重启程序，也不会重调或重建视频解码器。

**注意**：设置里的 `volume` / `rate` / `pitch` / `voice_id` 是原项目的语音播报，和这里的 `audio_*` 无关。

## 2. 线程与数据流

```
视频 DSP 线程（原线程，未换）          音频工作线程（专属、低优先级）                  设备回调线程
FrontEnd::demod() 或 fpvDROID demod()
        │  只读地复制最后解出的基带样本
        ▼
 BasebandRing（无锁 SPSC，256 个预分配 chunk，每个最多 8192 个 float，约 8 MiB）
        │  NCO 6.0/6.5 MHz → 两级复带通抽取 20M→2M→400 kS/s → FM 鉴别
        │  → 30 Hz DC 隔直 → 包络静噪 → 实低通抽取 400k→80k → 有理重采样 3/5 到 48 kHz
        ▼
 20 ms 固定块（960 帧）→ 脉冲限幅 → 可选 transport squelch → AudioSep（若选，原始域）→ 手动/AI 噪声谱减（两者同时开启时按频点取较大值减一次）→ 可选 RNNoise（AudioSep 模式下关闭）→ 音量 → 三次分数重采样（漂移）
        ▼
 PcmRing（SPSC，16384 帧 = 341 ms；每帧带 double 采集时间戳）
        │  PcmOutputState：先攒到 40 ms 预填；每 10 ms 回调取 480 帧；不足则记欠载并重新预填
        ▼
 miniaudio：WASAPI（Windows）/ ALSA、PulseAudio（Linux），f32 立体声（单声道复制到左右）
```

### 2.1 音频抽头（视频 DSP 线程）

- 位置在 `src/radio/radio.cpp::handle_watch()` 里：标准解码路径在 `_fe->demod(..., d, &bad)` 之后、进入视频
  解码队列之前；fpvDROID 路径在 `_fd->demod(...)` 之后，读 `FpvdEngine::samples(*blk.fb)`。两处都只是
  `AudioPipeline::tap()`。
- `tap()` 的内容：检查 `accept` 和 in-flight 计数 → 在预分配的 `BasebandRing` 槽里 `memcpy` → 写长度、
  时间戳、`gap` 标记 → release-store 发布。**不加锁、不分配、不等待**。队列满时直接丢弃当前音频 chunk，
  记 `tap_drops` / `tap_overflow_events` 并给下一个成功 chunk 标 `gap`；视频线程不会回头等音频。
- 音频关闭时 `accept == false`，`tap()` 只是一次原子读取后返回。`BasebandRing` 只在第一次打开音频时分配。
- 视频 DSP 线程或解调器重建（换台、换解码器、USB 重启、丢 bank）通过 `gap || new_stream` 传给音频线程，
  音频线程清解调历史并从下一个新 chunk 重新开始；`stream_resets` 计数。只改音频状态，不碰视频状态。
- 视频解码循环多了一个只读指标 `_video_decode_age_ms`（USB bank 到达 → 视频该块解码完的毫秒数），它只用于
  音频状态里的 A/V 偏移参考和一个原子写，不参与任何视频分支。

### 2.2 解调 DSP 链（`src/audio/audio_demod.cpp`）

输入是 `FrontEnd::demod()` 的输出：模拟视频 FM 解调后的复合基带，单位 MHz、速率 20 MS/s。声音是这个
基带里 6.0 或 6.5 MHz 处的 FM 副载波。

1. **复混频**：乘 `exp(-j 2π fc/fs n)`，把目标副载波搬到 0 Hz（fc = 6.0 或 6.5 MHz）。
2. **两级复带通抽取**（等价于围绕 fc 的带通，然后取复包络）：
   - `ha`: 51 抽头 Kaiser(beta 8.6) 低通，fc=760 kHz @20 MS/s，抽取 10 → 2 MS/s；0..150 kHz 通带，≥1.85 MHz 阻带约 −84 dB。
   - `hb`: 41 抽头，fc=280 kHz @2 MS/s，抽取 5 → 400 kS/s；0..150 kHz 通带，≥450 kHz 阻带约 −87 dB（距 500 kHz 的另一个副载波约 −96 dB）。
   - 两路都是对称 FIR，用环形历史 + 折叠成对乘加，状态在任意长度 chunk 之间保持连续。
3. **FM 鉴别器** 在 400 kS/s：`arg(z[n]·conj(z[n-1])) · fs/(2π) / 50000`，即 50 kHz 峰值频偏 = 1.0。
   400 kS/s 的 Nyquist 200 kHz 对 ±65 kHz 的 FM 声音副载波足够，且比在 800 kS/s 鉴别省一半多 CPU。
4. **30 Hz 一阶 DC 隔直**，去掉副载波偏离标称频率和 NCO 残余带来的直流。
5. **静噪门**：跟踪带通后复包络（5 ms 平滑），包络长期低于 0.0002 MHz 就认为没有声音副载波，把鉴别器
   输出在约 1 ms 内淡出（乘 0 并平滑）。没有这个门时，选错 6.0/6.5 MHz 或没装 VTX 时 FM 鉴别器会把
   数值残余变成很响的相位噪声。门的阈值远低于真实副载波，正常信号不会触发。
6. **实音频低通抽取**：61 抽头，fc=40 kHz @400 kS/s，抽取 5 → 80 kS/s；0..20 kHz 通带，≥60 kHz 阻带约 −86 dB。
7. **有理重采样 3/5**：80 kS/s → 48 kS/s。321 抽头插值 FIR（240 kS/s，21.5 kHz 截止，≥24 kHz 阻带约 −88 dB），按
   `y[m] = Σ h[m·5 − 3q]·x[q]` 直接求值；直流增益已乘 3 保持单位增益。
8. 输出为单声道 float，标称 ±1.0；音量在后面的工作线程按块施加并硬限幅到 ±1。

整条链的群延迟约 0.755 ms（`AudioDemod::group_delay_s()`）。复位后的前 ~7 ms 作为滤波/静噪瞬态被
`warmup_frames()` 丢掉。

### 2.3 固定块、输出队列和漂移控制

- 工作线程把所有输入 chunk 的解调输出攒起来；每够 **960 帧 @48 kHz = 20 ms** 就处理一块。块带第一帧的
  真实采集时间戳（`t_s` 从原 Radio bank 的 steady-clock 时间开始，加滤波器群延迟）。
- **PCM 环形缓冲** `PcmRing`：16384 帧（341 ms），单生产者单消费者，每帧还有 `double` 时间戳。缓冲满时只丢
  音频并计数；绝不阻塞视频或 DSP。
- **预填与欠载**：`PcmOutputState` 在 PCM 环 ≥ 960 帧（20 ms）时还不会启动；到 **40 ms** 才把 `playing`
  置真并开始每个 10 ms 周期取 480 帧。设备回调要的帧数不够时把余下补零，`underruns++`、
  `underrun_frames +=` 缺的帧数，并停止消费、等 PCM 环重新到 40 ms 后再开始。初始等待预填不算欠载。
- **漂移控制器**（`src/audio/audio_drift.cpp`），只操作音频：
  - 目标 `target_ms = 40`；死区 `deadband_ms = 4`（|误差|≤4 ms 时 ratio=1，不改变音高）；
  - 死区外比例控制：`ppm = clamp((target − fill_ms) · 100, ±2500)`，比例 = `1 + ppm·1e-6`；
  - 反馈符号：环里水少 → 输出多于输入（加快音频、让水位回来）；水多 → 少输出。最大 ±0.25% 微重采样，听感上远小于
    一个半音；
  - **超限截断重锚**：`fill_ms > 120` 时丢弃进来的整个音频块并重置重采样相位，直到 `fill_ms ≤ target+deadband=44` 才继续
    （`dropped_blocks`/`reanchors`）；`fill_ms < 12` 时同样重置一次，随后由输出回调的欠载再预填重新起锚；
    PCM 环真的写满时也计 `pcm_drops`/`pcm_overflows` 并重置；
  - 微重采样用 Catmull-Rom 三次插值，保留跨块的 1~2 个输入样本作历史，块边界不做零填充，48 kHz 过采样域不产生
    可听混叠；输入/输出时间戳按实际分数位置计算。
- **优先级**：工作线程 Linux `nice 10`、Windows `BELOW_NORMAL`。音频可以被调度晚甚至欠载；设备回调线程由
  miniaudio 管理。

### 2.4 输出后端（`src/audio/audio_output.cpp`）

- 内置 [miniaudio](../third_party/miniaudio/miniaudio.h) **0.11.26**（单头文件，许可证见
  [LICENSE](../third_party/miniaudio/LICENSE)：Public Domain / MIT-0）。Windows 走 WASAPI（miniaudio 默认回退到
  DirectSound/WinMM），Linux 走 ALSA/PulseAudio；都没有时 miniaudio 会选它自己的 `Null` 后端。
- 请求格式：f32、立体声（工作线程已有单声道 float，回调里复制到 L/R）、48 kHz；`periodSizeInFrames=480`（10 ms）、
  `periods=2`（20 ms 总缓冲）、`performanceProfile=low_latency`。
- 如果 `ma_device_init/start` 失败，或配置要求强制静默（`AudioConfig::silent_output=true`，用于离线自测），
  `AudioOutput` 启一个 **按 10 ms 节拍消费的静默线程**，解码器、环形缓冲、漂移控制和指标照常工作。这个情况
  `backend="silent"`/`real_output=false` 并带 `output_error`。WSL 本机没有可用的真实声卡时，miniaudio 的自然
  `Null` 后端也会工作并标记 `backend="miniaudio/Null"`、`real_output=false`、`output_error` 说明没有声卡。
- 设备真正打开时 `backend="miniaudio/<后端名>"`，`device_latency_ms` 用设备实际 `internalPeriodSizeInFrames ×
  internalPeriods` 估算，并在 `audio_age_ms` 里加上。

## 3. 确定性后处理、采样噪声谱减与可选 RNNoise

### 3.1 纯 DSP 前级（`audio_post.cpp`，独立音频线程）

- **脉冲限幅**（`audio_pulse=true`）：快攻慢放参考包络（瞬时上升到新峰值、150 ms 释放）相对 `pulse_peak_ratio`（默认 6×）和绝对 `pulse_floor`（0.05）检测尖峰；超限时瞬时把增益压到 `limit/peak`，随后以 `pulse_release_ms`（默认 8 ms）平滑恢复。是软限幅，不加前瞻延迟；稳定的大正弦不触发。
- **Transport squelch（旧的 Hiss / weak-signal gate 已拆除）**：默认 `audio_gate=false`。打开后只在 FM 副载波包络门关闭或视频锁定 sidechain 失效（`demod.carrier_gate()>0.25 && video_lock_recent>=0.25` 不同时成立）且持续 `gate_hold_ms` 后 MUTE；健康 sidechain 回来即恢复。**RMS 与高频比只作为诊断输出，不再用于静音或衰减**。这是根据实机反馈做的 fail-open 修改：之前的“高频比 ≥0.85 就 MUTE、要降到 0.5 才退出”的判据会被长期高频噪声永久锁死，也会挡住小声正常声音。
- **不再有 CRITICAL / 临界增益控制**（枚举仍保留兼容，但当前状态机不进入）。`audio_gate_*` 的旧阈值设置仍可读取但已不参与处理。
- **淡入淡出**：`PcmOutputState` 预填/欠载 10 ms（`audio_fade_ms`）淡入、部分欠载时最后可用帧淡到零并计数 `underrun_fade_outs`；baseband gap/换台时在已排队 PCM 后追加从最后样本淡到零的尾段 `gap_fades`，随后门/降噪从零淡入。重锚/写满也走 `on_discontinuity`。
- **全旁路测试点**：`PostProcessor` gate off + pulse off 第一块即 `memcmp` bit-exact；`AiPostStage` Off/wet0 也不改块。最终声卡流经过音量、可选谱减、可选 RNNoise、漂移微重采样和格式转换，不能拿最终设备输出要求逐比特等于解调输出。

### 3.2 采样背景噪声 + 频域谱减（`audio_spectral.h/.cpp`）

**为什么：** 20:17 在运行中的 PlayRX 真实音频上用 WASAPI loopback 采了 30 s 低音量原始 PCM（volume=20、pulse/gate/AI 均关，避免削波）。稳态段 RMS 约 −30 dBFS，峰值 0.717，无削波；频谱能量宽带集中在 3–16 kHz（12–16 kHz 约为总能量的 30%），且逐秒电平变化很大（有房间/宝宝/手机声被 VTX 话筒拾入）。因此它**不是**平稳白噪，不能靠单一固定 gate。静态噪声谱画像对安静段有效（离线评估 alpha=1.5 时安静秒 RMS 再降约 9 dB，而加入的 1 k/3 k 合成测试音幅度基本不变），但无法消灭非平稳的高能量突发；RNNoise/更低噪声前级仍可叠加。

实现：

1. **采样**：`POST /api/audio/noise/capture {"seconds":N}`，N 可自定义为 1–1800 秒（UI 的“采样时长（秒，1–1800）”+“开始采样”按钮；`audio_noise_capture_seconds` 设置会保存）。在音频线程收到请求后，把经过解调、**post 之前、音量之前**的原始 PCM 收集到双缓冲（各预留 1800 s = 86.4M floats，约 346 MB 容量/份；只有启用音频时创建）；音频线程只做拷贝和指针交换，采样完成后的全部分帧 FFT（30 分钟约 180000 帧）在类自带的独立分析线程完成，结果由音频线程通过原子标志取回，不会阻塞音频线程或造成欠载。UI 会显示采样进度/“正在后台分析背景噪声谱…”。
2. **画像**：按 960 点（20 ms）、hop 480（10 ms）、FFT 1024 分帧，sqrt-Hann 窗；新版本对**全部分帧**平均功率谱（包括采样期间偶发较响的电流声），不再只取最安静的一半帧——先把图传放在安静位置、只留本底电流声，再把采样拉长到 1–1800 s，可令电流噪声谱统计更完整、本地谱减更强。旧的 quietest-half 画像文件仍可加载使用；新文件的 `quiet_fraction` 写 `1.0`。结果保存为 `%APPDATA%\Play RX\noise_profile.bin`（Linux 为 data 目录；格式：`PRXNOI1\0`，版本/48000/960/480/1024/513/quiet_fraction + 513 个 float 功率值）。不带个人数据，也可重新采样覆盖。
3. **处理**：`SpectralNoiseReducer` 对正常播放的块做 50% 重叠 sqrt-Hann WOLA STFT（960 窗、480 hop、1024 FFT），逐频点：
   `r = strength * profile[k] / P[k]`，`g = r>=1 ? 0 : sqrt(1-r)`，再 `g = max(g, floor)`；gain 做跨帧平滑。默认 `audio_noise_strength=1.5`、`audio_noise_floor=0.12`，UI 可调；floor 的最低增益保证不是硬静音。包含 10 ms 的单 hop 算法延迟；启用/停用用 20 ms 干湿交叉淡化，Off 或无画像时走完全不碰样本的 dry 分支。
4. **设置**：`audio_noise_reduce` 默认 `true`，但没有已保存的画像时 `profile_ready=false`，仍完全 dry；第一次捕获成功后自动生效，也可手动关闭；`audio_noise_strength`、`audio_noise_floor` 可实时调整并保存。UI 的「Bypass all audio processing」会一键把 pulse/transport gate/noise profile/AI 全关（不改音量/载波/feed）。
5. **局限**：单路音频无法真正盲分离；静态 PSD 谱减主要压稳定背景（本机实测安静环境约 7~13 dB，视强度），对高声压突发/与语音重叠的噪声只能少压或可能压制一部分正常声音；如果换环境、换 VTX、温度/供电导致噪声谱变化，应重新“开始采样”（可设较长时长）。若噪声来自供电/接地/麦克风前级，优先硬件处理。固定样本不适用于剧烈非平稳噪声；RNNoise 仍是语音专用可选后级，不是通用 FSE 分离器。

### 3.2.1 独立 AI 噪声画像源（从 AudioSep 的噪声估计中学习）

手动采样和 AI 采样现在是两个独立来源，文件、开关、状态和删除范围都分开：

- **手动源**：仍是 `%APPDATA%\Play RX\noise_profile.bin`，由“开始采样”按钮触发；`audio_noise_reduce` 只控制这个源是否参与谱减。
- **AI 源**：`%APPDATA%\Play RX\noise_profile_ai.bin` 保存从 AudioSep 电流噪声估计学到的平均功率谱；`audio_noise_ai_reduce` 独立控制它是否参与谱减（默认关闭；尚无 AI 画像时不会生效，关闭记录只停止学习，已学到的画像仍可继续使用）。
- **独立记录开关**：`audio_noise_ai_record`（默认关闭）。只在 `audio_ai="audiosep"` 且 AudioSep 稳定返回有效结果时学习；预热、等待 GPU 服务、回退、载波/视频断流、digital silence 不写入。记录不需要打开 `audio_noise_ai_reduce`，也不会改动手动源。
- **处理顺序**：AudioSep 选中的路径改为先经过 AudioSep 再进谱减，所以它的 1 s 噪声估计（以及从中学到的画像）是在本地谱减之前的原始域里取得的，和手动画像属于同一域。两者同时使用时，每个频点取 `max(manual[k], ai[k])`，只计算一次增益，不是先减一遍再减第二遍；`audio_noise_strength`/`audio_noise_floor` 共用。不同时使用时，各源也可以单独驱动本地谱减。
- **记录方式**：AudioSep 成功处理一个 1 s 窗口后，在 AudioSep 独立线程上按与手动源相同的 960 帧窗、480 hop、1024 FFT、sqrt-Hann 分帧，把该窗口平均成 513 个 float 功率值；每 0.5 s 追加一条记录到 `%APPDATA%\Play RX\noise_ai_source.bin`，并在线更新 `noise_profile_ai.bin`。只保存频谱统计，不保存原始 PCM，不上传网络。源文件头 36 字节（`PRXAIS1\0`、版本/采样率/窗/hop/FFT/频点数/记录长度），每条记录 2052 字节。
- **自定义上限**：`audio_noise_ai_max_mb` 默认 500，可在 UI/设置里改成 1–500 MB。上限包含 AI 源文件（头 + 全部记录），不限制手动画像。每次追加前检查 `当前字节 + 本记录 > 上限`；满后只置 `full=true` 并停止追加，不覆盖旧记录，不自动删除。已学到的 AI 画像在下一次音频块仍可用于谱减；调大上限后，如果记录开关仍开且 AudioSep 正在运行，会继续写入。
- **删除重建**：`POST /api/audio/noise/ai/clear` / UI“删除并重建 AI 源”只删除 AI 画像和 AI 特征源，手动画像和手动采样文件不受影响；若记录开关仍打开且 AudioSep 正在运行，会从空源重新记录。启动时从源文件恢复已有字节/记录数并加载 AI 画像；源文件损坏会给出 `noise_ai_error`，可用删除重建清除。
- **新增状态字段**：`noise_ai_profile_ready`、`noise_ai_source_full`、`noise_ai_source_bytes`、`noise_ai_source_records`、`noise_ai_limit_bytes`、`noise_ai_error`。UI 的中文音频卡里会显示 AI 画像是否就绪、已用/上限、是否满、记录策略，以及两个来源各自是否启用。

**注意**：AI 源只能从 AudioSep 实际运行过的声音里学；AudioSep 关闭或没有 GPU 运行时不会自动采样。AI 对纯音/音乐的误判、爆发声或它没见过的噪声仍会被学进候选画像；因此默认 `audio_noise_ai_reduce=false`，先手动采样或在安静环境让 AI 记录一段、确认效果后再打开。

### 3.3 可选本地 RNNoise（`audio_ai.h/.cpp` + `third_party/rnnoise/`）

- 上游 commit `70f1d256acd4b34a572f999a05c87bf00b67730d`，BSD-3-Clause；模型来自官方 `model_version` 指定的权重包，运行文件 `rnnoise_weights.bin` 15 MB（构建用 `-DUSE_WEIGHTS_FILE`，不在仓库放 75 MB 生成源码）。**不联网、无 GPU**。权重上游没有单独明确许可，保留 `third_party/rnnoise/UPSTREAM.md` 与安装包 licenses；公开发行前复核。
- 主链路已是 48 kHz 单声道；RNNoise 原生 480 帧（10 ms）直接调用，**10 ms 算法延迟**，active 时计入 `audio_age_ms/av_offset_ms`。干湿信号用 480 帧延迟线对齐，切换经 10 ms 淡出→冷启动预热帧→10 ms 淡入，不硬切。
- Off、wet=0、无模型或只有 `audio_gate` 关着时均不会阻止它；`ai_only_normal=true` 才在 transport gate 状态非 NORMAL 时旁路。之前“关掉 gate 后 AI 仍被 NORMAL 限制锁住”的问题已修：gate 关时状态强制为 NORMAL。
- 每块测 RNNoise 网络调用的微秒数并记 P99；超 `audio_ai_timeout_us`（默认 5000 µs，UI 以 ms 展示）时锁存 `auto_bypass` 并计数。**新修**：超时锁存不再要重启/切模式：每 5 秒自动允许一次重试（仍超时再锁），修改预算或切模式会立即清除锁存。同步调用的超时仍是 soft timeout，不能抢占卡死的推理；RNNoise 实际 P99 约 1–3 ms。GTCRN 选项已按要求从 UI 和设置接受值中移除；`AiMode::Gtcrn` 仅作为内部无用枚举保留，正常配置不会进入。
- 实机观察：当前安装版曾出现 `ai_state=auto_bypass` 且把 `audio_ai_timeout_ms` 从 5 改到100 后仍锁着（旧逻辑只在模式切换时清），导致“效果一般”；新逻辑已修复。同时新的音频线程 watchdog（`main.cpp` poll_status）：音频已启用、blocks 连续 3 s 不增长，并且 input_chunks 还在增长，或更常见的 tap ring 已满（tap_drops 增长 / tap_ms 接近 104.86 ms 上限）时，仅重启该 feed 的 AudioPipeline（`audio_restarts` 内部计数/日志查），无需重启软件。后一种情况正是实际旧版卡住时的表现：blocks/input_chunks 都不再增长但 tap_drops 持续暴涨；v4 已修正 watchdog 判据。若检测到仍无效，UI 的 Bypass all 可立即回退到纯解调 PCM。

### 3.4 AudioSep 开放域分离（实验，本地 GPU，`audio_ai="audiosep"`）

针对“只保留人声”的缺口，按用户要求接入 AudioSep（[Audio-AGI/AudioSep](https://github.com/Audio-AGI/AudioSep)，MIT 代码；官方 `audiosep_base_4M_steps.ckpt` + CLAP `music_speech_audioset_epoch_15_esc_89.98.pt`，SHA-256 分别为 `F8CDA01BFD0EBD141EEF45D41DB7A3ADA23A56568465840D3CFF04B8010CE82C`、`51C68F12F9D7EA25FDAACCF741EC7F81E93EE594455410F3BCA4F47F88D8E006`）。

- **源码与部署步骤**：`tools/audiosep/README.md`、`tools/audiosep/server.py`、`tools/audiosep/pack/`（独立 GPU Pack 的安装/卸载脚本）。
- **本机部署**：`%APPDATA%\Play RX\audiosep\`（本实验约 5.75 GB，未放入主安装包）：私用 Python 3.11、torch 2.4.1 + torch-directml 0.2.5、AudioSep 源码、两份 checkpoints、本地 HF 缓存、`server.py`。当前测试 GPU 为 AMD Radeon RX 7900 XT，DirectML 路径实测可用（不需 CUDA）。可用环境变量 `PLAYRX_AUDIOSEP_HOME` 覆盖目录。
- **启动**：选择 AudioSep 后主程序用 `CreateProcessW` 启动 `audiosep\python\python.exe audiosep\server.py 17666`（无窗口、独立进程），模型加载+warmup 后开始监听 `127.0.0.1:17666`；模型加载约 7 s。安装主程序本身只包含 C++ 客户端，不联网上传；推理完全在本机。
- **协议**：TCP 回环，握手 `"ASEP"+uint32 version=1`；之后每个请求是 `uint32 n` + n 个小端 float32（48 kHz mono 原始 PCM），响应相同长度 float32 的**目标声源估计**（这里是电流噪声）。预设文本 query 固定为 `electrical noise, static, hiss, buzz, high frequency interference`。`server.py` 在本地把 48k→32k（AudioSep 的采样率）、推理、32k→48k 回去，并在服务端将输入乘 0.5、输出乘 2，保持与实采评估一致的幅度。
- **C++ 音频线程前端 `audio_audiosep.cpp`（实验、高延迟、异步）**：1 s 窗（48000 帧）、0.5 s hop（24000 帧，50% Hann 重叠平均），对每个窗的噪声估计做加权重叠并逐窗减除；`audio_ai_mix` 作为减除强度。窗由独立 stage 线程经 TCP 发送，音频线程只入队/出队，不等 socket；在首个窗结果回来前输出 0（约 1 s 预热，会短暂静音）。服务未连接/仍在启动时原声直通，不会静音；模式切换、baseband gap/retune 会清空窗缓存。**播放层的欠载/reanchor 不清空 AudioSep 窗**（避免连续重锚时永远凑不满 1 s）。`audiosep_latency_ms=(输入总帧数-已输出干净帧数)/48k`，启用时会加进 `audio_age_ms`/`av_offset_ms`；另有 `audiosep_state`/`available`/`last_ms`/`p99_ms`/`calls`/`fallbacks`/`error` 指标。模式由 `audio_ai` 选择：关闭 / RNNoise / AudioSep；AudioSep 不使用 RNNoise 的 `only_normal` 和时间预算。
- **实测**：Windows 10、RX 7900 XT、DirectML：模型加载 7.0 s，1 s 窗纯推理 warmup 后约 15~17 ms（server 往返，torch-directml 的 col2im 有少量 CPU fallback 警告），实测 WASAPI 10 s 音频管线（第 3 s 切 AudioSep）：`audiosep_state=active, latency=1000.0 ms, calls=12, fallbacks=0, underruns=0, reanchors=0`，`audio_age_ms≈1081`。集成后的 Windows 模拟器 (模拟基带、无真实硬件) 也验证了选择 AudioSep 后自动拉起 GPU 服务、从 warming → active（calls≥1, latency=1000 ms）。
- **效果与局限（诚实结论）**：在对 30 s 实采电流噪声的测试中，流式谱减后的噪声能量可以大幅下降；在“真实噪声 + 合成语音 + 440/660/880 Hz 纯音”的 5 s 混合测试中，窗口 1 s 时语音基本保留，但纯音/音乐也会被误判成电流类噪声而显著分离。AudioSep 是零样本、关键词引导模型，不是“只去电流、其它一律保留”的通用仲裁器；把 AudioSep 当“语音优先/强力模式”，若更重视环境声应降低 `audio_ai_mix`（如 0.5~0.7）或关闭它，只用采样噪声谱减。当前 `audio_noise_reduce` 仍可叠加；想单独评估 AudioSep 可先关闭采样谱减。prompt 固定，后续要改需要重启 sidecar。
- **分发注意**：PyTorch/torch-directml/Python/AudioSep 源码与 checkpoint 许可各自独立；当前仅为用户本机实验部署，不应直接把 5.75 GB runtime 打进公开发行包。AudioSep 权重官方来源（Hugging Face Space `Audio-AGI/AudioSep/checkpoint`）的再分发许可需在对外发布前复核。
### 3.5 独立处理后音频录音（`audio_recorder.h/.cpp`）

- **入口**：Settings → 音频里的“独立音频录音（处理后 WAV）”→“开始录音 / 停止录音”。这是独立按钮，不依赖或改变 DVR 视频录像开关；只录当前选中的模拟音频源。切换音频源、关闭该源音频或退出程序会自动停止并保存。
- **取样点**：在音频工作线程完成 `post`（脉冲/断流静噪）、AudioSep、手动/AI 噪声画像谱减和 RNNoise 之后，在**监听音量与设备重采样之前**取样。因此调小耳机音量不影响录音音量，录像里听到的是当前所有处理后的声音；AudioSep 的约 1 秒延迟和高延迟预热也如实包含在监听流里，录音从按下按钮后开始接收输出块。
- **文件**：`dvr_folder()/Audio/PlayRX-audio-YYYYMMDD-HHMMSS.wav`（Windows 默认 `Videos\Play RX\Audio\`；sim 是 `build/dvr/Audio/`；与 DVR 影视目录分开，DVR 清理器不会把它当视频）。标准 44 字节 RIFF/WAVE 头，48 kHz、单声道、16-bit PCM。超过 ±1.0 的音频样值在写入 16-bit 时饱和；不跟随监听音量。WAV 32-bit RIFF 大小上限对应约 12.4 小时，接近上限会停止并报错。录音不是 MP4 内嵌音轨，也不会改变视频文件。
- **异步/不阻塞**：音频线程只把 float 样本复制到预先分配的 5 秒有界队列（`kMaxPendingFrames=240000`）；独立写线程负责打开文件、float→int16、写盘、停止时回填 RIFF/data 长度并关闭。磁盘跟不上时丢弃新样本并累加 `audio_record_dropped`，音频线程绝不等待磁盘；因此不会增加音频或视频的解析延迟。默认 5 秒队列上限只影响极端慢盘，录音正常时 dropped 应为 0。
- **API**：`POST /api/audio/record/start {}` 返回 `{"ok":true,"path":"..."}`；`POST /api/audio/record/stop {}` 请求停止并返回 `{"ok":true}`（保存异步完成）。要求当前音频源为模拟 feed 且 audio pipeline enabled/running；前一次文件仍在收尾时再次 start 返回 409。状态字段：`audio_record_active`（正在接收样本）、`audio_record_busy`（从 start 到 WAV 关闭/失败收尾）、`audio_record_frames`（已写入帧数；秒数 = frames/48000）、`audio_record_dropped`、`audio_record_path`（本次或最近一次路径）、`audio_record_error`。UI 的录音状态每秒轮询显示时长与最终路径。
- **局限**：只录当前音频源，不支持同时录制多路音频；不内嵌视频（后续可将处理后的 48 kHz 流编码 AAC 并写入 MP4 音轨）；WAV 没有时间戳/同步元数据，不能替代录像同步实现。切换音频源后旧文件的录音自动停止；新的音频源需重新按按钮。

### 3.6 可选手动残噪软削底、补偿增益和峰值保护（`audio_residual.h/.cpp`）

这是全部当前处理之后的可选后期阶段，默认关闭，**由自己的总开关独立控制，不受 AI 模式或噪声画像开关限制**：`post`、AudioSep、手动/AI 画像谱减、RNNoise 之后的输出都会进入它（可用于只开 AudioSep、只开 RNNoise 或完全不开画像降噪的场景）。总开关关闭时 10 ms 淡出，随后逐样本 dry；该阶段自身没有额外延迟。所有参数保存到设置并可实时改。

- **顺序**：`... → 手动/AI 噪声画像谱减 → 可选 AI（RNNoise 或 AudioSep）→ 残噪软削底 → 整体补偿增益 → 峰值保护 → 独立录音取样 → 监听音量/设备重采样`。AI 开着时，残噪阶段处理的是 AI 输出；AudioSep 的既有高延迟仍由其自身计入，残噪阶段不额外增加延迟。
- **手动参数**（`audio_res_*`）：
  - `audio_res_enabled`（默认 false）：这一阶段的总开关；关闭则 bit-exact dry、0 额外延迟。
  - `audio_res_threshold_db`（默认 −48，允许 −90…−6）：软削底阈值，单位 dBFS；输入 RMS 低于阈值才逐渐削减。
  - `audio_res_ratio`（默认 2.0，1…6）：向下扩展倍率；1 关闭削底；越大曲线越陡。
  - `audio_res_max_cut_db`（默认 18，0…40）：最大削减量；不会把声音硬静音。
  - `audio_res_attack_ms`（默认 2，0.1…50）：包络起音；`audio_res_release_ms`（默认 120，10…1000）：包络释放。包络对谱减后的功率做平滑，避免按瞬时样本误判。
  - `audio_res_makeup_db`（默认 0，0…18）：削底之后的整体补偿增益。
  - `audio_res_limiter_ceiling_db`（默认 −1，−24…−0.1）：峰值保护上限（dBFS）；`audio_res_limiter_release_ms`（默认 60，1…1000）：限幅增益恢复时间。
- **算法**：固定 4 dB 软拐点的向下扩展器。低于阈值时衰减为 `(1−1/ratio) × (threshold − level)`，限制在 `max_cut_db` 内；用起音/释放平滑功率包络。随后乘补偿增益，再做零延迟前馈峰值限幅：当前样本超过上限时立即把增益压到 `ceiling/peak`，之后按释放时间恢复，因此当前样本不会超过设定上限。没有前视、没有额外算法延迟；开关总开关用 `fade_ms` 交叉淡化。
- **读数**：`residual_active`、`residual_expander_gain_db`（本块削底平均增益，负 dB）、`residual_limiter_gain_db`（本块限幅最大衰减，负 dB）、`residual_input_rms_db`（进入残噪阶段、即当前处理链末端 RMS——可能是谱减后、RNNoise 后或 AudioSep 后；即使旁路也持续测量用于调阈值）、`residual_output_rms_db`（阶段输出 RMS）。UI 的音频页显示这些数值和当前是否旁路。
- **调参建议**：先在安静时看 `residual_input_rms_db`，把阈值设在它上方约 2–5 dB；再逐渐增加最大削减/倍率。补偿增益不提高信噪比—有声音时残余噪声也被同样放大，必须配合峰值保护上限，别把补偿拉到限幅持续重压。全部旁路会同时关闭本阶段；恢复默认值也会恢复本节默认值。
- **局限**：软削底只让低电平停顿更安静，不分离同时存在的语音和噪声；对强突发、音乐、轻声/提示音仍可能误伤。峰值保护是快速限幅而非母带压缩；阈值、补偿和上限都需要按实际听感调。

## 4. 指标怎么读（Settings → Audio / `/api/state` 的 `slots[i].audio`）

原有字段不变，下面是新增/变更：

| 字段 | 含义 |
|---|---|
| `post_state` | transport gate 的 `normal` / `mute`（旧 `critical` 保留但当前不进）；不存在的 `audio_gate` 默认关时恒为 normal |
| `post_gain` | 当前门增益（0 或 1；旧 critical_gain 不再使用） |
| `post_rms_db`, `post_hf_ratio` | 当前块 RMS(dBFS) / 归一化高频比，**只读诊断**，不影响静音 |
| `pulses_suppressed`, `gate_state_changes` | 脉冲限幅次数、transport gate 状态变更次数 |
| `underrun_fade_outs`, `underrun_fade_ins`, `gap_fades` | 欠载淡出/淡入、断流尾段计数 |
| `ai_state` | off / unavailable / warming / switching / active / bypassed / auto_bypass |
| `ai_available`, `ai_error` | 权重是否加载及错误 |
| `ai_mix`, `ai_latency_ms`, `ai_last_ms`, `ai_p99_ms`, `ai_calls`, `ai_fallbacks` | 干湿、10 ms 延迟（active 时 auto offset 计入）、耗时/P99、调用和自动旁路计数；旧锁存会在 5 s 后重试 |
| `noise_profile_ready`, `noise_capturing`, `noise_capture_progress`, `noise_error` | 背景噪声画像是否加载/正在采集/进度/错误 |
| `noise_active`, `noise_latency_ms`, `noise_mean_gain_db` | 谱减是否正在处理、10 ms 延迟（active 时计入 age）、最近平均每 bin 增益 dB |
| `audio_record_active`, `audio_record_busy`, `audio_record_frames`, `audio_record_dropped`, `audio_record_path`, `audio_record_error` | 独立处理后音频录音状态、已写帧数、队列溢出丢帧、WAV 路径与错误 |
| `residual_active`, `residual_expander_gain_db`, `residual_limiter_gain_db`, `residual_input_rms_db`, `residual_output_rms_db` | 残噪处理是否生效、削底平均/限幅最大衰减 dB、阶段输入/输出 RMS dBFS（AI开启时为AI输出） |
| `noise_ai_profile_ready`, `noise_ai_source_full`, `noise_ai_source_bytes`, `noise_ai_source_records`, `noise_ai_limit_bytes`, `noise_ai_error` | AI 独立画像是否就绪、源文件是否满/已用字节/记录数/上限/错误；`noise_profile_ready` 仍是手动源 |
| `audio_age_ms`, `av_offset_ms` | active 时包含 RNNoise 10 ms 和/或采样谱减 10 ms 的算法延迟 |

`audio_noise_reduce`/`audio_noise_strength`/`audio_noise_floor` 均可实时改并保存；其余旧阈值 `audio_gate_open_db`/`_mute_db`/`_hf_*`/`_critical_gain` 仍在设置文件里加载但当前对处理无效（不参与门控）。
## 5. 验证结果

### 5.1 Linux 自测（WSL Ubuntu 22.04，AMD Ryzen 7 5800X）

`bash tests/audio/run.sh`（也可 CMake `-DARX_BUILD_AUDIO_TESTS=ON` 后跑 `build-audio/playrx_audio_selftest`）：**1016 项检查，0 失败**。覆盖：

- 残噪阶段 `ResidualEnhancer`：关闭或不允许 bit-exact dry；低于阈值正弦的输出 RMS 比≈0.44；正常电平增益≈1；+6 dB 补偿实测≈1.995；+18 dB 补偿并用 −6 dBFS 上限时峰值≈0.501187 且限幅增益≈−18 dB；总开关关闭淡出后恢复 bit-exact dry；旁路时仍测量阶段输入 RMS。

- 独立录音 `AudioRecorder`：96000 帧正弦输入的 WAV 头/48000/16-bit/mono 写盘与幅度（峰值≈0.500）、stop 收尾、二次录音计数重置；真实 `AudioPipeline` 的 2.5 s 合成解调流程通过录音队列得到 119040 帧、0 丢帧、最终 WAV 存在且 `audio_record_error` 为空。

- 解调/基带环/PCM 环/漂移闭环/整条 pipeline 仍通过：1 kHz 0.7998、3 kHz 0.2000、另一副载波泄漏 0.00000；30 分钟 ±1000 ppm 闭环 0 underrun/reanchor/drop。
- `PostProcessor`：gate off + pulse off 第一块 `memcmp` bit-exact；白噪/小声/干净音在 gate 关闭或侧链健康时都保持 NORMAL/gain=1（不再被 RMS/HF 静音）；只有 carrier/video sidechain 失效才在 hold 后 MUTE；侧链恢复即解除；欠载淡入淡出和 gap 尾段计数正确；脉冲限幅 0.5 单样尖峰压到约 0.05、持续 0.8 正弦零误触发。
- 独立 600 s 捕获测试：30000 个 960-帧块全部收入（28.8M floats），后台分析与画像落盘约 0.75 s。1800 s 满载测试：90000 个 960-帧块（86.4M floats）全部收入，后台分析约 2.28 s 后 profile_ready=true，进程峰值 RSS 约 342 MB，音频线程不阻塞。用户实机用 600 s 全帧画像反馈“非常惊艳，基本听不到电流噪声”，仅偶发爆发与画像外噪声有残留；随后上限提高到 1800 s。
- `SpectralNoiseReducer`：无 profile 时 bit-exact dry；20 s 噪声捕获走异步分析（采样结束立即返回、`analyzing=true`，后台约 2000 FFT）→ 44 字节头+513 float 的 profile 保存/重载；对稳态白噪 RMS 比 0.316（均值增益−13.3 dB）；关闭淡出后 bit-exact；WOLA 恒等重建误差 2.44e-6，确认 **480 帧延迟/10 ms**；`only_normal`/gate 关与 AI 的联动已修；超时锁存通过改预算会清除并回到 active。
- `PcmOutputState`：预填淡入、部分欠载淡出/重计帧、重预填再次淡入。
- 整条 pipeline 干净基带：`post_state=normal,gain=1.000,post_rms_db=-4.7,post_hf_ratio=0.013,ai_state=off`。

### 5.2 Windows 与实机音频

- 真实运行实例调查：安装版 09:06 启动，在运行中抓到 `post_state=mute,gain=1,post_hf_ratio≈0.85~0.96`，以及 `ai_state=auto_bypass, ai_fallbacks=1` 且把超时从 5 ms 改到100 ms 后仍锁存（旧逻辑）。确认了“开 Hiss gate 后锁死无声”和“RNNoise 其实没在工作”两个原因。
- 通过 WASAPI loopback 实采运行中输出（先 volume50 取噪声/再用 volume20、关闭 pulse/gate/AI 取无削波 raw PCM）：30.06 s、1442880 帧、峰值 0.717、RMS −30.1 dBFS、无削波；安静秒约 −40 dBFS。频谱宽带集中在 3–16 kHz（12–16 kHz 占约30%）；按安静一半帧生成的 profile 离线回放：alpha=1.5/floor=.12 时安静秒额外衰减约 7~13 dB，合成的 1k/3k 测试音幅度基本不变。生成 `noise_profile.bin` 已放到 `%APPDATA%\Play RX` 供新版本自动读取（也可在 UI 重新“开始采样”）。
- Windows 新构建 WASAPI 实时 harness（10 s，合成干净基带，前3 s纯DSP→RNNoise）：`underruns=0, reanchors=0, tap/pcm drops=0, post_state=normal, gain=1.000`，`ai_state=active, ai_fallbacks=0, ai_p99≈1.86 ms, load≈0.23 核`；AI active 后 `audio_age` 比纯 DSP 高 10 ms。加入栅栏/采样谱减的编译也通过。
- Linux 模拟器端到端（仅视频、无副载波合成录波）：默认 `audio_gate=false` 时高频噪声也保持 `post_state=normal,gain=1`；`POST /api/audio/noise/capture` → profile ready 持久化；谱减自动 active，`noise_mean_gain_db≈−13.2 dB, noise_latency_ms=10, underruns 0`；关闭后 `noise_active=false`，无重启。UI 语法检查（node --check）通过；音频卡、指标、按钮和状态已全部中文化；UI 只剩 Off / RNNoise。
- 实机还曾一次观察到音频线程在改设置后不再消费（tap ring 104.86 ms 满、blocks 停、tap_drops 增长），用 feed off/on 才恢复。已加入主线程 watchdog：音频开启且 input_chunks 增长、blocks 3 s 不增长时只重启该 feed 的音频 worker（新日志 `audio: worker made no progress...`），无需重启软件。
- Windows 安装包校验内含 `PlayRX.exe`、`rnnoise_weights.bin`、新 `web/app.js`、`licenses/RNNoise-*`、驱动辅助文件；未实际执行安装器。

**局限**：WSL 没有真实声卡；真实 WASAPI 的试听、长时间同步仍需用户装新包验证。谱减是单路 PSD 画像，不是真盲分离，安静段可压 7~13 dB，对非平稳高能量突发（房间声/宝宝/手机被 VTX 话筒拾入）作用有限；如果噪声随环境变化，重新“开始采样”（最长1800秒）。AI 模式为关闭 / RNNoise / AudioSep（见 3.4）；RNNoise 仅作为可选语音后级，超时是软超时。旧 `gate_*` 阈值设置现已被忽略，UI 已删除它们以消除误导。
## 6. 本机 GCC 11 构建兼容（与音频功能无关但为了能构建/启动）

这台 WSL 的 GCC 11 对上游最新代码有三处不兼容，默认干净构建会失败或启动崩溃；本项目做了最小本地修补，
不改算法语义：

1. `third_party/kepyur/native/dsp/hdz/vec.h` 和 `third_party/fpvdroid/native/dsp/vec.h` 使用 Clang 的
   `__builtin_shufflevector`。新增 `src/platform/compat/gcc_shufflevector.h`，在两个 vec.h 中 include：
   GCC 下用 `__builtin_shuffle` + `int32` 掩码向量实现同样的四通道重排；Clang 下不参与。
2. `src/radio/combine.cpp` 的 `Known known[std::size(_known)]` GCC 11 不接受为常量数组界，改成 `Known known[3]`（数组就是 3 项）。
3. 全局 `arx::LiveOut g_live` 在 `main()` 前启动线程并调用 `perf::name_thread`，GCC 11 的静态初始化顺序会先跑它、
   后构造 perf 的全局 map 而 crash。改为 `live_out()` 函数内 static 懒构造；`::LiveOut` 的用法改为 `live_out()`。

本机为构建还临时做了（**不在仓库里**）：在 `/home/apm/playrx-deps` 里本地解包了 libturbojpeg / libusb 的开发文件，
pip 安装 cmake/ninja 到 `~/.local`（sudo 需要密码，未系统级安装）。正常 `linux/install.sh` 的用户不需要这些手工步骤。

## 7. 文件清单

新增：
- `src/audio/audio_ring.h` — BasebandRing / PcmRing
- `src/audio/audio_demod.h/.cpp` — 解调链
- `src/audio/audio_drift.h/.cpp` — 漂移控制器 / 三次分数重采样器
- `src/audio/audio_post.h/.cpp` — 脉冲限幅 + fail-open transport squelch（旧 Hiss/weak-signal gate 已移除）
- `src/audio/audio_spectral.h/.cpp` — 背景噪声画像采样、持久化、sqrt-Hann WOLA 谱减（10 ms）
- `src/audio/audio_recorder.h/.cpp` — 独立处理后音频录音：有界队列 + 异步 48 kHz/16-bit mono WAV 写线程
- `src/audio/audio_residual.h/.cpp` — 可选手动残噪软削底 + 补偿增益 + 零延迟前馈峰值保护
- `src/audio/audio_audiosep.h/.cpp` — 实验性 AudioSep GPU sidecar 的异步 TCP 前端（1 s 窗 / 0.5 s hop、Hann 重叠平均）；模型与 Python runtime 在 `%APPDATA%\Play RX\audiosep`
- `src/audio/audio_ai.h/.cpp` — RNNoise 装载、统一 AI 阶段、干湿混合、切换淡入淡出、软超时自动旁路
- `src/audio/audio_output.h/.cpp` — PcmOutputState / PcmRing 消费者 / AudioOutput（含欠载淡入淡出）
- `src/audio/miniaudio_impl.cpp` — miniaudio 单头实现
- `src/audio/audio_pipeline.h/.cpp` — 线程、抽头、固定块、状态 JSON
- `src/platform/compat/gcc_shufflevector.h` — GCC 11 构建兼容
- `tests/audio/audio_selftest.cpp`, `tests/audio/run.sh`
- `third_party/miniaudio/miniaudio.h`, `LICENSE` — vendored miniaudio 0.11.26
- `third_party/rnnoise/` — RNNoise 固定提交源码、BSD-3-Clause COPYING、模型权重与来源说明
- 本文件

接入/修改：
- `src/radio/radio.h/.cpp` — `set_audio` (含完整 AudioConfig), `audio_status_json`, `AudioPipeline` 所有；DSP 两路抽头；close 时 shutdown；`_video_decode_age_ms` 与视频锁定 sidechain 原子更新。
- `src/app/main.cpp` — 所有 `audio_*` 设置保存/加载/apply；`POST /api/audio/noise/capture`；状态 JSON；每拍配置；音频 worker 3 s stall watchdog。
- `web/app.js` — Settings → Audio 新卡片、实时指标、DSP/AI 参数与重置默认。
- `CMakeLists.txt` — `${AUDIO_SOURCES}`，`arx_rnnoise` 静态库与 `rnnoise_weights.bin` 复制，include 目录，`ARX_BUILD_AUDIO_TESTS` 选项。

子模块 `third_party/kepyur` 还按官方 README 应用了 `patches/` 并切到 wifi-sdr 的 `9433c1f`（这是构建原项目的前提，不是本音频功能自己的改动）；这部分的 `hdz/vec.h` 多了上面的兼容 include。
