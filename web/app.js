// AnalogRX app: shell (race bar, navigation) and views. Talks to the engine over the JSON API.
import {$, $$, esc, get, post, toast, ask, copy, fit, cssVar, every, video, multiSelect, events} from './arx.js';
import {logFor, cmpVer} from './changelog.js';
import {view as analyserView} from './analyser.js';
import {showDriverSteps, simpleSteps, driverFiles, copyText} from './driver.js';

// ---------------------------------------------------------------- shared state
const S = {state: null, race: null, channels: [], settings: {bands: ['R']}};
const BANDS = [
  {value: 'R', label: 'Raceband', hint: 'R1–R8'},
  {value: 'F', label: 'Fatshark / ImmersionRC', hint: 'F1–F8'},
  {value: 'A', label: 'Boscam A', hint: 'A1–A8'},
  {value: 'B', label: 'Boscam B', hint: 'B1–B8'},
  {value: 'E', label: 'Boscam E', hint: 'E1–E8'},
  {value: 'L', label: 'Lowband', hint: 'L1–L8 · 5362–5621 MHz'},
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
  locked: ['Locked', 'pill-good'], no_signal: ['No signal', 'pill-warn'], opening: ['Opening adapter', 'pill-accent'],
  no_adapter: ['No adapter', 'pill-bad'], reconnecting: ['Reconnecting', 'pill-warn'], error: ['Adapter error', 'pill-bad'], closed: ['Closed', ''],
  analyser: ['Signal analyser', 'pill-accent'], timing: ['Timing only', 'pill-good'], rotorhazard: ['RotorHazard', 'pill-good'],
  usb_live: ['USB video', 'pill-good'], usb_wait: ['USB: no picture', 'pill-warn'], usb_error: ['USB video error', 'pill-bad'],
  net_live: ['Feed node', 'pill-good'], net_wait: ['Feed node: no picture', 'pill-warn'], net_error: ['Feed node not reached', 'pill-bad'],
};
// Slots: where a slot's pictures come from (the adapter, or a capture device such as a USB video receiver)
let CAPTURES = [];
const loadCaptures = () => get('/api/captures').then(l => { CAPTURES = Array.isArray(l) ? l : []; }).catch(() => {});
function videoOpts(p) {
  const cur = p.video || '';
  let o = `<option value="" ${cur ? '' : 'selected'}>Adapter</option>`;
  const kind = id => (String(id).startsWith('net:') ? 'Network' : 'USB');  // a feed node on the network, or a USB device
  for (const c of CAPTURES) o += `<option value="${esc(c.id)}" ${c.id === cur ? 'selected' : ''}>${kind(c.id)} · ${esc(c.name)}</option>`;
  if (cur && !CAPTURES.some(c => c.id === cur)) o += `<option value="${esc(cur)}" selected>${kind(cur)} · ${esc(p.video_name || 'device')} (${kind(cur) === 'Network' ? 'not heard' : 'not plugged in'})</option>`;
  return o;
}
// an adapter's name for people: the one given on Adapters & scan, else "Adapter <USB port>"
const adapterName = id => { const a = S.state?.adapters?.find(x => x.id === id); return a?.label || (id ? 'Adapter ' + id : ''); };
// Slots: the adapter picker for a slot (Auto, or one adapter by its USB port)
function adapterOpts(p) {
  const ads = S.state?.adapters || [];
  const cur = p.pin || '';
  let o = `<option value="" ${cur ? '' : 'selected'}>Auto${!cur && p.adapter ? ' · ' + esc(adapterName(p.adapter)) : ''}</option>`;
  for (const a of ads) o += `<option value="${esc(a.id)}" ${a.id === cur ? 'selected' : ''}>${esc(a.label || 'Adapter ' + a.id)}${a.label ? ' · ' + esc(a.id) : ''}</option>`;
  if (cur && !ads.some(a => a.id === cur)) o += `<option value="${esc(cur)}" selected>${esc(adapterName(cur))} (not plugged in)</option>`;
  return o;
}
const statePill = s => {
  const [t, c] = STATE_LABEL[s.state] || [s.state || '?', ''];
  return `<span class="pill ${c}">${esc(t)}</span>`;
};
// two-antenna video: what each antenna adds (the radio's last second)
function abInfo(p) {
  const d = p.ab;
  if (!d || !d.on) return '<span class="faint">Off</span>';
  const fu = S.settings.antennas === 'fusion' && p.system !== 'hdzero';
  if (d.snr_a <= -99) return `<span class="faint">On</span>`;
  if (d.snr_a < 0 && d.snr_b < 0) return `<span class="faint">On · no signal</span>`;
  const share = Math.round(d.b_share * 100);
  const gain = d.snr_c - Math.max(d.snr_a, d.snr_b);
  const tip = `A ${d.snr_a.toFixed(1)} dB, B ${d.snr_b.toFixed(1)} dB, combined ${d.snr_c.toFixed(1)} dB SNR · A faded ${(d.a_fade * 100).toFixed(0)}% of the time${d.a_fade > 0 ? `, ${Math.round(d.rescued * 100)}% of that rescued by B` : ''}${fu ? ` · Fusion at work ${Math.round((d.fused || 0) * 100)}% (less on a clean signal)` : ''}`;
  const cls = d.coherence < 0.1 && d.snr_b < 0 ? 'pill-warn' : 'pill-good';
  const txt = d.coherence < 0.1 && d.snr_b < 0 ? 'B hears nothing' : `B ${share}% · +${Math.max(0, gain).toFixed(1)} dB`;
  return `<span class="pill ${cls}" title="${esc(tip)}">${txt}</span>`;
}
// Record signal: how long. Analog at 20 MS/s gets more, to catch a picture breaking up; the rest is twice the data
const recSecs = p => p.system === 'hdzero' || S.settings.msps === 40 ? 1 : 3;
// How an adapter's two antennas are used (settings antennas): the Live page and Settings → Receivers
const ANT_OPTIONS = '<option value="diversity">Diversity</option><option value="fusion">Fusion</option><option value="fpvdroid">fpvDROID</option><option value="off">One antenna</option>';
const antToast = () => ({diversity: 'Diversity: both antennas combined', fusion: 'Fusion: both antennas cleaned up and combined', fpvdroid: 'fpvDROID: its own decoder, both antennas', off: 'One antenna: antenna A only'})[S.settings.antennas]
  + (S.settings.diversity && !isRx() ? '. Timing uses Best of A/B' : '');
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
  return list.map(c => `<option value="${esc(c.name)}" data-mhz="${c.mhz}" ${c === cur ? 'selected' : ''}>${esc(c.name)} · ${c.mhz}${on.has(c.band) ? '' : ' (band off)'}</option>`).join('');
}
const chosen = select => ({channel: select.value, mhz: Number(select.selectedOptions[0]?.dataset.mhz)});


// Windows Update can put Realtek's own Wi-Fi driver on a receiver adapter (it outranks WinUSB): the adapter then
// shows at USB 2, "too slow", and never opens. A banner says so on every page; the steps (driver.js) are on the
// Adapters page.
const copyRow = c => `<div class="drv-cmd"><code class="mono">${esc(c)}</code><button class="btn btn-sm" data-copy="${esc(c)}">Copy</button></div>`;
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
  const who = probs.map(p => `<b>${esc(p.name || 'RTL8812BU')}</b>${p.port ? ` <span class="faint">(port ${esc(p.port)})</span>` : ''}`).join(', ');
  box.innerHTML = `<div class="drv-row"><div><div class="drv-head">${probs.length > 1 ? `${probs.length} adapters are` : 'An adapter is'} on the Windows Wi-Fi driver, not the receiver driver</div>
    <div>Windows Update has replaced the driver on ${who}, so it shows as USB 2 and can't be used.${infs.length ? ` The file to remove on this PC: <b class="mono">${infs.map(esc).join(', ')}</b>.` : ''}</div></div>
    <a class="btn btn-primary" href="#/adapters/driver">Show the steps</a></div>`;
}


// ---------------------------------------------------------------- race bar + shell
function renderBar() {
  const st = S.state;
  $('#sim-pill').classList.toggle('hidden', !st.sim);
  $('#foot').innerHTML = `${usedSlots().length} feed(s) · ${st.adapters.length} adapter(s)<br>` +
    `OBS: <span class="mono">localhost:${st.port}</span>` + (st.feed_error ? `<br><span style="color:var(--bad)">${esc(st.feed_error)}</span>` : '');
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
  b.innerHTML = `<i class="obs-dot"></i>OBS ${on ? 'on' : 'off'}`;
  b.title = on ? 'OBS pages are live. Switch off to blank them and stop their video (saves this PC and OBS work when you are not streaming)'
    : 'OBS pages are off: blank, idle, no video. Switch on before you go live (they come back at once)';
}
$('#obs-src').onclick = async () => {
  try {
    S.settings = await post('/api/settings', {obs_sources: S.settings.obs_sources === false});
    renderObsSwitch();
  } catch { toast('Could not switch the OBS pages'); }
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
  $('#nav-pilots').textContent = rx ? 'Feeds' : 'Slots';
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
    <div class="view-head"><h1>Live</h1><span class="sub" id="live-sub"></span><div class="spacer"></div>
      <span class="faint live-hint">Click a feed to show it alone · F11 full screen</span>
      <button class="btn hidden" id="live-rec"><i class="rec-dot"></i><span></span></button>
      <button class="btn hidden" id="live-ll" title="Low latency: the feed you clicked (or the first) in its own window, each line drawn the moment it arrives instead of a whole picture at a time. F11 or double-click in that window for full screen: the lowest latency."><svg viewBox="0 0 24 24" width="16" height="16" fill="none" stroke="currentColor" stroke-width="2" stroke-linejoin="round" style="vertical-align:-3px;margin-right:4px"><path d="M13 2 4 14h7l-1 8 9-12h-7z"/></svg><span>Low latency</span></button>
      <select class="select" id="live-ant" aria-label="Antennas" title="How each adapter's two antennas make the picture, on every feed.&#10;Diversity: both added together, the stronger one counting for more.&#10;Fusion: each is cleaned up first, for a weak signal or reflections off walls and the ground. Uses more processor.&#10;fpvDROID: the decoder of the fpvDROID app, with its own way of combining the antennas. Made for weak signals, and uses the least processor.&#10;One antenna: antenna A only.">${ANT_OPTIONS}</select>
      <select class="select hidden" id="live-shape" aria-label="Picture shape"><optgroup label="Picture shape"><option value="0">Auto</option><option value="1">4:3</option><option value="2">16:9</option></optgroup><option value="" hidden>Mixed</option></select>
      <button class="btn" id="live-hd" title="HD picture on every feed: a steady picture (still parts like OSD text and sky settle down) and less noise near the edge of range. Adds no delay. Highlighted when on. Costs about a fifth of a CPU core per feed. (Sharp OSD is in Settings → Picture.)">HD</button>
      <span class="faint hidden" id="live-llstat" title="In the app: from a line arriving over USB to the moment it is handed to the display (average · worst in the last second). Add the display's own scan-out: about half a refresh (8 ms at 60 Hz, 2 ms at 240 Hz)."></span>
      <label class="row tight hidden" id="live-llsolo" title="While low latency is on, the other feeds stop decoding (their timing and pictures too), so the low latency feed has the PC to itself. They come back when low latency ends."><input type="checkbox" class="switch"><span class="faint">Pause other feeds</span></label>
      <select class="select" id="live-add" title="Watch a channel: adds a feed on it, no setup needed"></select></div>
    <div class="tiles" id="tiles"></div>`;
  // the quick way in: pick a channel, get a feed on it (named "Pilot n"; rename it on the Slots / Feeds page later)
  // low latency: one feed in its own Direct3D window (Windows), drawn line by line
  const llBtn = $('#live-ll', el);
  llBtn.onclick = async () => {
    const cur = S.state?.lowlat?.slot || 0, first = usedSlots()[0]?.slot || 0;
    const want = cur ? 0 : (focus || first);
    if (!cur && !want) return toast('Watch a channel first');
    try {
      const r = await post('/api/lowlat', {slot: want});
      if (want && !r.slot) toast('Could not open the low latency window');
      else if (want) toast('Low latency window open · F11 there for full screen');
      await pollState();
    } catch { toast('Could not change low latency'); }
  };
  // HD: on or off for every feed (settings hd); the button is highlighted while it is on
  const hdBtn = $('#live-hd', el);
  hdBtn.onclick = async () => {
    try {
      S.settings = await post('/api/settings', {hd: !S.settings.hd});
      toast(S.settings.hd ? 'HD on' : 'HD off');
      hdUpdate();
    } catch { toast('Could not change HD'); }
  };
  // Diversity, Fusion or one antenna, for every feed (settings antennas)
  const antSel = $('#live-ant', el);
  antSel.onchange = async () => {
    const v = antSel.value;
    antSel.blur();
    try {
      S.settings = await post('/api/settings', {antennas: v});
      toast(antToast());
    } catch { toast('Could not change the antennas'); }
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
      toast(`${focus && list[0] ? list[0].name || 'Feed ' + focus : 'Every feed'}: picture ${['Auto (16:9 when the camera says so)', '4:3', '16:9'][v]}`);
    } catch { toast('Could not change the picture shape'); }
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
    const title = `Picture shape of ${focus ? list[0].name || 'this feed' : list.length > 1 ? 'every feed (click a feed to change only that one)' : 'the feed'}.\nAuto: 16:9 when the camera says so, else 4:3${w < 0 ? '' : ` (it says ${w ? '16:9' : '4:3'} now)`}.\nMany analog 16:9 cameras don't say: if the picture looks squeezed, choose 16:9.`;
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
    const txt = !d.on ? 'Record' : d.error ? "Can't record" : d.slots.length ? `REC ${recTime()}` : `${recWaiting().length ? 'Paused' : 'No video'} ${recTime()}`;
    const span = recBtn.querySelector('span');
    if (span.textContent !== txt) span.textContent = txt;
    const title = !d.on ? 'Record every feed (folder and quality: Settings → Recording)'
      : d.error ? `${d.error}. Click for the recording settings`
      : `${d.slots.length ? `Recording ${d.slots.length} feed${d.slots.length === 1 ? '' : 's'}` : recWaiting().length ? 'Paused: no signal. The clips so far are saved, and recording starts again by itself when a feed is back. Going' : 'Nothing to record until a feed has a picture (Settings → Recording → Record no signal). Going'} to ${S.settings.dvr_dir_now}. Click to stop. Folder and quality: Settings → Recording`;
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
    const name = n => S.state.slots[n - 1]?.name || `Feed ${n}`;
    const back = (waited || []).filter(n => !all.some(w => w.slot === n) && d.slots.includes(n));
    waited = all.map(w => w.slot);
    if (back.length) toast(`${back.map(name).join(', ')} ${back.length > 1 ? 'are' : 'is'} back: recording a new clip`);
    const others = d.slots.some(n => !all.some(w => w.slot === n));  // (one just coming back is not another feed)
    const sig = list.map(w => `${w.id}/${name(w.slot)}`).join() + (others ? '+' : '');
    if (sig !== noteSig) {
      noteSig = sig;
      if (list.length) {
        const many = list.length > 1, s = list[0].after;
        $('b', note).innerHTML = `Recording paused<i class="who">: no signal from ${esc(list.map(w => name(w.slot)).join(', '))}</i>`;
        $('.long', note).textContent = `${s && list.every(w => w.after === s) ? `No signal for ${s} seconds: ` : ''}${many ? 'clips' : 'clip'} saved. A new one starts by itself when ${many ? 'a feed' : 'the feed'} is back.${others ? ' Other feeds are still recording.' : ''}`.replace(/^c/, 'C');
        $('.short', note).textContent = `${many ? 'Clips' : 'Clip'} saved. Resumes by itself.`;
        note.title = `${$('b', note).textContent}. ${$('.long', note).textContent}`;
        $('[data-n=stop]', note).textContent = others ? 'Save all recordings' : 'Save recording';
        $('[data-n=stop]', note).title = 'Stops recording. Every clip is saved';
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
    if (d.on && S.race?.running && !await ask({title: 'Stop recording during a race?', text: 'The rest of this race will have no replay.', ok: 'Stop recording', danger: true})) return;
    const len = recTime();
    recBtn.disabled = true;
    try {
      S.settings = await post('/api/settings', {dvr_on: !d.on});
      toast(d.on ? `Recording stopped and saved (${len})` + (isRx() ? '' : '. Races have no replay until you record again') : 'Recording every feed');
      await pollState();
    } catch { toast('Could not change recording'); }
    recBtn.disabled = false;
  };
  function hdUpdate() { hdBtn.classList.toggle('btn-primary', !!S.settings.hd); }
  function llUpdate() {
    const ll = S.state?.lowlat || {}, on = ll.slot || 0;
    llBtn.classList.toggle('hidden', !ll.supported);
    llBtn.classList.toggle('btn-primary', !!on);
    const s = on && usedSlots().find(x => x.slot === on);
    const txt = on ? `Low latency: ${s?.name || 'Feed ' + on} · stop` : 'Low latency';
    const span = llBtn.querySelector('span');
    if (span.textContent !== txt) span.textContent = txt;
    if (ll.error && !on) llBtn.title = 'Low latency: ' + ll.error;
    const stat = $('#live-llstat', el), solo = $('#live-llsolo', el), box = solo.querySelector('input');
    stat.classList.toggle('hidden', !on);
    const st = on ? (ll.age_ms ? `${ll.age_ms.toFixed(1)} ms in app · worst ${ll.age_max_ms.toFixed(1)}` : 'waiting for a picture') + (ll.fullscreen ? ' · full screen' : ' · windowed (F11 there)') : '';
    if (stat.textContent !== st) stat.textContent = st;
    solo.classList.toggle('hidden', !ll.supported);
    if (document.activeElement !== box) box.checked = !!ll.solo;
  }
  $('#live-llsolo input', el).onchange = async e => {
    try { await post('/api/lowlat', {solo: e.target.checked}); await pollState(); }
    catch { toast('Could not change it'); }
  };
  const addSel = $('#live-add', el);
  let addSig = '';
  function fillAdd() {
    const full = usedSlots().length >= 8;
    const sig = S.settings.bands.join('') + '/' + S.channels.length + '/' + full;
    if (sig === addSig || document.activeElement === addSel) return;
    addSig = sig;
    addSel.innerHTML = `<option value="">${full ? 'All 8 slots in use' : '+ Watch a channel…'}</option>` + (full ? '' : channelOptions(0).replace(/ selected/g, ''));
    addSel.value = '';
    addSel.disabled = full;
  }
  addSel.onchange = async () => {
    if (!addSel.value) return;
    const ch = chosen(addSel);
    addSel.value = '';
    addSel.blur();
    try { await post('/api/pilots', {name: '', pilot_id: 0, ...ch}); toast(`Watching ${ch.channel}`); await pollState(); }
    catch (err) { toast(err.status === 409 ? 'All 8 slots are in use' : 'Could not add the feed'); }
  };
  const tilesEl = $('#tiles', el), tiles = new Map();
  let stream = null, streamKey = '';  // one WebSocket for every tile, reopened when the pilots change
  const tileHtml = n => `<canvas></canvas><div class="tile-cap"><span class="tile-n">${n}</span><span class="tile-name"></span><span class="tile-ch"></span></div>
    <div class="tile-ctl"><select class="select tile-sel" title="Channel"></select>
      <button class="btn btn-icon tile-fs" title="Full screen (Esc to leave)"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round"><path d="M4 9V4h5M20 9V4h-5M4 15v5h5M20 15v5h-5"/></svg></button></div>
    <div class="tile-laps"></div><div class="tile-msg"></div><div class="tile-foot"></div>`;

  function layout() {
    if (fsFocus && !document.body.classList.contains('immersive')) { fsFocus = false; focus = 0; return update(); }  // left full screen: back to every feed
    const shown = [...tiles.values()].filter(t => !t.hidden);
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
    const ar = shown.every(t => t.classList.contains('wide')) ? 16 / 9 : 4 / 3;  // every feed 16:9: wider tiles fit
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
    $('#live-sub', el).textContent = slots.length ? `${slots.length} ${isRx() ? 'feed' : 'pilot'}${slots.length > 1 ? 's' : ''}` : '';
    const want = new Set(slots.map(s => s.slot));
    for (const [n, t] of tiles) if (!want.has(n)) { t.remove(); tiles.delete(n); }
    const key = [...want].join(',');
    if (key !== streamKey) {
      stream?.close();
      streamKey = key;
      stream = key ? video([...want], n => tiles.get(n)?.querySelector('canvas')) : null;
    }
    for (const s of slots) {
      let t = tiles.get(s.slot);
      if (!t) {
        t = document.createElement('div');
        t.className = 'tile';
        t.innerHTML = tileHtml(s.slot);
        t.onclick = () => { focus = focus === s.slot ? 0 : s.slot; update(); };
        const ctl = t.querySelector('.tile-ctl'), sel = t.querySelector('.tile-sel');
        ctl.onclick = e => e.stopPropagation();  // the controls: not "show this feed alone"
        sel.onchange = async () => {
          const ch = chosen(sel);
          sel.blur();
          try { await post(`/api/pilots/${s.slot}`, ch); toast(`Feed ${s.slot} → ${ch.channel}`); await pollState(); }
          catch { toast('Could not change the channel'); }
        };
        t.querySelector('.tile-fs').onclick = () => {
          if (document.body.classList.contains('immersive') && focus === s.slot) { immersive(false); layout(); return; }
          if (focus !== s.slot) fsFocus = true;  // the grid comes back when full screen ends
          focus = s.slot;
          immersive(true);
          update();
        };
        tiles.set(s.slot, t);
        tilesEl.append(t);
      }
      const sel = t.querySelector('.tile-sel'), selSig = s.channel + '/' + s.system + '/' + Math.round(s.mhz) + '/' + S.settings.bands.join('') + '/' + S.channels.length;
      if (sel.dataset.sig !== selSig && document.activeElement !== sel) { sel.dataset.sig = selSig; sel.innerHTML = channelOptions(s.mhz, s.channel, s.system === 'hdzero'); }
      t.hidden = focus && focus !== s.slot && want.has(focus);
      t.classList.toggle('wide', !!s.wide);  // a 16:9 camera: a 16:9 tile
      if (!t.querySelector('.tile-rec')) t.querySelector('.tile-cap').insertAdjacentHTML('beforeend', '<i class="rec-dot tile-rec" title="Being recorded"></i>');
      t.querySelector('.tile-rec').classList.toggle('hidden', !S.state.dvr?.slots.includes(s.slot));
      t.querySelector('.tile-name').textContent = s.name;
      t.querySelector('.tile-ch').textContent = `${s.channel} ${Math.round(s.mhz)}`;
      const msg = {analyser: 'PAUSED · SIGNAL ANALYSER', paused: 'PAUSED · LOW LATENCY', no_signal: 'NO SIGNAL', opening: 'OPENING ADAPTER', reconnecting: 'RECONNECTING', no_adapter: 'NO ADAPTER', error: 'ADAPTER ERROR', timing: 'TIMING ONLY', rotorhazard: 'ROTORHAZARD TIMING', usb_wait: 'NO USB PICTURE', usb_error: 'USB VIDEO ERROR'}[s.state] || '';
      // not locked, but pictures still arriving (a weak or breaking-up signal): don't cover them with "NO SIGNAL"
      const pics = performance.now() - Number(t.querySelector('canvas').dataset.at || -1e9) < 1500;
      const weak = s.state === 'no_signal' && pics;
      t.querySelector('.tile-msg').textContent = weak ? '' : msg;
      const r = raceOf(s.slot);
      const llPill = S.state?.lowlat?.slot === s.slot ? ' <span class="pill pill-accent plain" title="Also in the low latency window">LOW LATENCY</span>' : '';
      const still = weak && S.settings.show_static, foot = s.state === 'locked' ? `<span class="pill pill-good">${s.fps} fps</span>${llPill}` : still ? '<span class="pill pill-warn">No signal</span>' : weak ? '<span class="pill pill-warn" title="The receiver is not locked onto this picture: move closer, or check the channel">Weak signal</span>' : '';
      const paused = recWaiting().some(w => w.slot === s.slot) ? '<span class="pill" title="No signal: the clip so far is saved. A new one starts by itself when the feed is back">Recording paused</span>' : '';
      const fe = t.querySelector('.tile-foot');
      if (fe.dataset.h !== foot + paused) fe.dataset.h = foot + paused, fe.innerHTML = foot + paused;
    }
    if (!slots.length && !$('.empty', el)) tilesEl.insertAdjacentHTML('beforebegin',
      `<div class="card empty"><b>Nothing to watch yet</b>Pick a channel from <b>+ Watch a channel</b> (top right) to see it straight away, let the <a href="#/setup">guided setup</a> help, or set up named ${isRx() ? 'feeds on the <a href="#/pilots">Feeds</a>' : 'pilots on the <a href="#/pilots">Slots</a>'} page.</div>`);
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
  toast(err ? `Camera: ${err}` : on ? `“${camName(n)}” is now a camera: restart Discord / Trackside / OBS to see it` : `“${camName(n)}” removed from the camera list`);
}

// ---- Pilots: add, rename, change channel, remove; OBS URLs
views.pilots = el => {
  // Play RX calls them feeds, and sets each feed's gain here (it has no Timing page)
  const rx = isRx(), Noun = rx ? 'Feed' : 'Pilot', noun = Noun.toLowerCase();
  el.innerHTML = `
    <div class="view-head"><h1>${rx ? 'Feeds' : 'Slots'}</h1><span class="sub">${rx ? 'Each feed gets a slot, an adapter and an OBS feed of its own.'
      : 'Who flies on each adapter right now. Pick a pilot from your <a href="#/roster">pilot list</a> (or type a guest’s name); loading a heat from an <a href="#/events">event</a> fills them too. Each slot keeps its adapter, gate tuning and OBS feed.'}</span></div>
    <div class="card"><div class="card-b"><form class="row wide" id="add">
      ${rx ? '' : '<label class="field" style="flex:1;min-width:200px"><span>Pilot</span><select class="select" name="pid"></select></label>'}
      <label class="field ${rx ? '' : 'hidden'}" data-guest style="flex:1;min-width:180px"><span>${rx ? 'Feed name' : 'Guest name'}</span><input class="input" name="name" placeholder="${rx ? 'e.g. Alex, or Gate cam' : 'e.g. Sam'}" maxlength="40"></label>
      <label class="field"><span>Channel</span><select class="select" name="ch">${channelOptions(0)}</select></label>
      <div class="field"><span>&nbsp;</span><button class="btn btn-primary">Add ${noun}</button></div>
    </form></div></div>
    <div class="sl-list" id="rows"></div>
    <p class="hint">In OBS: Sources → + → <b>Browser</b>, paste a ${noun}'s URL, width 1280, height 960. A slot keeps its URL when
    the ${noun} in it changes, so set OBS up once.${rx ? ' Gain: start at 30 dB; <b>Auto</b> sets it from the strongest signal of the last 20 s (fly close to the antenna first).' : ' The race standings overlay is on the <a href="#/race">Race</a> page.'}</p>`;
  $('#add', el).onsubmit = async e => {
    e.preventDefault();
    const f = e.target;
    try {
      const pid = rx ? 0 : Number(f.pid.value) || 0;
      if (!rx && f.pid.value === '') return toast('Choose a pilot (or Guest)');
      await post('/api/pilots', {name: f.name.value.trim(), pilot_id: pid, ...chosen(f.ch)});
      f.name.value = '';
      if (!rx) f.pid.value = '';
      f.name.focus();
      pollState();
    } catch (err) { toast(err.status === 409 ? `All 8 ${noun} slots are in use` : `Could not add the ${noun}`); }
  };
  const rows = $('#rows', el);
  let sig = '', list = [];
  // the pilot list: a picker for each slot (choose who flies on that adapter) and for Add
  const pilotOpts = (id, inUse) => `${list.map(p => `<option value="${p.id}" ${p.id === id ? 'selected' : ''} ${inUse.has(p.id) && p.id !== id ? 'disabled' : ''}>${esc(p.name)}${p.callsign ? ` · ${esc(p.callsign)}` : ''}${inUse.has(p.id) && p.id !== id ? ' (in a slot)' : ''}</option>`).join('')}`;
  function fillAdd() {
    if (rx) return;
    const sel = $('#add [name=pid]', el), v = sel.value;
    const inUse = new Set(usedSlots().map(s => s.pilot_id).filter(Boolean));
    sel.innerHTML = `<option value="">Choose…</option>${pilotOpts(0, inUse)}<option value="0">Guest (type a name)</option>`;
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
        <div class="sl-head"><div class="sl-h1"><span class="rc-slot sl-n" title="Slot ${p.slot}">${p.slot}</span>
          <div class="sl-who">${rx ? `<input class="input" data-k="name" value="${esc(p.name)}" maxlength="40" title="Feed name">`
            : `<select class="select" data-k="pid" title="Who flies on this adapter">${pilotOpts(p.pilot_id, inUse)}
              <option value="0" ${p.pilot_id ? '' : 'selected'}>Guest</option></select>
              ${p.pilot_id ? '' : `<input class="input" data-k="name" value="${esc(p.name)}" maxlength="40" placeholder="Guest name">`}`}</div></div>
          <div class="sl-state" data-k="state"></div>
          <div class="sl-acts">${p.video ? '' : `<button class="btn btn-sm btn-ghost" data-act="record" title="Save ${recSecs(p)} second${recSecs(p) === 1 ? '' : 's'} of this slot's raw radio signal from both antennas (${recSecs(p) === 1 ? 'about 320' : 'about 480'} MB) to the rec folder. ${p.system === 'hdzero' ? 'For an HDZero quad that doesn&#39;t show a picture, for example: send us the files so we can teach the decoder its format.' : 'Press it while the picture is breaking up: the files let us compare ways of cleaning it up on your own signal.'}">Record signal</button>`}<button class="btn btn-sm" data-act="remove" title="Remove from slot ${p.slot}">Remove</button></div></div>
        <div class="sl-body">
          <section class="sl-sec sl-radio"><div class="rc-sec-h">Radio</div><div class="sl-grid">
            ${fld('System', `<select class="select" data-k="system"><option value="analog" ${p.system === 'hdzero' ? '' : 'selected'}>Analog</option><option value="hdzero" ${p.system === 'hdzero' ? 'selected' : ''}>HDZero</option></select>`, 'The video system the pilot flies. HDZero: Raceband channels only, decoded at 40 MS/s (about one CPU core per HDZero pilot).')}
            ${fld('Channel', `<select class="select" data-k="mhz">${channelOptions(p.mhz, p.channel, p.system === 'hdzero')}</select>`)}
            ${fld('Video', `<select class="select" data-k="video">${videoOpts(p)}</select>`, 'Video from the adapter, or from a USB video receiver / capture card (set its channel on the receiver itself). With USB video the adapter only times laps (none needed with RotorHazard).')}
            ${fld('Adapter', `<select class="select" data-k="adapter">${adapterOpts(p)}</select>`, 'Which adapter this slot uses. Auto: whichever is free. Name adapters on Adapters &amp; scan.')}
            ${fld('<span data-k="abhow">Diversity</span>', '<span class="sl-val" data-k="abinfo"></span>', 'Both antennas used together: Diversity, Fusion or fpvDROID, chosen on the Live page')}
            ${fld('Picture', `<select class="select" data-k="shape"><option value="0" ${p.shape ? '' : 'selected'}>Auto</option><option value="1" ${p.shape === 1 ? 'selected' : ''}>4:3</option><option value="2" ${p.shape === 2 ? 'selected' : ''}>16:9</option></select>`, 'The camera&#39;s picture shape. 16:9: a 16:9 camera squeezes its picture into the 4:3 frame; it is shown 16:9 with black bars above and below, in the same box. Auto: 16:9 when the camera sends the widescreen signal (PAL WSS / NTSC ID-1; HDZero transmitters always say). Many analog FPV cameras don&#39;t: then pick 16:9.')}
            ${rx ? fld('Gain', `<div class="row tight" style="flex-wrap:nowrap"><input class="input num" data-k="gain" type="number" min="0" max="45" step="1" value="${p.gain_db < 0 ? 30 : p.gain_db}" style="width:64px"><span class="faint">dB</span><button class="btn btn-sm btn-ghost" data-act="autogain" title="Set from the strongest signal of the last 20 s">Auto</button></div>`) : ''}
          </div></section>
          ${rx ? '' : `<section class="sl-sec"><div class="rc-sec-h">Timing</div><div class="sl-grid one">
            ${fld('Quad', p.pilot_id ? `<div class="sl-qp" data-qp-slot="${p.slot}"></div>` : '<span class="faint sl-val">Guest: no quads</span>', 'The quad this pilot flies: its gate timing (and RotorHazard levels) are kept with it', 'div')}
            ${fld('Gate', `<div class="sl-val"><a class="btn btn-sm" href="#/timing/${p.slot}">Tune gate</a></div>`, '', 'div')}</div></section>`}
          <section class="sl-sec"><div class="rc-sec-h">Outputs</div><div class="sl-grid one">
            ${fld('OBS browser source', `<div class="sl-val sl-url"><span class="mono" title="${esc(p.url)}">${esc(String(p.url).split('/').slice(3).map(x => '/' + x).join(''))}</span><button class="btn btn-sm" data-act="copy" title="Copy ${esc(p.url)}">Copy</button></div>`, '', 'div')}
            ${vcamOk() ? fld('Camera', '<div class="sl-val sl-cam"><input type="checkbox" class="switch" data-k="cam"><span class="faint" data-k="camname"></span></div>', `Listed as “${esc(camName(p.slot))}” in Discord, FPV Trackside, OBS and other programs (restart them to see a new one)`) : ''}</div></section>
        </div>
      </div>`).join('') : `<div class="card empty"><b>No ${noun}s</b>Add the first one above.</div>`;
      // each pilot's quad (their gate timing), picked here too
    }
    for (const p of slots) {
      const tr = rows.querySelector(`.sl-card[data-slot="${p.slot}"]`);
      if (!tr) continue;
      const gl = p.glitches, gh = statePill(p) + (p.video_error || p.video_format ? `<div class="faint" style="font-size:var(--fs-xs);margin-top:2px;max-width:260px;white-space:normal">${esc(p.video_error || p.video_format)}</div>` : '') + (p.share_note ? `<div class="faint" style="font-size:var(--fs-xs);margin-top:2px;max-width:260px;white-space:normal">${esc(p.share_note)}</div>` : '') + (gl && (gl.restarts || gl.rephases || gl.lost) ? `<div class="faint" style="font-size:var(--fs-xs);margin-top:2px" title="Since the adapter opened. USB restarts: the stream paused and restarted. Re-syncs: the picture jumped and the decoder caught up. Lost: the picture was lost and found again. Each shows as a brief tear or roll.">USB restarts ${gl.restarts} · re-syncs ${gl.rephases}${gl.lost ? ` · lost ${gl.lost}` : ''}</div>` : '');
      const sc = tr.querySelector('[data-k=state]');
      if (sc.innerHTML !== gh) sc.innerHTML = gh;
      const how = tr.querySelector('[data-k=abhow]'), hw = p.system === 'hdzero' ? 'Diversity' : ({fusion: 'Fusion', fpvdroid: 'fpvDROID'})[S.settings.antennas] || 'Diversity';
      if (how.textContent !== hw) how.textContent = hw;
      const ai = tr.querySelector('[data-k=abinfo]'), h = abInfo(p);
      if (ai.innerHTML !== h) ai.innerHTML = h;
      const ao = tr.querySelector('[data-k=shape] option[value="0"]'), at = p.wide_signal === 1 ? 'Auto · 16:9' : p.wide_signal === 0 ? 'Auto · 4:3' : 'Auto';
      if (ao && ao.textContent !== at) ao.textContent = at;  // what the camera's widescreen signal says
      const cam = tr.querySelector('[data-k=cam]');
      if (cam && document.activeElement !== cam) {
        cam.checked = camOn(p.slot);
        const t = cam.checked ? camName(p.slot) : 'Off', cn = tr.querySelector('[data-k=camname]');
        if (cn.textContent !== t) cn.textContent = t;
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
      toast(!c ? `Slot ${n}: video from the adapter` : c.net ? `Slot ${n}: video from feed node ${c.name} (it tunes to ${S.state.slots[n - 1].channel} itself)` : `Slot ${n}: video from ${c.name}. Set the receiver to ${S.state.slots[n - 1].channel} yourself.`);
    }
    else if (k === 'system') {
      await post(`/api/pilots/${n}`, {system: e.target.value});
      await pollState();
      const sl = S.state.slots[n - 1];
      toast(e.target.value === 'hdzero' ? `Slot ${n}: HDZero on ${sl.channel}` : `Slot ${n}: analog video`);
    }
    else if (k === 'shape') {
      await post(`/api/pilots/${n}`, {shape: Number(e.target.value)});
      toast(`Slot ${n}: picture ${['auto (16:9 when the camera says so)', '4:3', '16:9'][Number(e.target.value)]}`);
    }
    else if (k === 'adapter') {
      await post(`/api/pilots/${n}`, {adapter: e.target.value});
      toast(e.target.value ? `Slot ${n} uses ${adapterName(e.target.value)}` : `Slot ${n}: any free adapter`);
    }
    else if (k === 'pid') {
      const id = Number(e.target.value);
      const p = list.find(x => x.id === id), cur = S.state.slots[n - 1].channel;
      // their usual channel too, unless a heat is loaded (the heat planned the channels)
      const usual = p?.channel && p.channel !== cur && !S.state?.heat ? S.channels.find(c => c.name === p.channel) : null;
      await post(`/api/pilots/${n}`, usual ? {pilot_id: id, mhz: usual.mhz, channel: usual.name} : {pilot_id: id});
      if (p) toast(`${p.name} on slot ${n}${usual ? ` on their usual channel ${usual.name}` : p.channel && p.channel !== cur ? ` (their usual channel is ${p.channel})` : ''}`);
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
      toast(`${p.name}: gain ${g.gain_db} dB`);
      sig = '';
      setTimeout(pollState, 300);
    }
    if (b.dataset.act === 'record') {
      // raw IQ of both antennas (40 MS/s: ~160 MB a second each, 20 MS/s half of that) -> rec\pilotN-<time>.cs16 / _b.cs16 / .json, then show the folder
      let r;
      const secs = recSecs(p);
      try { r = await post(`/api/record/${n}`, {seconds: secs}); } catch { toast(`Slot ${n}: the adapter isn't receiving yet`); return; }
      b.disabled = true;
      b.textContent = 'Recording…';
      setTimeout(async () => {
        b.disabled = false;
        b.textContent = 'Record signal';
        toast(`Slot ${n}: signal saved as ${String(r.file).split('/').pop()} (+ _b.cs16 and .json) in ${r.folder}`);
        try { await post('/api/record/open'); } catch {}
      }, 3000 + 1000 * secs);
    }
    if (b.dataset.act === 'remove' && confirm(`Remove ${p.name} from slot ${n}?`)) {
      try { await post(`/api/pilots/${n}/remove`); } catch { toast('Wait until the adapter has finished opening'); }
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
    <div class="view-head"><h1>Adapters &amp; scan</h1></div>
    <div class="grid-2"><div>
      <div class="card"><div class="card-h"><h3>Adapters</h3><div class="spacer"></div><button class="btn btn-sm" id="rescan">Rescan USB</button></div>
        <div class="card-b flush"><table class="table"><thead><tr><th>USB port</th><th>Name</th><th>Adapter</th><th>Link</th><th>Used by</th></tr></thead><tbody id="ad"></tbody></table></div></div>
      <div class="card"><div class="card-h"><h3>Find transmitters</h3><span class="faint">sweeps 5.3–6.0 GHz on a spare adapter</span><div class="spacer"></div>
        <button class="btn btn-sm btn-primary" id="scan">Scan the bands</button></div>
        <div class="card-b flush"><table class="table"><thead><tr><th>Channel</th><th class="r">MHz</th><th>Video</th><th class="r">SNR</th><th></th></tr></thead><tbody id="found"></tbody></table></div></div>
    </div><div class="card"><div class="card-h"><h3>Setting up an adapter</h3></div><div class="card-b hint" style="line-height:1.7">
      <b style="color:var(--text)">RTL8812BU only</b> (e.g. TP-Link Archer T4U v3). Plug it into a <b style="color:var(--text)">USB 3</b> port, at most two per USB controller.<br><br>
      Each adapter needs the <b style="color:var(--text)">WinUSB</b> driver. Plug the adapters in and run <b style="color:var(--text)">${esc(S.state?.product || 'Play League')} - Set up adapters</b> from the Start menu, then unplug them, plug them back in and Rescan USB. It lists what it found and asks before it changes anything.<br><br>
      ${driverHelp ? `<b style="color:var(--text)">Not working?</b> The steps for each problem are at the bottom of this page.<br><br>` : ''}
      Antenna 1 (path A) feeds the picture; with Diversity on (Settings → Receivers) antenna 2 (path B) joins it.<br><br>
      <b style="color:var(--text)">Names</b> (e.g. "Desk left") make the adapter picker on the Feeds page easy to read. Windows tells adapters apart only by
      the USB port they are plugged into, so a name belongs to the port: keep each adapter in the same port.</div></div></div>
    ${driverHelp ? `<div class="card"><div class="card-h"><h3>Adapter not working?</h3><span class="faint">open what you see, then do the steps in order</span></div>
      <div class="card-b flush" id="ad-help">
        <details class="drv-sec"><summary>No adapter is listed</summary><div class="drv-help">${simpleSteps(S).none}</div></details>
        <details class="drv-sec"><summary>USB 2 · too slow, or a black picture</summary><div class="drv-help">${simpleSteps(S).slow}</div></details>
        <details class="drv-sec" id="drv-help"><summary>Wrong driver, or it stopped working after a Windows update</summary><div class="drv-help" id="drv-body"></div></details></div></div>` : ''}`;
  if (driverHelp) $('#ad-help', el).addEventListener('click', copyClick);
  $('#rescan', el).onclick = () => post('/api/adapters/rescan').then(pollState);
  // naming an adapter (a USB port: the name stays with the port, whichever adapter is plugged into it)
  $('#ad', el).addEventListener('change', async e => {
    const id = e.target.dataset.name;
    if (id === undefined) return;
    await post('/api/adapters/name', {id, name: e.target.value.trim()});
    toast(e.target.value.trim() ? `Port ${id}: "${e.target.value.trim()}"` : `Port ${id}: name cleared`);
    pollState();
  });
  $('#ad', el).addEventListener('keydown', e => { if (e.key === 'Enter' && e.target.matches('input')) e.target.blur(); });
  $('#scan', el).onclick = () => post('/api/scan').then(pollState);
  $('#found', el).addEventListener('click', async e => {
    const b = e.target.closest('[data-mhz]');
    if (!b) return;
    const name = prompt((isRx() ? 'Feed' : 'Pilot') + ' name for ' + b.dataset.name + '?', '');
    if (name === null) return;
    try { await post('/api/pilots', {name, mhz: Number(b.dataset.mhz), channel: b.dataset.ch}); toast(isRx() ? 'Feed added' : 'Pilot added'); pollState(); } catch { toast('All 8 slots are in use'); }
  });
  function update() {
    const st = S.state;
    if (driverHelp) showDriverSteps($('#drv-body', el), S);
    const adSig = JSON.stringify(st.adapters) + st.usb_busy;
    if ($('#ad', el).dataset.sig !== adSig && !editing($('#ad', el))) {
    $('#ad', el).dataset.sig = adSig;
    $('#ad', el).innerHTML = st.adapters.length ? st.adapters.map(a => `<tr><td class="mono">${esc(a.id)}</td>
      <td><input class="input inline" data-name="${esc(a.id)}" value="${esc(a.label || '')}" placeholder="e.g. Desk left" maxlength="40" style="min-width:120px"></td><td>${esc(a.name)}</td>
      <td>${a.driver ? `<span class="pill pill-bad" title="Windows Update put its Wi-Fi driver (${esc(a.driver)}) on this adapter: the steps to fix it are further down this page">Wrong driver</span>`
        : a.usb3 ? '<span class="pill pill-good">USB 3</span>' : '<span class="pill pill-bad">USB 2 · too slow</span>'}</td>
      <td>${a.user === 'free' ? '<span class="faint">free</span>' : esc(a.user)}</td></tr>`).join('')
      : `<tr><td colspan="5"><div class="empty"><b>${st.usb_busy ? 'Looking for adapters…' : 'No adapter found'}</b>${st.usb_busy ? '' : 'Check the WinUSB driver and the USB 3 port, then Rescan.'}</div></td></tr>`;
    }
    $('#rescan', el).disabled = st.usb_busy;
    const sc = st.scan;
    const btn = $('#scan', el);
    btn.disabled = sc.running || !sc.spare;
    btn.textContent = sc.running ? `Scanning ${sc.step + 1} / ${sc.steps || '…'}` : 'Scan the bands';
    btn.title = sc.spare ? '' : 'Every adapter is in use by a pilot';
    $('#found', el).innerHTML = sc.found.length ? sc.found.map(f => `<tr><td><b>${esc(f.name || '?')}</b></td><td class="r">${f.mhz.toFixed(1)}</td>
      <td>${esc(f.std)}</td><td class="r">${f.snr.toFixed(0)} dB</td>
      <td class="r"><button class="btn btn-sm" data-mhz="${f.mhz}" data-ch="${esc(f.name)}" data-name="${esc(f.name || f.mhz.toFixed(0))}">${isRx() ? 'Add feed' : 'Add pilot'}</button></td></tr>`).join('')
      : `<tr><td colspan="5"><div class="empty">${sc.running ? 'Scanning…' : sc.spare ? 'No scan yet.' : 'Scanning needs an adapter that no pilot is using.'}</div></td></tr>`;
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
    <div class="view-head"><h1>OBS</h1><span class="sub">Everything to put in OBS: each feed as a source.</span></div>
    <div class="card"><div class="card-h"><h3>Sources</h3><div class="spacer"></div><span class="faint">OBS: Sources → + → Browser, paste the URL, set the size shown</span></div>
      <div class="card-b flush" id="o-src"></div></div>
    <p class="hint">Raw video (<span class="mono">/feed/N.mjpg</span>) is 720 × 480 with non-square pixels (an HDZero pilot's is 960 × 720, already 4:3): in OBS, right-click it → Transform →
    Edit Transform → Bounding Box Type <b>Stretch to bounds</b>, 4:3. For every source, right-click → Scale Filtering → <b>Lanczos</b>.</p>`;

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
    for (const s of feeds) out.push({group: rx ? 'Feeds' : 'Pilot feeds', key: 'p' + s.slot, title: `${esc(s.name)} <span class="faint">${esc(s.channel)}</span>`,
      what: rx ? 'This feed\'s video.' : 'This slot\'s video, with the pilot\'s name tag and lap counter. The URL stays with the slot when the pilot changes.',
      path: `/pilot/${s.slot}${rx ? '' : pilotOpts()}`, size: '1440 × 1080', aspect: '4 / 3',
      opt: rx ? '' : `<div class="row" style="gap:6px 16px;flex-wrap:wrap">${chk('pname', 'Name tag', pick.pname !== false)}${chk('plaps', 'Lap counter', pick.plaps !== false)}${chk('pslot', 'Slot number', !!pick.pslot)}
        <span class="faint">(all pilot feeds)</span></div>`});
    for (const s of usedSlots()) out.push({group: 'Raw video', key: 'r' + s.slot, title: `${esc(s.name)} <span class="faint">${esc(s.channel)}</span>`,
      what: 'The picture only, as Motion JPEG (for an OBS Media Source or other software). <span class="mono">/snapshot/' + s.slot + '.jpg</span> is one frame.',
      path: `/feed/${s.slot}.mjpg`, size: '720 × 480 → stretch to 4:3', raw: true});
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
          <div class="o-url"><span class="mono o-urlbox" title="${esc(url)}">${esc(url)}</span><span class="o-size">${x.size}</span><button class="btn btn-sm" data-copy="${esc(url)}">Copy</button>
            ${x.raw ? '' : `<button class="btn btn-sm btn-ghost" data-prev="${x.key}">${open.has(x.key) ? 'Hide preview' : 'Preview'}</button>`}</div></div>
        ${open.has(x.key) ? `<div class="o-prev${x.aspect ? ' feed' : ''}"><iframe src="${esc(x.path)}" title="preview" loading="lazy"></iframe></div>` : ''}</div>`;
    }
    $('#o-src', el).innerHTML = html || '<div class="empty" style="padding:var(--s4)">No sources yet: add a ' + (rx ? 'feed on the Feeds' : 'pilot on the Slots') + ' page.</div>';
  }
  $('#o-src', el).addEventListener('click', e => {
    const c = e.target.closest('[data-copy]');
    if (c) { copy(c.dataset.copy).then(() => toast('Copied: paste it into an OBS Browser Source')); return; }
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
  ['receivers', 'Receivers', 'Bands, sample rate, antennas, tuning', ''],
  ['picture', 'Picture', 'Smooth lines, OSD edges, sparkle repair, comb filter', ''],
  ['audio', '音频', '模拟图传音频：来源、副载波、音量与降噪', ''],
  ['obs', 'Video out', 'FPV Trackside, cameras', ''],
  ['dvr', 'Recording', 'The DVR: folder, quality, disk limit', ''],
  ['data', 'Network', 'Other devices', ''],
];
views.settings = (el, arg) => {
  const sections = SETTINGS_SECTIONS.filter(x => !(isRx() && x[3]));
  let sec = sections.some(x => x[0] === arg) ? arg : (() => { try { return localStorage.getItem('settings.sec'); } catch { return null; } })();
  if (!sections.some(x => x[0] === sec)) sec = sections[0][0];
  el.innerHTML = `
    <div class="view-head"><h1>Settings</h1><span class="sub">Saved on this PC and applied straight away unless noted.</span><div class="spacer"></div>
      <a class="btn" href="#/setup" title="The first-time steps again: adapter, first picture, picture settings and what you use it for">Guided setup</a></div>
    <div class="set-layout"><nav class="set-nav" id="set-nav">${sections.map(([k, t, d, c]) => `<a href="#/settings/${k}" data-sec="${k}" class="${c}">
        <b>${t}</b><span>${d}</span></a>`).join('')}</nav>
    <div class="set-body">
    <div class="card" data-sec="receivers"><div class="card-h"><h3>Channels</h3></div><div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div><div class="setting-t">Bands available</div>
        <div class="setting-d">Which bands the channel pickers offer. Pilots already on a band you turn off keep their channel.</div></div>
        <div id="bands"></div></div>
    </div></div>
    <div class="card" data-sec="receivers"><div class="card-h"><h3>Receivers</h3></div><div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div><div class="setting-t">Sample rate</div>
        <div class="setting-d"><b>20 MS/s</b> (recommended): streams without dropouts on Windows; captures ~18 MHz around the channel.
        <b>40 MS/s</b>: ~35 MHz, more margin for off-frequency VTXs, but needs a USB port that never pauses more than ~0.2 ms;
        on many Windows PCs it drops out about once a second. Applies to every receiver straight away.</div></div>
        <select class="select" data-s="msps"><option value="20">20 MS/s</option><option value="40">40 MS/s</option></select></div>
      <div class="setting"><div><div class="setting-t">Diversity / Fusion / fpvDROID</div>
        <div class="setting-d">Video from both of each adapter's antennas. <b>Diversity</b>: A and B are added into one cleaner
        picture, so a fade on one antenna is covered by the other. <b>Fusion</b>: each antenna is also cleaned up first, which
        helps a weak signal and one that reflects off walls or the ground; on a strong signal it steps back by itself.
        <b>fpvDROID</b>: analog video by the decoder of the fpvDROID app (by Auburn), with its own way of combining the antennas. Made
        for weak signals; its switches are under Picture.
        <b>One antenna</b>: antenna A only. Fit two video antennas to every adapter for all but this one. HDZero combines
        both antennas in its own way with any of them. Also on the Live page.
        CPU per adapter: Diversity about 10% of a core, Fusion up to 20%; fpvDROID the least, all in. Applies to every receiver straight away.</div></div>
        <select class="select" data-s="antennas" data-t="str">${ANT_OPTIONS}</select></div>
      <div class="setting"><div><div class="setting-t">Tune beside the channel</div>
        <div class="setting-d">Each adapter tunes about 4 MHz to one side of its pilot's channel. Its chip filters out whatever
        sits at the very centre of its tuning, and on the channel itself that is the picture's black level: the result is
        stripes at the left edge and faint ghost outlines. On (recommended) keeps the picture clear of it. Retunes every
        receiver straight away.</div></div>
        <input type="checkbox" class="switch" data-s="offset_tune"></div>
      <div class="setting"><div><div class="setting-t">USB 3 recovery <span class="pill pill-warn">New</span></div>
        <div class="setting-d">On some USB 3 ports, mostly on older laptops, an adapter's USB link locks up now and then and the
        picture drops out for a few seconds. On (recommended): after the first lockup on this PC, the adapter frees itself in
        place, usually without losing a picture, and a bank that would arrive too late is skipped instead of restarting the
        stream. Turn it off if an adapter seems worse with it. Takes effect at each adapter's next stream start.</div></div>
        <input type="checkbox" class="switch" data-s="usb3_recovery"></div>
      <div class="setting"><div><div class="setting-t">Spread decoding over more cores <span class="pill pill-warn">New</span></div>
        <div class="setting-d">For slower PCs (Intel N100 or Celeron, older laptops): each feed's work is shared across more of the
        processor's cores, instead of one core doing most of it. Turn it on if the picture stutters or the log shows
        <span class="mono">decode</span> near 100%. The same picture, a fraction of a millisecond later. On a fast PC it makes
        no difference. Applies straight away.</div></div>
        <input type="checkbox" class="switch" data-s="two_core"></div>
      <div class="setting" id="usbcheck-row"><div style="flex:1"><div class="setting-t">USB check</div>
        <div class="setting-d">Watches every open adapter for 20 s and reports how much of its stream arrives, the USB controller
        it is plugged into, and whether the PC is on battery. Nothing is interrupted: it measures the adapters
        as they run, so give each one a channel first. Copy the report to send it in if an adapter keeps dropping out.
        For the best results: laptop on its charger, Windows power mode on Best performance.</div>
        <div id="usbcheck-out" class="stack" style="margin-top:8px"></div></div>
        <div class="row" style="gap:6px"><button class="btn btn-sm" id="usbcheck-go">Run check</button>
        <button class="btn btn-sm" id="usbcheck-copy" hidden>Copy report</button></div></div>
    </div></div>
    <div class="card" data-sec="picture"><div class="card-h"><h3>Picture</h3><div class="spacer"></div><span class="faint">every receiver, straight away; no added frames of delay</span></div><div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div><div class="setting-t">Weak signal recovery <span class="pill">fpvDROID</span></div>
        <div class="setting-d">Brings shapes and lines back out of the static by following the signal from line to line. Works only while the
        signal is weak. A little fine detail goes with the noise. No delay. These four switches are for analog feeds with
        <b>fpvDROID</b> chosen (Receivers section, or the Live page), and apply straight away.</div></div>
        <input type="checkbox" class="switch" data-s="fd_recover"></div>
      <div class="setting"><div><div class="setting-t">Noise filter <span class="pill">fpvDROID</span></div>
        <div class="setting-d">Takes colour speckle and grain out of skies and other plain parts of the picture. Edges and OSD text stay sharp, and
        a clean signal is left alone. Needs the comb filter (below) on.</div></div>
        <input type="checkbox" class="switch" data-s="fd_noise"></div>
      <div class="setting"><div><div class="setting-t">Hide static rows <span class="pill">fpvDROID</span></div>
        <div class="setting-d">A row of the picture wrecked by a burst of interference shows what was there a moment before.</div></div>
        <input type="checkbox" class="switch" data-s="fd_hold"></div>
      <div class="setting"><div><div class="setting-t">Auto levels <span class="pill">fpvDROID</span></div>
        <div class="setting-d">Sets black and white from what the camera sends, for more contrast from a dull camera. Off: the camera's picture as it is.</div></div>
        <input type="checkbox" class="switch" data-s="fd_levels"></div>
      <div class="setting"><div><div class="setting-t">Sharp OSD</div>
        <div class="setting-d">Crisper OSD text. Where the picture is holding still (the OSD, mostly), the lines between each half-picture's
        lines are the real lines from the other half instead of being filled in, so letters and numbers keep their full height detail;
        anything moving is filled in as before. Coloured fringes around the letters are taken out too. Uses only pictures
        already shown: no delay. Applies straight away.</div></div>
        <input type="checkbox" class="switch" data-s="sharp_osd"></div>
      <div class="setting"><div><div class="setting-t">Sharper feeds <span class="pill pill-warn">New</span></div>
        <div class="setting-d">Less compression between the receiver and the app window and OBS on this computer: cleaner colour edges and
        fewer blocky artefacts. Costs about a millisecond and a little more processor time. Phones and other computers on the
        network keep the smaller pictures. Turn it off on a slow PC. Applies straight away.</div></div>
        <input type="checkbox" class="switch" data-s="sharp_feeds"></div>
      <div class="setting"><div><div class="setting-t">HDZero clean-up <span class="pill pill-warn">New</span></div>
        <div class="setting-d">HDZero sends no error correction, so weak signal shows as flashing squares of noise. On: a square that
        arrived damaged keeps what was there a moment before (or is filled in from around it) instead of flashing.
        Uses only pictures already shown: no delay. Off: every square exactly as it was received. Applies straight away.</div></div>
        <input type="checkbox" class="switch" data-s="hdz_clean"></div>
      <div class="setting"><div><div class="setting-t">Smooth lines</div>
        <div class="setting-d">Analog video sends every other line of the picture at a time. Off: each of those lines is shown
        twice (stair-stepped edges, and a slight up-and-down shimmer). On: each line goes in its own place and the ones
        between are filled in along the edges. Smoother diagonals, a steady picture, no delay. Applies straight away.</div></div>
        <input type="checkbox" class="switch" data-s="smooth_lines"></div>
      <div class="setting"><div><div class="setting-t">Static instead of No Signal</div>
        <div class="setting-d">With no signal, an analog feed shows the receiver's own static, like goggles do, so a weak picture can be seen
        coming and going. Everywhere the feed is shown: Live, OBS, the low latency window. Off: a black picture with NO SIGNAL.
        HDZero is digital and has no static: it keeps NO SIGNAL. Applies straight away.</div></div>
        <input type="checkbox" class="switch" data-s="show_static"></div>
      <div class="setting"><div><div class="setting-t">Clean OSD edges</div>
        <div class="setting-d">An adaptive comb filter (NTSC, with the comb filter on): sharp black / white edges, like OSD text,
        no longer show rainbow fringes or a faint halo. Where the line above is clearly different the picture falls back to
        the simpler filter there, and the colour is separated line against line. Adds no delay. Applies straight away.</div></div>
        <input type="checkbox" class="switch" data-s="acomb"></div>
      <div class="setting"><div><div class="setting-t">Sparkle repair</div>
        <div class="setting-d">For a weak picture on a single antenna: the white and black sparkles (where the signal slips for an instant)
        are patched over from the picture either side, and a badly broken line is redrawn from the lines above and below it.
        Little to gain with Diversity or Fusion on, or a strong signal: leave it off there. Adds no delay. Applies straight away.</div></div>
        <input type="checkbox" class="switch" data-s="repair"></div>
      <div class="setting"><div><div class="setting-t">Comb filter (NTSC)</div>
        <div class="setting-d">Separates colour from brightness using the line before: no echo rings after edges. Off: the classic
        notch filter. Applies to every receiver straight away.</div></div>
        <input type="checkbox" class="switch" data-s="comb"></div>
    </div></div>
    <div class="card" data-sec="audio" id="audio-card"><div class="card-h"><h3>模拟图传音频</h3><div class="spacer"></div><span class="pill" id="audio-pill">关闭</span></div>
      <div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div><div class="setting-t">音频来源</div>
        <div class="setting-d">解码某个模拟视频源的 FM 声音副载波，类似眼镜的音频。默认关闭。音频管线运行在独立 CPU 线程；视频 DSP 线程只把鉴别器输出复制到无锁队列，绝不等待音频，也不为音频分配内存。一次只播一路（HDZero 没有模拟声音）。</div></div>
        <select class="select" data-s="audio_feed">${[0,1,2,3,4,5,6,7,8].map(n => `<option value="${n}">${n ? '音频源 ' + n : '关闭'}</option>`).join('')}</select></div>
      <div class="setting"><div><div class="setting-t">声音副载波</div>
        <div class="setting-d"><b>6.5 MHz</b> 是大多数模拟 5.8 GHz 图传的声音副载波，少数用 <b>6.0 MHz</b>。接收机的 20 MS/s 基带会在这个频率做复带通、FM 鉴别，再抽取到 48 kHz。</div></div>
        <select class="select" data-s="audio_carrier" data-t="str"><option value="6.5">6.5 MHz</option><option value="6.0">6.0 MHz</option></select></div>
      <div class="setting"><div><div class="setting-t">音量</div>
        <div class="setting-d">输出音量，0–100。解码器把 50 kHz 峰值频偏归一到满幅；副载波包络静噪会在没有正确副载波时压掉噪声。</div></div>
        <input class="input num" type="number" min="0" max="100" step="1" data-s="audio_volume"></div>
      <div class="setting"><div><div class="setting-t">脉冲限幅</div>
        <div class="setting-d">相对慢速参考包络抑制短促尖峰。超过阈值的爆音会被拉低并平滑释放；正常音频不变。</div></div>
        <input type="checkbox" class="switch" data-s="audio_pulse"></div>
      <div class="setting"><div><div class="setting-t">断流静噪（仅载波 / 视频丢失）</div>
        <div class="setting-d"><b>默认关闭。</b>打开后只在 FM 载波或视频锁定丢失并持续超过保持时间时静音。RMS 和高频占比现在只作诊断，不再参与静音；小声正常话音和持续高频噪声都不会把它锁死。</div></div>
        <input type="checkbox" class="switch" data-s="audio_gate"></div>
      <details style="margin:8px 0"><summary class="setting-t" style="cursor:pointer">高级：脉冲与断流静噪时序</summary>
        <div style="display:grid;grid-template-columns:repeat(auto-fit,minmax(190px,1fr));gap:10px;margin:10px 0">
          <label class="setting-t">脉冲峰值倍率（相对包络） <input class="input num" type="number" min="1.25" max="32" step="0.5" data-s="audio_pulse_ratio"></label>
          <label class="setting-t">脉冲绝对下限 <input class="input num" type="number" min="0" max="0.5" step="0.005" data-s="audio_pulse_floor"></label>
          <label class="setting-t">脉冲释放时间（毫秒） <input class="input num" type="number" min="0.5" max="200" step="0.5" data-s="audio_pulse_release_ms"></label>
          <label class="setting-t">脉冲参考包络时间（毫秒） <input class="input num" type="number" min="5" max="5000" step="5" data-s="audio_pulse_env_ms"></label>
          <label class="setting-t">断流静噪保持时间（毫秒） <input class="input num" type="number" min="0" max="5000" step="10" data-s="audio_gate_hold_ms"></label>
          <label class="setting-t">淡入淡出时间（毫秒） <input class="input num" type="number" min="1" max="50" step="1" data-s="audio_fade_ms"></label>
        </div>
        <div class="setting"><div class="setting-t">断流静噪使用载波 / 视频旁链</div><input type="checkbox" class="switch" data-s="audio_gate_sidechain"></div>
      </details>
      <div class="setting"><div><div class="setting-t">采样时长（秒，1–1800）</div>
        <div class="setting-d">可以自定义，最长 <b>1800 秒（30 分钟）</b>。更长的采样会把更完整的电流噪声频谱和偶发变化平均进画像；建议先把飞控图传放在尽量安静的位置，只留下本底电流噪音，再开始采样。采样全程在音频线程之外异步分析，不阻塞播放。</div></div>
        <input class="input num" type="number" min="1" max="1800" step="1" data-s="audio_noise_capture_seconds"></div>
      <div class="setting"><div><div class="setting-t">背景噪声采样画像</div>
        <div class="setting-d"><b>推荐：</b>设好时长后点“开始采样”。它会记录任何门控/AI 之前的原始解调 PCM，现在会对<b>全部分帧</b>计算平均功率谱（包括偶发较响的电流声），不再只取最安静的一半帧——这样长采样能把电流噪声谱统计得更完整，本地谱减也会更强。请尽量保持环境安静；人声、手机、宝宝声如果进入采样，也可能被当成背景噪声写进画像。之后勾选“使用背景噪声画像降噪”。频域谱减不是硬静音，会通过最低增益保留较低音量的正常声音，但对强于画像的突发电流声仍有限。</div>
        <div id="audio-noise-status" class="faint mono" style="margin-top:4px"></div></div>
        <button class="btn btn-sm" id="audio-noise-capture" type="button">开始采样</button></div>
      <div class="setting"><div><div class="setting-t">使用手动噪声画像降噪</div>
        <div class="setting-d">关闭或尚无画像时走逐样本一致的纯 DSP 路径。画像保存在设置文件夹。开启/关闭会以 20 毫秒交叉淡化，不重启音频；有新画像后会自动采用。它是独立的手动采样来源，不受 AI 画像开关影响。</div></div>
        <input type="checkbox" class="switch" data-s="audio_noise_reduce"></div>      <div class="setting"><div><div class="setting-t">使用 AI 噪声画像降噪（独立来源）</div>
        <div class="setting-d">AI 噪声画像是从 AudioSep 在本地 GPU 运行时分离出的电流噪声估计中学习到的平均功率谱，与手动画像分开保存。可以单独开启手动画像、AI 画像，或两者同时开启；同时开启时每个频点取两者较大值后只做一次谱减，不会把同一份噪声扣两遍。尚无 AI 画像时这个开关不会生效；关闭记录只停止学习，已学到的画像仍可继续使用。</div></div>
        <input type="checkbox" class="switch" data-s="audio_noise_ai_reduce"></div>
      <div class="setting"><div><div class="setting-t">记录 AI 噪声特征（仅 AudioSep 运行时）</div>
        <div class="setting-d">AudioSep 在本地 GPU 稳定运行后，把每 1 秒噪声估计窗口汇总成一组 513 频点功率谱特征并追加到独立的 AI 特征源；不保存原始 PCM、不联网。手动采样不受影响，手动与 AI 也可以同时记录。记录会在线更新 AI 画像，下一次音频块即可用于谱减；预热、等待 GPU 服务、数字静音或已满上限时不写入。</div>
        <div id="audio-noise-ai-status" class="faint mono" style="margin-top:4px"></div></div>
        <input type="checkbox" class="switch" data-s="audio_noise_ai_record"></div>
      <div class="setting"><div><div class="setting-t">AI 特征源容量上限（MB，1–500）</div>
        <div class="setting-d">自定义 AI 特征源文件的最大占用，默认 500 MB（最大上限 500 MB）。达到上限后停止追加并显示“已满”，不会覆盖旧记录；已学到的 AI 画像仍可继续用于降噪。调大上限后，如果记录开关仍打开且 AudioSep 正在运行，会继续记录。</div></div>
        <input class="input num" type="number" min="1" max="500" step="1" data-s="audio_noise_ai_max_mb"></div>
      <div class="setting"><div><div class="setting-t">删除并重建 AI 噪声源</div>
        <div class="setting-d">只删除 AI 学到的画像和 AI 特征源，手动采样画像、手动采样文件不受影响。如果“记录 AI 噪声特征”仍打开且 AudioSep 正在运行，会从空源重新开始记录；不会自动删除或覆盖已有记录，除非点这个按钮。</div></div>
        <button class="btn btn-sm" id="audio-noise-ai-clear" type="button">删除并重建 AI 源</button></div>
      <details style="margin:8px 0"><summary class="setting-t" style="cursor:pointer">高级：采样谱减参数</summary>
        <div style="display:grid;grid-template-columns:repeat(auto-fit,minmax(200px,1fr));gap:10px;margin:10px 0">
          <label class="setting-t">降噪强度 α（常见 1–2） <input class="input num" type="number" min="0" max="4" step="0.1" data-s="audio_noise_strength"></label>
          <label class="setting-t">每频点最低增益（0.02–1） <input class="input num" type="number" min="0.02" max="1" step="0.02" data-s="audio_noise_floor"></label>
        </div>
      </details>
      <div class="setting"><div><div class="setting-t">AI 降噪 / 通用分离（本地）</div>
        <div class="setting-d"><b>RNNoise</b>：在本音频线程运行，48 kHz、480 采样一帧，增加 10 毫秒算法延迟；它是语音模型，只保留人声，环境声/音乐/提示音会被明显压掉。<b>AudioSep（GPU·实验）</b>：开放域通用声源分离，用文本关键词分离出“电流类噪声”再从原声里减掉；延迟高，但更接近通用分离，不限定只有人声。关闭和干湿比 0 都走不改样本的纯 DSP 分支；模型从本机读取，不联网上传。</div></div>
        <select class="select" data-s="audio_ai" data-t="str"><option value="off">关闭</option><option value="rnnoise">RNNoise（本地语音）</option><option value="audiosep">AudioSep（本地 GPU·实验）</option></select></div>
      <div class="setting"><div><div class="setting-t">AudioSep 预设：消除电流类噪音</div>
        <div class="setting-d">关键词固定为英文 <span class="mono">electrical noise, static, hiss, buzz, high frequency interference</span>，用于让模型分离出电流/嘶嘶声/高频干扰，再回原声里减掉。<br><br>首次选择后程序会自动启动本机 GPU 服务并加载约 1.3 GB 的模型，通常需数秒到十几秒；加载后音频先预热约 1 秒（此时会短暂静音），然后以约 1 秒窗口 + 推理时间的高延迟输出。GPU 服务不可用/加载失败时原声直接保持，不会静音。<br><br><b>局限：</b>AudioSep 是零样本模型，不是真正的“任意声源白名单”。它通常能保留人声，但对纯音、音乐等非语音仍可能当成电流声一起分离掉；请把下面的减除强度从 0.7 开始试，保留环境音优先时降到 0.5 左右。</div></div></div>
      <div class="setting"><div><div class="setting-t">AI 混合 / AudioSep 减除强度</div><div class="setting-d">RNNoise：0 = 纯 DSP，1 = 完全使用 RNNoise；启用时干声用延时线对齐，切换先淡出到零再换路淡入，不会硬切爆音。AudioSep：0 = 不减，1 = 完全减去模型估计的电流噪声，0.7 是较保守的起始值（减得少一些，也更保留其它声音）。</div></div>
        <input class="input num" type="number" min="0" max="1" step="0.05" data-s="audio_ai_mix"></div>
      <div class="setting"><div><div class="setting-t">仅在信号正常时启用 AI</div><div class="setting-d">仅针对 RNNoise：断流静噪进入非正常状态时自动旁路；静噪关闭时不会阻止 AI。AudioSep 不受此项控制。</div></div>
        <input type="checkbox" class="switch" data-s="audio_ai_only_normal"></div>
      <div class="setting"><div><div class="setting-t">RNNoise 时间预算（每 20 毫秒块，毫秒）</div><div class="setting-d">只用于 RNNoise：耗时超过预算时自动旁路并计数；每 5 秒会自动重试一次，修改预算或切换模式会立即解除旁路锁存。AudioSep 在独立 GPU 线程异步推理。</div></div>
        <input class="input num" type="number" min="1" max="100" step="1" data-s="audio_ai_timeout_ms"></div>
      <div class="setting"><div><div class="setting-t">独立音频录音（处理后 WAV）</div>
        <div class="setting-d">录制当前音频来源经过脉冲限幅、断流静噪、谱减和 AI 后的声音；在监听音量之前取样，调小耳机音量不影响录像音量。这里只录声音，不录视频，也不依赖 DVR 录像开关。文件是 48 kHz / 16 位 / 单声道 PCM WAV，写入在独立线程异步进行，不阻塞音频或视频；切换音频源或关闭音频会自动停止并保存。文件位于 DVR 文件夹下的 Audio 子文件夹。</div>
        <div id="audio-record-status" class="faint mono" style="margin-top:4px;overflow-wrap:anywhere"></div></div>
        <button class="btn btn-sm" id="audio-record-toggle" type="button">开始录音</button></div>
      <div class="setting"><div><div class="setting-t">残噪软削底 + 补偿增益 + 峰值保护（手动）</div>
        <div class="setting-d">在手动/AI 噪声画像谱减之后处理低电平残余，仅在 <b>AI 模式关闭</b> 且手动或 AI 噪声画像至少一个已启用并就绪时生效。开启 RNNoise/AudioSep 或关闭两个画像源时自动旁路。先看下方“谱减后输入 RMS”，把阈值设在安静时剩余底噪上方约 2–5 dB，再慢慢增加最大削减；软削底不会硬静音，补偿在削底之后，峰值保护在补偿之后。该阶段无额外算法延迟，旁路时逐样本不变。全部旁路会同时关闭它。</div></div>
        <input type="checkbox" class="switch" data-s="audio_res_enabled"></div>
      <div class="setting" style="display:block"><div class="setting-t">残噪软削底参数</div>
        <div style="display:grid;grid-template-columns:repeat(auto-fit,minmax(190px,1fr));gap:10px;margin:10px 0">
          <label class="setting-t">削底阈值 dBFS（−90～−6） <input class="input num" type="number" min="-90" max="-6" step="0.5" data-s="audio_res_threshold_db"></label>
          <label class="setting-t">削底倍率（1～6，1=不削） <input class="input num" type="number" min="1" max="6" step="0.1" data-s="audio_res_ratio"></label>
          <label class="setting-t">最大削减 dB（0～40） <input class="input num" type="number" min="0" max="40" step="1" data-s="audio_res_max_cut_db"></label>
          <label class="setting-t">起音 ms（0.1～50） <input class="input num" type="number" min="0.1" max="50" step="0.1" data-s="audio_res_attack_ms"></label>
          <label class="setting-t">释放 ms（10～1000） <input class="input num" type="number" min="10" max="1000" step="5" data-s="audio_res_release_ms"></label>
        </div>
        <div class="faint">低于阈值才逐渐削减；倍率越大曲线越陡，最大削减限制最深的衰减；软拐点固定 4 dB。起音决定开门速度，释放决定关门迟缓，释放太快容易听到喘息。</div>
      </div>
      <div class="setting" style="display:block"><div class="setting-t">整体补偿增益与峰值保护</div>
        <div style="display:grid;grid-template-columns:repeat(auto-fit,minmax(190px,1fr));gap:10px;margin:10px 0">
          <label class="setting-t">整体补偿增益 dB（0～18） <input class="input num" type="number" min="0" max="18" step="0.5" data-s="audio_res_makeup_db"></label>
          <label class="setting-t">峰值保护上限 dBFS（−24～−0.1） <input class="input num" type="number" min="-24" max="-0.1" step="0.1" data-s="audio_res_limiter_ceiling_db"></label>
          <label class="setting-t">峰值保护释放 ms（1～1000） <input class="input num" type="number" min="1" max="1000" step="5" data-s="audio_res_limiter_release_ms"></label>
        </div>
        <div class="faint">补偿增益加在削底与峰值保护之间，所以有声音时残余噪声也会同样被放大；请不要只靠拉高补偿来追求降噪。峰值保护是零延迟前馈限幅，立即压住超过上限的样本，再按释放时间恢复。</div>
        <div id="audio-res-status" class="faint mono" style="margin-top:8px;overflow-wrap:anywhere"></div>
      </div>
      <div class="setting"><div><div class="setting-t">旁路全部音频处理</div><div class="setting-d">立即关闭脉冲限幅、断流静噪、采样谱减和 AI；来源、音量和 PCM/漂移路径保持不变。声音异常时按这个，不用重启软件。</div></div>
        <button class="btn btn-sm" id="audio-bypass" type="button">全部旁路</button></div>
      <div class="setting"><div><div class="setting-t">恢复音频处理默认值</div><div class="setting-d">只恢复后处理与 AI 的默认值；音频来源、副载波和音量保持当前值。</div></div>
        <button class="btn btn-sm" id="audio-defaults" type="button">恢复默认</button></div>
      <div class="setting" style="display:block"><div class="setting-t">实时指标</div>
        <div class="setting-d">关注：PCM 队列约 40 毫秒、门状态与增益、脉冲次数、谱减平均增益、RNNoise 延迟 P99 与回退次数、AudioSep GPU 状态/延迟/回退，以及视频队列/丢帧对比。RNNoise 或采样谱减启用时会自动计入其 10 毫秒延迟，AudioSep 启用时会把约 1 秒窗口和推理等待计入音画偏移。</div>
        <div id="audio-mon" class="mono" style="margin-top:8px;line-height:1.75"></div></div>
      <div class="setting"><div><div class="setting-t">AI 状态</div>
        <div class="setting-d">低于正常信号、模型不可用或推理超时会自动旁路；关闭或干湿比 0 走精确的纯 DSP 分支。</div></div>
        <span class="pill" id="audio-denoise">关闭</span></div>
    </div></div>    <div class="card" data-sec="obs" id="ts-card"><div class="card-h"><h3>FPV Trackside</h3><div class="spacer"></div><span class="pill" id="ts-pill"></span></div>
      <div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div><div class="setting-t">Send the video feeds to FPV Trackside</div>
        <div class="setting-d">Every pilot's video goes to Trackside as its own stream. In Trackside: <b>Video Setup → Add → RTMP Server</b>,
        once per pilot, keeping the port it suggests: the first one (19301) shows pilot 1, the next (19302) pilot 2, and so on.
        </div></div>
        <input type="checkbox" class="switch" data-s="ts_on"></div>
      <div class="setting"><div><div class="setting-t">Trackside computer</div>
        <div class="setting-d">127.0.0.1 when Trackside runs on this computer; otherwise its address on the network (e.g. 192.168.1.20),
        for example to send a Raspberry Pi's feeds to the Trackside PC.</div></div>
        <input class="input" data-s="ts_host" data-t="str"></div>
      <div class="setting"><div><div class="setting-t">First port, frame rate and quality</div>
        <div class="setting-d">Pilot 1 uses the first port, pilot 2 the next, and so on (Trackside starts at 19301). 30 frames a second is
        plenty for a screen and halves the work; 2500 kbit/s per pilot looks clean.</div></div>
        <div class="sc-grid three"><label class="sl-f"><span>First port</span><input class="input num" data-s="ts_port" type="number" min="1" max="65000"></label>
        <label class="sl-f"><span>Frame rate</span><select class="select" data-s="ts_fps"><option value="30">30 fps</option><option value="60">60 fps</option></select></label>
        <label class="sl-f"><span>Quality <i>kbit/s</i></span><input class="input num" data-s="ts_kbps" type="number" min="300" max="20000" step="100"></label></div></div>
      <div class="setting"><div><div class="setting-t">Picture shape</div>
        <div class="setting-d">Trackside shows each stream in a 4:3 pilot view, so <b>Fill</b> (recommended) sends the picture filling the stream
        and Trackside brings it back to its true 4:3 shape. <b>Side bars</b> keeps it 4:3 inside a 16:9 stream with black bars either side:
        use it only if the picture looks too wide in a 16:9 layout.</div></div>
        <select class="select" data-s="ts_bars" data-t="bool"><option value="false">Fill</option><option value="true">Side bars</option></select></div>
      <div class="setting" style="display:block"><div class="setting-t" style="margin-bottom:6px">Streams</div><div id="ts-list" class="stack" style="gap:4px"></div></div>
    </div></div>
    <div class="card ${vcamOk() ? '' : 'hidden'}" data-sec="obs" id="cam-card"><div class="card-h"><h3>Cameras</h3><div class="spacer"></div><span class="pill" id="cam-pill"></span></div>
      <div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div><div class="setting-t">Slots as cameras</div>
        <div class="setting-d">A slot switched on here (or in its row on the ${isRx() ? 'Feeds' : 'Slots'} page) shows up as a webcam,
        “${esc(camName(1))}”, “${esc(camName(2))}” …, in Discord, FPV Trackside, OBS, Zoom and other programs, with no delay added.
        Pick it in that program's camera or video settings. Restart the program after switching one on: most only look for cameras when they start.
        Only the ones switched on are listed. A camera with no pilot (or no video) shows a “no video” card.</div>
        <div class="setting-d" id="cam-err"></div></div></div>
      <div class="setting" style="display:block"><div class="row" id="cam-list" style="gap:8px 18px"></div></div>
    </div></div>
    <div class="card" data-sec="dvr"><div class="card-h"><h3>Recording (DVR)</h3><div class="spacer"></div><span class="pill" id="dvr-pill"></span></div>
      <div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div><div class="setting-t">Record every ${isRx() ? 'feed' : 'pilot'}</div>
        <div class="setting-d">${isRx() ? 'While this is on, every feed is recorded' : "Every slot's video is recorded all the time"} as H.264 MP4 (plays in any video player), in 5-minute files, one
        folder per day. ${isRx() ? 'It is off each time Play RX starts.' : "The Replay page plays it back against each race's laps."} Live video never waits on it. The
        <b>Record</b> button on the Live page is this same switch.</div>
        <div class="setting-d" id="dvr-now"></div></div>
        <input type="checkbox" class="switch" data-s="dvr_on"></div>
      <div class="setting"><div><div class="setting-t">When a feed is lost</div>
        <div class="setting-d">How long a recording waits for a feed that loses its signal. It keeps recording meanwhile (analog static, or black)
        and carries on in the same clip if the feed is back in time. After that the clip is saved and recording pauses; a new clip starts by
        itself when the feed is back. Not used while Record no signal is on: that never pauses.</div></div>
        <select class="select" style="width:260px;height:32px" data-s="dvr_hold_s">${[0, 5, 10, 15, 30, 60].map(s => `<option value="${s}">${s ? `Wait ${s} seconds` : 'Pause straight away (0 s)'}</option>`).join('')}</select></div>
      <div class="setting"><div><div class="setting-t">Record no signal / static</div>
        <div class="setting-d">Keep recording a feed while it has no signal: analog records the receiver's static, HDZero and USB video record black.
        Off: a feed is only recorded while it has a picture. On, every feed fills the disk for as long as recording is on.</div></div>
        <input type="checkbox" class="switch" data-s="dvr_nosignal"></div>
      <div class="setting"><div><div class="setting-t">Save recordings to</div><div class="setting-d mono" id="dvr-dir" style="overflow-wrap:anywhere"></div></div>
        <div class="row tight"><button class="btn btn-sm" id="dvr-pick">Change…</button><button class="btn btn-sm btn-ghost" id="dvr-open">Open folder</button>
          <button class="btn btn-sm btn-ghost hidden" id="dvr-default">Use the default</button></div></div>
      <div class="setting"><div><div class="setting-t">Quality</div>
        <div class="setting-d">Higher keeps more detail in noisy or fast pictures, in bigger files. A change starts a new file; older recordings stay as they are.</div>
        <div class="setting-d" id="dvr-rate"></div></div>
        <div class="stack" style="gap:var(--s2)"><select class="select" style="width:100%;height:32px" data-s="dvr_quality" data-t="str"><option value="small">Small files · 2 Mbit/s</option><option value="standard">Standard · 4 Mbit/s</option>
          <option value="high">High · 8 Mbit/s</option><option value="max">Best · 15 Mbit/s</option><option value="custom">Custom…</option></select>
          <div class="sc-unit hidden" id="dvr-custom" title="For every feed, analog or HDZero: 1 to 50"><input class="input num" type="number" min="1" max="50" step="0.5" data-s="dvr_mbps"><span class="faint">Mbit/s</span></div></div></div>
      <div class="setting"><div><div class="setting-t">Disk limit</div>
        <div class="setting-d">When the recordings pass this, the oldest are deleted first.${isRx() ? ' To keep one for good, copy it to another folder.' : ' Recordings marked <b>Keep</b> on the Replay page are never deleted.'}</div><div class="setting-d" id="dvr-use"></div></div>
        <div class="sc-unit"><input class="input num" type="number" min="1" max="100000" step="10" data-s="dvr_max_gb"><span class="faint">GB</span></div></div>
    </div></div>
    <div class="card" data-sec="data"><div class="card-h"><h3>Network</h3></div><div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div><div class="setting-t">Allow other devices on the network</div>
        <div class="setting-d">Lets a tablet or another PC open the app and the OBS feeds at this PC's address.
        Windows asks to allow it through the firewall the first time. <b>Takes effect when the app restarts.</b></div>
        <div class="setting-d" id="lan-now"></div></div>
        <input type="checkbox" class="switch" id="lan"></div>
      <div class="setting"><div><div class="setting-t">Server address</div><div class="setting-d">The app and the OBS feeds.</div></div>
        <span class="mono" id="addr"></span></div>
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
  const s = S.settings;
  multiSelect($('#bands', el), {
    options: BANDS, selected: s.bands, min: 1,
    summary: (sel, names) => (sel.length === BANDS.length ? 'All bands' : names.join(', ')),
    async onChange(bands) {
      S.settings = await post('/api/settings', {bands});
      toast(`Channel pickers now offer ${bands.length === BANDS.length ? 'all bands' : bands.length === 1 ? BANDS.find(b => b.value === bands[0]).label : bands.length + ' bands'}`);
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
        toast(k === 'obs_url' ? 'The OBS address starts with ws:// (e.g. ws://localhost:4455): kept the previous one' : 'Not accepted: kept the previous value');
      }
      for (const o of $$('[data-s="' + k + '"]', el)) if (o !== c && o.type === 'checkbox') o.checked = !!S.settings[k];  // the same switch shown twice
    });
  }
  const lan = $('#lan', el);
  lan.checked = s.lan;
  lan.onchange = async () => { S.settings = await post('/api/settings', {lan: lan.checked}); show(); toast('Restart the app to apply'); };
  // ---- FPV Trackside card: each pilot's stream and how it is doing
  const tsShow = () => {
    const t = S.state?.trackside, pill = $('#ts-pill', el), list = $('#ts-list', el);
    if (!t || !pill || !list) return;
    const slots = usedSlots(), live = t.slots.filter(x => x.state === 'live').length;
    pill.className = 'pill ' + (!t.on ? '' : !t.supported ? 'pill-bad' : live ? 'pill-good' : 'pill-warn');
    pill.textContent = !t.on ? 'Off' : !t.supported ? 'Not on this computer yet' : live ? `${live} live` : 'Waiting for Trackside';
    const lbl = {live: ['Live', 'pill-good'], waiting: ['Waiting for Trackside', 'pill-warn'], connecting: ['Connecting', 'pill-accent'],
                 error: ['Error', 'pill-bad'], unsupported: ['Not available', 'pill-bad'], idle: ['No video', ''], off: ['Off', '']};
    const h = !t.on ? '<span class="faint">Off.</span>' : slots.length ? slots.map(p => {
      const x = t.slots[p.slot - 1] || {}, [txt, cls] = lbl[x.state] || [x.state || '?', ''];
      return `<div class="row tight" style="flex-wrap:wrap"><b style="min-width:110px">${p.slot} · ${esc(p.name)}</b><span class="pill ${cls}">${txt}${x.state === 'live' && x.fps ? ' · ' + x.fps + ' fps' : ''}</span>
        <span class="mono faint" style="word-break:break-all">${esc(x.url || '')}</span>${x.error && x.state !== 'live' ? `<span class="faint">${esc(x.error)}</span>` : ''}</div>`;
    }).join('') : '<span class="faint">No pilots.</span>';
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
    pill.textContent = err ? 'Problem' : on.length ? `${on.length} on` : 'Off';
    $('#cam-err', el).textContent = err;
    if (editing(box)) return;
    const names = Object.fromEntries(usedSlots().map(p => [p.slot, p.name]));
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
  // ---- Local Analog VTX audio: live metrics for the selected feed
  const audioShow = () => {
    const box = $('#audio-mon', el), pill = $('#audio-pill', el), dn = $('#audio-denoise', el);
    if (!box || !pill) return;
    const n = Number(S.settings.audio_feed) || 0;
    const slot = n && S.state ? S.state.slots[n - 1] : null;
    const a = slot && slot.audio;
    const ns = $('#audio-noise-status', el), cap = $('#audio-noise-capture', el);
    const ans = $('#audio-noise-ai-status', el), aic = $('#audio-noise-ai-clear', el);
    const recBtn = $('#audio-record-toggle', el), recStatus = $('#audio-record-status', el);
    const resStatus = $('#audio-res-status', el);
    if (ans) {
      if (!a) ans.textContent = '尚无 AI 噪声画像。';
      else {
        const used = (Number(a.noise_ai_source_bytes) || 0) / 1048576, lim = (Number(a.noise_ai_limit_bytes) || 0) / 1048576;
        let txt = 'AI 噪声画像' + (a.noise_ai_profile_ready ? '已就绪' : '未学习') + ' · 特征源 ' + used.toFixed(1) + ' / ' + lim.toFixed(0) + ' MB';
        if (a.noise_ai_source_full) txt += ' · 已满，停止记录（删除并重建可重来）';
        else if (S.settings.audio_noise_ai_record) txt += (S.settings.audio_ai === 'audiosep' && a.audiosep_state === 'active') ? ' · 正在记录' : ' · 等待 AudioSep 运行';
        else txt += ' · 记录关闭';
        if (a.noise_ai_error) txt += ' · 提示：' + a.noise_ai_error;
        ans.textContent = txt;
      }
    }
    if (aic) aic.disabled = !n || !a;
    if (recStatus) {
      if (!a) recStatus.textContent = '先选择并启动模拟音频来源。';
      else if (a.audio_record_active) recStatus.textContent = '正在录音 · ' + (Number(a.audio_record_frames || 0) / 48000).toFixed(1) + ' 秒 · ' + (a.audio_record_path || '');
      else if (a.audio_record_busy) recStatus.textContent = '正在写入并保存 WAV…';
      else if (a.audio_record_error) recStatus.textContent = '录音提示：' + a.audio_record_error + (a.audio_record_path ? ' · ' + a.audio_record_path : '');
      else if (a.audio_record_path) recStatus.textContent = '已保存 · ' + (Number(a.audio_record_frames || 0) / 48000).toFixed(1) + ' 秒' + (Number(a.audio_record_dropped || 0) ? ' · 因写盘落后丢弃 ' + Number(a.audio_record_dropped) + ' 帧' : '') + ' · ' + a.audio_record_path;
      else recStatus.textContent = '未录音。';
    }
    if (recBtn) {
      const finishing = !!(a && a.audio_record_busy && !a.audio_record_active);
      recBtn.disabled = !(n && a && a.enabled && a.running) || finishing;
      recBtn.dataset.rec = a && a.audio_record_active ? '1' : '0';
      recBtn.textContent = a && a.audio_record_active ? '停止录音' : finishing ? '正在保存…' : '开始录音';
    }
    if (resStatus) {
      if (!a) resStatus.textContent = '残噪处理：先选择并启动模拟音频来源。';
      else {
        const profilesActive = !!((S.settings.audio_noise_reduce && a.noise_profile_ready) || (S.settings.audio_noise_ai_reduce && a.noise_ai_profile_ready));
        let state;
        if (a.residual_active) state = '运行中';
        else if (S.settings.audio_ai !== 'off') state = '已旁路（AI 已开启）';
        else if (!profilesActive) state = '已旁路（需启用手动或 AI 噪声画像且画像就绪）';
        else if (!S.settings.audio_res_enabled) state = '已旁路（总开关关闭）';
        else state = '正在等待/淡入';
        const db = v => Number(v) > -119 ? Number(v).toFixed(1) + ' dBFS' : '—';
        let txt = '残噪处理：' + state + ' · 谱减后输入 ' + db(a.residual_input_rms_db);
        if (a.residual_active) txt += ' · 削底平均增益 ' + Number(a.residual_expander_gain_db || 0).toFixed(1) + ' dB · 补偿 +' + Number(S.settings.audio_res_makeup_db || 0).toFixed(1) + ' dB · 限幅最低增益 ' + Number(a.residual_limiter_gain_db || 0).toFixed(1) + ' dB · 输出 ' + db(a.residual_output_rms_db);
        if (a.residual_input_rms_db <= -119) txt += ' · 等待音频流';
        resStatus.textContent = txt;
      }
    }
    if (ns) {
      if (a && a.noise_capturing) ns.textContent = '正在采样背景… ' + Math.round((Number(a.noise_capture_progress) || 0) * 100) + '%';
      else if (a && a.noise_analyzing) ns.textContent = '采样完成，正在后台分析背景噪声谱…';
      else if (a && a.noise_error) ns.textContent = '画像提示：' + a.noise_error;
      else if (a && a.noise_profile_ready) ns.textContent = '背景噪声画像已就绪（已载入）';
      else ns.textContent = n ? '尚无背景噪声画像；请在外部声音较安静时点“开始采样”。' : '先选择音频来源，再采样它的背景噪声。';
    }
    if (cap) {
      const busy = !!(a && (a.noise_capturing || a.noise_analyzing));
      cap.disabled = busy;
      cap.textContent = a && a.noise_capturing ? '采样中…' : a && a.noise_analyzing ? '分析中…' : '开始采样';
    }
    if (!n) {
      pill.className = 'pill'; pill.textContent = '关闭'; if (dn) dn.textContent = '关闭';
      box.innerHTML = '<span class="faint">音频已关闭。选择一个音频来源即可启动独立音频线程。</span>';
      return;
    }
    if (!slot || !slot.used) {
      pill.className = 'pill pill-warn'; pill.textContent = '无音频源';
      box.innerHTML = '<span class="faint">音频源 ' + n + ' 还没有分配图传。</span>';
      return;
    }
    if (!a || a.enabled === false) {
      pill.className = 'pill pill-accent'; pill.textContent = a ? '已停止' : '启动中…';
      box.innerHTML = '<span class="faint">音频源 ' + n + ' · ' + esc(slot.system || 'analog') + '。音频管线尚未运行。</span>';
      return;
    }
    const num = (v, d = 1) => Number.isFinite(Number(v)) ? Number(v).toFixed(d) : '—';
    const age = v => Number(v) >= 0 ? num(v, 0) + ' 毫秒' : '—';
    const on = a.state === 'streaming';
    pill.className = 'pill ' + (!a.running ? 'pill-warn' : !on ? 'pill-warn' : a.real_output ? 'pill-good' : 'pill-warn');
    pill.textContent = !a.running ? '关闭' : !on ? '等待音频' : a.real_output ? '正在播放' : '静音输出';
    const aiNames = {off: '关闭', unavailable: '模型不可用', warming: '预热中', switching: '切换中', active: '运行中', bypassed: '已旁路', auto_bypass: '超时自动旁路'};
    const aiText = aiNames[a.ai_state] || a.ai_state || '关闭';
    const postNames = {normal: '正常', critical: '临界', mute: '静音'};
    const asNames = {off: '关闭', waiting: '等待 GPU 服务', warming: '预热中', active: '运行中', error: '错误'};
    if (dn) dn.textContent = S.settings.audio_ai === 'audiosep' ? ('AudioSep ' + (asNames[a.audiosep_state] || a.audiosep_state || '关闭')) : aiText;
    const back = a.backend && a.backend !== 'off' ? esc(a.backend) : '—';
    const err = a.output_error ? ' · ' + esc(a.output_error) : '';
    const heap = [];
    heap.push('<div><b>PCM 队列</b> ' + num(a.pcm_ms) + ' 毫秒 <span class="faint">（目标 ' + num(a.target_ms, 0) + ' 毫秒，峰值 ' + num(a.pcm_peak_ms) + ' 毫秒）</span> · <b>tap 队列</b> ' + num(a.tap_ms, 2) + ' 毫秒 <span class="faint">（峰值 ' + num(a.tap_peak_ms, 2) + ' 毫秒）</span></div>');
    heap.push('<div><b>漂移</b> ' + (Number(a.ratio_ppm) >= 0 ? '+' : '') + num(a.ratio_ppm, 0) + ' ppm · <b>重锚</b> ' + Number(a.reanchors) + ' · <b>欠载</b> ' + Number(a.underruns) + '（' + Number(a.underrun_frames) + ' 帧）· <b>淡入淡出</b> 出 ' + Number(a.underrun_fade_outs) + ' / 入 ' + Number(a.underrun_fade_ins) + ' · 断流 ' + Number(a.gap_fades) + '</div>');
    heap.push('<div><b>后级门控</b> ' + esc(postNames[a.post_state] || a.post_state || '—') + ' · 增益 ' + num((Number(a.post_gain) || 0) * 100, 0) + '% · RMS ' + num(a.post_rms_db, 1) + ' dBFS · 高频比 ' + num(a.post_hf_ratio, 2) + ' · <b>脉冲</b> ' + Number(a.pulses_suppressed || 0) + ' · 状态变化 ' + Number(a.gate_state_changes || 0) + '</div>');
    heap.push('<div><b>采样谱减</b> 画像' + (a.noise_profile_ready ? '就绪' : '未采样') + ' · 采样' + (a.noise_capturing ? ' ' + Math.round((Number(a.noise_capture_progress) || 0) * 100) + '%' : a.noise_analyzing ? ' 分析中' : ' 空闲') + ' · <b>处理</b> ' + (a.noise_active ? '运行中' : '旁路') + ' · 延迟 +' + num(a.noise_latency_ms, 1) + ' 毫秒 · 平均增益 ' + num(a.noise_mean_gain_db, 1) + ' dB</div>');
    heap.push('<div><b>噪声画像来源</b> 手动' + (S.settings.audio_noise_reduce ? '启用' : '关闭') + ' · AI ' + (S.settings.audio_noise_ai_reduce ? '启用' : '关闭') + ' · AI 特征记录' + (S.settings.audio_noise_ai_record ? '开启' : '关闭') + ' · 两者同时开启时按频点取较大值只减一次</div>');
    if (a.noise_error) heap.push('<div><b>画像提示</b> ' + esc(a.noise_error) + '</div>');
    if (S.settings.audio_ai === 'audiosep') {
      heap.push('<div><b>AudioSep GPU</b> ' + esc(asNames[a.audiosep_state] || a.audiosep_state || '关闭') + ' · 服务' + (a.audiosep_available ? '已就绪' : '未连接') + ' · <b>延迟 +' + num(a.audiosep_latency_ms, 0) + ' 毫秒</b> · <b>最近推理</b> ' + num(a.audiosep_last_ms, 2) + ' 毫秒 / <b>P99</b> ' + num(a.audiosep_p99_ms, 2) + ' 毫秒 · <b>回退</b> ' + Number(a.audiosep_fallbacks || 0) + ' 次 · 调用 ' + Number(a.audiosep_calls || 0) + '</div>');
      heap.push('<div class="faint">AudioSep 固定关键词：electrical noise, static, hiss, buzz, high frequency interference → 分离出的电流噪声估计会在 1 秒滑动窗口内减除。预热/延迟期间会短暂静音；等待 GPU 服务时原声直通。</div>');
      if (a.audiosep_error) heap.push('<div><b>AudioSep 提示</b> ' + esc(a.audiosep_error) + '</div>');
    } else {
      heap.push('<div><b>AI</b> ' + esc(aiText) + ' · 模型' + (a.ai_available ? '已加载' : '不可用') + ' · 干湿比 ' + num(a.ai_mix, 2) + ' · 延迟 +' + num(a.ai_latency_ms, 1) + ' 毫秒 · <b>最近</b> ' + num(a.ai_last_ms, 2) + ' 毫秒 / <b>P99</b> ' + num(a.ai_p99_ms, 2) + ' 毫秒 · <b>回退</b> ' + Number(a.ai_fallbacks || 0) + ' 次 · 调用 ' + Number(a.ai_calls || 0) + '</div>');
      if (a.ai_error) heap.push('<div><b>AI 提示</b> ' + esc(a.ai_error) + '</div>');
    }
    heap.push('<div><b>音画估算</b> 音频 ' + age(a.audio_age_ms) + ' − 视频解码 ' + age(a.video_age_ms) + ' = <b>' + age(a.av_offset_ms) + '</b> <span class="faint">（设备缓冲约 ' + num(a.device_latency_ms) + ' 毫秒）</span></div>');
    heap.push('<div><b>丢弃</b> tap ' + Number(a.tap_drops) + ' 样本 / ' + Number(a.tap_overflow_events) + ' 次 · PCM ' + Number(a.pcm_drops) + ' 帧 / ' + Number(a.pcm_overflows) + ' 次</div>');
    heap.push('<div><b>音频</b> ' + num((Number(a.carrier_hz) || 0) / 1e6, 1) + ' MHz · ' + Number(a.blocks) + ' 块 · 已写入 ' + Number(a.pcm_frames) + ' 帧 · 流重置 ' + Number(a.stream_resets) + ' · <b>工作线程负载</b> ' + num((Number(a.load) || 0) * 100, 0) + '%</div>');
    heap.push('<div><b>视频</b> 解码年龄 ' + age(a.video_age_ms) + ' · USB 丢弃 ' + Number(a.video_dropped || 0) + ' · 解码丢弃 ' + Number(a.video_decode_dropped || 0) + ' <span class="faint">（对比音频开/关，不应增长）</span></div>');
    heap.push('<div><b>输出</b> ' + back + err + ' · 状态 ' + esc(a.state || '?') + ' · 最近基带 ' + age(a.last_input_age_ms) + '</div>');
    if (!on) heap.push('<div class="faint" style="margin-top:4px">正在等待模拟基带流。请确认该音频源有图像且处于模拟频道；HDZero 没有模拟音频。</div>');
    box.innerHTML = heap.join('');
  };
  {
    const reset = $('#audio-defaults', el);
    if (reset) reset.addEventListener('click', async () => {
      try {
        S.settings = await post('/api/settings', {
          audio_pulse: true, audio_pulse_ratio: 6, audio_pulse_floor: 0.05, audio_pulse_release_ms: 8,
          audio_pulse_env_ms: 150, audio_gate: false, audio_gate_hold_ms: 80, audio_fade_ms: 10,
          audio_gate_sidechain: true, audio_ai: 'off', audio_ai_mix: 1, audio_ai_only_normal: true,
          audio_ai_timeout_ms: 5, audio_noise_reduce: true, audio_noise_strength: 1.5, audio_noise_floor: 0.12, audio_noise_capture_seconds: 20,
          audio_noise_ai_reduce: false, audio_noise_ai_record: false, audio_noise_ai_max_mb: 500,
          audio_res_enabled: false, audio_res_threshold_db: -48, audio_res_ratio: 2, audio_res_max_cut_db: 18, audio_res_attack_ms: 2, audio_res_release_ms: 120, audio_res_makeup_db: 0, audio_res_limiter_ceiling_db: -1, audio_res_limiter_release_ms: 60,
        });
        toast('已恢复音频处理默认值');
        location.reload();
      } catch { toast('恢复音频处理默认值失败'); }
    });
    const cap = $('#audio-noise-capture', el);
    if (cap) cap.addEventListener('click', async () => {
      const sec = Math.max(1, Math.min(1800, Math.round(Number(S.settings.audio_noise_capture_seconds) || 20)));
      try { await post('/api/audio/noise/capture', {seconds: sec}); toast('正在采样 ' + sec + ' 秒背景噪声…'); audioShow(); }
      catch { toast('无法开始采样——请先选择模拟音频来源'); }
    });
    const bypass = $('#audio-bypass', el);
    // These controls are queried again in this setup scope: the names inside audioShow are local to that callback.
    const audioRecBtn = $('#audio-record-toggle', el);
    if (audioRecBtn) audioRecBtn.addEventListener('click', async () => {
      if (audioRecBtn.dataset.rec === '1') {
        try { await post('/api/audio/record/stop', {}); toast('正在停止并保存独立录音…'); audioShow(); }
        catch { toast('停止独立录音失败'); }
      } else {
        try { const r = await post('/api/audio/record/start', {}); toast('开始独立录音：' + (r.path || '')); audioShow(); }
        catch { toast('无法开始独立录音——请确认模拟音频来源已启用且正在运行'); }
      }
      setTimeout(audioShow, 400);
    });
    const audioAiClearBtn = $('#audio-noise-ai-clear', el);
    if (audioAiClearBtn) audioAiClearBtn.addEventListener('click', async () => {
      if (!confirm('只删除 AI 学到的噪声画像和 AI 特征源，手动采样画像不受影响。若记录开关仍打开，AI 记录会从空源重新开始。继续？')) return;
      try { await post('/api/audio/noise/ai/clear', {}); toast('AI 噪声源已清空，等待重新记录'); audioShow(); }
      catch { toast('无法清空 AI 噪声源——请先选择模拟音频来源'); }
    });
    if (bypass) bypass.addEventListener('click', async () => {
      try {
        S.settings = await post('/api/settings', {audio_pulse: false, audio_gate: false, audio_ai: 'off', audio_noise_reduce: false, audio_noise_ai_reduce: false, audio_noise_ai_record: false, audio_res_enabled: false});
        toast('已旁路全部音频处理');
        location.reload();
      } catch { toast('旁路音频处理失败'); }
    });
  }
  const offAudio = onState(audioShow);
  audioShow();
  usbCheck(el);
  // ---- Recording (DVR)
  const dvrShow = async () => {
    const d = await get('/api/dvr').catch(() => null);
    if (!d || !alive) return;
    $('#dvr-dir', el).textContent = S.settings.dvr_dir_now || d.dir;
    $('#dvr-default', el).classList.toggle('hidden', !S.settings.dvr_dir);
    const pill = $('#dvr-pill', el);
    pill.className = 'pill ' + (d.error ? 'pill-bad' : d.recording.length ? 'pill-bad pill-live' : d.on ? 'pill-good' : '');
    pill.textContent = d.error ? 'Problem' : d.recording.length ? `Recording ${d.recording.length}` : d.on ? 'On' : 'Off';
    $('#dvr-now', el).innerHTML = d.error ? `<span style="color:var(--bad)">${esc(d.error)}</span>`
      : d.recording.length ? `Recording ${isRx() ? 'feed' : 'slot'}${d.recording.length > 1 ? 's' : ''} ${d.recording.map(r => r.slot).join(', ')} now.` : d.on ? 'Nothing to record right now (no pictures).' : '';
    const st = S.settings, preset = {small: 2, standard: 4, high: 8, max: 15}[st.dvr_quality], gbh = m => (m * 0.46).toFixed(1);  // GB an hour, as measured
    $('#dvr-custom', el).classList.toggle('hidden', !!preset);
    const hours = st.dvr_max_gb / ((preset || st.dvr_mbps) * 0.46);
    $('#dvr-rate', el).textContent = (preset ? `About ${gbh(preset)} GB per ${isRx() ? 'feed' : 'pilot'} per hour (HDZero, with its bigger picture, about ${gbh(preset * 1.7)} GB)` : `About ${gbh(st.dvr_mbps)} GB per ${isRx() ? 'feed' : 'pilot'} per hour`)
      + `. The disk limit holds about ${hours >= 10 ? Math.round(hours) : hours.toFixed(1)} hours of one ${isRx() ? 'feed' : 'pilot'}, ${hours / 4 >= 10 ? Math.round(hours / 4) : (hours / 4).toFixed(1)} of four.`;
    $('#dvr-use', el).textContent = `Using ${d.used_gb.toFixed(1)} GB of ${d.max_gb} GB in ${d.segments} file${d.segments === 1 ? '' : 's'}${d.free_gb >= 0 ? ` · ${d.free_gb.toFixed(0)} GB free on the drive` : ''}.`;
  };
  let alive = true;
  every(3000, dvrShow, () => alive);
  $('#dvr-pick', el).classList.toggle('hidden', S.state?.platform === 'linux');  // no folder window there
  $('#dvr-pick', el).onclick = async () => {
    toast('Choose the folder in the window that opens');
    const r = await post('/api/dvr/pick').catch(() => null);
    if (r?.dir) { S.settings = await post('/api/settings', {dvr_dir: r.dir}); toast('Recordings now go to ' + r.dir); dvrShow(); }
  };
  for (const c of $$('[data-s^="dvr_"]', el)) c.addEventListener('change', () => setTimeout(dvrShow, 300));  // the sizes and state follow at once
  $('#dvr-open', el).onclick = () => post('/api/dvr/open');
  $('#dvr-default', el).onclick = async () => { S.settings = await post('/api/settings', {dvr_dir: ''}); dvrShow(); };
  const show = () => {
    $('#addr', el).textContent = `http://${S.settings.lan_active ? '<this PC>' : 'localhost'}:${S.settings.port}/`;
    $('#lan-now', el).textContent = S.settings.lan_active ? 'Right now: on.' : 'Right now: this PC only.';
  };
  show();
  return {unmount() { alive = false; offTs(); offCam(); offAudio(); }};
};

// ---- Log
// ---- Feed node: lend this PC's adapters to a race PC on the network (shared cameras). Here: switch the mode
// on, see what is being sent. On a race PC: which feed nodes it can see, and nodes added by address.
views.node = el => {
  let alive = true, vid = null, sig = '';
  el.innerHTML = `
    <div class="view-head"><h1>Feed node</h1><span class="sub">Share cameras: more adapters than one PC's USB can carry, on a second PC.</span></div>
    <div class="card"><div class="card-h"><div><h3>This PC as a feed node</h3>
        <div class="faint">Its adapters receive feeds for another PC running Play RX on the network (the main PC), which picks the channels and shows and sends the video.</div></div>
        <div class="spacer"></div><input type="checkbox" class="switch" id="nd-on"></div>
      <div class="card-b stack" id="nd-body"></div></div>
    <div class="card" id="nd-race"><div class="card-h"><div><h3>On the main PC</h3>
        <div class="faint">Use a feed node's adapters for a feed: Feeds → the feed's <b>Video</b> → <b>Network · node name</b>.</div></div></div>
      <div class="card-b stack">
        <div class="setting" style="padding:0"><div><div class="setting-t">Feed nodes found on the network</div>
          <div class="setting-d" id="nd-heard">Looking…</div></div></div>
        <div class="setting" style="padding:0"><div><div class="setting-t">Add a feed node by address</div>
          <div class="setting-d">If it isn't found by itself (another subnet, a firewall): its address as the node's Feed node page shows it,
          e.g. <span class="mono">192.168.1.20:8090</span>. Separate several with commas.</div></div>
          <div class="row tight"><input class="input mono" id="nd-manual" style="width:260px" placeholder="192.168.1.20:8090"><button class="btn btn-sm" id="nd-save">Save</button></div></div>
      </div></div>
    <div class="card"><div class="card-h"><h3>How it works</h3></div><div class="card-b"><ul class="hint" style="margin:0;padding-left:18px;line-height:1.6">
      <li>Each USB 3 controller carries only so many adapters. A second PC (a laptop, a mini PC) with its own adapters adds more.</li>
      <li>Connect both PCs by <b>wired Ethernet</b> (gigabit) if you can: each feed is about 25 Mbit/s of video. Wi-Fi works for one or two feeds but adds delay and drop-outs.</li>
      <li>The node sends each feed's picture. OBS, FPV Trackside and the cameras all run on the main PC, exactly as for its own adapters.</li>
      <li>The first time, Windows asks to let the app through the firewall on both PCs: allow it on private networks.</li></ul></div></div>`;
  const on = () => !!S.settings.node_mode;
  function draw() {
    if (!alive) return;
    $('#nd-on', el).checked = on();
    $('#nd-race', el).classList.toggle('hidden', on());
    const st = S.state || {}, body = $('#nd-body', el);
    if (!on()) {
      if (vid) { vid.close(); vid = null; }
      sig = '';
        body.innerHTML = '<p class="hint" style="margin:0">Off: this PC shows its own feeds. Switch on to lend its adapters to a main PC: the menu narrows to what a node needs, and the main PC finds it on the network.</p>';
      return;
    }
    const lent = (st.slots || []).filter(s => s.used);
    const s = `${st.lan}|${(st.ips || []).join()}|${st.host}|` + lent.map(x => [x.slot, x.name, x.channel, x.state, x.node_streams, x.node_lent].join(':')).join('|');
    if (s === sig) return;
    sig = s;
    const addr = (st.ips || []).map(ip => `<div class="nd-addr">${esc(ip)}:${st.port}</div>`).join('') || '<div class="faint">No network address (not connected?)</div>';
    body.innerHTML = `
      ${st.lan ? '' : `<div class="card empty" style="text-align:left"><b>Restart the app to finish</b>The main PC can reach this PC only after a restart (other devices on the network were not allowed yet).</div>`}
      <div class="row" style="align-items:flex-start;gap:var(--s6);flex-wrap:wrap">
        <div><div class="faint">Main PCs see it as</div><input class="input" id="nd-name" style="width:220px;font-weight:600" maxlength="40" value="${esc(st.host || '')}" title="Change it, then press Enter"></div>
        <div><div class="faint">Address (if the main PC doesn't find it by itself)</div>${addr}</div>
        <div><div class="faint">Adapters</div><b style="font-size:var(--fs-lg)">${(st.adapters || []).length}</b></div></div>
      <div class="o-group" style="margin:0 calc(-1 * var(--s4))">Feeds the main PC takes from this node's adapters</div>
      ${lent.length ? `<div class="nd-slots">${lent.map(x => {
        const lab = STATE_LABEL[x.state] || [x.state, ''];
        return `<div class="nd-slot"><canvas data-slot="${x.slot}"></canvas><div class="nd-cap"><b>${esc(x.name)}</b><span class="faint">${esc(x.channel)}</span>
          <span class="pill ${lab[1]}">${esc(lab[0])}</span><div class="spacer"></div>
          ${x.node_streams ? '<span class="pill pill-good plain">Sending</span>' : '<span class="pill plain">Not sent</span>'}</div></div>`;
      }).join('')}</div>` : '<div class="empty" style="padding:var(--s4)"><b>Waiting for the main PC</b>On the main PC: Feeds → a feed\'s Video → Network · ' + esc(st.host || 'this node') + '.</div>'}`;
    if (vid) vid.close();
    vid = lent.length ? video(lent.map(x => x.slot), n => $(`canvas[data-slot="${n}"]`, el)) : null;
  }
  el.addEventListener('change', async e => {  // the node's name, as race PCs list it
    if (e.target.id !== 'nd-name') return;
    S.settings = await post('/api/settings', {node_name: e.target.value.trim()});
    toast('Renamed');
    sig = '';
    await pollState();
  });
  $('#nd-on', el).onchange = async e => {
    const want = e.target.checked;
    if (want && !await ask({title: 'Make this PC a feed node?', ok: 'Make it a feed node', text:
      'Its adapters will receive feeds for a main PC on the network. The menu narrows to the node\'s pages, '
      + 'and other devices on the network are allowed to connect (Windows may ask about the firewall).'
      + (S.state?.lan ? '' : '<br><br><b>The app needs a restart</b> afterwards so the main PC can reach it.')})) { e.target.checked = false; return; }
    S.settings = await post('/api/settings', {node_mode: want});
    toast(want ? 'Feed node mode on' : 'Feed node mode off: this PC shows its own feeds again');
    route();
  };
  // race PC: nodes heard (through /api/captures, the same list the Slots page offers)
  async function heard() {
    if (!alive || on()) return;
    const l = await get('/api/captures').catch(() => []);
    const nodes = l.filter(c => c.net);
    $('#nd-heard', el).innerHTML = nodes.length ? nodes.map(n => `<div><b>${esc(n.name)}</b> <span class="mono faint">${esc(n.id.slice(4))}</span></div>`).join('')
      : 'None yet. Switch on feed node mode on the other PC (and restart it once); it shows up here within a few seconds.';
  }
  $('#nd-manual', el).value = S.settings.nodes || '';
  $('#nd-save', el).onclick = async () => {
    S.settings = await post('/api/settings', {nodes: $('#nd-manual', el).value.trim()});
    toast('Saved');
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
const PERF_JOBS = [['usb', 'USB'], ['sim signal', 'Sim signal'], ['demod', 'Demod'], ['decode', 'Decode'], ['decode 2', 'Decode 2'],
  ['pictures', 'Pictures'], ['DVR', 'DVR'], ['Trackside', 'Trackside']];
function perfCard(el) {
  const host = $('#perf', el);
  let text = '';
  const pct = v => (v >= 0.05 ? `${v < 10 ? v.toFixed(1) : Math.round(v)}%` : '–');
  const draw = p => {
    if (!p.seconds) { host.innerHTML = '<div class="card-b hint">Measuring…</div>'; return; }
    const slots = new Map(), shared = [];
    for (const t of p.threads) {
      const m = /^(slot \d+|scanner) (.+)$/.exec(t.name);
      if (!m) { shared.push(t); continue; }
      if (!slots.has(m[1])) slots.set(m[1], {jobs: {}, total: 0});
      const s = slots.get(m[1]);
      s.jobs[m[2]] = (s.jobs[m[2]] || 0) + t.cpu;
      s.total += t.cpu;
    }
    // a slot with nothing running (its recorder waiting, no radio) is left out
    const rows = [...slots].filter(([, s]) => s.total >= 0.05 || Object.keys(s.jobs).some(j => j !== 'DVR' && j !== 'Trackside'))
      .sort((a, b) => (a[0] === 'scanner') - (b[0] === 'scanner') || parseInt(a[0].slice(5)) - parseInt(b[0].slice(5)));
    const cols = PERF_JOBS.filter(([k]) => rows.some(([, s]) => k in s.jobs));
    const who = k => {
      if (k === 'scanner') return 'Scanner';
      const n = Number(k.slice(5)), sl = S.state?.slots?.[n - 1];
      return `${n}${sl?.used && sl.name ? ` · ${esc(sl.name)}` : ''}`;
    };
    if (p.other >= 0.05) shared.push({name: 'other (not named: USB library, system)', n: 0, cpu: p.other});
    shared.sort((a, b) => b.cpu - a.cpu);
    const whole = p.total / p.cores;
    $('#perf-sum', el).textContent = `${(p.total / 100).toFixed(2)} cores · ${whole.toFixed(1)}% of this PC (${p.cores} threads)`;
    host.innerHTML = `<div class="card-b flush"><table class="table perf-t">
        <thead><tr><th>Slot</th>${cols.map(([, l]) => `<th class="r">${l}</th>`).join('')}<th class="r">Total</th></tr></thead>
        <tbody>${rows.map(([k, s]) => `<tr><td>${who(k)}</td>${cols.map(([j]) => `<td class="r">${pct(s.jobs[j] || 0)}</td>`).join('')}<td class="r"><b>${pct(s.total)}</b></td></tr>`).join('') ||
          `<tr><td colspan="${cols.length + 2}" class="hint">No radios running</td></tr>`}</tbody></table>
      <table class="table perf-t"><thead><tr><th>Shared</th><th class="r">Threads</th><th class="r">CPU</th></tr></thead>
        <tbody>${shared.filter(t => t.cpu >= 0.05).map(t => `<tr><td>${esc(t.name)}</td><td class="r">${t.n || ''}</td><td class="r">${pct(t.cpu)}</td></tr>`).join('') ||
          '<tr><td colspan="3" class="hint">Nothing else busy</td></tr>'}</tbody></table></div>`;
    text = `Play League ${$('#brand-ver')?.textContent || ''}: ${$('#perf-sum', el).textContent} (% = one core)\n` +
      rows.map(([k, s]) => `${k}: ${Object.entries(s.jobs).filter(([, v]) => v >= 0.05).map(([j, v]) => `${j} ${pct(v)}`).join(', ')} = ${pct(s.total)}`).join('\n') +
      '\n' + shared.filter(t => t.cpu >= 0.05).map(t => `${t.name}${t.n > 1 ? ` (${t.n})` : ''}: ${pct(t.cpu)}`).join('\n');
  };
  $('#perf-copy', el).onclick = () => text && copy(text);
  return draw;
}

// ---------------------------------------------------------------- What's new: every version (web/changelog.js)
const NEWS_KIND = {new: ['New', 'pill-good'], better: ['Better', 'pill-accent'], fixed: ['Fixed', 'pill-warn']};
const newsApp = () => (isRx() ? 'rx' : 'league');
// (a change's text; [name](https://github.com/name) in it: whoever is thanked, a link that opens in the browser)
const newsText = t => esc(t).replace(/\[([^\]]+)\]\((https:\/\/github\.com\/[\w-]+)\)/g, '<a href="$2" target="_blank" rel="noopener">$1</a>');
const newsRows = list => list.map(e => `<section class="news-v"><div class="news-h"><b>${esc(e.v)}</b><span>${
  new Date(e.d + 'T12:00').toLocaleDateString('en-GB', {day: 'numeric', month: 'short', year: 'numeric'})}</span></div>
  <ul>${e.c.map(([k, t]) => `<li><span class="pill plain ${NEWS_KIND[k][1]}">${NEWS_KIND[k][0]}</span><span>${newsText(t)}</span></li>`).join('')}</ul></section>`).join('');
views.news = el => {
  const all = logFor(newsApp()), ver = S.state?.version || '';
  el.innerHTML = `<div class="view-head"><h1>What's new</h1><span class="muted">${ver ? 'You have ' + esc(ver) : ''}</span><div class="spacer"></div>
    <input class="input news-find" id="news-find" type="search" placeholder="Find a change" aria-label="Find a change"></div>
    <div class="card"><div class="card-b news" id="news-list"></div></div>`;
  const show = () => {
    const w = $('#news-find', el).value.trim().toLowerCase();
    const list = !w ? all : all.map(e => (e.v.startsWith(w) ? e : {...e, c: e.c.filter(x => x[1].toLowerCase().includes(w))})).filter(e => e.c.length);
    $('#news-list', el).innerHTML = newsRows(list) || '<div class="faint">Nothing found.</div>';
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
  bg.innerHTML = `<div class="ask news-note" role="dialog" aria-modal="true" aria-label="What's new"><h3>What's new in ${esc(S.state.product || '')} ${esc(ver)}</h3>
    <div class="news" tabindex="0">${newsRows(fresh)}${old.length ? '<div class="news-old">Earlier updates</div>' + newsRows(old) : ''}</div>
    <div class="row news-foot"><span class="faint">Always here under What's new in the menu</span><div class="spacer"></div><button class="btn btn-primary" data-n="ok">Got it</button></div></div>`;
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
const suRow = (t, d, ctl) => `<div class="setting"><div><div class="setting-t">${t}</div><div class="setting-d">${d}</div></div>${ctl}</div>`;
const suSwitch = (k, t, d) => suRow(t, d, `<input type="checkbox" class="switch" data-s="${k}" aria-label="${t}">`);
const suUrl = u => `<div class="drv-cmd"><code class="mono">${esc(u)}</code><button class="btn btn-sm" data-copy="${esc(u)}">Copy</button></div>`;

views.setup = (el, arg) => {
  const rx = isRx(), app = esc(S.state?.product || 'Play League'), win = S.state?.platform === 'windows', feed = rx ? 'feed' : 'pilot';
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
    const m = {no_signal: 'NO SIGNAL', opening: 'OPENING ADAPTER', reconnecting: 'RECONNECTING', no_adapter: 'NO ADAPTER', error: 'ADAPTER ERROR', paused: 'PAUSED', timing: 'TIMING ONLY', rotorhazard: 'ROTORHAZARD TIMING', usb_wait: 'NO USB PICTURE', usb_error: 'USB VIDEO ERROR'};
    $('.su-msg', el).textContent = S.state?.scan.running ? 'LOOKING FOR QUADS' : !s ? 'NO CHANNEL CHOSEN YET' : m[s.state] || '';
    const u = s ? `<b>${esc(s.channel)} ${Math.round(s.mhz)}</b> ${statePill(s)}${s.state === 'locked' ? `<span class="faint">${s.fps} fps</span>` : ''}` : '';
    const box = $('.su-under', el);
    if (box.innerHTML !== u) box.innerHTML = u;
  };

  const steps = [{
    t: 'Adapter', h: 'Is your adapter ready?',
    ok: () => goodAdapters().length > 0,
    html: () => `<p class="su-lead">${app} receives video with a USB Wi-Fi adapter that has the <b>RTL8812BU</b> chip, such as the TP-Link Archer T4U v3.
        Plug it into a <b>USB 3</b> port (usually blue). Each adapter shows one ${feed}.</p>
      <div class="su-ads" id="su-ads"></div>
      <div class="row"><button class="btn" id="su-rescan">Look again</button></div>
      <div class="drv-help su-drv hidden" id="su-drv"></div>`,
    mount() {
      $('#su-rescan', el).onclick = () => post('/api/adapters/rescan').then(pollState).catch(() => toast('Could not look for adapters'));
      $('#su-drv', el).addEventListener('click', copyClick);
    },
    update() {
      const st = S.state, probs = st.driver_problems || [];
      const item = (cls, head, text) => `<div class="su-ad ${cls}"><i>${cls === 'ok' ? '✓' : '!'}</i><div><b>${head}</b><div>${text}</div></div></div>`;
      const setUp = win ? `Close ${app}, run <b>${app} - Set up adapters</b> from the Start menu, unplug the adapter, plug it back in and start ${app} again.` : '';
      let h = st.adapters.map(a => {
        const who = `${esc(a.label || a.name || 'Adapter')} <span class="faint">port ${esc(a.id)}</span>`;
        if (a.driver) return item('bad', who, 'Windows has put its own Wi-Fi driver on this adapter. The steps below put the receiver driver back.');
        if (!a.usb3) return item('bad', who, `Connected at USB 2, which is too slow for video. Try a blue USB 3 port, plugged straight into the computer.${win ? ' Already in one? Windows may have changed its driver: <a href="#/adapters/driver">how to check</a>.' : ''}`);
        return item('ok', who, `Ready: found and connected at USB 3${win ? ', with the right driver' : ''}.`);
      }).join('');
      if (!st.adapters.length && probs.length) h = item('bad', 'Wrong driver', 'Windows has put its own Wi-Fi driver on your adapter. The steps below put the receiver driver back.');
      else if (!st.adapters.length) h = st.usb_busy ? item('wait', 'Looking for adapters…', 'This takes a few seconds.')
        : item('bad', 'No adapter found', `Plug one in, then press <b>Look again</b>.${win ? ` Already plugged in? It probably has no receiver driver yet. ${setUp}` : ''}`);
      const box = $('#su-ads', el), d = $('#su-drv', el), on = probs.length > 0 || (!st.adapters.length && !d.classList.contains('hidden'));  // (the steps ask to unplug them)
      if (box.dataset.h !== h) box.dataset.h = h, box.innerHTML = h;
      $('#su-rescan', el).disabled = st.usb_busy;
      d.classList.toggle('hidden', !on);
      if (on) showDriverSteps(d, S);
    },
  }, {
    t: 'First picture', h: 'Get your first picture', vid: true,
    ok: () => slot()?.state === 'locked',
    html: () => `<p class="su-lead">Power up a quad a few metres away, then choose its video system and channel. If you don't know the channel, let ${app} look for it.</p>
      <div class="su-form"><div class="field"><span>Video system</span><div class="seg su-seg" id="su-sys"><button data-v="analog">Analog</button><button data-v="hdzero">HDZero</button></div></div>
        <label class="field"><span>Channel</span><select class="select" id="su-ch"></select></label></div>
      <div class="su-scan"><button class="btn" id="su-scan">Find my quad</button><span class="hint" id="su-scanmsg"></span></div>
      <div class="su-found" id="su-found"></div>
      <div class="su-tip" id="su-tip"></div>`,
    mount() {
      const sel = $('#su-ch', el), sys = () => SU.sys || slot()?.system || 'analog';
      const fill = () => {
        const s = slot(), hdz = sys() === 'hdzero';
        for (const b of $$('#su-sys button', el)) b.classList.toggle('on', b.dataset.v === sys());
        // every band, not only those switched on: someone new does not know theirs is off (choosing one switches it on)
        sel.innerHTML = '<option value="">Choose…</option>' + BANDS.filter(b => !hdz || b.value === 'R').map(b => `<optgroup label="${esc(b.label)}">${S.channels.filter(c => c.band === b.value)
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
        } catch (err) { toast(err.status === 409 ? 'All 8 slots are in use' : 'Could not tune to it'); }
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
        } catch { toast('Could not start looking'); }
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
      b.textContent = sc.running ? `Looking… ${sc.steps ? Math.min(99, Math.round(100 * sc.step / sc.steps)) + '%' : ''}` : 'Find my quad';
      $('#su-scanmsg', el).textContent = sc.running ? 'Checking every channel' : !can ? (goodAdapters().length ? 'Needs an adapter that nothing is using.' : 'Needs a working adapter (step 1).') : 'Analog only: takes a few seconds.';
      const f = SU.wantScan && !sc.running ? (sc.found.length ? '<span class="faint">Found:</span>' + sc.found.map(x => `<button class="btn btn-sm${s && s.channel === x.name ? ' btn-primary' : ''}" data-mhz="${x.mhz}" data-ch="${esc(x.name)}">${esc(x.name || x.mhz.toFixed(0))} · ${x.snr.toFixed(0)} dB</button>`).join('')
        : '<span class="faint">No analog video found. Is the quad powered, with its antenna on, and not in pit mode?</span>') : '';
      const fb = $('#su-found', el);
      if (fb.dataset.h !== f) fb.dataset.h = f, fb.innerHTML = f;
      const tip = !s || sc.running ? '' : s.state === 'locked' ? '<b class="ok-t">That works.</b> You have a picture.'
        : s.state === 'no_signal' ? `<b>No picture yet?</b> Check the quad is on <b>${esc(s.channel)}</b> (${Math.round(s.mhz)} MHz), is not in pit mode, and that Analog or HDZero matches its video system. ${s.system === 'hdzero' ? 'HDZero can take a few seconds to appear.' : ''}`
        : s.state === 'opening' ? 'Starting the adapter: this takes a few seconds.'
        : s.state === 'reconnecting' ? 'Lost the adapter for a moment. Connecting to it again.'
        : s.state === 'no_adapter' ? 'No working adapter is free for this channel. Go back to step 1.'
        : s.state === 'error' ? `The adapter could not start${s.error ? ': ' + esc(s.error) : ''}. Unplug it, plug it back in, then try step 1 again.`
        : '';
      const tb = $('#su-tip', el);
      if (tb.dataset.h !== tip) tb.dataset.h = tip, tb.innerHTML = tip;
    },
  }, {
    t: 'Picture', h: 'Set up the picture', vid: true,
    html: () => {
      // the computer the page runs on is the one decoding only when it is open there
      const slow = ['localhost', '127.0.0.1'].includes(location.hostname) && navigator.hardwareConcurrency <= 4;
      return `<p class="su-lead">These are already set to what suits most people. Switch one and watch the picture${slot()?.state === 'locked' ? '' : ' (once you have one)'}.</p>
      ${suSwitch('diversity', 'Diversity', 'Combines both of the adapter\'s antennas into one stronger picture. Leave it on if two antennas are fitted.<div class="su-ab" id="su-ab"></div>')}
      ${suSwitch('sharp_osd', 'Sharp OSD', 'Crisper on-screen text on analog video. Switch it off if text looks odd while flying.')}
      ${suSwitch('two_core', 'Slower computer', `Shares the work over more processor cores, for an Intel N100, a Celeron or an older laptop. ${slow ? '<b class="ok-t">Suggested for this computer.</b>' : 'Most computers don\'t need it.'}`)}`;
    },
    update() {
      const s = slot(), h = s && s.system !== 'hdzero' && s.state === 'locked' ? 'Antenna B now: ' + abInfo(s) : '';
      const b = $('#su-ab', el);
      if (b.dataset.h !== h) b.dataset.h = h, b.innerHTML = h;
    },
  }, {
    t: 'Use', h: 'What will you use it for?',
    html: () => {
      const c = (k, t, d) => `<button class="su-use" data-use="${k}" aria-pressed="false"><b>${t}</b><span>${d}</span></button>`;
      return `<p class="su-lead">Choose as many as you like. You'll only see what each one needs.</p>
      <div class="su-uses">${c('watch', 'Watching', 'Feeds on this screen')}${c('obs', 'OBS', 'Streaming or recording with OBS')}${c('ts', 'FPV Trackside', 'Send the feeds to Trackside')}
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
        const box = (t, h) => `<div class="su-panel"><h3>${t}</h3>${h}</div>`;
        let h = '';
        if (SU.use.has('watch')) h += box('Watching', `<ul>
          <li>The <b>Live</b> page shows every feed. Click one to see it alone, and press F11 for full screen.</li>
          <li><b>+ Watch a channel</b> there adds another feed, one per adapter.</li>
          ${S.state.lowlat?.supported ? '<li><b>Low latency</b> opens one feed in its own window with the least delay, for flying.</li>' : ''}
          <li><b>Record</b> saves the feeds as video files. The folder and quality are in Settings → Recording.</li></ul>`);
        if (SU.use.has('obs')) h += box('OBS', `<p>In OBS: Sources → + → <b>Browser</b>. Paste this address, with width 1280 and height 960:</p>
          ${suUrl(s?.url || `http://localhost:${S.state.port}/pilot/${n}`)}
          <p>The <b>OBS</b> page has the address of every other feed and source.</p>`);
        if (SU.use.has('ts')) h += box('FPV Trackside', ts && !ts.supported ? '<p>Not available on this computer yet.</p>'
          : suSwitch('ts_on', 'Send the feeds to FPV Trackside', `Then in Trackside: <b>Video Setup → Add → RTMP Server</b>, once per ${feed}, keeping the port it suggests. Is Trackside on another computer? Put its address in Settings → OBS.`));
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
        try { S.settings = await post('/api/settings', {[k]: c.type === 'checkbox' ? c.checked : c.value}); } catch { toast('Could not change it'); }
        set();
      });
    }
  }

  el.innerHTML = `<div class="su"><div class="view-head"><h1>Set up ${app}</h1><div class="spacer"></div><button class="btn btn-ghost" id="su-close">Close setup</button></div>
    <nav class="steps su-steps" aria-label="Setup steps">${steps.map((x, i) => `<a class="step ${i + 1 === n ? 'now' : i + 1 < n ? 'done' : ''}" href="#/setup/${i + 1}"${i + 1 === n ? ' aria-current="step"' : ''}><i>${i + 1}</i>${x.t}</a>`).join('')}</nav>
    <div class="card"><div class="card-b"><h2>${step.h}</h2>
      ${step.vid ? `<div class="su-two"><div>${step.html()}</div><div>${vidHtml}</div></div>` : step.html()}</div>
      <div class="su-foot"><button class="btn" id="su-back"${n === 1 ? ' disabled' : ''}>Back</button><div class="spacer"></div><button class="btn btn-primary" id="su-next"></button></div></div>
    <p class="hint">You can open this again from Settings at any time.</p></div>`;
  bind(el);
  step.mount?.();
  const home = rx ? '#/live' : '#/dash';
  $('#su-close', el).onclick = () => { toast('Open it again from Settings'); setupDone(home); };
  $('#su-back', el).onclick = () => { location.hash = `#/setup/${n - 1}`; };
  $('#su-next', el).onclick = () => { if (last) setupDone(home); else location.hash = `#/setup/${n + 1}`; };
  const update = () => {
    if (!S.state) return;
    if (step.vid) vidShow();
    step.update?.();
    const good = !step.ok || step.ok(), b = $('#su-next', el), t = last ? 'Finish' : good ? 'Next' : 'Skip this step';
    if (b.textContent !== t) b.textContent = t;
    b.classList.toggle('btn-primary', good);
  };
  const off = onState(update);
  update();
  return {unmount() { alive = false; off(); offVideo?.close(); }};
};

views.log = el => {
  el.innerHTML = `<div class="view-head"><h1>Log</h1></div>
    <div class="card"><div class="card-h"><h3>CPU use</h3><span class="hint">% of one core, from the system's own count, every 2 s</span><div class="spacer"></div>
      <span class="mono muted" id="perf-sum"></span><button class="btn btn-sm" id="perf-copy">Copy</button></div><div id="perf"></div></div>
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
    go.textContent = r.running ? `Checking… ${Math.ceil(r.left)} s` : r.ran ? 'Run again' : 'Run check';
    if (!r.ran) { out.innerHTML = ''; return; }
    const pc = [r.cpu, r.power && (r.power === 'battery' ? '<b class="warn-t">on battery</b>' : 'on mains'),
      r.plan && `plan ${esc(r.plan)}`, r.mode && (r.mode === 'best power efficiency' ? `<b class="warn-t">mode ${esc(r.mode)}</b>` : `mode ${esc(r.mode)}`)]
      .filter(Boolean).map(s => s === r.cpu ? esc(s) : s).join(' · ');
    const rows = (r.adapters || []).map(a => {
      const who = esc(a.label || a.name || 'Adapter') + ` <span class="faint">${esc(a.id)} · ${isRx() ? "feed" : "pilot"} ${a.slot} · USB ${a.usb3 ? 3 : 2}</span>`;
      let res;
      if (a.gone) res = '<span class="faint">released during the check</span>';
      else if (a.pct < 0) res = `<span class="faint">${a.gapped ? 'timing only (gapped): no sample count' : 'not streaming'}</span>`;
      else {
        const good = a.pct >= 99.5 && a.restarts === 0;
        res = `<b class="${good ? 'ok-t' : 'warn-t'}">${a.pct.toFixed(1)}%</b> of samples · ${a.restarts} restarts · ${a.drops} banks dropped · ${a.unwedged} lockups freed`;
      }
      const ctl = a.controller ? `<div class="faint">${esc(a.controller)}</div>` : '';
      const warn = !a.usb3 ? '<div class="warn-t">USB 2 link: too slow for video. Use a blue USB 3 port, a USB 3 cable or a powered USB 3 hub.</div>' : '';
      return `<div>${who}<div>${res}</div>${ctl}${warn}</div>`;
    }).join('') || '<div class="faint">No adapter was open when the check started. Give each adapter a channel first, then run it again.</div>';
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
    try { await navigator.clipboard.writeText(report); toast('USB check report copied'); } catch { prompt('Copy this:', report); }
  };
  poll().then(r => { if (r.running) watch(); }).catch(() => {});
}
