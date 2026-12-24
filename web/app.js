// AnalogRX app: shell (race bar, navigation) and views. Talks to the engine over the JSON API.
import {$, $$, esc, get, post, toast, ask, copy, fit, cssVar, every, video, multiSelect, events} from './arx.js';
import {logFor, cmpVer} from './changelog.js';
import {t, formatList, getSavedLanguage, setLanguagePreference, supportedLanguages, AUTO} from './i18n.js';
import {view as analyserView} from './analyser.js';
import {showDriverSteps, simpleSteps, driverFiles, copyText} from './driver.js';

// ---------------------------------------------------------------- shared state
const S = {state: null, race: null, channels: [], settings: {bands: ['R']}};
const BANDS = [
  {value: 'R', label: t("app.bands.label.raceband"), hint: 'R1–R8'},
  {value: 'F', label: 'Fatshark / ImmersionRC', hint: 'F1–F8'},
  {value: 'A', label: 'Boscam A', hint: 'A1–A8'},
  {value: 'B', label: 'Boscam B', hint: 'B1–B8'},
  {value: 'E', label: 'Boscam E', hint: 'E1–E8'},
  {value: 'L', label: t("app.bands.label.lowband"), hint: 'L1–L8 · 5362–5621 MHz'},
];
const listeners = new Set();  // views re-render from S on every poll
const leagueListeners = new Set();  // views showing the pilot list or events: reload on a league change
const onLeague = fn => (leagueListeners.add(fn), () => leagueListeners.delete(fn));
const onState = fn => (listeners.add(fn), () => listeners.delete(fn));
// someone is typing or choosing inside `box` (an input, list or text box has focus): don't redraw it under them.
// A clicked button keeps focus too, but must not stop a redraw (a removed pilot stayed listed, a struck lap unstruck)
const editing = box => !!box && box.contains(document.activeElement) && document.activeElement.matches('input, select, textarea');

async function pollState() {
  const [state, race] = await Promise.all([get('/api/state'), get('/api/race')]);
  S.state = state;
  S.race = race;
  S.flow = {phase: 'idle', pilots: []};
  renderBar();
  for (const fn of listeners) fn();
}

const STATE_LABEL = {
  locked: [t("app.state_label.locked.locked"), 'pill-good'], no_signal: [t("app.state_label.no_signal.no_signal"), 'pill-warn'], opening: [t("app.state_label.opening.opening_adapter"), 'pill-accent'],
  starting: [t("app.state_label.starting.starting"), 'pill-accent'], lost: [t("app.state_label.lost.lost"), 'pill-warn'],
  no_adapter: [t("app.state_label.no_adapter.no_adapter"), 'pill-bad'], reconnecting: [t("app.state_label.reconnecting.reconnecting"), 'pill-warn'], error: [t("app.state_label.error.adapter_error"), 'pill-bad'], closed: [t("app.state_label.closed.closed"), ''],
  paused: [t("app.state_label.paused.paused"), ''],
  analyser: [t("app.state_label.analyser.signal_analyser"), 'pill-accent'],
  timing: [t("app.state_label.timing.timing_only"), 'pill-good'], rotorhazard: ['RotorHazard', 'pill-good'],
  usb_live: [t("app.state_label.usb_live.usb_video"), 'pill-good'], usb_wait: [t("app.state_label.usb_wait.usb_no_picture"), 'pill-warn'], usb_error: [t("app.state_label.usb_error.usb_video_error"), 'pill-bad'],
  net_live: [t("app.state_label.net_live.feed_node"), 'pill-good'], net_wait: [t("app.state_label.net_wait.feed_node_no_picture"), 'pill-warn'], net_error: [t("app.state_label.net_error.feed_node_not_reached"), 'pill-bad'],
};
// Slots: where a slot's pictures come from (the adapter, or a capture device such as a USB video receiver)
let CAPTURES = [];
const loadCaptures = () => get('/api/captures').then(l => { CAPTURES = Array.isArray(l) ? l : []; }).catch(() => {});
function videoOpts(p) {
  const cur = p.video || '';
  let o = `<option value="" ${cur ? '' : 'selected'}>${t("app.videoopts.adapter")}</option>`;
  const kind = id => (String(id).startsWith('net:') ? 'network' : 'usb');  // a feed node on the network, or a USB device
  const kindLabel = value => value === 'network' ? t("app.videoopts.kind.network") : 'USB';
  for (const c of CAPTURES) o += `<option value="${esc(c.id)}" ${c.id === cur ? 'selected' : ''}>${kindLabel(kind(c.id))} · ${esc(c.name)}</option>`;
  if (cur && !CAPTURES.some(c => c.id === cur)) {
    const name = `${kindLabel(kind(cur))} · ${p.video_name || t("app.videoopts.device")}`;
    const reason = kind(cur) === 'network' ? t("app.videoopts.not_heard") : t("app.videoopts.not_plugged_in");
    o += `<option value="${esc(cur)}" selected>${esc(t("app.videoopts.unavailable", {name, reason}))}</option>`;
  }
  return o;
}
// an adapter's name for people: the one given on Adapters & scan, else "Adapter <USB port>"
const adapterName = id => { const a = S.state?.adapters?.find(x => x.id === id); return a?.label || (id ? t("app.adaptername.adapter", {id}) : ''); };
// Slots: the adapter picker for a slot (Auto, or one adapter by its USB port)
function adapterOpts(p) {
  const ads = S.state?.adapters || [];
  const cur = p.pin || '';
  let o = `<option value="" ${cur ? '' : 'selected'}>${t("app.adapteropts.auto")}${!cur && p.adapter ? ' · ' + esc(adapterName(p.adapter)) : ''}</option>`;
  for (const a of ads) o += `<option value="${esc(a.id)}" ${a.id === cur ? 'selected' : ''}>${esc(a.label || t("app.adapteropts.o.adapter", {id: a.id}))}${a.label ? ' · ' + esc(a.id) : ''}</option>`;
  if (cur && !ads.some(a => a.id === cur)) o += `<option value="${esc(cur)}" selected>${esc(t("app.adapteropts.not_plugged_in", {name: adapterName(cur)}))}</option>`;
  return o;
}
const statePill = s => {
  const [label, c] = STATE_LABEL[s.state] || [s.state || '?', ''];
  return `<span class="pill ${c}">${esc(label)}</span>`;
};
const stateText = state => STATE_LABEL[state]?.[0] || state || '';
function localizeAdapterUser(user) {
  if (!user) return '';
  const rx = S.state?.edition === 'rx';
  if (user === 'free') return t("app.adapters.free");
  if (user === 'spare') return t("app.adapters.spare");
  if (user === 'scan') return t("app.adapters.scanning");
  const m = /^pilot (\d+)(?: \(chosen by pilot (\d+)\))?$/.exec(user);
  if (!m) return user;
  const who = n => t(rx ? "app.adapters.feed_n" : "app.adapters.pilot_n", {n});
  return m[2] ? t("app.adapters.chosen_by", {user: who(m[1]), by: who(m[2])}) : who(m[1]);
}
function localizeVideoFormat(format) {
  if (!format) return '';
  const m = /^node slot (\d+)(?: · (.+))?$/.exec(format);
  if (!m) return format;
  return m[2]
    ? t("app.video_format.node_slot_state", {slot: m[1], state: stateText(m[2])})
    : t("app.video_format.node_slot", {slot: m[1]});
}
function localizeShareNote(note, noun) {
  if (!note) return '';
  let m = /^Timed together with ([^.]+)\. (.+)$/.exec(note);
  if (m) return t("app.share_note.timed_with", {channel: m[1], note: localizeShareNote(m[2], noun)});
  if (note === "Video from a USB device. No adapter is free to time this pilot's laps: plug in another adapter, use RotorHazard, or add laps by hand.")
    return t("app.share_note.usb_no_adapter", {noun});
  m = /^Waiting for its chosen adapter "(.+)" \(not plugged in, or in another USB port\)\. Or set Adapter to Auto\.$/.exec(note);
  if (m) return t("app.share_note.waiting_not_plugged", {adapter: m[1]});
  m = /^Waiting for its chosen adapter "(.+)" to be free\.$/.exec(note);
  if (m) return t("app.share_note.waiting_free", {adapter: m[1]});
  m = /^(.+) is (\d+) MHz from the nearest pilot \(([^)]+)\): too far apart to share an adapter \(up to (\d+) MHz\)\. Use neighbouring channels, or plug in another adapter\.$/.exec(note);
  if (m) return t("app.share_note.too_far", {channel: m[1], mhz: m[2], nearest: m[3], span: m[4], noun});
  m = /^The adapter timing (.+) already covers as much of the band as it can \((\d+) MHz\)\. Plug in another adapter, or move pilots onto channels closer together\.$/.exec(note);
  if (m) return t("app.share_note.adapter_covers", {channels: m[1], span: m[2], noun});
  return note;
}
const POWER_MODE_KEYS = {
  'best power efficiency': 'app.power_mode.best_power_efficiency',
  'best performance': 'app.power_mode.best_performance',
  'balanced': 'app.power_mode.balanced',
};
const POWER_PLAN_KEYS = {
  'Balanced': 'app.power_plan.balanced',
  'High performance': 'app.power_plan.high_performance',
  'Power saver': 'app.power_plan.power_saver',
  'Ultimate Performance': 'app.power_plan.ultimate_performance',
};
const PERF_THREAD_KEYS = {
  'engine': 'app.perf_thread.engine',
  'window + engine': 'app.perf_thread.window_engine',
  'window': 'app.perf_thread.window',
  'low latency window': 'app.perf_thread.low_latency_window',
  'web server': 'app.perf_thread.web_server',
  'web requests': 'app.perf_thread.web_requests',
  'live events': 'app.perf_thread.live_events',
  'video MJPEG': 'app.perf_thread.video_mjpeg',
  'video to OBS': 'app.perf_thread.video_obs',
  'video to app': 'app.perf_thread.video_app',
  'feed node out': 'app.perf_thread.feed_node_out',
  'USB video capture': 'app.perf_thread.usb_video_capture',
  'DVR housekeeping': 'app.perf_thread.dvr_housekeeping',
  'radio': 'app.perf_thread.radio',
};
const localizePowerMode = mode => POWER_MODE_KEYS[mode] ? t(POWER_MODE_KEYS[mode]) : mode;
const localizePowerPlan = plan => POWER_PLAN_KEYS[plan] ? t(POWER_PLAN_KEYS[plan]) : plan;
const localizeThreadName = name => PERF_THREAD_KEYS[name] ? t(PERF_THREAD_KEYS[name]) : name;
const localizeNodeName = name => name === 'Feed node' ? t("app.node.default_name") : name;
const localizeAdapterName = name => {
  const m = /^Simulated adapter (\d+)$/.exec(name || '');
  return m ? t("app.adapters.simulated_n", {n: m[1]}) : name;
};
const localizeSlotName = name => {
  const m = /^Pilot (\d+)$/.exec(name || '');
  return m ? t(S.state?.edition === 'rx' ? "app.adapters.feed_n" : "app.adapters.pilot_n", {n: m[1]}) : name;
};
const ERROR_TEXT = {
  'WSAStartup failed': 'app.error.wsa_startup',
  'socket() failed': 'app.error.socket_failed',
  'no socket': 'app.error.no_socket',
  'adapter not found': 'app.error.adapter_not_found',
  'permission denied opening the adapter (udev rule missing?)': 'app.error.adapter_permission',
  'claim failed (adapter busy?)': 'app.error.adapter_busy',
  'adapter busy': 'app.error.adapter_busy',
  'the fd is not the requested adapter': 'app.error.adapter_wrong',
  'libusb_init failed': 'app.error.libusb_init',
  'CreateRadio failed': 'app.error.create_radio',
  'USB video devices are only supported on Windows so far': 'app.error.usb_video_windows_only',
  'Media Foundation did not start': 'app.error.media_foundation',
  'The device is not plugged in, or another program is using it': 'app.error.capture_unplugged_or_busy',
  'Could not read from the device': 'app.error.capture_read',
  "The device's picture format cannot be converted": 'app.error.capture_format',
  'The device reports no picture size': 'app.error.capture_size',
  'The device stopped (unplugged?)': 'app.error.capture_stopped',
  'not a network address': 'app.error.net_address',
  'the node stopped sending': 'app.error.node_stopped',
  'the node closed the connection': 'app.error.node_closed',
  'the node refused the stream': 'app.error.node_refused',
  'the stream stopped': 'app.error.stream_stopped',
  'no H.264 encoder: install ffmpeg (sudo apt install ffmpeg)': 'app.error.no_h264_ffmpeg',
  'no H.264 encoder on this PC': 'app.error.no_h264',
  'could not start ffmpeg': 'app.error.ffmpeg_start',
  'ffmpeg stopped': 'app.error.ffmpeg_stopped',
  'ffmpeg is not installed (sudo apt install ffmpeg)': 'app.error.ffmpeg_missing',
  'the H.264 encoder refused the format': 'app.error.h264_format',
  'no picture buffer from the encoder': 'app.error.encoder_buffer',
  'the connection closed': 'app.error.rtmp_closed',
  'the server did not answer': 'app.error.rtmp_no_answer',
  'the server closed the connection': 'app.error.rtmp_closed_by_server',
  'bad chunk': 'app.error.rtmp_bad_chunk',
  'message too large': 'app.error.rtmp_large',
  'not an rtmp:// address': 'app.error.rtmp_address',
  'handshake failed': 'app.error.rtmp_handshake',
  'no SPS / PPS': 'app.error.rtmp_sps',
  'PlayLeagueCam.dll not found beside the app': 'app.error.vcam_dll',
  'the cameras could not be registered': 'app.error.vcam_register',
  'Low latency mode is Windows only': 'app.error.lowlat_windows_only',
  'That PC is not in feed node mode (Feed node in its side menu)': 'app.error.node_mode_required',
  'The feed node has no free slot': 'app.error.node_no_slot',
  'busy': 'app.error.busy',
  'could not create the window': 'app.error.lowlat_window',
  'no Direct3D 11 device': 'app.error.lowlat_d3d',
  'DXGI 1.2 is missing (Windows 8 or newer needed)': 'app.error.lowlat_dxgi',
  'could not create the swap chain': 'app.error.lowlat_swap',
  'd3dcompiler_47.dll is missing': 'app.error.lowlat_compiler',
  'could not compile the shaders': 'app.error.lowlat_shaders',
  'the graphics device was lost: open low latency again': 'app.error.lowlat_lost',
  'Unknown': 'app.error.unknown',
  'unknown error': 'app.error.unknown',
  'failed': 'app.error.failed_short',
};
const ERROR_WHAT = {
  'creating the file': 'app.error.what.creating_file',
  'setting up H.264': 'app.error.what.setting_up_h264',
  'setting the picture format': 'app.error.what.setting_picture_format',
  'starting to write': 'app.error.what.starting_to_write',
  'writing a picture': 'app.error.what.writing_picture',
  'MFStartup': 'app.error.what.mfstartup',
  'starting the H.264 encoder': 'app.error.what.starting_h264_encoder',
  "the encoder's output format": 'app.error.what.encoder_output_format',
  "the encoder's input format": 'app.error.what.encoder_input_format',
  'preparing the picture': 'app.error.what.preparing_picture',
  'encoding': 'app.error.what.encoding',
  'the H.264 encoder': 'app.error.what.h264_encoder',
};
function localizeError(message) {
  if (!message) return '';
  let m;
  if (m = /^slot (\d+): (.+)$/.exec(message))
    return t("app.error.slot", {slot: m[1], detail: localizeError(m[2])});
  if (m = /^port (\d+) is in use$/.exec(message))
    return t("app.error.port_in_use", {port: m[1]});
  if (m = /^can(?:'t|not) find (.+)$/.exec(message))
    return t("app.error.cant_find_host", {host: m[1]});
  if (m = /^no answer from (.+?):(\d+)(?: \((.+)\))?$/.exec(message)) {
    const hint = m[3] === 'is it on, in feed node mode, with other devices allowed?' ? t("app.error.hint.feed_node") : m[3];
    return hint ? t("app.error.no_answer_hint", {host: m[1], port: m[2], hint}) : t("app.error.no_answer", {host: m[1], port: m[2]});
  }
  if (m = /^the node said (\d+)$/.exec(message))
    return t("app.error.node_status", {code: m[1]});
  if (m = /^the drive with the recordings folder isn't there \((.+)\)$/.exec(message))
    return t("app.error.dvr_drive", {drive: m[1]});
  if (m = /^can't use the recordings folder: (.+)$/.exec(message))
    return t("app.error.dvr_folder", {detail: m[1]});
  if (m = /^creating the file: (.+)$/.exec(message))
    return t("app.error.dvr_creating_file", {detail: localizeError(m[1])});
  if (m = /^starting the file: (.+)$/.exec(message))
    return t("app.error.dvr_starting_file", {detail: localizeError(m[1])});
  if (m = /^writing: (.+)$/.exec(message))
    return t("app.error.dvr_writing", {detail: localizeError(m[1])});
  if (m = /^libusb_wrap_sys_device: (.+)$/.exec(message))
    return t("app.error.libusb_wrap", {detail: m[1]});
  if (m = /^libusb_open: (.+)$/.exec(message))
    return t("app.error.libusb_open", {detail: m[1]});
  if (m = /^the server refused \((.+)\)$/.exec(message))
    return t("app.error.rtmp_refused", {detail: m[1]});
  if (m = /^no answer from the server \(waiting for (.+)\)$/.exec(message))
    return t("app.error.rtmp_waiting", {detail: m[1]});
  if (m = /^nothing listening at (.+), or the receiver stopped$/.exec(message))
    return t("app.error.trackside_not_listening", {url: m[1]});
  if (m = /^nothing listening on (.+)$/.exec(message))
    return t("app.error.rtmp_not_listening", {address: m[1]});
  if (m = /^cannot open (.+)$/.exec(message))
    return t("app.error.sim_open", {path: m[1]});
  if (m = /^short read: (.+)$/.exec(message))
    return t("app.error.sim_read", {path: m[1]});
  if (m = /^(.+) failed \((0x[0-9a-f]+|\d+)\)$/i.exec(message)) {
    const what = ERROR_WHAT[m[1]] ? t(ERROR_WHAT[m[1]]) : m[1];
    return t("app.error.failed", {what, code: m[2]});
  }
  const key = ERROR_TEXT[message];
  return key ? t(key) : message;
}
// two-antenna video: what each antenna adds (the radio's last second)
function abInfo(p) {
  const d = p.ab;
  if (!d || !d.on) return `<span class="faint">${t("app.abinfo.off")}</span>`;
  const fu = S.settings.antennas === 'fusion' && p.system !== 'hdzero';
  if (d.snr_a <= -99) return `<span class="faint">${t("app.abinfo.on")}</span>`;
  if (d.snr_a < 0 && d.snr_b < 0) return `<span class="faint">${t("app.abinfo.on_no_signal")}</span>`;
  const share = Math.round(d.b_share * 100);
  const gain = d.snr_c - Math.max(d.snr_a, d.snr_b);
  const tip = t("app.abinfo.tip", {a: d.snr_a.toFixed(1), b: d.snr_b.toFixed(1), combined: d.snr_c.toFixed(1), fade: (d.a_fade * 100).toFixed(0)})
    + (d.a_fade > 0 ? ' ' + t("app.abinfo.tip.rescued", {pct: Math.round(d.rescued * 100)}) : '')
    + (fu ? ' ' + t("app.abinfo.tip.fusion", {pct: Math.round((d.fused || 0) * 100)}) : '');
  const cls = d.coherence < 0.1 && d.snr_b < 0 ? 'pill-warn' : 'pill-good';
  const txt = d.coherence < 0.1 && d.snr_b < 0 ? t("app.abinfo.txt.b_hears_nothing") : `B ${share}% · +${Math.max(0, gain).toFixed(1)} dB`;
  return `<span class="pill ${cls}" title="${esc(tip)}">${txt}</span>`;
}
// Record signal: how long. Analog at 20 MS/s gets more, to catch a picture breaking up; the rest is twice the data
const recSecs = p => p.system === 'hdzero' || S.settings.msps === 40 ? 1 : 3;
// How an adapter's two antennas are used (settings antennas): the Live page and Settings → Receivers
const ANT_OPTIONS = `<option value="diversity">${t("app.ant_options.diversity")}</option><option value="fusion">${t("app.ant_options.fusion")}</option><option value="fpvdroid">${t("app.ant_options.fpvdroid")}</option><option value="off">${t("app.ant_options.off")}</option>`;
const antToast = () => ({diversity: t("app.anttoast.diversity.diversity_both_antennas_combined"), fusion: t("app.anttoast.fusion.fusion_both_antennas_cleaned_up_and_combined"), fpvdroid: t("app.anttoast.fpvdroid.fpvdroid_its_own_decoder_both_antennas"), off: t("app.anttoast.off.one_antenna_antenna_a_only")})[S.settings.antennas]
  + (S.settings.diversity && !isRx() ? ' ' + t("app.anttoast.timing_uses_best_of_a_b") : '');
const usedSlots = () => (S.state ? S.state.slots.filter(s => s.used) : []);
const raceOf = n => S.race?.pilots[n - 1];

// <option>s for a channel picker: the bands enabled in Settings, plus the current channel if it is in a band
// that has since been turned off. Values are channel names ("R7"); data-mhz carries the frequency.
// hdz: an HDZero pilot's picker: Raceband only (HDZero transmits on R1..R8 alone)
function channelOptions(mhz, name = '', hdz = false) {
  const on = hdz ? new Set(['R']) : new Set(S.settings.bands);
  const all = hdz ? S.channels.filter(c => c.band === 'R') : S.channels;
  let cur = all.find(c => c.name === name && Math.abs(c.mhz - mhz) < 3);
  if (!cur && mhz) {
    const near = [...all].sort((a, b) => Math.abs(a.mhz - mhz) - Math.abs(b.mhz - mhz) || on.has(b.band) - on.has(a.band));
    cur = near.find(c => on.has(c.band) && Math.abs(c.mhz - mhz) < 3) || near[0];
  }
  const list = all.filter(c => on.has(c.band) || c === cur);
  if (!cur) cur = list[0];
  return list.map(c => `<option value="${esc(c.name)}" data-mhz="${c.mhz}" ${c === cur ? 'selected' : ''}>${on.has(c.band) ? `${esc(c.name)} · ${c.mhz}` : esc(t("app.channeloptions.band_off", {name: c.name, mhz: c.mhz}))}</option>`).join('');
}
const chosen = select => ({channel: select.value, mhz: Number(select.selectedOptions[0]?.dataset.mhz)});


// Windows Update can put Realtek's own Wi-Fi driver on a receiver adapter (it outranks WinUSB): the adapter then
// shows at USB 2, "too slow", and never opens. A banner says so on every page; the steps (driver.js) are on the
// Adapters page.
const copyRow = c => `<div class="drv-cmd"><code class="mono">${esc(c)}</code><button class="btn btn-sm" data-copy="${esc(c)}">${t("app.copyrow.copy")}</button></div>`;
function copyClick(e) {
  const b = e.target.closest('[data-copy]');
  if (b) copyText(b.dataset.copy);
}
function openDriverHelp() {
  const d = $('#drv-help');
  if (d) d.open = true, d.scrollIntoView({block: 'start'});
}
document.addEventListener('click', e => { if (e.target.closest('a[href="#/adapters/driver"]')) openDriverHelp(); });  // (already on that page)
function renderDriverWarn() {
  const box = $('#drv-warn'), probs = S.state?.driver_problems || [];
  const sig = JSON.stringify(probs);
  if (box.dataset.sig === sig) return;
  box.dataset.sig = sig;
  box.classList.toggle('hidden', !probs.length);
  if (!probs.length) { box.innerHTML = ''; return; }
  const infs = driverFiles(S.state);
  const who = probs.map(p => `<b>${esc(p.name || 'RTL8812BU')}</b>${p.port ? ` <span class="faint">${t("app.renderdriverwarn.port", {port: esc(p.port)})}</span>` : ''}`).join(', ');
  box.innerHTML = `<div class="drv-row"><div><div class="drv-head">${probs.length > 1 ? t("app.renderdriverwarn.many_adapters", {count: probs.length}) : t("app.renderdriverwarn.one_adapter")}</div>
    <div>${t("app.renderdriverwarn.body", {
      who,
      files: infs.length ? ' ' + t("app.renderdriverwarn.file_to_remove", {files: `<b class="mono">${infs.map(esc).join(', ')}</b>`}) : '',
    })}</div></div>
    <a class="btn btn-primary" href="#/adapters/driver">${t("app.renderdriverwarn.show_steps")}</a></div>`;
}


// ---------------------------------------------------------------- race bar + shell
function renderBar() {
  const st = S.state;
  $('#sim-pill').classList.toggle('hidden', !st.sim);
  $('#foot').innerHTML = `${t("app.renderbar.footer", {feeds: usedSlots().length, adapters: st.adapters.length})}<br>` +
    `OBS: <span class="mono">localhost:${st.port}</span>` + (st.feed_error ? `<br><span style="color:var(--bad)">${esc(localizeError(st.feed_error))}</span>` : '');
  renderDriverWarn();
}

function immersive(on, slot) {
  const was = document.body.classList.contains('immersive');
  on = on ?? !was;
  document.body.classList.toggle('immersive', on);
  if (on !== was) {
    // the app window: borderless full screen (a native toggle); a browser: the page's own full screen
    if (window.arxFullscreen) window.arxFullscreen();
    else if (on) document.documentElement.requestFullscreen?.().catch(() => {});
    else if (document.fullscreenElement) document.exitFullscreen?.().catch(() => {});
  }
  if (on && location.hash.split('/')[1] !== 'live') location.hash = slot ? `#/live/${slot}` : '#/live';
  setTimeout(() => window.dispatchEvent(new Event('resize')), 50);
}
// a browser left its own full screen (its Esc): leave the video-only view too
document.addEventListener('fullscreenchange', () => {
  if (!document.fullscreenElement && !window.arxFullscreen && document.body.classList.contains('immersive')) immersive(false);
});
$('#fullscreen').onclick = () => immersive(true);

// The top bar's OBS switch: off = every OBS page (browser source) goes blank and idle and gets no video, so neither
// this PC nor OBS spends anything on them. On again: they are back at once (no reload, no delay on a scene switch).
function renderObsSwitch() {
  const b = $('#obs-src'), on = S.settings.obs_sources !== false;
  b.classList.toggle('off', !on);
  b.innerHTML = `<i class="obs-dot"></i>OBS ${on ? t("app.renderobsswitch.b_innerhtml.on") : t("app.renderobsswitch.b_innerhtml.off")}`;
  b.title = on ? t("app.renderobsswitch.b_title.obs_pages_are_live_switch_off_to_blank")
    : t("app.renderobsswitch.b_title.obs_pages_are_off_blank_idle_no_video");
}
$('#obs-src').onclick = async () => {
  try {
    S.settings = await post('/api/settings', {obs_sources: S.settings.obs_sources === false});
    renderObsSwitch();
  } catch { toast(t("app.onclick.could_not_switch_the_obs_pages")); }
};
// links to other sites (Discord, the GitHub profiles in What's new): in the app window they open in the system browser
// (a browser just opens a new tab)
document.addEventListener('click', e => {
  const a = window.arxOpenExternal && e.target.closest?.('a[href^="https://"]');
  if (!a || a.origin === location.origin) return;
  e.preventDefault();
  window.arxOpenExternal(a.href);
});
addEventListener('keydown', e => {
  if (e.key === 'F11') { e.preventDefault(); immersive(); }
  else if (e.key === 'Escape' && document.body.classList.contains('immersive')) immersive(false);
});

// ---------------------------------------------------------------- editions
// One UI for both products: Play League (receivers + racing) and Play RX (receivers only: feeds to the app
// and OBS). In Play RX the racing parts (class league-only) are hidden and "pilots" read as "feeds".
const isRx = () => S.state?.edition === 'rx';
function applyEdition() {
  const rx = isRx(), product = S.state?.product || (rx ? 'Play RX' : 'Play League');
  document.body.classList.toggle('rx', rx);
  const ver = S.state?.version || '';
  document.title = ver ? `${product} ${ver}` : product;
  $('#brand-name').textContent = product;
  $('#brand-ver').textContent = ver ? 'v' + ver : '';
  $('#brand-mark').textContent = rx ? 'RX' : 'PL';
  $('#nav-pilots').textContent = rx ? t("app.applyedition.textcontent.feeds") : t("app.applyedition.textcontent.slots");
}

let obsShow = () => {};  // the Settings card replaces it while open

// ---------------------------------------------------------------- views
const views = {};
let current = null;

function route() {
  const [, name0, arg] = location.hash.split('/');
  const nodeMode = !!S.settings?.node_mode;
  document.body.classList.toggle('node-mode', nodeMode);
  const name = name0 || (nodeMode ? 'node' : S.state?.edition === 'rx' ? 'live' : 'dash');  // Play League opens on the Dashboard; a feed node on its page
  const rxOff = false;  // the racing views are not in Play RX
  const nodeOff = nodeMode && !['node', 'live', 'pilots', 'adapters', 'analyser', 'settings', 'log', 'news', 'timing'].includes(name);  // a feed node: no racing pages (Timing: view only)
  const view = nodeOff ? 'node' : views[name] && !rxOff ? name : 'live';
  $$('#nav .nav-item').forEach(a => a.classList.toggle('active', a.dataset.view === view));
  if (current?.unmount) current.unmount();
  // a fresh container for every page: listeners a page adds to it go away with it (never answer another page)
  const old = $('#view'), el = old.cloneNode(false);
  for (const k of Object.keys(el.dataset)) delete el.dataset[k];  // nothing a page marked on its container carries over to the next page
  old.replaceWith(el);
  current = views[view](el, arg) || {};
}
addEventListener('hashchange', route);

// ---- Live: every pilot's video
// Recording and a lost feed: after the wait set in Settings its clip is finished, and a new one starts when it is back.
// Slots waiting like that (state.dvr.waiting), still in use; and the losses whose note was closed.
const recWaiting = () => (S.state?.dvr?.on ? S.state.dvr.waiting || [] : []).filter(w => S.state.slots[w.slot - 1]?.used);
const recSeen = new Set();

views.live = (el, arg) => {
  let focus = Number(arg) || 0, fsFocus = false;  // fsFocus: a tile's full-screen button chose the feed shown alone
  el.innerHTML = `
    <div class="view-head"><h1>${t("app.views_live.el_innerhtml.live")}</h1><span class="sub" id="live-sub"></span><div class="spacer"></div>
      <span class="faint live-hint">${t("app.views_live.el_innerhtml.click_a_feed_to_show_it_alone_f11")}</span>
      <button class="btn hidden" id="live-rec"><i class="rec-dot"></i><span></span></button>
      <button class="btn hidden" id="live-ll" title="${t("app.views_live.el_innerhtml.low_latency_the_feed_you_clicked_or_the")}"><svg viewBox="0 0 24 24" width="16" height="16" fill="none" stroke="currentColor" stroke-width="2" stroke-linejoin="round" style="vertical-align:-3px;margin-right:4px"><path d="M13 2 4 14h7l-1 8 9-12h-7z"/></svg><span>${t("app.views_live.el_innerhtml.low_latency")}</span></button>
      <select class="select" id="live-ant" aria-label="${t("app.views_live.el_innerhtml.antennas")}" title="${t("app.views_live.el_innerhtml.how_each_adapter_s_two_antennas_make_the")}">${ANT_OPTIONS}</select>
      <select class="select hidden" id="live-shape" aria-label="${t("app.views_live.el_innerhtml.picture_shape")}" title="${t("app.views_live.el_innerhtml.picture_shape")}"><optgroup label="${t("app.views_live.el_innerhtml.picture_shape")}"><option value="0">${t("app.views_live.shape.auto")}</option><option value="1">4:3</option><option value="2">16:9</option></optgroup><option value="" hidden>${t("app.views_live.shape.mixed")}</option></select>
      <button class="btn" id="live-hd" title="${t("app.views_live.el_innerhtml.hd_picture_on_every_feed_a_steady_picture")}">HD</button>
      <span class="faint hidden" id="live-llstat" title="${t("app.views_live.el_innerhtml.in_the_app_from_a_line_arriving_over")}"></span>
      <label class="row tight hidden" id="live-llsolo" title="${t("app.views_live.el_innerhtml.while_low_latency_is_on_the_other_feeds")}"><input type="checkbox" class="switch"><span class="faint">${t("app.views_live.el_innerhtml.pause_other_feeds")}</span></label>
      <select class="select" id="live-add" title="${t("app.views_live.el_innerhtml.watch_a_channel_adds_a_feed_on_it")}"></select></div>
    <div class="tiles" id="tiles"></div>`;
  // the quick way in: pick a channel, get a feed on it (named "Pilot n"; rename it on the Slots / Feeds page later)
  // low latency: one feed in its own Direct3D window (Windows), drawn line by line
  const llBtn = $('#live-ll', el);
  llBtn.onclick = async () => {
    const cur = S.state?.lowlat?.slot || 0, first = usedSlots()[0]?.slot || 0;
    const want = cur ? 0 : (focus || first);
    if (!cur && !want) return toast(t("app.views_live.llbtn_onclick.watch_a_channel_first"));
    try {
      const r = await post('/api/lowlat', {slot: want});
      if (want && !r.slot) toast(t("app.views_live.llbtn_onclick.could_not_open_the_low_latency_window"));
      else if (want) toast(t("app.views_live.llbtn_onclick.low_latency_window_open_f11_there_for_full"));
      await pollState();
    } catch { toast(t("app.views_live.llbtn_onclick.could_not_change_low_latency")); }
  };
  // HD: on or off for every feed (settings hd); the button is highlighted while it is on
  const hdBtn = $('#live-hd', el);
  hdBtn.onclick = async () => {
    try {
      S.settings = await post('/api/settings', {hd: !S.settings.hd});
      toast(S.settings.hd ? t("app.views_live.hdbtn_onclick.hd_on") : t("app.views_live.hdbtn_onclick.hd_off"));
      hdUpdate();
    } catch { toast(t("app.views_live.hdbtn_onclick.could_not_change_hd")); }
  };
  // Diversity, Fusion or one antenna, for every feed (settings antennas)
  const antSel = $('#live-ant', el);
  antSel.onchange = async () => {
    const v = antSel.value;
    antSel.blur();
    try {
      S.settings = await post('/api/settings', {antennas: v});
      toast(antToast());
    } catch { toast(t("app.views_live.antsel_onchange.could_not_change_the_antennas")); }
    antUpdate();
  };
  function antUpdate() {
    antSel.classList.toggle('hidden', !!(S.settings.node_mode || S.settings.timing_only));  // no pictures here
    if (document.activeElement !== antSel && antSel.value !== S.settings.antennas) antSel.value = S.settings.antennas;
  }
  // Picture shape (each slot's own setting, also on its card): of the feed shown alone, else of every feed
  const shapeSel = $('#live-shape', el);
  const shapeSlots = () => usedSlots().filter(s => !focus || s.slot === focus);
  shapeSel.onchange = async () => {
    const v = Number(shapeSel.value), list = shapeSlots();
    shapeSel.blur();
    try {
      for (const s of list) await post(`/api/pilots/${s.slot}`, {shape: v});
      const target = focus && list[0]
        ? localizeSlotName(list[0].name) || t(isRx() ? "app.adapters.feed_n" : "app.adapters.pilot_n", {n: focus})
        : t("app.views_live.shape.every_feed");
      toast(t("app.views_live.shape.toast", {target, picture: [t("app.views_live.shape.auto_detail"), '4:3', '16:9'][v]}));
    } catch { toast(t("app.views_live.shape.could_not_change")); }
    await pollState().catch(() => {});
    shapeUpdate();
  };
  function shapeUpdate() {
    const list = shapeSlots();
    shapeSel.classList.toggle('hidden', !list.length || !!(S.settings.node_mode || S.settings.timing_only));
    if (!list.length || document.activeElement === shapeSel) return;
    const v = list.every(s => s.shape === list[0].shape) ? String(list[0].shape) : '';
    if (shapeSel.value !== v) shapeSel.value = v;
    const said = new Set(list.map(s => s.wide_signal)), w = said.size === 1 ? [...said][0] : -1;
    const target = focus
      ? localizeSlotName(list[0].name) || t("app.views_live.shape.this_feed")
      : t(list.length > 1 ? "app.views_live.shape.every_feed_multi" : "app.views_live.shape.the_feed");
    const now = w < 0 ? '' : ' ' + t("app.views_live.shape.now", {shape: w ? '16:9' : '4:3'});
    const title = t("app.views_live.shape.title", {target, now});
    if (shapeSel.title !== title) shapeSel.title = title;
  }
  // Record: starts and stops the DVR for every feed; while it records, the time recorded so far
  const recBtn = $('#live-rec', el);
  let recAt = {s: 0, t: 0, go: false};  // the last count from the app, and when it came: the button counts on from there
  const recTime = () => {
    const s = Math.floor(recAt.s + (recAt.go ? (performance.now() - recAt.t) / 1000 : 0)), p = n => String(n).padStart(2, '0');
    return s >= 3600 ? `${Math.floor(s / 3600)}:${p(Math.floor(s / 60) % 60)}:${p(s % 60)}` : `${Math.floor(s / 60)}:${p(s % 60)}`;
  };
  function recShow() {
    const d = S.state?.dvr;
    if (!d) return;
    recBtn.classList.toggle('hidden', !!(S.settings.node_mode || S.settings.timing_only));  // no pictures here to record
    recBtn.classList.toggle('rec-on', d.on && !d.error);
    recBtn.classList.toggle('rec-bad', d.on && !!d.error);
    recBtn.classList.toggle('rec-wait', d.on && !d.slots.length);
    const txt = !d.on ? t("app.views_live.recshow.txt.record") : d.error ? t("app.views_live.recshow.txt.can_t_record") : d.slots.length ? `REC ${recTime()}` : `${recWaiting().length ? t("app.views_live.recshow.txt.paused") : t("app.views_live.recshow.txt.no_video")} ${recTime()}`;
    const span = recBtn.querySelector('span');
    if (span.textContent !== txt) span.textContent = txt;
    const dir = S.settings.dvr_dir_now;
    const title = !d.on ? t("app.views_live.recshow.title.record_every_feed_folder_and_quality_setti")
      : d.error ? t("app.views_live.recshow.title.error", {error: localizeError(d.error)})
      : d.slots.length ? t("app.views_live.recshow.recording_feeds", {count: d.slots.length, dir})
      : recWaiting().length ? t("app.views_live.recshow.title.paused", {dir})
      : t("app.views_live.recshow.title.nothing", {dir});
    if (recBtn.title !== title) recBtn.title = title;
  }
  function recUpdate() {
    const d = S.state?.dvr;
    if (!d) return;
    // the app's count is whole seconds and arrives late: only take it when ours has drifted, so the seconds run evenly
    const mine = recAt.s + (recAt.go ? (performance.now() - recAt.t) / 1000 : 0), go = d.on && d.slots.length > 0;
    if (go !== recAt.go || Math.abs(mine - d.run_s) > 1.5) recAt = {s: d.run_s, t: performance.now(), go};
    recShow();
    recNote();
  }
  // A feed lost for longer than the wait: say (in the top bar, clear of the video) that its clip is saved and that
  // recording carries on by itself. Stays until it is closed or the feed is back.
  const note = $('#rec-note');
  let waited = null, noteSig = '';  // waited: the slots waiting last time
  function recNote() {
    const all = recWaiting(), list = all.filter(w => !recSeen.has(w.id)), d = S.state.dvr;
    const name = n => {
      const slot = S.state.slots[n - 1];
      return slot?.name ? localizeSlotName(slot.name) : t("app.views_live.recnote.name.feed", {n});
    };
    const back = (waited || []).filter(n => !all.some(w => w.slot === n) && d.slots.includes(n));
    waited = all.map(w => w.slot);
    if (back.length) toast(t("app.views_live.recnote.back", {count: back.length, names: formatList(back.map(name))}));
    const others = d.slots.some(n => !all.some(w => w.slot === n));  // (one just coming back is not another feed)
    const sig = list.map(w => `${w.id}/${name(w.slot)}`).join() + (others ? '+' : '');
    if (sig !== noteSig) {
      noteSig = sig;
      if (list.length) {
        const many = list.length > 1, s = list[0].after;
        $('b', note).innerHTML = t("app.views_live.recnote.innerhtml.paused", {names: `<i class="who">${esc(formatList(list.map(w => name(w.slot))))}</i>`});
        const signal = s && list.every(w => w.after === s) ? t("app.views_live.recnote.no_signal", {seconds: s}) + ' ' : '';
        const othersText = others ? ' ' + t("app.views_live.recnote.others") : '';
        $('.long', note).textContent = signal + t(many ? "app.views_live.recnote.long_other" : "app.views_live.recnote.long_one", {others: othersText});
        $('.short', note).textContent = t(many ? "app.views_live.recnote.short_other" : "app.views_live.recnote.short_one");
        note.title = `${$('b', note).textContent}. ${$('.long', note).textContent}`;
        $('[data-n=stop]', note).textContent = others ? t("app.views_live.recnote.textcontent.save_all_recordings") : t("app.views_live.recnote.textcontent.save_recording");
        $('[data-n=stop]', note).title = t("app.views_live.recnote.title.stops_recording_every_clip_is_saved");
      }
    }
    note.classList.toggle('hidden', !list.length);
  }
  note.onclick = e => {
    const b = e.target.closest('[data-n]');
    if (!b) return;
    if (b.dataset.n === 'stop') return recBtn.onclick();
    for (const w of recWaiting()) recSeen.add(w.id);
    recNote();
  };
  recBtn.onclick = async () => {
    const d = S.state?.dvr;
    if (!d) return;
    if (d.on && d.error) { location.hash = '#/settings/dvr'; return; }
    if (d.on && S.race?.running && !await ask({title: t("app.views_live.recbtn_onclick.title.stop_recording_during_a_race"), text: t("app.views_live.recbtn_onclick.text.the_rest_of_this_race_will_have_no"), ok: t("app.views_live.recbtn_onclick.ok.stop_recording"), danger: true})) return;
    const len = recTime();
    recBtn.disabled = true;
    try {
      S.settings = await post('/api/settings', {dvr_on: !d.on});
      toast(d.on ? t(isRx() ? "app.views_live.recbtn_onclick.stopped" : "app.views_live.recbtn_onclick.stopped_league", {time: len}) : t("app.views_live.recbtn_onclick.recording_every_feed"));
      await pollState();
    } catch { toast(t("app.views_live.recbtn_onclick.could_not_change_recording")); }
    recBtn.disabled = false;
  };
  function hdUpdate() { hdBtn.classList.toggle('btn-primary', !!S.settings.hd); }
  function llUpdate() {
    const ll = S.state?.lowlat || {}, on = ll.slot || 0;
    llBtn.classList.toggle('hidden', !ll.supported);
    llBtn.classList.toggle('btn-primary', !!on);
    const s = on && usedSlots().find(x => x.slot === on);
    const txt = on ? t("app.views_live.llupdate.txt.on", {feed: localizeSlotName(s?.name) || t("app.views_live.llupdate.txt.feed_n", {n: on})}) : t("app.views_live.llupdate.txt.low_latency_2");
    const span = llBtn.querySelector('span');
    if (span.textContent !== txt) span.textContent = txt;
    if (ll.error && !on) llBtn.title = t("app.views_live.llupdate.llbtn_title.error", {error: localizeError(ll.error)});
    const stat = $('#live-llstat', el), solo = $('#live-llsolo', el), box = solo.querySelector('input');
    stat.classList.toggle('hidden', !on);
    const st = on ? t(`app.views_live.llupdate.st.${ll.age_ms ? 'active' : 'waiting'}_${ll.fullscreen ? 'full' : 'windowed'}`, {avg: ll.age_ms?.toFixed(1), max: ll.age_max_ms?.toFixed(1)}) : '';
    if (stat.textContent !== st) stat.textContent = st;
    solo.classList.toggle('hidden', !ll.supported);
    if (document.activeElement !== box) box.checked = !!ll.solo;
  }
  $('#live-llsolo input', el).onchange = async e => {
    try { await post('/api/lowlat', {solo: e.target.checked}); await pollState(); }
    catch { toast(t("app.views_live.onchange.could_not_change_it")); }
  };
  const addSel = $('#live-add', el);
  let addSig = '';
  function fillAdd() {
    const full = usedSlots().length >= 8;
    const sig = S.settings.bands.join('') + '/' + S.channels.length + '/' + full;
    if (sig === addSig || document.activeElement === addSel) return;
    addSig = sig;
    addSel.innerHTML = `<option value="">${full ? t("app.views_live.filladd.addsel_innerhtml.all_8_slots_in_use") : t("app.views_live.filladd.addsel_innerhtml.watch_a_channel")}</option>` + (full ? '' : channelOptions(0).replace(/ selected/g, ''));
    addSel.value = '';
    addSel.disabled = full;
  }
  addSel.onchange = async () => {
    if (!addSel.value) return;
    const ch = chosen(addSel);
    addSel.value = '';
    addSel.blur();
    try { await post('/api/pilots', {name: '', pilot_id: 0, ...ch}); toast(t("app.views_live.addsel_onchange.watching", {channel: ch.channel})); await pollState(); }
    catch (err) { toast(err.status === 409 ? t("app.views_live.addsel_onchange.all_8_slots_are_in_use") : t("app.views_live.addsel_onchange.could_not_add_the_feed")); }
  };
  const tilesEl = $('#tiles', el), tiles = new Map();
  let stream = null, streamKey = '';  // one WebSocket for every tile, reopened when the pilots change
  const tileHtml = n => `<canvas></canvas><div class="tile-cap"><span class="tile-n">${n}</span><span class="tile-name"></span><span class="tile-ch"></span></div>
    <div class="tile-ctl"><select class="select tile-sel" title="${t("app.views_live.tilehtml.channel")}"></select>
      <button class="btn btn-icon tile-fs" title="${t("app.views_live.tilehtml.full_screen_esc_to_leave")}"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round"><path d="M4 9V4h5M20 9V4h-5M4 15v5h5M20 15v5h-5"/></svg></button></div>
    <div class="tile-laps"></div><div class="tile-msg"></div><div class="tile-foot"></div>`;

  function layout() {
    if (fsFocus && !document.body.classList.contains('immersive')) { fsFocus = false; focus = 0; return update(); }  // left full screen: back to every feed
    const shown = [...tiles.values()].filter(tile => !tile.hidden);
    const n = shown.length;
    if (!n) return;
    // full screen on one feed: it fills the screen edge to edge (the picture keeps its shape)
    const solo = document.body.classList.contains('immersive') && n === 1;
    tilesEl.classList.toggle('solo', solo);
    if (solo) { tilesEl.style.gridTemplateColumns = ''; tilesEl.style.width = ''; return; }
    const immersiveOn = document.body.classList.contains('immersive');
    // full screen: an 8 px edge all round, the same as the gap between feeds
    const W = immersiveOn ? innerWidth - 16 : tilesEl.clientWidth, H = (immersiveOn ? innerHeight - 16 : innerHeight - tilesEl.getBoundingClientRect().top - 24);
    let best = 1, bw = 0;
    const ar = shown.every(tile => tile.classList.contains('wide')) ? 16 / 9 : 4 / 3;  // every feed 16:9: wider tiles fit
    for (let c = 1; c <= n; c++) {
      const r = Math.ceil(n / c), w = Math.min((W - (c - 1) * 8) / c, ((H - (r - 1) * 8) / r) * ar);
      if (w > bw) { bw = w; best = c; }
    }
    // full screen, several feeds: a wall centred both ways, a short last row centred under the others
    tilesEl.classList.toggle('wall', immersiveOn);
    const tw = Math.floor(bw);
    if (immersiveOn) {
      tilesEl.style.gridTemplateColumns = '';
      tilesEl.style.width = `${best * tw + (best - 1) * 8}px`;
      tilesEl.style.setProperty('--tw', `${tw}px`);
      return;
    }
    tilesEl.style.width = '';
    tilesEl.style.gridTemplateColumns = `repeat(${best}, ${tw}px)`;
    tilesEl.style.justifyContent = 'center';
  }
  addEventListener('resize', layout);

  function update() {
    const slots = usedSlots();
    fillAdd();
    recUpdate();
    llUpdate();
    hdUpdate();
    antUpdate();
    shapeUpdate();
    $('#live-sub', el).textContent = slots.length ? t(isRx() ? "app.views_live.subtitle.feeds" : "app.views_live.subtitle.pilots", {count: slots.length}) : '';
    const want = new Set(slots.map(s => s.slot));
    for (const [n, tile] of tiles) if (!want.has(n)) { tile.remove(); tiles.delete(n); }
    const key = [...want].join(',');
    if (key !== streamKey) {
      stream?.close();
      streamKey = key;
      stream = key ? video([...want], n => tiles.get(n)?.querySelector('canvas')) : null;
    }
    for (const s of slots) {
      let tile = tiles.get(s.slot);
      if (!tile) {
        tile = document.createElement('div');
        tile.className = 'tile';
        tile.innerHTML = tileHtml(s.slot);
        tile.onclick = () => { focus = focus === s.slot ? 0 : s.slot; update(); };
        const ctl = tile.querySelector('.tile-ctl'), sel = tile.querySelector('.tile-sel');
        ctl.onclick = e => e.stopPropagation();  // the controls: not "show this feed alone"
        sel.onchange = async () => {
          const ch = chosen(sel);
          sel.blur();
          try { await post(`/api/pilots/${s.slot}`, ch); toast(t("app.views_live.update.sel_onchange.feed", {slot: s.slot, channel: ch.channel})); await pollState(); }
          catch { toast(t("app.views_live.update.sel_onchange.could_not_change_the_channel")); }
        };
        tile.querySelector('.tile-fs').onclick = () => {
          if (document.body.classList.contains('immersive') && focus === s.slot) { immersive(false); layout(); return; }
          if (focus !== s.slot) fsFocus = true;  // the grid comes back when full screen ends
          focus = s.slot;
          immersive(true);
          update();
        };
        tiles.set(s.slot, tile);
        tilesEl.append(tile);
      }
      const sel = tile.querySelector('.tile-sel'), selSig = s.channel + '/' + s.system + '/' + Math.round(s.mhz) + '/' + S.settings.bands.join('') + '/' + S.channels.length;
      if (sel.dataset.sig !== selSig && document.activeElement !== sel) { sel.dataset.sig = selSig; sel.innerHTML = channelOptions(s.mhz, s.channel, s.system === 'hdzero'); }
      tile.hidden = focus && focus !== s.slot && want.has(focus);
      tile.classList.toggle('wide', !!s.wide);  // a 16:9 camera: a 16:9 tile
      if (!tile.querySelector('.tile-rec')) tile.querySelector('.tile-cap').insertAdjacentHTML('beforeend', `<i class="rec-dot tile-rec" title="${esc(t("app.views_live.update.text"))}"></i>`);
      tile.querySelector('.tile-rec').classList.toggle('hidden', !S.state.dvr?.slots.includes(s.slot));
      tile.querySelector('.tile-name').textContent = localizeSlotName(s.name);
      tile.querySelector('.tile-ch').textContent = `${s.channel} ${Math.round(s.mhz)}`;
      const msg = {analyser: t("app.views_live.update.msg.analyser.paused_signal_analyser"), paused: t("app.views_live.update.msg.paused.paused_low_latency"), no_signal: t("app.views_live.update.msg.no_signal.no_signal"), opening: t("app.views_live.update.msg.opening.opening_adapter"), starting: t("app.views_live.update.msg.starting.starting_adapter"), reconnecting: t("app.views_live.update.msg.reconnecting.reconnecting"), lost: t("app.views_live.update.msg.lost.signal_lost"), no_adapter: t("app.views_live.update.msg.no_adapter.no_adapter"), error: t("app.views_live.update.msg.error.adapter_error"), timing: t("app.views_live.update.msg.timing.timing_only"), rotorhazard: t("app.views_live.update.msg.rotorhazard.rotorhazard_timing"), usb_wait: t("app.views_live.update.msg.usb_wait.no_usb_picture"), usb_error: t("app.views_live.update.msg.usb_error.usb_video_error")}[s.state] || '';
      // not locked, but pictures still arriving (a weak or breaking-up signal): don't cover them with "NO SIGNAL"
      const pics = performance.now() - Number(tile.querySelector('canvas').dataset.at || -1e9) < 1500;
      const weak = s.state === 'no_signal' && pics;
      tile.querySelector('.tile-msg').textContent = weak ? '' : msg;
      const r = raceOf(s.slot);
      const llPill = S.state?.lowlat?.slot === s.slot ? ` <span class="pill pill-accent plain" title="${esc(t("app.views_live.update.llpill.low_latency_title"))}">${t("app.views_live.update.llpill.low_latency")}</span>` : '';
      const still = weak && S.settings.show_static, foot = s.state === 'locked' ? `<span class="pill pill-good">${s.fps} fps</span>${llPill}` : still ? `<span class="pill pill-warn">${t("app.views_live.update.foot.no_signal")}</span>` : weak ? `<span class="pill pill-warn" title="${esc(t("app.views_live.update.foot.weak_signal_title"))}">${t("app.views_live.update.foot.weak_signal")}</span>` : '';
      const paused = recWaiting().some(w => w.slot === s.slot) ? `<span class="pill" title="${esc(t("app.views_live.update.paused.recording_paused_title"))}">${t("app.views_live.update.paused.recording_paused")}</span>` : '';
      const fe = tile.querySelector('.tile-foot');
      if (fe.dataset.h !== foot + paused) fe.dataset.h = foot + paused, fe.innerHTML = foot + paused;
    }
    if (!slots.length && !$('.empty', el)) {
      const link = isRx() ? `<a href="#/pilots">${t("app.views_live.empty.feeds")}</a>` : `<a href="#/pilots">${t("app.views_live.empty.slots")}</a>`;
      const noun = (isRx() ? t("app.views_pilots.noun.feed") : t("app.views_pilots.noun.pilot")).toLowerCase();
      tilesEl.insertAdjacentHTML('beforebegin', `<div class="card empty"><b>${t("app.views_live.empty.title")}</b>${t("app.views_live.empty.body", {
        watch: `<b>${t("app.views_live.empty.watch_channel")}</b>`,
        setup: `<a href="#/setup">${t("app.views_live.empty.guided_setup")}</a>`,
        link,
        noun,
      })}</div>`);
    }
    if (slots.length) $('.empty', el)?.remove();
    layout();
  }
  const off = onState(update);
  if (S.state) update();
  let alive = true;
  every(250, recShow, () => alive);
  return {unmount() { alive = false; off(); note.classList.add('hidden'); removeEventListener('resize', layout); stream?.close(); }};
};

// ---- virtual cameras (Windows): bit n of settings.vcam_mask lists slot n as "<product> Pilot n" in other programs
const vcamOk = () => !!S.state?.vcam?.supported;
const camName = n => `${S.state?.product || 'Play League'} Pilot ${n}`;
const camOn = n => !!((S.settings.vcam_mask || 0) >> n & 1);
async function setCam(n, on) {
  const m = on ? (S.settings.vcam_mask || 0) | 1 << n : (S.settings.vcam_mask || 0) & ~(1 << n);
  S.settings = await post('/api/settings', {vcam_mask: m});
  await pollState();
  const err = S.state?.vcam?.error;
  toast(err ? t("app.setcam.camera_error", {error: localizeError(err)}) : t(on ? "app.setcam.added" : "app.setcam.removed", {name: camName(n)}));
}

// ---- Pilots: add, rename, change channel, remove; OBS URLs
views.pilots = el => {
  // Play RX calls them feeds, and sets each feed's gain here (it has no Timing page)
  const rx = isRx(), Noun = rx ? t("app.views_pilots.noun.feed") : t("app.views_pilots.noun.pilot"), noun = Noun.toLowerCase();
  const sub = rx ? t("app.views_pilots.el_innerhtml.each_feed_gets_a_slot_an_adapter_and")
    : t("app.views_pilots.el_innerhtml.who_flies_on_each_adapter_right_now_pick", {
      roster: `<a href="#/roster">${t("app.views_pilots.el_innerhtml.pilot_list")}</a>`,
      events: `<a href="#/events">${t("app.views_pilots.el_innerhtml.events_link")}</a>`,
    });
  el.innerHTML = `
    <div class="view-head"><h1>${rx ? t("app.views_pilots.el_innerhtml.feeds") : t("app.views_pilots.el_innerhtml.slots")}</h1><span class="sub">${sub}</span></div>
    <div class="card"><div class="card-b"><form class="row wide" id="add">
      ${rx ? '' : `<label class="field" style="flex:1;min-width:200px"><span>${t("app.views_pilots.noun.pilot")}</span><select class="select" name="pid"></select></label>`}
      <label class="field ${rx ? '' : 'hidden'}" data-guest style="flex:1;min-width:180px"><span>${rx ? t("app.views_pilots.el_innerhtml.feed_name") : t("app.views_pilots.el_innerhtml.guest_name")}</span><input class="input" name="name" placeholder="${rx ? t("app.views_pilots.el_innerhtml.e_g_alex_or_gate_cam") : t("app.views_pilots.el_innerhtml.e_g_sam")}" maxlength="40"></label>
      <label class="field"><span>${t("app.views_pilots.el_innerhtml.channel")}</span><select class="select" name="ch">${channelOptions(0)}</select></label>
      <div class="field"><span>&nbsp;</span><button class="btn btn-primary">${t("app.views_pilots.add_button", {noun})}</button></div>
    </form></div></div>
    <div class="sl-list" id="rows"></div>
    <p class="hint">${rx ? t("app.views_pilots.el_innerhtml.hint_feed", {noun, browser: `<b>${t("app.views_pilots.el_innerhtml.browser")}</b>`, auto: `<b>${t("app.views_pilots.auto")}</b>`}) : t("app.views_pilots.el_innerhtml.hint_pilot", {noun, browser: `<b>${t("app.views_pilots.el_innerhtml.browser")}</b>`, race: `<a href="#/race">${t("app.views_pilots.el_innerhtml.race_link")}</a>`})}</p>`;
  $('#add', el).onsubmit = async e => {
    e.preventDefault();
    const f = e.target;
    try {
      const pid = rx ? 0 : Number(f.pid.value) || 0;
      if (!rx && f.pid.value === '') return toast(t("app.views_pilots.onsubmit.choose_a_pilot_or_guest"));
      await post('/api/pilots', {name: f.name.value.trim(), pilot_id: pid, ...chosen(f.ch)});
      f.name.value = '';
      if (!rx) f.pid.value = '';
      f.name.focus();
      pollState();
    } catch (err) { toast(err.status === 409 ? t(rx ? "app.views_pilots.all_slots_in_use.feeds" : "app.views_pilots.all_slots_in_use.pilots") : t("app.views_pilots.onsubmit.could_not_add", {noun})); }
  };
  const rows = $('#rows', el);
  let sig = '', list = [];
  // the pilot list: a picker for each slot (choose who flies on that adapter) and for Add
  const pilotOpts = (id, inUse) => list.map(p => {
    const label = p.callsign ? `${p.name} · ${p.callsign}` : p.name;
    const text = inUse.has(p.id) && p.id !== id ? t("app.views_pilots.pilotopts.in_a_slot", {name: label}) : label;
    return `<option value="${p.id}" ${p.id === id ? 'selected' : ''} ${inUse.has(p.id) && p.id !== id ? 'disabled' : ''}>${esc(text)}</option>`;
  }).join('');
  function fillAdd() {
    if (rx) return;
    const sel = $('#add [name=pid]', el), v = sel.value;
    const inUse = new Set(usedSlots().map(s => s.pilot_id).filter(Boolean));
    sel.innerHTML = `<option value="">${t("app.views_pilots.choose")}</option>${pilotOpts(0, inUse)}<option value="0">${t("app.views_pilots.guest_type_name")}</option>`;
    sel.value = v;
  }
  async function loadList() {
    if (rx) return;
    sig = '';
    fillAdd();
    update();
  }
  if (!rx) {
    $('#add [name=pid]', el).onchange = e => {
      const f = e.target.form;
      $('[data-guest]', f).classList.toggle('hidden', e.target.value !== '0');
      const p = list.find(x => String(x.id) === e.target.value);
      if (p?.channel) for (const o of f.ch.options) if (o.value === p.channel) f.ch.value = p.channel;  // their usual channel
    };
  }
  function update() {
    const slots = usedSlots();
    // rebuild only when the set of pilots changes (and not while someone is typing in the table)
    const s = slots.map(p => p.slot + ':' + p.name + ':' + p.pilot_id + ':' + p.mhz + ':' + p.channel + ':' + p.system + ':' + p.gain_db + ':' + p.pin + ':' + (p.pin ? '' : p.adapter) + ':' + p.video + ':' + p.shape).join('|') + '/' + CAPTURES.map(c => c.id).join(',') + '/' + S.settings.bands.join('') + '/' + list.length +
      '/' + (S.state?.adapters || []).map(a => a.id + '=' + a.label).join(',');
    const inUse = new Set(slots.map(p => p.pilot_id).filter(Boolean));
    if (s !== sig && !editing(rows)) {
      sig = s;
      if (!editing($('#add', el))) fillAdd();
      // a card per slot: who (and their status) along the top, then Radio (channel, video, adapter, diversity),
      // Timing (quad) and Outputs (camera, OBS URL) side by side, stacking on a narrow window
      // every field: its name over one 30 px control, on the same rows in every section, so the controls line up across a card
      const fld = (label, html, title, tag = 'label') => `<${tag} class="sl-f"${title ? ` title="${title}"` : ''}><span>${label}</span>${html}</${tag}>`;
      rows.innerHTML = slots.length ? slots.map(p => `<div class="card sl-card${rx ? ' rx' : ''}" data-slot="${p.slot}">
        <div class="sl-head"><div class="sl-h1"><span class="rc-slot sl-n" title="${t("app.views_pilots.position", {slot: p.slot})}">${p.slot}</span>
          <div class="sl-who">${rx ? `<input class="input" data-k="name" value="${esc(localizeSlotName(p.name))}" maxlength="40" title="${t("app.views_pilots.feed_name")}">`
            : `<select class="select" data-k="pid" title="${t("app.views_pilots.select_pilot")}">${pilotOpts(p.pilot_id, inUse)}
              <option value="0" ${p.pilot_id ? '' : 'selected'}>${t("app.views_pilots.guest")}</option></select>
              ${p.pilot_id ? '' : `<input class="input" data-k="name" value="${esc(localizeSlotName(p.name))}" maxlength="40" placeholder="${t("app.views_pilots.guest_name")}">`}`}</div></div>
          <div class="sl-state" data-k="state"></div>
          <div class="sl-acts">${p.video ? '' : `<button class="btn btn-sm btn-ghost" data-act="record" title="${esc(t("app.views_pilots.record_signal.title", {count: recSecs(p), size: recSecs(p) === 1 ? 320 : 480, hint: p.system === 'hdzero' ? t("app.views_pilots.update.rows_innerhtml.for_an_hdzero_quad_that_doesn_t_show") : t("app.views_pilots.update.rows_innerhtml.press_it_while_the_picture_is_breaking_up")}))}">${t("app.views_pilots.record_signal.button")}</button>`}<button class="btn btn-sm" data-act="remove" title="${t("app.views_pilots.remove_from_slot", {slot: p.slot})}">${t("app.views_pilots.remove_button")}</button></div></div>
        <div class="sl-body">
          <section class="sl-sec sl-radio"><div class="rc-sec-h">${t("app.views_pilots.update.rows_innerhtml.radio")}</div><div class="sl-grid">
            ${fld(t("app.views_pilots.update.rows_innerhtml.system"), `<select class="select" data-k="system"><option value="analog" ${p.system === 'hdzero' ? '' : 'selected'}>${t("app.views_pilots.system.analog")}</option><option value="hdzero" ${p.system === 'hdzero' ? 'selected' : ''}>HDZero</option></select>`, t("app.views_pilots.update.rows_innerhtml.the_video_system_the_pilot_flies_hdzero_raceband"))}
            ${fld(t("app.views_pilots.update.rows_innerhtml.channel"), `<select class="select" data-k="mhz">${channelOptions(p.mhz, p.channel, p.system === 'hdzero')}</select>`)}
            ${fld(t("app.views_pilots.update.rows_innerhtml.video"), `<select class="select" data-k="video">${videoOpts(p)}</select>`, t("app.views_pilots.update.rows_innerhtml.video_from_the_adapter_or_from_a_usb"))}
            ${fld(t("app.views_pilots.update.rows_innerhtml.adapter"), `<select class="select" data-k="adapter">${adapterOpts(p)}</select>`, t("app.views_pilots.update.rows_innerhtml.which_adapter_this_slot_uses_auto_whichever_is"))}
            ${fld(`<span data-k="abhow">${t("app.views_pilots.update.hw.diversity")}</span>`, '<span class="sl-val" data-k="abinfo"></span>', t("app.views_pilots.update.rows_innerhtml.both_antennas_used_together_diversity_or_f"))}
            ${fld(t("app.views_pilots.update.rows_innerhtml.picture"), `<select class="select" data-k="shape"><option value="0" ${p.shape ? '' : 'selected'}>${t("app.views_pilots.auto")}</option><option value="1" ${p.shape === 1 ? 'selected' : ''}>4:3</option><option value="2" ${p.shape === 2 ? 'selected' : ''}>16:9</option></select>`, t("app.views_pilots.update.rows_innerhtml.the_camera_s_picture_shape_16_9_a"))}
            ${rx ? fld(t("app.views_pilots.update.rows_innerhtml.gain"), `<div class="row tight" style="flex-wrap:nowrap"><input class="input num" data-k="gain" type="number" min="0" max="45" step="1" value="${p.gain_db < 0 ? 30 : p.gain_db}" style="width:64px"><span class="faint">dB</span><button class="btn btn-sm btn-ghost" data-act="autogain" title="${t("app.views_pilots.update.rows_innerhtml.set_from_the_strongest_signal_of_the_last")}">${t("app.views_pilots.update.rows_innerhtml.auto")}</button></div>`) : ''}
          </div></section>
          ${rx ? '' : `<section class="sl-sec"><div class="rc-sec-h">${t("app.views_pilots.timing")}</div><div class="sl-grid one">
            ${fld(t("app.views_pilots.update.rows_innerhtml.quad"), p.pilot_id ? `<div class="sl-qp" data-qp-slot="${p.slot}"></div>` : `<span class="faint sl-val">${t("app.views_pilots.guest_no_quads")}</span>`, t("app.views_pilots.update.rows_innerhtml.the_quad_this_pilot_flies_its_gate_timing"), 'div')}
            ${fld(t("app.views_pilots.update.rows_innerhtml.gate"), `<div class="sl-val"><a class="btn btn-sm" href="#/timing/${p.slot}">${t("app.views_pilots.tune_gate")}</a></div>`, '', 'div')}</div></section>`}
          <section class="sl-sec"><div class="rc-sec-h">${t("app.views_pilots.update.rows_innerhtml.outputs")}</div><div class="sl-grid one">
            ${fld(t("app.views_pilots.update.rows_innerhtml.obs_browser_source"), `<div class="sl-val sl-url"><span class="mono" title="${esc(p.url)}">${esc(String(p.url).split('/').slice(3).map(x => '/' + x).join(''))}</span><button class="btn btn-sm" data-act="copy" title="${esc(t("app.views_pilots.copy_url", {url: p.url}))}">${t("app.views_pilots.copy_button")}</button></div>`, '', 'div')}
            ${vcamOk() ? fld(t("app.views_pilots.update.rows_innerhtml.camera"), '<div class="sl-val sl-cam"><input type="checkbox" class="switch" data-k="cam"><span class="faint" data-k="camname"></span></div>', esc(t("app.views_pilots.camera_listed_as", {name: camName(p.slot)}))) : ''}</div></section>
        </div>
      </div>`).join('') : `<div class="card empty"><b>${t(rx ? "app.views_pilots.empty.feeds" : "app.views_pilots.empty.pilots")}</b>${t("app.views_pilots.empty.hint")}</div>`;
      // each pilot's quad (their gate timing), picked here too
    }
    for (const p of slots) {
      const tr = rows.querySelector(`.sl-card[data-slot="${p.slot}"]`);
      if (!tr) continue;
      const gl = p.glitches, videoNote = p.video_error ? localizeError(p.video_error) : localizeVideoFormat(p.video_format);
      const gh = statePill(p) + (videoNote ? `<div class="faint" style="font-size:var(--fs-xs);margin-top:2px;max-width:260px;white-space:normal">${esc(videoNote)}</div>` : '') + (p.share_note ? `<div class="faint" style="font-size:var(--fs-xs);margin-top:2px;max-width:260px;white-space:normal">${esc(localizeShareNote(p.share_note, noun))}</div>` : '') + (gl && (gl.restarts || gl.rephases || gl.lost) ? `<div class="faint" style="font-size:var(--fs-xs);margin-top:2px" title="${t("app.views_pilots.update.gh.since_the_adapter_opened_usb_restarts_the_stream")}">${t(gl.lost ? "app.views_pilots.update.gh.counts_lost" : "app.views_pilots.update.gh.counts", {restarts: gl.restarts, rephases: gl.rephases, lost: gl.lost})}</div>` : '');
      const sc = tr.querySelector('[data-k=state]');
      if (sc.innerHTML !== gh) sc.innerHTML = gh;
      const how = tr.querySelector('[data-k=abhow]'), hw = p.system === 'hdzero' ? t("app.views_pilots.update.hw.diversity") : ({fusion: t("app.views_pilots.update.hw.fusion"), fpvdroid: 'fpvDROID'})[S.settings.antennas] || t("app.views_pilots.update.hw.diversity");
      if (how.textContent !== hw) how.textContent = hw;
      const ai = tr.querySelector('[data-k=abinfo]'), h = abInfo(p);
      if (ai.innerHTML !== h) ai.innerHTML = h;
      const ao = tr.querySelector('[data-k=shape] option[value="0"]'), at = p.wide_signal === 1 ? t("app.views_pilots.update.at.auto_16_9") : p.wide_signal === 0 ? t("app.views_pilots.update.at.auto_4_3") : t("app.views_pilots.update.at.auto");
      if (ao && ao.textContent !== at) ao.textContent = at;  // what the camera's widescreen signal says
      const cam = tr.querySelector('[data-k=cam]');
      if (cam && document.activeElement !== cam) {
        cam.checked = camOn(p.slot);
        const label = cam.checked ? camName(p.slot) : t("app.views_pilots.update.t.off"), cn = tr.querySelector('[data-k=camname]');
        if (cn.textContent !== label) cn.textContent = label;
      }
    }
  }
  rows.addEventListener('change', async e => {
    const tr = e.target.closest('.sl-card'), k = e.target.dataset.k;
    if (!tr || !k) return;
    const n = tr.dataset.slot;
    if (k === 'gain') await post(`/api/gate/${n}`, {gain_db: Math.max(0, Math.min(45, Number(e.target.value) || 0))});
    else if (k === 'cam') {
      await setCam(Number(n), e.target.checked);
      e.target.blur();
    }
    else if (k === 'video') {
      await post(`/api/pilots/${n}`, {video: e.target.value});
      const c = CAPTURES.find(x => x.id === e.target.value);
      toast(!c ? t("app.views_pilots.video_toast.adapter", {slot: n}) : c.net ? t("app.views_pilots.video_toast.node", {slot: n, name: c.name, channel: S.state.slots[n - 1].channel}) : t("app.views_pilots.video_toast.usb", {slot: n, name: c.name, channel: S.state.slots[n - 1].channel}));
    }
    else if (k === 'system') {
      await post(`/api/pilots/${n}`, {system: e.target.value});
      await pollState();
      const sl = S.state.slots[n - 1];
      toast(e.target.value === 'hdzero' ? t("app.views_pilots.system_toast.hdzero", {slot: n, channel: sl.channel}) : t("app.views_pilots.system_toast.analog", {slot: n}));
    }
    else if (k === 'shape') {
      await post(`/api/pilots/${n}`, {shape: Number(e.target.value)});
      toast(t("app.views_pilots.shape_toast", {slot: n, picture: [t("app.views_pilots.auto_16_9_when_the_camera_says_so"), '4:3', '16:9'][Number(e.target.value)]}));
    }
    else if (k === 'adapter') {
      await post(`/api/pilots/${n}`, {adapter: e.target.value});
      toast(e.target.value ? t("app.views_pilots.adapter_toast.set", {slot: n, adapter: adapterName(e.target.value)}) : t("app.views_pilots.adapter_toast.auto", {slot: n}));
    }
    else if (k === 'pid') {
      const id = Number(e.target.value);
      const p = list.find(x => x.id === id), cur = S.state.slots[n - 1].channel;
      // their usual channel too, unless a heat is loaded (the heat planned the channels)
      const usual = p?.channel && p.channel !== cur && !S.state?.heat ? S.channels.find(c => c.name === p.channel) : null;
      await post(`/api/pilots/${n}`, usual ? {pilot_id: id, mhz: usual.mhz, channel: usual.name} : {pilot_id: id});
      if (p) toast(usual ? t("app.views_pilots.pilot_toast.usual", {name: p.name, slot: n, channel: usual.name}) : p.channel && p.channel !== cur ? t("app.views_pilots.pilot_toast.other", {name: p.name, slot: n, channel: p.channel}) : t("app.views_pilots.pilot_toast.plain", {name: p.name, slot: n}));
    }
    else await post(`/api/pilots/${n}`, k === 'mhz' ? chosen(e.target) : {name: e.target.value.trim()});
    sig = '';
    pollState();
  });
  rows.addEventListener('keydown', e => { if (e.key === 'Enter' && e.target.matches('input')) e.target.blur(); });
  // the device list again when a picker opens (a receiver plugged in since)
  rows.addEventListener('focusin', e => { if (e.target.dataset.k === 'video') loadCaptures().then(() => { const v = e.target.value; const p = S.state.slots[e.target.closest('.sl-card').dataset.slot - 1]; e.target.innerHTML = videoOpts(p); e.target.value = v; }); });
  rows.addEventListener('click', async e => {
    const b = e.target.closest('[data-act]');
    if (!b) return;
    const n = b.closest('.sl-card').dataset.slot, p = S.state.slots[n - 1];
    if (b.dataset.act === 'copy') copy(p.url);
    if (b.dataset.act === 'autogain') {
      const g = await post(`/api/gate/${n}/autogain`);
      toast(t("app.views_pilots.gain_toast", {name: localizeSlotName(p.name), gain: g.gain_db}));
      sig = '';
      setTimeout(pollState, 300);
    }
    if (b.dataset.act === 'record') {
      // raw IQ of both antennas (40 MS/s: ~160 MB a second each, 20 MS/s half of that) -> rec\pilotN-<time>.cs16 / _b.cs16 / .json, then show the folder
      let r;
      const secs = recSecs(p);
      try { r = await post(`/api/record/${n}`, {seconds: secs}); } catch { toast(t("app.views_pilots.record_error", {slot: n})); return; }
      b.disabled = true;
      b.textContent = t("app.views_pilots.b_textcontent.recording");
      setTimeout(async () => {
        b.disabled = false;
        b.textContent = t("app.views_pilots.b_textcontent.record_signal");
        toast(t("app.views_pilots.signal_saved", {slot: n, file: String(r.file).split('/').pop(), folder: r.folder}));
        try { await post('/api/record/open'); } catch {}
      }, 3000 + 1000 * secs);
    }
    if (b.dataset.act === 'remove' && confirm(t("app.views_pilots.remove_confirm", {name: localizeSlotName(p.name), slot: n}))) {
      try { await post(`/api/pilots/${n}/remove`); } catch { toast(t("app.views_pilots.wait_until_the_adapter_has_finished_opening")); }
      pollState();
    }
  });
  const off = onState(update), offL = onLeague(loadList);
  if (S.state) update();
  loadList();
  loadCaptures().then(() => { sig = ''; if (S.state) update(); });
  return {unmount() { off(); offL(); }};
};

function setHtml(box, html) { if (box.dataset.html !== html) { box.dataset.html = html; box.innerHTML = html; } }

// ---- Adapters & scan
views.analyser = el => analyserView(el, {S, onState, usedSlots, isRx, adapterName});

views.adapters = (el, sub) => {
  const driverHelp = S.state?.platform === 'windows';
  el.innerHTML = `
    <div class="view-head"><h1>${t("app.views_adapters.el_innerhtml.adapters_scan")}</h1></div>
    <div class="grid-2"><div>
      <div class="card"><div class="card-h"><h3>${t("app.views_adapters.el_innerhtml.adapters")}</h3><div class="spacer"></div><button class="btn btn-sm" id="rescan">${t("app.views_adapters.el_innerhtml.rescan_usb")}</button></div>
        <div class="card-b flush"><table class="table"><thead><tr><th>${t("app.views_adapters.el_innerhtml.usb_port")}</th><th>${t("app.views_adapters.el_innerhtml.name")}</th><th>${t("app.views_adapters.el_innerhtml.adapter")}</th><th>${t("app.views_adapters.el_innerhtml.link")}</th><th>${t("app.views_adapters.el_innerhtml.used_by")}</th></tr></thead><tbody id="ad"></tbody></table></div></div>
      <div class="card"><div class="card-h"><h3>${t("app.views_adapters.el_innerhtml.find_transmitters")}</h3><span class="faint">${t("app.views_adapters.el_innerhtml.sweeps_5_3_6_0_ghz_on_a")}</span><div class="spacer"></div>
        <button class="btn btn-sm btn-primary" id="scan">${t("app.views_adapters.el_innerhtml.scan_the_bands")}</button></div>
        <div class="card-b flush"><table class="table"><thead><tr><th>${t("app.views_adapters.el_innerhtml.channel")}</th><th class="r">MHz</th><th>${t("app.views_adapters.el_innerhtml.video")}</th><th class="r">${t("app.views_adapters.el_innerhtml.snr")}</th><th></th></tr></thead><tbody id="found"></tbody></table></div></div>
    </div><div class="card"><div class="card-h"><h3>${t("app.views_adapters.el_innerhtml.setting_up_an_adapter")}</h3></div><div class="card-b hint" style="line-height:1.7">
      ${t("app.views_adapters.el_innerhtml.adapters_note", {
        chip: `<b style="color:var(--text)">${t("app.views_adapters.el_innerhtml.rtl8812bu_only")}</b>`,
        usb3: '<b style="color:var(--text)">USB 3</b>',
      })}<br><br>
      ${t("app.views_adapters.el_innerhtml.winusb_note", {
        winusb: '<b style="color:var(--text)">WinUSB</b>',
        command: `<b style="color:var(--text)">${esc(S.state?.product || 'Play League')} - ${t("app.setup_adapters")}</b>`,
      })}<br><br>
      ${driverHelp ? t("app.views_adapters.el_innerhtml.not_working_note", {
        heading: `<b style="color:var(--text)">${t("app.views_adapters.el_innerhtml.not_working")}</b>`,
      }) + '<br><br>' : ''}
      ${t("app.views_adapters.el_innerhtml.antenna_1_path_a_feeds_the_picture_with")}<br><br>
      ${t("app.views_adapters.el_innerhtml.e_g_desk_left_make_the_adapter_picker", {names: `<b style="color:var(--text)">${t("app.views_adapters.el_innerhtml.names")}</b>`})}</div></div></div>
    ${driverHelp ? `<div class="card"><div class="card-h"><h3>${t("app.views_adapters.el_innerhtml.adapter_not_working")}</h3><span class="faint">${t("app.views_adapters.el_innerhtml.adapter_not_working_hint")}</span></div>
      <div class="card-b flush" id="ad-help">
        <details class="drv-sec"><summary>${t("app.views_adapters.el_innerhtml.no_adapter_listed")}</summary><div class="drv-help">${simpleSteps(S).none}</div></details>
        <details class="drv-sec"><summary>${t("app.views_adapters.el_innerhtml.usb2_black_picture")}</summary><div class="drv-help">${simpleSteps(S).slow}</div></details>
        <details class="drv-sec" id="drv-help"><summary>${t("app.views_adapters.el_innerhtml.wrong_driver_windows_update")}</summary><div class="drv-help" id="drv-body"></div></details></div></div>` : ''}`;
  if (driverHelp) $('#ad-help', el).addEventListener('click', copyClick);
  $('#rescan', el).onclick = () => post('/api/adapters/rescan').then(pollState);
  // naming an adapter (a USB port: the name stays with the port, whichever adapter is plugged into it)
  $('#ad', el).addEventListener('change', async e => {
    const id = e.target.dataset.name;
    if (id === undefined) return;
    await post('/api/adapters/name', {id, name: e.target.value.trim()});
    toast(e.target.value.trim() ? t("app.views_adapters.named", {port: id, name: e.target.value.trim()}) : t("app.views_adapters.name_cleared", {port: id}));
    pollState();
  });
  $('#ad', el).addEventListener('keydown', e => { if (e.key === 'Enter' && e.target.matches('input')) e.target.blur(); });
  $('#scan', el).onclick = () => post('/api/scan').then(pollState);
  $('#found', el).addEventListener('click', async e => {
    const b = e.target.closest('[data-mhz]');
    if (!b) return;
    const name = prompt(t(isRx() ? "app.prompts.feed_name" : "app.prompts.pilot_name", {name: b.dataset.name}), '');
    if (name === null) return;
    try { await post('/api/pilots', {name, mhz: Number(b.dataset.mhz), channel: b.dataset.ch}); toast(isRx() ? t("app.views_adapters.feed_added") : t("app.views_adapters.pilot_added")); pollState(); } catch { toast(t("app.views_adapters.all_8_slots_are_in_use")); }
  });
  function update() {
    const st = S.state;
    if (driverHelp) showDriverSteps($('#drv-body', el), S);
    const adSig = JSON.stringify(st.adapters) + st.usb_busy;
    if ($('#ad', el).dataset.sig !== adSig && !editing($('#ad', el))) {
    $('#ad', el).dataset.sig = adSig;
    $('#ad', el).innerHTML = st.adapters.length ? st.adapters.map(a => `<tr><td class="mono">${esc(a.id)}</td>
      <td><input class="input inline" data-name="${esc(a.id)}" value="${esc(a.label || '')}" placeholder="${t("app.adapters.name_placeholder")}" maxlength="40" style="min-width:120px"></td>
      <td>${a.driver ? `<span class="pill pill-bad" title="${t("app.adapters.driver_warning", {driver: a.driver})}">${t("app.adapters.wrong_driver")}</span>`
        : a.usb3 ? '<span class="pill pill-good">USB 3</span>' : `<span class="pill pill-bad">${t("app.adapters.usb2_too_slow")}</span>`}</td>
      <td>${a.user === 'free' ? `<span class="faint">${esc(localizeAdapterUser(a.user))}</span>` : esc(localizeAdapterUser(a.user))}</td></tr>`).join('')
      : `<tr><td colspan="5"><div class="empty"><b>${st.usb_busy ? t("app.views_adapters.update.innerhtml.looking_for_adapters") : t("app.views_adapters.update.innerhtml.no_adapter_found")}</b>${st.usb_busy ? '' : t("app.views_adapters.update.innerhtml.check_the_winusb_driver_and_the_usb_3")}</div></td></tr>`;
    }
    $('#rescan', el).disabled = st.usb_busy;
    const sc = st.scan;
    const btn = $('#scan', el);
    btn.disabled = sc.running || !sc.spare;
    btn.textContent = sc.running ? t("app.views_adapters.scanning", {step: sc.step + 1, steps: sc.steps || '…'}) : t("app.views_adapters.update.btn_textcontent.scan_the_bands");
    btn.title = sc.spare ? '' : t("app.views_adapters.update.btn_title.every_adapter_is_in_use_by_a_pilot");
    $('#found', el).innerHTML = sc.found.length ? sc.found.map(f => `<tr><td><b>${esc(f.name || '?')}</b></td><td class="r">${f.mhz.toFixed(1)}</td>
      <td>${esc(f.std)}</td><td class="r">${f.snr.toFixed(0)} dB</td>
      <td class="r"><button class="btn btn-sm" data-mhz="${f.mhz}" data-ch="${esc(f.name)}" data-name="${esc(f.name || f.mhz.toFixed(0))}">${isRx() ? t("app.views_adapters.update.innerhtml.add_feed") : t("app.views_adapters.update.innerhtml.add_pilot")}</button></td></tr>`).join('')
      : `<tr><td colspan="5"><div class="empty">${sc.running ? t("app.views_adapters.update.innerhtml.scanning") : sc.spare ? t("app.views_adapters.update.innerhtml.no_scan_yet") : t("app.views_adapters.update.innerhtml.scanning_needs_an_adapter_that_no_pilot_is")}</div></td></tr>`;
  }
  const off = onState(update);
  if (S.state) update();
  if (sub === 'driver') openDriverHelp();
  return {unmount: off};
};

// ---- Settings
// ---- OBS: every source Play League offers (what it is, its size, a copy button, a live preview), and the scenes
// (switch from here; automatic switching follows the race). Scene control needs the Play League window on the race
// PC (it alone can read the saved OBS password).
views.obs = el => {
  const rx = isRx(), base = location.origin;
  let alive = true, current = '', sig = '';
  el.innerHTML = `
    <div class="view-head"><h1>OBS</h1><span class="sub">${t("app.views_obs.el_innerhtml.everything_to_put_in_obs_each_feed_as")}</span></div>
    <div class="card"><div class="card-h"><h3>${t("app.views_obs.el_innerhtml.sources")}</h3><div class="spacer"></div><span class="faint">${t("app.views_obs.el_innerhtml.obs_sources_browser_paste_the_url_set_the")}</span></div>
      <div class="card-b flush" id="o-src"></div></div>
    <p class="hint">${t("app.views_obs.el_innerhtml.raw_note", {
      path: '<span class="mono">/feed/N.mjpg</span>',
      stretch: `<b>${t("app.views_obs.el_innerhtml.stretch_to_bounds")}</b>`,
      lanczos: '<b>Lanczos</b>',
    })}</p>`;

  // ---------------- sources
  const pick = {};
  try { Object.assign(pick, JSON.parse(localStorage.getItem('obs.pick') || '{}')); } catch { /* none */ }
  // what each source shows (the options build its URL; OBS needs the URL copied again after a change)
  const qs = o => { const s = Object.entries(o).filter(([, v]) => v != null).map(([k, v]) => `${k}=${v}`).join('&'); return s ? '?' + s : ''; };
  const pilotOpts = () => qs({name: pick.pname === false ? 0 : null, laps: pick.plaps === false ? 0 : null, slot: pick.pslot ? 1 : null});
  const chk = (k, label, on) => `<label class="row tight"><input type="checkbox" class="switch" data-pick="${k}" ${on ? 'checked' : ''}><span>${label}</span></label>`;
  const sources = () => {
    const out = [];
    const feeds = usedSlots();
    for (const s of feeds) out.push({group: rx ? t("app.views_obs.sources.group.feeds") : t("app.views_obs.sources.group.pilot_feeds"), key: 'p' + s.slot, title: `${esc(localizeSlotName(s.name))} <span class="faint">${esc(s.channel)}</span>`,
      what: rx ? t("app.views_obs.sources.what.this_feed_s_video") : t("app.views_obs.sources.what.this_slot_s_video_with_the_pilot_s"),
      path: `/pilot/${s.slot}${rx ? '' : pilotOpts()}`, size: '1440 × 1080', aspect: '4 / 3',
      opt: rx ? '' : `<div class="row" style="gap:6px 16px;flex-wrap:wrap">${chk('pname', t("app.views_obs.sources.opt.name_tag"), pick.pname !== false)}${chk('plaps', t("app.views_obs.sources.opt.lap_counter"), pick.plaps !== false)}${chk('pslot', t("app.views_obs.sources.opt.slot_number"), !!pick.pslot)}<span class="faint">${t("app.views_obs.sources.opt.all_pilot_feeds")}</span></div>`});
    for (const s of usedSlots()) out.push({group: t("app.views_obs.sources.group.raw_video"), key: 'r' + s.slot, title: `${esc(localizeSlotName(s.name))} <span class="faint">${esc(s.channel)}</span>`,
      what: t("app.views_obs.sources.what.raw_mjpeg", {snapshot: `<span class="mono">/snapshot/${s.slot}.jpg</span>`}),
      path: `/feed/${s.slot}.mjpg`, size: t("app.views_obs.sources.size.720_480_stretch_to_4_3"), raw: true});
    return out;
  };
  const open = new Set();
  function drawSources() {
    const list = sources();
    const s = list.map(x => x.key + x.path).join('|') + [...open].join(',');
    if (s === sig) return;
    sig = s;
    let html = '', g = '';
    for (const x of list) {
      if (x.group !== g) { g = x.group; html += `<div class="o-group">${esc(g)}</div>`; }
      const url = base + x.path;
      html += `<div class="o-src" data-key="${x.key}"><div class="o-main"><div class="o-t">${x.title}</div><div class="o-what">${x.what}</div>
          ${x.opt ? `<div class="o-opt">${x.opt}</div>` : ''}
          <div class="o-url"><span class="mono o-urlbox" title="${esc(url)}">${esc(url)}</span><span class="o-size">${x.size}</span><button class="btn btn-sm" data-copy="${esc(url)}">${t("app.views_obs.copy_button")}</button>${x.raw ? '' : `<button class="btn btn-sm btn-ghost" data-prev="${x.key}">${open.has(x.key) ? t("app.views_obs.drawsources.html.hide_preview") : t("app.views_obs.drawsources.html.preview")}</button>`}</div></div>
        ${open.has(x.key) ? `<div class="o-prev${x.aspect ? ' feed' : ''}"><iframe src="${esc(x.path)}" title="${t("app.views_obs.preview")}" loading="lazy"></iframe></div>` : ''}</div>`;
    }
    $('#o-src', el).innerHTML = html || `<div class="empty" style="padding:var(--s4)">${t(rx ? "app.views_obs.empty.feeds" : "app.views_obs.empty.pilots")}</div>`;
  }
  $('#o-src', el).addEventListener('click', e => {
    const c = e.target.closest('[data-copy]');
    if (c) { copy(c.dataset.copy).then(() => toast(t("app.views_obs.copied_paste_it_into_an_obs_browser_source"))); return; }
    const p = e.target.closest('[data-prev]');
    if (p) { open.has(p.dataset.prev) ? open.delete(p.dataset.prev) : open.add(p.dataset.prev); drawSources(); }
  });
  $('#o-src', el).addEventListener('change', e => {
    const k = e.target.dataset.pick;
    if (!k) return;
    pick[k] = e.target.type === 'checkbox' ? e.target.checked : k === 'top' ? Math.max(3, Math.min(32, Number(e.target.value) || 10)) : e.target.value;
    try { localStorage.setItem('obs.pick', JSON.stringify(pick)); } catch { /* private window */ }
    drawSources();
  });
  const off = onState(drawSources);
  drawSources();
  return {unmount() { alive = false; off(); obsShow = () => {}; }};
};

const SETTINGS_SECTIONS = [
  ['receivers', t("app.settings_sections.receivers"), t("app.settings_sections.bands_sample_rate_diversity_fusion_tuning"), ''],
  ['picture', t("app.settings_sections.picture"), t("app.settings_sections.smooth_lines_osd_edges_sparkle_repair_comb"), ''],
  ['obs', t("app.settings_sections.video_out"), t("app.settings_sections.fpv_trackside_cameras"), ''],
  ['dvr', t("app.settings_sections.recording"), t("app.settings_sections.the_dvr_folder_quality_disk_limit"), ''],
  ['data', t("app.settings_sections.network"), t("app.settings_sections.other_devices"), ''],
  ['app', t("settings.app.title"), t("settings.app.desc"), ''],
];
views.settings = (el, arg) => {
  const sections = SETTINGS_SECTIONS.filter(x => !(isRx() && x[3]));
  let sec = sections.some(x => x[0] === arg) ? arg : (() => { try { return localStorage.getItem('settings.sec'); } catch { return null; } })();
  if (!sections.some(x => x[0] === sec)) sec = sections[0][0];
  el.innerHTML = `
    <div class="view-head"><h1>${t("app.views_settings.el_innerhtml.settings")}</h1><span class="sub">${t("app.views_settings.el_innerhtml.saved_on_this_pc_and_applied_straight_away")}</span><div class="spacer"></div>
      <a class="btn" href="#/setup" title="${t("app.views_settings.el_innerhtml.the_first_time_steps_again_adapter_first_picture")}">${t("app.views_settings.el_innerhtml.guided_setup")}</a></div>
    <div class="set-layout"><nav class="set-nav" id="set-nav">${sections.map(([k, label, d, c]) => `<a href="#/settings/${k}" data-sec="${k}" class="${c}">
        <b>${label}</b><span>${d}</span></a>`).join('')}</nav>
    <div class="set-body">
    <div class="card" data-sec="receivers"><div class="card-h"><h3>${t("app.views_settings.el_innerhtml.channels")}</h3></div><div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.bands_available")}</div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.which_bands_the_channel_pickers_offer_pilo")}</div></div>
        <div id="bands"></div></div>
    </div></div>
    <div class="card" data-sec="receivers"><div class="card-h"><h3>${t("app.views_settings.el_innerhtml.receivers")}</h3></div><div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.sample_rate")}</div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.sample_rate_note", {ms20: '<b>20 MS/s</b>', ms40: '<b>40 MS/s</b>'})}</div></div>
        <select class="select" data-s="msps"><option value="20">20 MS/s</option><option value="40">40 MS/s</option></select></div>
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.diversity_fusion")}</div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.antennas_note", {
          diversity: `<b>${t("app.views_settings.el_innerhtml.diversity")}</b>`,
          fusion: `<b>${t("app.views_settings.el_innerhtml.fusion")}</b>`,
          fpvdroid: `<b>${t("app.views_settings.el_innerhtml.fpvdroid")}</b>`,
          one: `<b>${t("app.views_settings.el_innerhtml.one_antenna")}</b>`,
        })}</div></div>
        <select class="select" data-s="antennas" data-t="str">${ANT_OPTIONS}</select></div>
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.tune_beside_the_channel")}</div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.each_adapter_tunes_about_4_mhz_to_one")}</div></div>
        <input type="checkbox" class="switch" data-s="offset_tune"></div>
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.usb_3_recovery")} <span class="pill pill-warn">${t("app.views_settings.el_innerhtml.new")}</span></div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.on_some_usb_3_ports_mostly_on_older")}</div></div>
        <input type="checkbox" class="switch" data-s="usb3_recovery"></div>
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.spread_decoding_over_more_cores")} <span class="pill pill-warn">${t("app.views_settings.el_innerhtml.new")}</span></div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.two_core_note", {decode: `<span class="mono">${t("app.views_settings.el_innerhtml.decode")}</span>`})}</div></div>
        <input type="checkbox" class="switch" data-s="two_core"></div>
      <div class="setting" id="usbcheck-row"><div style="flex:1"><div class="setting-t">${t("app.views_settings.el_innerhtml.usb_check")}</div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.watches_every_open_adapter_for_20_s_and")}</div>
        <div id="usbcheck-out" class="stack" style="margin-top:8px"></div></div>
        <div class="row" style="gap:6px"><button class="btn btn-sm" id="usbcheck-go">${t("app.views_settings.el_innerhtml.run_check")}</button>
        <button class="btn btn-sm" id="usbcheck-copy" hidden>${t("app.views_settings.el_innerhtml.copy_report")}</button></div></div>
    </div></div>
    <div class="card" data-sec="picture"><div class="card-h"><h3>${t("app.views_settings.el_innerhtml.picture")}</h3><div class="spacer"></div><span class="faint">${t("app.views_settings.el_innerhtml.every_receiver_straight_away_no_added_frames_of")}</span></div><div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.fd_recover")} <span class="pill">fpvDROID</span></div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.fd_recover_note", {fpvdroid: `<b>${t("app.views_settings.el_innerhtml.fpvdroid")}</b>`})}</div></div>
        <input type="checkbox" class="switch" data-s="fd_recover"></div>
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.fd_noise")} <span class="pill">fpvDROID</span></div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.fd_noise_note")}</div></div>
        <input type="checkbox" class="switch" data-s="fd_noise"></div>
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.fd_hold")} <span class="pill">fpvDROID</span></div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.fd_hold_note")}</div></div>
        <input type="checkbox" class="switch" data-s="fd_hold"></div>
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.fd_levels")} <span class="pill">fpvDROID</span></div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.fd_levels_note")}</div></div>
        <input type="checkbox" class="switch" data-s="fd_levels"></div>
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.sharp_osd")}</div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.crisper_osd_text_where_the_picture_is_holding")}</div></div>
        <input type="checkbox" class="switch" data-s="sharp_osd"></div>
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.sharper_feeds")} <span class="pill pill-warn">${t("app.views_settings.el_innerhtml.new_2")}</span></div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.less_compression_between_the_receiver_and")}</div></div>
        <input type="checkbox" class="switch" data-s="sharp_feeds"></div>
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.hdzero_clean_up")} <span class="pill pill-warn">${t("app.views_settings.el_innerhtml.new_2")}</span></div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.hdzero_sends_no_error_correction_so_weak_signal")}</div></div>
        <input type="checkbox" class="switch" data-s="hdz_clean"></div>
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.smooth_lines")}</div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.analog_video_sends_every_other_line_of_the")}</div></div>
        <input type="checkbox" class="switch" data-s="smooth_lines"></div>
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.static_instead_of_no_signal")}</div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.with_no_signal_an_analog_feed_shows_the")}</div></div>
        <input type="checkbox" class="switch" data-s="show_static"></div>
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.clean_osd_edges")}</div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.an_adaptive_comb_filter_ntsc_with_the_comb")}</div></div>
        <input type="checkbox" class="switch" data-s="acomb"></div>
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.sparkle_repair")}</div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.for_a_weak_picture_on_a_single_antenna")}</div></div>
        <input type="checkbox" class="switch" data-s="repair"></div>
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.comb_filter_ntsc")}</div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.separates_colour_from_brightness_using_the")}</div></div>
        <input type="checkbox" class="switch" data-s="comb"></div>
    </div></div>
    <div class="card" data-sec="obs" id="ts-card"><div class="card-h"><h3>FPV Trackside</h3><div class="spacer"></div><span class="pill" id="ts-pill"></span></div>
      <div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.send_the_video_feeds_to_fpv_trackside")}</div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.trackside_note", {action: `<b>${t("app.views_settings.el_innerhtml.video_setup_add_rtmp_server")}</b>`})}</div></div>
        <input type="checkbox" class="switch" data-s="ts_on"></div>
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.trackside_computer")}</div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.127_0_0_1_when_trackside_runs_on")}</div></div>
        <input class="input" data-s="ts_host" data-t="str"></div>
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.first_port_frame_rate_and_quality")}</div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.pilot_1_uses_the_first_port_pilot_2")}</div></div>
        <div class="sc-grid three"><label class="sl-f"><span>${t("app.views_settings.el_innerhtml.first_port")}</span><input class="input num" data-s="ts_port" type="number" min="1" max="65000"></label>
        <label class="sl-f"><span>${t("app.views_settings.el_innerhtml.frame_rate")}</span><select class="select" data-s="ts_fps"><option value="30">30 fps</option><option value="60">60 fps</option></select></label>
        <label class="sl-f"><span>${t("app.views_settings.el_innerhtml.quality")} <i>kbit/s</i></span><input class="input num" data-s="ts_kbps" type="number" min="300" max="20000" step="100"></label></div></div>
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.picture_shape")}</div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.trackside_shape_note", {
          fill: `<b>${t("app.views_settings.el_innerhtml.fill")}</b>`,
          bars: `<b>${t("app.views_settings.el_innerhtml.side_bars")}</b>`,
        })}</div></div>
        <select class="select" data-s="ts_bars" data-t="bool"><option value="false">${t("app.views_settings.el_innerhtml.fill")}</option><option value="true">${t("app.views_settings.el_innerhtml.side_bars")}</option></select></div>
      <div class="setting" style="display:block"><div class="setting-t" style="margin-bottom:6px">${t("app.views_settings.el_innerhtml.streams")}</div><div id="ts-list" class="stack" style="gap:4px"></div></div>
    </div></div>
    <div class="card ${vcamOk() ? '' : 'hidden'}" data-sec="obs" id="cam-card"><div class="card-h"><h3>${t("app.views_settings.el_innerhtml.cameras")}</h3><div class="spacer"></div><span class="pill" id="cam-pill"></span></div>
      <div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.slots_as_cameras")}</div>
        <div class="setting-d">${esc(t("app.settings.cameras.description", {
          page: t(isRx() ? "app.views_pilots.el_innerhtml.feeds" : "app.views_pilots.el_innerhtml.slots"),
          camera1: camName(1),
          camera2: camName(2),
        }))}</div>
        <div class="setting-d" id="cam-err"></div></div></div>
      <div class="setting" style="display:block"><div class="row" id="cam-list" style="gap:8px 18px"></div></div>
    </div></div>
    <div class="card" data-sec="dvr"><div class="card-h"><h3>${t("app.views_settings.el_innerhtml.recording_dvr")}</h3><div class="spacer"></div><span class="pill" id="dvr-pill"></span></div>
      <div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div><div class="setting-t">${t(isRx() ? "app.settings.dvr.record_every.feed" : "app.settings.dvr.record_every.pilot")}</div>
        <div class="setting-d">${t(isRx() ? "app.views_settings.el_innerhtml.dvr_note_feed" : "app.views_settings.el_innerhtml.dvr_note_slot", {record: `<b>${t("app.views_settings.el_innerhtml.record")}</b>`})}</div>
        <div class="setting-d" id="dvr-now"></div></div>
        <input type="checkbox" class="switch" data-s="dvr_on"></div>
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.when_a_feed_is_lost")}</div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.how_long_a_recording_waits_for_a_feed")}</div></div>
        <select class="select" style="width:260px;height:32px" data-s="dvr_hold_s">${[0, 5, 10, 15, 30, 60].map(s => `<option value="${s}">${s ? t("app.views_settings.el_innerhtml.wait_seconds", {seconds: s}) : t("app.views_settings.el_innerhtml.pause_straight_away_0_s")}</option>`).join('')}</select></div>
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.record_no_signal_static")}</div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.keep_recording_a_feed_while_it_has_no")}</div></div>
        <input type="checkbox" class="switch" data-s="dvr_nosignal"></div>
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.save_recordings_to")}</div><div class="setting-d mono" id="dvr-dir" style="overflow-wrap:anywhere"></div></div>
        <div class="row tight"><button class="btn btn-sm" id="dvr-pick">${t("app.views_settings.el_innerhtml.change")}</button><button class="btn btn-sm btn-ghost" id="dvr-open">${t("app.views_settings.el_innerhtml.open_folder")}</button>
          <button class="btn btn-sm btn-ghost hidden" id="dvr-default">${t("app.views_settings.el_innerhtml.use_the_default")}</button></div></div>
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.quality_2")}</div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.higher_keeps_more_detail_in_noisy_or_fast")}</div>
        <div class="setting-d" id="dvr-rate"></div></div>
        <div class="stack" style="gap:var(--s2)"><select class="select" style="width:100%;height:32px" data-s="dvr_quality" data-t="str"><option value="small">${t("app.views_settings.el_innerhtml.small_files_2_mbit_s")}</option><option value="standard">${t("app.views_settings.el_innerhtml.standard_4_mbit_s")}</option>
          <option value="high">${t("app.views_settings.el_innerhtml.high_8_mbit_s")}</option><option value="max">${t("app.views_settings.el_innerhtml.best_15_mbit_s")}</option><option value="custom">${t("app.views_settings.el_innerhtml.custom")}</option></select>
          <div class="sc-unit hidden" id="dvr-custom" title="${t("app.views_settings.el_innerhtml.for_every_feed_analog_or_hdzero_1_to")}"><input class="input num" type="number" min="1" max="50" step="0.5" data-s="dvr_mbps"><span class="faint">Mbit/s</span></div></div></div>
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.disk_limit")}</div>
        <div class="setting-d">${isRx() ? t("app.views_settings.el_innerhtml.disk_limit_note_feed") : t("app.views_settings.el_innerhtml.disk_limit_note_slot", {keep: `<b>${t("app.views_settings.keep")}</b>`})}</div><div class="setting-d" id="dvr-use"></div></div>
        <div class="sc-unit"><input class="input num" type="number" min="1" max="100000" step="10" data-s="dvr_max_gb"><span class="faint">GB</span></div></div>
    </div></div>
    <div class="card" data-sec="data"><div class="card-h"><h3>${t("app.views_settings.el_innerhtml.network")}</h3></div><div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.allow_other_devices_on_the_network")}</div>
        <div class="setting-d">${t("app.views_settings.el_innerhtml.lets_a_tablet_or_another_pc_open_the")} <b>${t("app.views_settings.el_innerhtml.takes_effect_when_the_app_restarts")}</b></div>
        <div class="setting-d" id="lan-now"></div></div>
        <input type="checkbox" class="switch" id="lan"></div>
      <div class="setting"><div><div class="setting-t">${t("app.views_settings.el_innerhtml.server_address")}</div><div class="setting-d">${t("app.views_settings.el_innerhtml.the_app_and_the_obs_feeds")}</div></div>
        <span class="mono" id="addr"></span></div>
    </div></div>
    <div class="card" data-sec="app" id="app-settings-card"><div class="card-h"><h3>${t("settings.app.language")}</h3></div>
      <div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div><div class="setting-t">${t("settings.app.interface_language")}</div>
        <div class="setting-d">${t("settings.app.language_hint")}</div></div>
        <select class="select" id="playrx-language" aria-label="${t("settings.app.interface_language")}">
          <option value="${AUTO}" ${getSavedLanguage() === AUTO ? 'selected' : ''}>${t("settings.app.follow_system")}</option>
          ${supportedLanguages.map(language => `<option value="${language.code}" ${getSavedLanguage() === language.code ? 'selected' : ''}>${language.nativeName}</option>`).join('')}
        </select></div>
    </div></div>
    </div></div>`;
  // one section at a time; the address follows it (#/settings/picture) without rebuilding the page
  const showSec = k => {
    sec = k;
    $$('#set-nav [data-sec]', el).forEach(x => x.classList.toggle('on', x.dataset.sec === k));
    $$('.set-body > .card[data-sec]', el).forEach(x => x.classList.toggle('hidden', x.dataset.sec !== k || (x.id === 'cam-card' && !vcamOk())));
    try { localStorage.setItem('settings.sec', k); } catch { /* private window */ }
    if (location.hash !== '#/settings/' + k) history.replaceState(null, '', '#/settings/' + k);
  };
  $('#set-nav', el).addEventListener('click', e => {
    const x = e.target.closest('[data-sec]');
    if (!x) return;
    e.preventDefault();
    showSec(x.dataset.sec);
  });
  showSec(sec);
  $('#playrx-language', el).addEventListener('change', e => setLanguagePreference(e.target.value));
  const s = S.settings;
  multiSelect($('#bands', el), {
    options: BANDS, selected: s.bands, min: 1,
    summary: (sel, names) => (sel.length === BANDS.length ? t("app.views_settings.summary.all_bands") : formatList(names)),
    async onChange(bands) {
      S.settings = await post('/api/settings', {bands});
      toast(bands.length === BANDS.length ? t("app.views_settings.onchange.all_bands_toast")
        : bands.length === 1 ? t("app.views_settings.onchange.one_band_toast", {band: BANDS.find(b => b.value === bands[0]).label})
        : t("app.views_settings.onchange.bands_toast", {count: bands.length}));
    },
  });
  // race start & voice: every control with data-s="key" saves on change
  for (const c of $$('[data-s]', el)) {
    const k = c.dataset.s;
    if (c.type === 'checkbox') c.checked = !!s[k]; else c.value = c.dataset.t === 'bool' ? String(!!s[k]) : s[k];
    c.addEventListener('change', async () => {
      const v = c.type === 'checkbox' ? c.checked : c.dataset.t === 'str' ? c.value : c.dataset.t === 'bool' ? c.value === 'true' : Number(c.value);
      S.settings = await post('/api/settings', {[k]: v});
      if (c.tagName === 'INPUT' && c.dataset.t === 'str' && v.trim() && String(S.settings[k] ?? '') !== v) {
        c.value = S.settings[k] ?? '';
        toast(k === 'obs_url' ? t("app.views_settings.the_obs_address_starts_with_ws_e_g") : t("app.views_settings.not_accepted_kept_the_previous_value"));
      }
      for (const o of $$('[data-s="' + k + '"]', el)) if (o !== c && o.type === 'checkbox') o.checked = !!S.settings[k];  // the same switch shown twice
    });
  }
  const lan = $('#lan', el);
  lan.checked = s.lan;
  lan.onchange = async () => { S.settings = await post('/api/settings', {lan: lan.checked}); show(); toast(t("app.views_settings.lan_onchange.restart_the_app_to_apply")); };
  // ---- FPV Trackside card: each pilot's stream and how it is doing
  const tsShow = () => {
    const trackside = S.state?.trackside, pill = $('#ts-pill', el), list = $('#ts-list', el);
    if (!trackside || !pill || !list) return;
    const slots = usedSlots(), live = trackside.slots.filter(x => x.state === 'live').length;
    pill.className = 'pill ' + (!trackside.on ? '' : !trackside.supported ? 'pill-bad' : live ? 'pill-good' : 'pill-warn');
    pill.textContent = !trackside.on ? t("app.views_settings.tsshow.pill_textcontent.off") : !trackside.supported ? t("app.views_settings.tsshow.pill_textcontent.not_on_this_computer_yet") : live ? t("app.views_settings.tsshow.pill_textcontent.live_count", {count: live}) : t("app.views_settings.tsshow.pill_textcontent.waiting_for_trackside");
    const lbl = {live: [t("app.views_settings.tsshow.lbl.live.live"), 'pill-good'], waiting: [t("app.views_settings.tsshow.lbl.waiting.waiting_for_trackside"), 'pill-warn'], connecting: [t("app.views_settings.tsshow.lbl.connecting.connecting"), 'pill-accent'],
                 error: [t("app.views_settings.tsshow.lbl.error.error"), 'pill-bad'], unsupported: [t("app.views_settings.tsshow.lbl.unsupported.not_available"), 'pill-bad'], idle: [t("app.views_settings.tsshow.lbl.idle.no_video"), ''], off: [t("app.views_settings.tsshow.lbl.off.off"), '']};
    const h = !trackside.on ? `<span class="faint">${t("app.views_settings.tsshow.h.off")}</span>` : slots.length ? slots.map(p => {
      const x = trackside.slots[p.slot - 1] || {}, [txt, cls] = lbl[x.state] || [x.state || '?', ''];
      return `<div class="row tight" style="flex-wrap:wrap"><b style="min-width:110px">${p.slot} · ${esc(localizeSlotName(p.name))}</b><span class="pill ${cls}">${txt}${x.state === 'live' && x.fps ? ' · ' + x.fps + ' fps' : ''}</span>
        <span class="mono faint" style="word-break:break-all">${esc(x.url || '')}</span>${x.error && x.state !== 'live' ? `<span class="faint">${esc(localizeError(x.error))}</span>` : ''}</div>`;
    }).join('') : `<span class="faint">${t("app.views_settings.tsshow.h.no_pilots")}</span>`;
    if (list.innerHTML !== h) list.innerHTML = h;
  };
  const offTs = onState(tsShow);
  tsShow();
  // ---- Cameras card: which slots are listed as webcams
  const camShow = () => {
    const box = $('#cam-list', el);
    if (!box) return;
    $('#cam-card', el).classList.toggle('hidden', !vcamOk() || sec !== 'obs');  // its own section only
    const on = [1, 2, 3, 4, 5, 6, 7, 8].filter(camOn), err = S.state?.vcam?.error || '';
    const pill = $('#cam-pill', el);
    pill.className = 'pill ' + (err ? 'pill-bad' : on.length ? 'pill-good' : '');
    pill.textContent = err ? t("app.views_settings.camshow.pill_textcontent.problem") : on.length ? t("app.views_settings.camshow.pill_textcontent.on_count", {count: on.length}) : t("app.views_settings.camshow.pill_textcontent.off");
    $('#cam-err', el).textContent = localizeError(err);
    if (editing(box)) return;
    const names = Object.fromEntries(usedSlots().map(p => [p.slot, localizeSlotName(p.name)]));
    const h = [1, 2, 3, 4, 5, 6, 7, 8].map(n => `<label class="row tight" style="flex-wrap:nowrap"><input type="checkbox" class="switch" data-cam="${n}" ${camOn(n) ? 'checked' : ''}>
      <span><b>${esc(camName(n))}</b>${names[n] ? ` <span class="faint">· ${esc(names[n])}</span>` : ''}</span></label>`).join('');
    if (box.dataset.h !== h) { box.dataset.h = h; box.innerHTML = h; }
  };
  $('#cam-list', el).addEventListener('change', async e => {
    const n = Number(e.target.dataset.cam);
    if (!n) return;
    await setCam(n, e.target.checked);
    e.target.blur();
    camShow();
  });
  const offCam = onState(camShow);
  camShow();
  $('[data-s=antennas]', el).addEventListener('change', e => { const v = e.target.value; setTimeout(() => S.settings.antennas === v && toast(antToast()), 400); });
  usbCheck(el);
  // ---- Recording (DVR)
  const dvrShow = async () => {
    const d = await get('/api/dvr').catch(() => null);
    if (!d || !alive) return;
    $('#dvr-dir', el).textContent = S.settings.dvr_dir_now || d.dir;
    $('#dvr-default', el).classList.toggle('hidden', !S.settings.dvr_dir);
    const pill = $('#dvr-pill', el);
    pill.className = 'pill ' + (d.error ? 'pill-bad' : d.recording.length ? 'pill-bad pill-live' : d.on ? 'pill-good' : '');
    pill.textContent = d.error ? t("app.views_settings.dvrshow.pill_textcontent.problem") : d.recording.length ? t("app.views_settings.dvrshow.pill_textcontent.recording_count", {count: d.recording.length}) : d.on ? t("app.views_settings.dvrshow.pill_textcontent.on") : t("app.views_settings.dvrshow.pill_textcontent.off");
    $('#dvr-now', el).innerHTML = d.error ? `<span style="color:var(--bad)">${esc(localizeError(d.error))}</span>`
      : d.recording.length ? t(isRx() ? "app.settings.dvr.recording.feeds" : "app.settings.dvr.recording.slots", {
        count: d.recording.length,
        slots: formatList(d.recording.map(r => r.slot)),
      }) : d.on ? t("app.views_settings.dvrshow.innerhtml.nothing_to_record_right_now_no_pictures") : '';
    const st = S.settings, preset = {small: 2, standard: 4, high: 8, max: 15}[st.dvr_quality], gbh = m => (m * 0.46).toFixed(1);  // GB an hour, as measured
    $('#dvr-custom', el).classList.toggle('hidden', !!preset);
    const hours = st.dvr_max_gb / ((preset || st.dvr_mbps) * 0.46);
    const noun = t(isRx() ? "app.settings.dvr.noun.feed" : "app.settings.dvr.noun.pilot");
    const hoursText = hours >= 10 ? Math.round(hours) : hours.toFixed(1);
    const fourHoursText = hours / 4 >= 10 ? Math.round(hours / 4) : (hours / 4).toFixed(1);
    $('#dvr-rate', el).textContent = (preset
      ? t("app.settings.dvr.rate.preset", {gb: gbh(preset), noun, hdzGb: gbh(preset * 1.7)})
      : t("app.settings.dvr.rate.custom", {gb: gbh(st.dvr_mbps), noun}))
      + ' ' + t("app.settings.dvr.capacity", {noun, hours: hoursText, fourHours: fourHoursText});
    const free = d.free_gb >= 0 ? t("app.settings.dvr.free_space", {free: d.free_gb.toFixed(0)}) : '';
    $('#dvr-use', el).textContent = t("app.settings.dvr.usage", {
      used: d.used_gb.toFixed(1),
      max: d.max_gb,
      count: d.segments,
    }) + (free ? ' ' + free : '');
  };
  let alive = true;
  every(3000, dvrShow, () => alive);
  $('#dvr-pick', el).classList.toggle('hidden', S.state?.platform === 'linux');  // no folder window there
  $('#dvr-pick', el).onclick = async () => {
    toast(t("app.views_settings.onclick.choose_the_folder_in_the_window_that_opens"));
    const r = await post('/api/dvr/pick').catch(() => null);
    if (r?.dir) { S.settings = await post('/api/settings', {dvr_dir: r.dir}); toast(t("app.views_settings.onclick.recordings_now_go_to", {dir: r.dir})); dvrShow(); }
  };
  for (const c of $$('[data-s^="dvr_"]', el)) c.addEventListener('change', () => setTimeout(dvrShow, 300));  // the sizes and state follow at once
  $('#dvr-open', el).onclick = () => post('/api/dvr/open');
  $('#dvr-default', el).onclick = async () => { S.settings = await post('/api/settings', {dvr_dir: ''}); dvrShow(); };
  const show = () => {
    const host = S.settings.lan_active ? (S.state?.ips?.[0] || 'localhost') : 'localhost';
    $('#addr', el).textContent = `http://${host}:${S.settings.port}/`;
    $('#lan-now', el).textContent = S.settings.lan_active ? t("app.views_settings.show.textcontent.right_now_on") : t("app.views_settings.show.textcontent.right_now_this_pc_only");
  };
  show();
  return {unmount() { alive = false; offTs(); offCam(); }};
};

// ---- Log
// ---- Feed node: lend this PC's adapters to a race PC on the network (shared cameras). Here: switch the mode
// on, see what is being sent. On a race PC: which feed nodes it can see, and nodes added by address.
views.node = el => {
  let alive = true, vid = null, sig = '';
  el.innerHTML = `
    <div class="view-head"><h1>${t("app.views_node.el_innerhtml.feed_node")}</h1><span class="sub">${t("app.views_node.el_innerhtml.share_cameras_more_adapters_than_one_pc_s")}</span></div>
    <div class="card"><div class="card-h"><div><h3>${t("app.views_node.el_innerhtml.this_pc_as_a_feed_node")}</h3>
        <div class="faint">${t("app.views_node.el_innerhtml.its_adapters_receive_feeds_for_another_pc")}</div></div>
        <div class="spacer"></div><input type="checkbox" class="switch" id="nd-on"></div>
      <div class="card-b stack" id="nd-body"></div></div>
    <div class="card" id="nd-race"><div class="card-h"><div><h3>${t("app.views_node.el_innerhtml.on_the_main_pc")}</h3>
        <div class="faint">${t("app.views_node.el_innerhtml.use_feed_node_note", {
          video: `<b>${t("app.views_node.el_innerhtml.video")}</b>`,
          network: `<b>${t("app.views_node.el_innerhtml.network_node_name")}</b>`,
        })}</div></div></div>
      <div class="card-b stack">
        <div class="setting" style="padding:0"><div><div class="setting-t">${t("app.views_node.el_innerhtml.feed_nodes_found_on_the_network")}</div>
          <div class="setting-d" id="nd-heard">${t("app.views_node.el_innerhtml.looking")}</div></div></div>
        <div class="setting" style="padding:0"><div><div class="setting-t">${t("app.views_node.el_innerhtml.add_a_feed_node_by_address")}</div>
          <div class="setting-d">${t("app.views_node.el_innerhtml.add_by_address_note", {example: '<span class="mono">192.168.1.20:8090</span>'})}</div></div>
          <div class="row tight"><input class="input mono" id="nd-manual" style="width:260px" placeholder="192.168.1.20:8090"><button class="btn btn-sm" id="nd-save">${t("app.views_node.el_innerhtml.save")}</button></div></div>
      </div></div>
    <div class="card"><div class="card-h"><h3>${t("app.views_node.el_innerhtml.how_it_works")}</h3></div><div class="card-b"><ul class="hint" style="margin:0;padding-left:18px;line-height:1.6">
      <li>${t("app.views_node.el_innerhtml.each_usb_3_controller_carries_only_so_many")}</li>
      <li>${t("app.views_node.el_innerhtml.connect_note", {wired: `<b>${t("app.views_node.el_innerhtml.wired_ethernet")}</b>`})}</li>
      <li>${t("app.views_node.el_innerhtml.the_node_sends_each_feed_s_picture_obs")}</li>
      <li>${t("app.views_node.el_innerhtml.the_first_time_windows_asks_to_let_the")}</li></ul></div></div>`;
  const on = () => !!S.settings.node_mode;
  function draw() {
    if (!alive) return;
    $('#nd-on', el).checked = on();
    $('#nd-race', el).classList.toggle('hidden', on());
    const st = S.state || {}, body = $('#nd-body', el);
    if (!on()) {
      if (vid) { vid.close(); vid = null; }
      sig = '';
        body.innerHTML = `<p class="hint" style="margin:0">${t("app.views_node.draw.body_innerhtml.off_this_pc_shows_its_own_feeds_switch")}</p>`;
      return;
    }
    const lent = (st.slots || []).filter(s => s.used);
    const s = `${st.lan}|${(st.ips || []).join()}|${st.host}|` + lent.map(x => [x.slot, x.name, x.channel, x.state, x.node_streams, x.node_lent].join(':')).join('|');
    if (s === sig) return;
    sig = s;
    const addr = (st.ips || []).map(ip => `<div class="nd-addr">${esc(ip)}:${st.port}</div>`).join('') || `<div class="faint">${t("app.views_node.draw.addr.no_network_address_not_connected")}</div>`;
    body.innerHTML = `
      ${st.lan ? '' : `<div class="card empty" style="text-align:left"><b>${t("app.views_node.draw.body_innerhtml.restart_the_app_to_finish")}</b>${t("app.views_node.draw.body_innerhtml.the_main_pc_can_reach_this_pc_only")}</div>`}
      <div class="row" style="align-items:flex-start;gap:var(--s6);flex-wrap:wrap">
        <div><div class="faint">${t("app.views_node.draw.body_innerhtml.main_pcs_see_it_as")}</div><input class="input" id="nd-name" style="width:220px;font-weight:600" maxlength="40" value="${esc(localizeNodeName(st.host) || '')}" title="${esc(t("app.views_node.draw.body_innerhtml.title_change_it_then_press_enter"))}"></div>
        <div><div class="faint">${t("app.views_node.draw.body_innerhtml.address_if_the_main_pc_doesn_t_find")}</div>${addr}</div>
        <div><div class="faint">${t("app.views_node.adapters_label")}</div><b style="font-size:var(--fs-lg)">${(st.adapters || []).length}</b></div></div>
      <div class="o-group" style="margin:0 calc(-1 * var(--s4))">${t("app.views_node.draw.body_innerhtml.feeds_the_main_pc_takes_from_this_node")}</div>
      ${lent.length ? `<div class="nd-slots">${lent.map(x => {
        const lab = STATE_LABEL[x.state] || [x.state, ''];
        return `<div class="nd-slot"><canvas data-slot="${x.slot}"></canvas><div class="nd-cap"><b>${esc(localizeSlotName(x.name))}</b><span class="faint">${esc(x.channel)}</span>
          <span class="pill ${lab[1]}">${esc(lab[0])}</span><div class="spacer"></div>
          ${x.node_streams ? `<span class="pill pill-good plain">${t("app.views_node.draw.body_innerhtml.sending")}</span>` : `<span class="pill plain">${t("app.views_node.draw.body_innerhtml.not_sent")}</span>`}</div></div>`;
      }).join('')}</div>` : `<div class="empty" style="padding:var(--s4)"><b>${t("app.views_node.draw.body_innerhtml.waiting_title")}</b>${t("app.views_node.draw.body_innerhtml.waiting_for_the_main_pc_on_the_main", {host: esc(localizeNodeName(st.host) || t("app.views_node.draw.body_innerhtml.this_node"))})}</div>`}`;
    if (vid) vid.close();
    vid = lent.length ? video(lent.map(x => x.slot), n => $(`canvas[data-slot="${n}"]`, el)) : null;
  }
  el.addEventListener('change', async e => {  // the node's name, as race PCs list it
    if (e.target.id !== 'nd-name') return;
    S.settings = await post('/api/settings', {node_name: e.target.value.trim()});
    toast(t("app.views_node.renamed"));
    sig = '';
    await pollState();
  });
  $('#nd-on', el).onchange = async e => {
    const want = e.target.checked;
    if (want && !await ask({title: t("app.views_node.onchange.title.make_this_pc_a_feed_node"), ok: t("app.views_node.onchange.ok.make_it_a_feed_node"), text:
      t("app.views_node.onchange.text.base")
      + (S.state?.lan ? '' : '<br><br>' + t("app.views_node.onchange.text.restart_needed", {restart: `<b>${t("app.views_node.onchange.text.restart_the_app")}</b>`}))})) { e.target.checked = false; return; }
    S.settings = await post('/api/settings', {node_mode: want});
    toast(want ? t("app.views_node.onchange.feed_node_mode_on") : t("app.views_node.onchange.feed_node_mode_off_this_pc_shows_its"));
    route();
  };
  // race PC: nodes heard (through /api/captures, the same list the Slots page offers)
  async function heard() {
    if (!alive || on()) return;
    const l = await get('/api/captures').catch(() => []);
    const nodes = l.filter(c => c.net);
    $('#nd-heard', el).innerHTML = nodes.length ? nodes.map(n => `<div><b>${esc(localizeNodeName(n.name))}</b> <span class="mono faint">${esc(n.id.slice(4))}</span></div>`).join('')
      : t("app.views_node.heard.innerhtml.none_yet_switch_on_feed_node_mode_on");
  }
  $('#nd-manual', el).value = S.settings.nodes || '';
  $('#nd-save', el).onclick = async () => {
    S.settings = await post('/api/settings', {nodes: $('#nd-manual', el).value.trim()});
    toast(t("app.views_node.onclick.saved"));
    heard();
  };
  every(3000, heard, () => alive);
  heard();
  const off = onState(draw);
  draw();
  return {unmount() { alive = false; off(); if (vid) vid.close(); }};
};

// CPU use (Log page): every named thread's processor time from the OS (GET /api/perf, % of ONE core over ~1 s),
// a row per pilot slot (its radio, decoder, recording, ...) and the shared work below.
const PERF_JOBS = [['usb', 'USB'], ['sim signal', t("app.perf_jobs.sim_signal")], ['demod', t("app.perf_jobs.demod")],
  ['hdz front end', t("app.perf_jobs.hdz_front_end")], ['hdz decode', t("app.perf_jobs.hdz_decode")],
  ['decode', t("app.perf_jobs.decode")], ['decode 2', t("app.perf_jobs.decode_2")], ['pictures', t("app.perf_jobs.pictures")],
  ['DVR', t("app.perf_jobs.dvr")], ['Trackside', 'Trackside']];
const PERF_JOB_LABELS = new Map(PERF_JOBS);
function perfSlotLabel(k) {
  if (k === 'scanner') return t("app.perfcard.draw.who.scanner");
  const n = Number(k.slice(5)), sl = S.state?.slots?.[n - 1];
  return `${n}${sl?.used && sl.name ? ` · ${localizeSlotName(sl.name)}` : ''}`;
}
function perfCard(el) {
  const host = $('#perf', el);
  let text = '';
  const pct = v => (v >= 0.05 ? `${v < 10 ? v.toFixed(1) : Math.round(v)}%` : '–');
  const draw = p => {
    if (!p.seconds) { host.innerHTML = `<div class="card-b hint">${t("app.perfcard.draw.host_innerhtml.measuring")}</div>`; return; }
    const slots = new Map(), shared = [];
    for (const thread of p.threads) {
      const m = /^(slot \d+|scanner) (.+)$/.exec(thread.name);
      if (!m) { shared.push(thread); continue; }
      if (!slots.has(m[1])) slots.set(m[1], {jobs: {}, total: 0});
      const s = slots.get(m[1]);
      s.jobs[m[2]] = (s.jobs[m[2]] || 0) + thread.cpu;
      s.total += thread.cpu;
    }
    // a slot with nothing running (its recorder waiting, no radio) is left out
    const rows = [...slots].filter(([, s]) => s.total >= 0.05 || Object.keys(s.jobs).some(j => j !== 'DVR' && j !== 'Trackside'))
      .sort((a, b) => (a[0] === 'scanner') - (b[0] === 'scanner') || parseInt(a[0].slice(5)) - parseInt(b[0].slice(5)));
    const cols = PERF_JOBS.filter(([k]) => rows.some(([, s]) => k in s.jobs));
    const who = k => esc(perfSlotLabel(k));
    if (p.other >= 0.05) shared.push({name: t("app.perfcard.draw.name.other_not_named_usb_library_system"), n: 0, cpu: p.other});
    shared.sort((a, b) => b.cpu - a.cpu);
    const whole = p.total / p.cores;
    $('#perf-sum', el).textContent = t("app.perfcard.summary", {total: (p.total / 100).toFixed(2), whole: whole.toFixed(1), cores: p.cores});
    host.innerHTML = `<div class="card-b flush"><table class="table perf-t">
        <thead><tr><th>${t("app.perfcard.draw.host_innerhtml.slot")}</th>${cols.map(([, l]) => `<th class="r">${l}</th>`).join('')}<th class="r">${t("app.perfcard.draw.host_innerhtml.total")}</th></tr></thead>
        <tbody>${rows.map(([k, s]) => `<tr><td>${who(k)}</td>${cols.map(([j]) => `<td class="r">${pct(s.jobs[j] || 0)}</td>`).join('')}<td class="r"><b>${pct(s.total)}</b></td></tr>`).join('') ||
          `<tr><td colspan="${cols.length + 2}" class="hint">${t("app.perfcard.draw.host_innerhtml.class_hint_no_radios_running")}</td></tr>`}</tbody></table>
      <table class="table perf-t"><thead><tr><th>${t("app.perfcard.draw.host_innerhtml.shared")}</th><th class="r">${t("app.perfcard.draw.host_innerhtml.threads")}</th><th class="r">CPU</th></tr></thead>
        <tbody>${shared.filter(thread => thread.cpu >= 0.05).map(thread => `<tr><td>${esc(localizeThreadName(thread.name))}</td><td class="r">${thread.n || ''}</td><td class="r">${pct(thread.cpu)}</td></tr>`).join('') ||
          `<tr><td colspan="3" class="hint">${t("app.perfcard.draw.host_innerhtml.nothing_else_busy")}</td></tr>`}</tbody></table></div>`;
    text = t("app.perfcard.text.header", {product: S.state?.product || 'Play League', version: $('#brand-ver')?.textContent || '', summary: $('#perf-sum', el).textContent}) + '\n' +
      rows.map(([k, s]) => `${perfSlotLabel(k)}: ${Object.entries(s.jobs).filter(([, v]) => v >= 0.05).map(([j, v]) => `${PERF_JOB_LABELS.get(j) || j} ${pct(v)}`).join(', ')} = ${pct(s.total)}`).join('\n') +
      '\n' + shared.filter(thread => thread.cpu >= 0.05).map(thread => `${localizeThreadName(thread.name)}${thread.n > 1 ? ` (${thread.n})` : ''}: ${pct(thread.cpu)}`).join('\n');
  };
  $('#perf-copy', el).onclick = () => text && copy(text);
  return draw;
}

// ---------------------------------------------------------------- What's new: every version (web/changelog.js)
const NEWS_KIND = {new: [t("app.news_kind.new.new"), 'pill-good'], better: [t("app.news_kind.better.better"), 'pill-accent'], fixed: [t("app.news_kind.fixed.fixed"), 'pill-warn']};
const newsApp = () => (isRx() ? 'rx' : 'league');
// (a change's text; [name](https://github.com/name) in it: whoever is thanked, a link that opens in the browser)
const newsText = text => esc(text).replace(/\[([^\]]+)\]\((https:\/\/github\.com\/[\w-]+)\)/g, '<a href="$2" target="_blank" rel="noopener">$1</a>');
const newsRows = list => list.map(e => `<section class="news-v"><div class="news-h"><b>${esc(e.v)}</b><span>${
  new Date(e.d + 'T12:00').toLocaleDateString(t("app.newsrows.en_gb"), {day: 'numeric', month: 'short', year: 'numeric'})}</span></div>
  <ul>${e.c.map(([k, text]) => `<li><span class="pill plain ${NEWS_KIND[k][1]}">${NEWS_KIND[k][0]}</span><span>${newsText(text)}</span></li>`).join('')}</ul></section>`).join('');
views.news = el => {
  const all = logFor(newsApp()), ver = S.state?.version || '';
  el.innerHTML = `<div class="view-head"><h1>${t("app.views_news.el_innerhtml.what_s_new")}</h1><span class="muted">${ver ? t("app.views_news.el_innerhtml.you_have", {version: esc(ver)}) : ''}</span><div class="spacer"></div>
    <input class="input news-find" id="news-find" type="search" placeholder="${t("app.views_news.el_innerhtml.find_a_change")}" aria-label="${t("app.views_news.el_innerhtml.find_a_change")}"></div>
    <div class="card"><div class="card-b news" id="news-list"></div></div>`;
  const show = () => {
    const w = $('#news-find', el).value.trim().toLowerCase();
    const list = !w ? all : all.map(e => (e.v.startsWith(w) ? e : {...e, c: e.c.filter(x => x[1].toLowerCase().includes(w))})).filter(e => e.c.length);
    $('#news-list', el).innerHTML = newsRows(list) || `<div class="faint">${t("app.views_news.show.innerhtml.nothing_found")}</div>`;
  };
  $('#news-find', el).oninput = show;
  show();
  return {};
};
// After an update: every version up to this one in a window that scrolls, what is new since the version last seen on
// this computer first, then the earlier updates. It comes back at every start until it
// is closed; closing it is kept by the app (seen_version), so it stays away until the next update.
async function newsNote() {
  let ver = S.state?.version, seen = S.settings?.seen_version;
  for (let i = 0; i < 60 && !(ver && seen); i++) {  // (the engine may still be starting)
    await new Promise(r => setTimeout(r, 1000));
    try { S.settings = await get('/api/settings'); } catch { /* next time */ }
    ver = S.state?.version;
    seen = S.settings?.seen_version;
  }
  if (!ver || !seen) return;
  const all = logFor(newsApp()).filter(e => cmpVer(e.v, ver) <= 0), fresh = all.filter(e => cmpVer(e.v, seen) > 0), old = all.slice(fresh.length);
  if (!fresh.length) return;
  const bg = document.createElement('div');
  bg.className = 'ask-bg';
  bg.innerHTML = `<div class="ask news-note" role="dialog" aria-modal="true" aria-label="${t("app.newsnote.title")}"><h3>${t("app.newsnote.heading", {product: esc(S.state.product || ''), version: esc(ver)})}</h3>
    <div class="news" tabindex="0">${newsRows(fresh)}${old.length ? `<div class="news-old">${t("app.newsnote.earlier_updates")}</div>${newsRows(old)}` : ''}</div>
    <div class="row news-foot"><span class="faint">${t("app.newsnote.bg_innerhtml.always_here_under_what_s_new_in_the")}</span><div class="spacer"></div><button class="btn btn-primary" data-n="ok">${t("app.newsnote.bg_innerhtml.got_it")}</button></div></div>`;
  const close = async () => {
    bg.remove();
    document.removeEventListener('keydown', key, true);
    try { S.settings = await post('/api/settings', {seen_version: ver}); } catch { /* shown again next time */ }
  };
  const key = e => { if (e.key === 'Escape') { e.stopPropagation(); close(); } };
  bg.addEventListener('click', e => { if (e.target.closest('[data-n]')) close(); });
  document.addEventListener('keydown', key, true);
  document.body.append(bg);
  $('.news', bg).focus();  // (arrow keys and Page Down scroll it)
}

// ---- Guided setup: opens on a new installation's first start (setting setup_done), and again from Settings.
// Short steps, each of which can be skipped: is the adapter all right, a first picture, how it looks, what it is for,
// and in Play League what a race needs. Nothing here is special to setup: it changes the same settings and feeds as
// the pages it points to.
const SU = {made: 0, sys: '', use: new Set(['watch']), wantScan: false};  // made: the feed setup itself added (it may move it)
try { SU.made = Number(sessionStorage.getItem('setup.made')) || 0; } catch { /* private window */ }
const suMade = n => { SU.made = n; try { sessionStorage.setItem('setup.made', n); } catch { /* private window */ } };
const setupDone = async to => {
  try { S.settings = await post('/api/settings', {setup_done: true}); } catch { /* asked again next start */ }
  if (to) location.hash = to;
};
// one setting's row: bound by data-s in views.setup
const suRow = (title, d, ctl) => `<div class="setting"><div><div class="setting-t">${title}</div><div class="setting-d">${d}</div></div>${ctl}</div>`;
const suSwitch = (k, title, d) => suRow(title, d, `<input type="checkbox" class="switch" data-s="${k}" aria-label="${title}">`);
const suUrl = u => `<div class="drv-cmd"><code class="mono">${esc(u)}</code><button class="btn btn-sm" data-copy="${esc(u)}">${t("app.copyrow.copy")}</button></div>`;

views.setup = (el, arg) => {
  const rx = isRx(), app = esc(S.state?.product || 'Play League'), win = S.state?.platform === 'windows', feed = rx ? t("app.views_setup.feed.feed") : t("app.views_setup.feed.pilot");
  // the feed the steps show: the one setup added, else the first there is
  const slot = () => usedSlots().find(s => s.slot === SU.made) || usedSlots()[0];
  const goodAdapters = () => (S.state?.adapters || []).filter(a => a.usb3 && !a.driver);
  let offVideo = null, vidKey = 0, alive = true;
  // the live picture (steps 2 and 3)
  const vidHtml = '<div class="su-vid"><canvas></canvas><div class="su-msg"></div></div><div class="su-under"></div>';
  const vidShow = () => {
    const s = slot(), n = s?.slot || 0;
    if (n !== vidKey) {
      offVideo?.close();
      vidKey = n;
      const c = $('.su-vid canvas', el);
      c.getContext('2d').clearRect(0, 0, c.width, c.height);
      offVideo = n ? video([n], () => $('.su-vid canvas', el)) : null;
    }
    const m = {no_signal: t("app.views_setup.vidshow.m.no_signal.no_signal"), lost: t("app.views_setup.vidshow.m.lost.signal_lost"), opening: t("app.views_setup.vidshow.m.opening.opening_adapter"), starting: t("app.views_setup.vidshow.m.starting.starting_adapter"), reconnecting: t("app.views_setup.vidshow.m.reconnecting.reconnecting"), no_adapter: t("app.views_setup.vidshow.m.no_adapter.no_adapter"), error: t("app.views_setup.vidshow.m.error.adapter_error"), paused: t("app.views_setup.vidshow.m.paused.paused"), timing: t("app.views_setup.vidshow.m.timing.timing_only"), rotorhazard: t("app.views_setup.vidshow.m.rotorhazard.rotorhazard_timing"), usb_wait: t("app.views_setup.vidshow.m.usb_wait.no_usb_picture"), usb_error: t("app.views_setup.vidshow.m.usb_error.usb_video_error")};
    $('.su-msg', el).textContent = S.state?.scan.running ? t("app.views_setup.vidshow.textcontent.looking_for_quads") : !s ? t("app.views_setup.vidshow.textcontent.no_channel_chosen_yet") : m[s.state] || '';
    const u = s ? `<b>${esc(s.channel)} ${Math.round(s.mhz)}</b> ${statePill(s)}${s.state === 'locked' ? `<span class="faint">${s.fps} fps</span>` : ''}` : '';
    const box = $('.su-under', el);
    if (box.innerHTML !== u) box.innerHTML = u;
  };

  const steps = [{
    t: t("app.views_setup.steps.t.adapter"), h: t("app.views_setup.steps.h.is_your_adapter_ready"),
    ok: () => goodAdapters().length > 0,
    html: () => `<p class="su-lead">${t("app.views_setup.steps.html.adapter_lead", {
      app,
      chip: '<b>RTL8812BU</b>',
      usb3: '<b>USB 3</b>',
      feed,
    })}</p>
      <div class="su-ads" id="su-ads"></div>
      <div class="row"><button class="btn" id="su-rescan">${t("app.views_setup.steps.html.look_again")}</button></div>
      <div class="drv-help su-drv hidden" id="su-drv"></div>`,
    mount() {
      $('#su-rescan', el).onclick = () => post('/api/adapters/rescan').then(pollState).catch(() => toast(t("app.views_setup.steps.mount.onclick.could_not_look_for_adapters")));
      $('#su-drv', el).addEventListener('click', copyClick);
    },
    update() {
      const st = S.state, probs = st.driver_problems || [];
      const item = (cls, head, text) => `<div class="su-ad ${cls}"><i>${cls === 'ok' ? '✓' : '!'}</i><div><b>${head}</b><div>${text}</div></div></div>`;
      const setUp = win ? t("app.views_setup.steps.update.setup", {app, command: `<b>${app} - ${t("app.setup_adapters")}</b>`}) : '';
      let h = st.adapters.map(a => {
        const who = `${esc(a.label || localizeAdapterName(a.name) || t("app.steps.update.h.who.adapter"))} <span class="faint">${t("app.steps.update.h.who.port", {id: esc(a.id)})}</span>`;
        if (a.driver) return item('bad', who, t("app.views_setup.steps.update.h.windows_has_put_its_own_wi_fi_driver"));
        if (!a.usb3) return item('bad', who, t("app.views_setup.steps.update.h.connected_at_usb_2_which_is_too_slow") + (win ? ' ' + t("app.views_setup.steps.update.h.already_in_one_windows_may_have_changed_its", {link: `<a href="#/adapters/driver">${t("app.views_setup.steps.update.h.how_to_check")}</a>`}) : ''));
        return item('ok', who, t(win ? "app.views_setup.steps.update.h.ready_win" : "app.views_setup.steps.update.h.ready"));
      }).join('');
      if (!st.adapters.length && probs.length) h = item('bad', t("app.views_setup.steps.update.h.wrong_driver"), t("app.views_setup.steps.update.h.windows_has_put_its_own_wi_fi_driver_2"));
      else if (!st.adapters.length) h = st.usb_busy ? item('wait', t("app.views_setup.steps.update.h.looking_for_adapters"), t("app.views_setup.steps.update.h.this_takes_a_few_seconds"))
        : item('bad', t("app.views_setup.steps.update.h.no_adapter_found"), t("app.views_setup.steps.update.h.plug_one_in_then_press_look_again", {look_again: `<b>${t("app.views_setup.steps.html.look_again")}</b>`}) + (win ? ' ' + t("app.views_setup.steps.update.h.already_plugged_in_it_probably_has_no_receiver") + ' ' + setUp : ''));
      const box = $('#su-ads', el), d = $('#su-drv', el), on = probs.length > 0 || (!st.adapters.length && !d.classList.contains('hidden'));  // (the steps ask to unplug them)
      if (box.dataset.h !== h) box.dataset.h = h, box.innerHTML = h;
      $('#su-rescan', el).disabled = st.usb_busy;
      d.classList.toggle('hidden', !on);
      if (on) showDriverSteps(d, S);
    },
  }, {
    t: t("app.views_setup.steps.t.first_picture"), h: t("app.views_setup.steps.h.get_your_first_picture"), vid: true,
    ok: () => slot()?.state === 'locked',
    html: () => `<p class="su-lead">${t("app.views_setup.steps.html.power_up_a_quad_a_few_metres_away", {app})}</p>
      <div class="su-form"><div class="field"><span>${t("app.views_setup.steps.html.video_system")}</span><div class="seg su-seg" id="su-sys"><button data-v="analog">${t("app.views_setup.steps.html.analog")}</button><button data-v="hdzero">HDZero</button></div></div>
        <label class="field"><span>${t("app.views_setup.steps.html.channel")}</span><select class="select" id="su-ch"></select></label></div>
      <div class="su-scan"><button class="btn" id="su-scan">${t("app.views_setup.steps.html.find_my_quad")}</button><span class="hint" id="su-scanmsg"></span></div>
      <div class="su-found" id="su-found"></div>
      <div class="su-tip" id="su-tip"></div>`,
    mount() {
      const sel = $('#su-ch', el), sys = () => SU.sys || slot()?.system || 'analog';
      const fill = () => {
        const s = slot(), hdz = sys() === 'hdzero';
        for (const b of $$('#su-sys button', el)) b.classList.toggle('on', b.dataset.v === sys());
        // every band, not only those switched on: someone new does not know theirs is off (choosing one switches it on)
        sel.innerHTML = `<option value="">${t("app.steps.mount.fill.sel_innerhtml.choose")}</option>` + BANDS.filter(b => !hdz || b.value === 'R').map(b => `<optgroup label="${esc(b.label)}">${S.channels.filter(c => c.band === b.value)
          .map(c => `<option value="${esc(c.name)}" data-mhz="${c.mhz}">${esc(c.name)} · ${c.mhz}</option>`).join('')}</optgroup>`).join('');
        sel.value = s && (s.system || 'analog') === sys() ? s.channel : '';
        if (sel.selectedIndex < 0) sel.value = '';
      };
      this.fill = fill;
      this.tune = async (channel, mhz) => {
        const band = S.channels.find(c => c.name === channel)?.band;
        try {
          if (band && !S.settings.bands.includes(band)) S.settings = await post('/api/settings', {bands: [...S.settings.bands, band]});
          let n = slot()?.slot;
          if (!n) { n = (await post('/api/pilots', {name: '', pilot_id: 0, channel, mhz})).slot; suMade(n); }
          await post(`/api/pilots/${n}`, {system: sys(), channel, mhz});
          await pollState();
          fill();
        } catch (err) { toast(err.status === 409 ? t("app.views_setup.steps.mount.tune.all_8_slots_are_in_use") : t("app.views_setup.steps.mount.tune.could_not_tune_to_it")); }
      };
      for (const b of $$('#su-sys button', el)) b.onclick = () => {
        SU.sys = b.dataset.v;
        const s = slot(), c = s && S.channels.find(x => x.name === s.channel);
        fill();
        if (c && (SU.sys === 'analog' || c.band === 'R')) this.tune(c.name, c.mhz);
      };
      sel.onchange = () => { const c = chosen(sel); sel.blur(); if (c.channel) this.tune(c.channel, c.mhz); };
      // looking needs an adapter nobody uses: with one adapter, the feed setup added steps aside for it
      $('#su-scan', el).onclick = async () => {
        try {
          if (!S.state.scan.spare && SU.made && usedSlots().some(s => s.slot === SU.made)) { await post(`/api/pilots/${SU.made}/remove`); suMade(0); }
          for (let i = 0; i < 20 && !S.state.scan.spare; i++) { await new Promise(r => setTimeout(r, 250)); await pollState(); }
          SU.sys = 'analog';
          fill();
          SU.wantScan = true;
          await post('/api/scan');
          await pollState();
        } catch { toast(t("app.views_setup.steps.mount.onclick.could_not_start_looking")); }
      };
      $('#su-found', el).addEventListener('click', e => {
        const b = e.target.closest('[data-mhz]');
        if (b) { SU.sys = 'analog'; this.tune(b.dataset.ch, Number(b.dataset.mhz)); }
      });
      fill();
      this.sig = '';
    },
    update() {
      const s = slot(), sc = S.state.scan, sig = s ? `${s.slot}/${s.channel}/${s.system}` : '';
      if (sig !== this.sig && document.activeElement !== $('#su-ch', el)) { this.sig = sig; this.fill(); }
      const can = sc.spare || (SU.made && s?.slot === SU.made), b = $('#su-scan', el);
      b.disabled = sc.running || !can;
      b.textContent = sc.running ? t("app.views_setup.steps.update.b_textcontent.looking", {percent: sc.steps ? Math.min(99, Math.round(100 * sc.step / sc.steps)) + '%' : ''}) : t("app.views_setup.steps.update.b_textcontent.find_my_quad");
      $('#su-scanmsg', el).textContent = sc.running ? t("app.views_setup.steps.update.textcontent.checking_every_channel") : !can ? (goodAdapters().length ? t("app.views_setup.steps.update.textcontent.needs_an_adapter_that_nothing_is_using") : t("app.views_setup.steps.update.textcontent.needs_a_working_adapter_step_1")) : t("app.views_setup.steps.update.textcontent.analog_only_takes_a_few_seconds");
      const f = SU.wantScan && !sc.running ? (sc.found.length ? `<span class="faint">${t("app.views_setup.steps.update.f.found")}</span>` + sc.found.map(x => `<button class="btn btn-sm${s && s.channel === x.name ? ' btn-primary' : ''}" data-mhz="${x.mhz}" data-ch="${esc(x.name)}">${esc(x.name || x.mhz.toFixed(0))} · ${x.snr.toFixed(0)} dB</button>`).join('')
        : `<span class="faint">${t("app.views_setup.steps.update.f.no_analog_video_found_is_the_quad_powered")}</span>`) : '';
      const fb = $('#su-found', el);
      if (fb.dataset.h !== f) fb.dataset.h = f, fb.innerHTML = f;
      const tip = !s || sc.running ? '' : s.state === 'locked' ? t("app.views_setup.steps.update.tip.that_works_you_have_a_picture", {ok: `<b class="ok-t">${t("app.views_setup.steps.update.tip.that_works")}</b>`})
        : s.state === 'no_signal' || s.state === 'lost' ? `<b>${t("app.setup.tips.no_picture")}</b> ${t("app.setup.tips.check_channel", {channel: esc(s.channel), mhz: Math.round(s.mhz)})}${s.system === 'hdzero' ? ' ' + t("app.views_setup.steps.update.tip.hdzero_can_take_a_few_seconds_to_appear") : ''}`
        : s.state === 'opening' || s.state === 'starting' ? t("app.views_setup.steps.update.tip.starting_the_adapter_the_first_time_takes_a")
        : s.state === 'reconnecting' ? t("app.views_setup.steps.update.tip.reconnecting")
        : s.state === 'no_adapter' ? t("app.views_setup.steps.update.tip.no_working_adapter_is_free_for_this_channel")
        : s.state === 'error' ? t(s.error ? "app.views_setup.steps.update.tip.error_detail" : "app.views_setup.steps.update.tip.error", {error: s.error ? esc(localizeError(s.error)) : ''})
        : '';
      const tb = $('#su-tip', el);
      if (tb.dataset.h !== tip) tb.dataset.h = tip, tb.innerHTML = tip;
    },
  }, {
    t: t("app.views_setup.steps.t.picture"), h: t("app.views_setup.steps.h.set_up_the_picture"), vid: true,
    html: () => {
      // the computer the page runs on is the one decoding only when it is open there
      const slow = ['localhost', '127.0.0.1'].includes(location.hostname) && navigator.hardwareConcurrency <= 4;
      return `<p class="su-lead">${t(slot()?.state === 'locked' ? "app.views_setup.steps.html.picture_lead" : "app.views_setup.steps.html.picture_lead_nopic")}</p>
      ${suSwitch('diversity', t("app.views_setup.steps.html.diversity"), `${t("app.views_setup.steps.html.combines_both_of_the_adapter_s_antennas_into")}<div class="su-ab" id="su-ab"></div>`)}
      ${suSwitch('sharp_osd', t("app.views_setup.steps.html.sharp_osd"), t("app.views_setup.steps.html.crisper_on_screen_text_on_analog_video_switch"))}
      ${suSwitch('two_core', t("app.views_setup.steps.html.slower_computer"), `${t("app.views_setup.steps.html.shares_the_work_over_more_processor_cores_for")} ${slow ? `<b class="ok-t">${t("app.views_setup.steps.html.suggested_for_this_computer")}</b>` : t("app.views_setup.steps.html.most_computers_don_t_need_it")}`)}`;
    },
    update() {
      const s = slot(), h = s && s.system !== 'hdzero' && s.state === 'locked' ? t("app.views_setup.steps.update.h.antenna_b_now", {info: abInfo(s)}) : '';
      const b = $('#su-ab', el);
      if (b.dataset.h !== h) b.dataset.h = h, b.innerHTML = h;
    },
  }, {
    t: t("app.views_setup.steps.t.use"), h: t("app.views_setup.steps.h.what_will_you_use_it_for"),
    html: () => {
      const c = (k, title, d) => `<button class="su-use" data-use="${k}" aria-pressed="false"><b>${title}</b><span>${d}</span></button>`;
      return `<p class="su-lead">${t("app.views_setup.steps.html.choose_as_many_as_you_like_you_ll")}</p>
      <div class="su-uses">${c('watch', t("app.views_setup.steps.html.watching"), t("app.views_setup.steps.html.feeds_on_this_screen"))}${c('obs', 'OBS', t("app.views_setup.steps.html.streaming_or_recording_with_obs"))}${c('ts', 'FPV Trackside', t("app.views_setup.steps.html.send_the_feeds_to_trackside"))}
      </div><div id="su-panels"></div>`;
    },
    mount() {
      $('.su-uses', el).onclick = e => {
        const b = e.target.closest('[data-use]');
        if (!b) return;
        SU.use[SU.use.has(b.dataset.use) ? 'delete' : 'add'](b.dataset.use);
        this.show();
      };
      $('#su-panels', el).addEventListener('click', copyClick);
      this.show = () => {
        for (const b of $$('[data-use]', el)) { const on = SU.use.has(b.dataset.use); b.classList.toggle('on', on); b.setAttribute('aria-pressed', on); }
        const s = slot(), n = s?.slot || 1, ts = S.state.trackside;
        const box = (title, h) => `<div class="su-panel"><h3>${title}</h3>${h}</div>`;
        let h = '';
        if (SU.use.has('watch')) h += box(t("app.steps.mount.show.h.watching"), `<ul>
          <li>${t("app.steps.mount.show.h.live_page_item", {live: `<b>${t("shell.nav.live")}</b>`})}</li>
          <li>${t("app.steps.mount.show.h.watch_channel_item", {watch: `<b>${t("app.steps.mount.show.h.watch_channel")}</b>`})}</li>
          ${S.state.lowlat?.supported ? `<li>${t("app.steps.mount.show.h.low_latency_item", {low_latency: `<b>${t("app.views_live.el_innerhtml.low_latency")}</b>`})}</li>` : ''}
          <li>${t("app.steps.mount.show.h.saves_the_feeds_as_video_files_the_folder", {record: `<b>${t("app.steps.mount.show.h.record")}</b>`})}</li></ul>`);
        if (SU.use.has('obs')) h += box('OBS', `<p>${t("app.steps.mount.show.h.obs_note", {browser: `<b>${t("app.steps.mount.show.h.browser")}</b>`})}</p>
          ${suUrl(s?.url || `http://localhost:${S.state.port}/pilot/${n}`)}<p>${t("app.steps.mount.show.h.the_obs_page_has_the_address_of_every", {obs: '<b>OBS</b>'})}</p>`);
        if (SU.use.has('ts')) h += box('FPV Trackside', ts && !ts.supported ? `<p>${t("app.steps.mount.show.h.not_available_on_this_computer_yet")}</p>`
          : suSwitch('ts_on', t("app.steps.mount.show.h.send_the_feeds_to_fpv_trackside"), t("app.steps.mount.show.h.trackside_note", {steps: `<b>${t("app.steps.mount.show.h.video_setup_add_rtmp_server")}</b>`, feed})));
        $('#su-panels', el).innerHTML = h;
        bind($('#su-panels', el));
      };
      this.show();
    },
  }];
  const n = Math.min(steps.length, Math.max(1, Number(arg) || 1)), step = steps[n - 1], last = n === steps.length;

  // the same switches as in Settings
  function bind(root) {
    for (const c of $$('[data-s]', root)) {
      const k = c.dataset.s, set = () => { if (c.type === 'checkbox') c.checked = !!S.settings[k]; else c.value = S.settings[k]; };
      set();
      c.addEventListener('change', async () => {
        try { S.settings = await post('/api/settings', {[k]: c.type === 'checkbox' ? c.checked : c.value}); } catch { toast(t("app.views_setup.bind.could_not_change_it")); }
        set();
      });
    }
  }

  el.innerHTML = `<div class="su"><div class="view-head"><h1>${t("app.setup.title", {product: app})}</h1><div class="spacer"></div><button class="btn btn-ghost" id="su-close">${t("app.views_setup.el_innerhtml.close_setup")}</button></div>
    <nav class="steps su-steps" aria-label="${t("app.views_setup.el_innerhtml.setup_steps")}">${steps.map((x, i) => `<a class="step ${i + 1 === n ? 'now' : i + 1 < n ? 'done' : ''}" href="#/setup/${i + 1}"${i + 1 === n ? ' aria-current="step"' : ''}><i>${i + 1}</i>${x.t}</a>`).join('')}</nav>
    <div class="card"><div class="card-b"><h2>${step.h}</h2>
      ${step.vid ? `<div class="su-two"><div>${step.html()}</div><div>${vidHtml}</div></div>` : step.html()}</div>
      <div class="su-foot"><button class="btn" id="su-back"${n === 1 ? ' disabled' : ''}>${t("app.setup.back")}</button><div class="spacer"></div><button class="btn btn-primary" id="su-next"></button></div></div>
    <p class="hint">${t("app.views_setup.el_innerhtml.you_can_open_this_again_from_settings_at")}</p></div>`;
  bind(el);
  step.mount?.();
  const home = rx ? '#/live' : '#/dash';
  $('#su-close', el).onclick = () => { toast(t("app.views_setup.onclick.open_it_again_from_settings")); setupDone(home); };
  $('#su-back', el).onclick = () => { location.hash = `#/setup/${n - 1}`; };
  $('#su-next', el).onclick = () => { if (last) setupDone(home); else location.hash = `#/setup/${n + 1}`; };
  const update = () => {
    if (!S.state) return;
    if (step.vid) vidShow();
    step.update?.();
    const good = !step.ok || step.ok(), b = $('#su-next', el), label = last ? t("app.views_setup.update.t.finish") : good ? t("app.views_setup.update.t.next") : t("app.views_setup.update.t.skip_this_step");
    if (b.textContent !== label) b.textContent = label;
    b.classList.toggle('btn-primary', good);
  };
  const off = onState(update);
  update();
  return {unmount() { alive = false; off(); offVideo?.close(); }};
};

views.log = el => {
  el.innerHTML = `<div class="view-head"><h1>${t("app.views_log.el_innerhtml.log")}</h1></div>
    <div class="card"><div class="card-h"><h3>${t("app.views_log.el_innerhtml.cpu_use")}</h3><span class="hint">${t("app.views_log.el_innerhtml.of_one_core_from_the_system_s_own")}</span><div class="spacer"></div>
      <span class="mono muted" id="perf-sum"></span><button class="btn btn-sm" id="perf-copy">${t("app.views_log.el_innerhtml.copy")}</button></div><div id="perf"></div></div>
    <div class="card"><div class="log" id="log"></div></div>`;
  const box = $('#log', el);
  let seq = 0, alive = true;
  const perf = perfCard(el);
  const stopPerf = every(2000, async () => perf(await get('/api/perf')), () => alive);
  const stop = every(500, async () => {
    const j = await get('/api/log?since=' + seq);
    if (!j.lines.length) return;
    seq = j.seq;
    const atEnd = box.scrollTop + box.clientHeight >= box.scrollHeight - 20;
    box.insertAdjacentHTML('beforeend', j.lines.map(l => `<div class="${esc(l[0])}">${esc(l)}</div>`).join(''));
    while (box.childElementCount > 1000) box.firstElementChild.remove();
    if (atEnd) box.scrollTop = box.scrollHeight;
  }, () => alive);
  return {unmount() { alive = false; stop(); stopPerf(); }};
};

// ---------------------------------------------------------------- start
(async function start() {
  try { S.channels = await get('/api/channels'); } catch { S.channels = [{name: 'R1', band: 'R', mhz: 5658}]; }
  try { S.settings = await get('/api/settings'); } catch { /* defaults */ }
  try { S.state = await get('/api/state'); } catch { /* the engine may still be starting */ }
  applyEdition();  // before the first full poll: Play RX must not ask for the race start
  await pollState().catch(() => {});
  if (S.settings.setup_done === false && !location.hash) location.replace('#/setup');  // a new installation: the guided setup, until it is finished or closed
  route();
  every(400, pollState);
  newsNote();
  // live events: a pass, a phase change or a league edit refreshes at once (the poll is the fallback)
  let soon = 0;
  renderObsSwitch();
  events(e => {
    if (e.type === 'obs') { S.settings.obs_sources = e.on; renderObsSwitch(); return; }  // (switched from another device)
    if (e.type === 'league' || e.type === 'heat') for (const fn of leagueListeners) fn(e);
    if (!soon) soon = setTimeout(() => { soon = 0; pollState().catch(() => {}); }, 30);
  });
})();

// Settings -> Receivers -> USB check: start a 20 s watch of every open adapter's stream, show it filling in, then a
// report line to copy (GET/POST /api/usb_check).
function usbCheck(el) {
  const out = $('#usbcheck-out', el), go = $('#usbcheck-go', el), cp = $('#usbcheck-copy', el);
  if (!out || !go) return;
  let report = '', stop = null;
  const show = r => {
    report = r.report || '';
    cp.hidden = !report || r.running;
    go.disabled = !!r.running;
    go.textContent = r.running ? t("app.usbcheck.checking", {seconds: Math.ceil(r.left)}) : r.ran ? t("app.usbcheck.show.go_textcontent.run_again") : t("app.usbcheck.show.go_textcontent.run_check");
    if (!r.ran) { out.innerHTML = ''; return; }
    const pc = [r.cpu, r.power && (r.power === 'battery' ? `<b class="warn-t">${t("app.usbcheck.show.pc.on_battery")}</b>` : t("app.usbcheck.show.pc.on_mains")),
      r.plan && t("app.usbcheck.show.pc.plan", {plan: esc(localizePowerPlan(r.plan))}), r.mode && (r.mode === 'best power efficiency' ? `<b class="warn-t">${t("app.usbcheck.show.pc.mode", {mode: esc(localizePowerMode(r.mode))})}</b>` : t("app.usbcheck.show.pc.mode", {mode: esc(localizePowerMode(r.mode))}))]
      .filter(Boolean).map(s => s === r.cpu ? esc(s) : s).join(' · ');
    const rows = (r.adapters || []).map(a => {
      const who = esc(a.label || localizeAdapterName(a.name) || t("app.usbcheck.show.rows.who.adapter")) + ` <span class="faint">${esc(a.id)} · ${isRx() ? t("app.usbcheck.show.rows.who.feed") : t("app.usbcheck.show.rows.who.pilot")} ${a.slot} · USB ${a.usb3 ? 3 : 2}</span>`;
      let res;
      if (a.gone) res = `<span class="faint">${t("app.usbcheck.show.rows.res.released_during_the_check")}</span>`;
      else if (a.pct < 0) res = `<span class="faint">${a.gapped ? t("app.usbcheck.show.rows.res.timing_only_gapped_no_sample_count") : t("app.usbcheck.show.rows.res.not_streaming")}</span>`;
      else {
        const good = a.pct >= 99.5 && a.restarts === 0;
        res = `<b class="${good ? 'ok-t' : 'warn-t'}">${t("app.usbcheck.samples", {pct: a.pct.toFixed(1)})}</b> ${t("app.usbcheck.connection_events", {restarts: a.restarts, drops: a.drops, unlocked: a.unwedged})}`;
      }
      const ctl = a.controller ? `<div class="faint">${esc(a.controller)}</div>` : '';
      const warn = !a.usb3 ? `<div class="warn-t">${t("app.usbcheck.show.rows.warn.usb_2_link_too_slow_for_video_use")}</div>` : '';
      return `<div>${who}<div>${res}</div>${ctl}${warn}</div>`;
    }).join('') || `<div class="faint">${t("app.usbcheck.show.rows.no_adapter_was_open_when_the_check_started")}</div>`;
    out.innerHTML = (pc ? `<div class="faint">${pc}</div>` : '') + rows;
  };
  const poll = () => get('/api/usb_check').then(r => {
    show(r);
    if (!r.running && stop) { stop(); stop = null; }
    return r;
  });
  const watch = () => { if (!stop) stop = every(1000, poll, () => el.isConnected); };
  go.onclick = () => post('/api/usb_check', {seconds: 20}).then(r => { show(r); watch(); });
  cp.onclick = async () => {
    try { await navigator.clipboard.writeText(report); toast(t("app.usbcheck.cp_onclick.usb_check_report_copied")); } catch { prompt(t("app.usbcheck.cp_onclick.copy_this"), report); }
  };
  poll().then(r => { if (r.running) watch(); }).catch(() => {});
}
