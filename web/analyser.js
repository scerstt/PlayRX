// The Analyser page: what else is on the air around an adapter, what it does to the video, and what to change.
// The radio side (src/radio/analyse.cpp) sweeps and names what it hears; read() here turns that into advice.
import {$, $$, esc, get, post, toast, ask, fit, cssVar, every} from './arx.js';
import {t, formatList, i18n} from './i18n.js';

const BANDS = {
  fpv: {name: t("analyser.band.fpv"), lo: 5635, hi: 5965, grid: 'g5', tick: 20},
  '5g': {name: t("analyser.band.5g"), lo: 5150, hi: 5990, grid: 'g5', tick: 50},
  '2g': {name: t("analyser.band.2g"), lo: 2400, hi: 2484, grid: 'g24', tick: 10},
};
const inFpv = s => s.hi > 5640 && s.lo < 5960;
const quantile = (a, q) => { const b = a.filter(v => v != null).sort((x, y) => x - y); return b.length ? b[Math.min(b.length - 1, Math.floor(q * b.length))] : null; };
const list = a => (a.length < 2 ? a.join('') : formatList(a));
const listOr = a => (a.length < 2 ? a.join('') : new Intl.ListFormat(i18n.language, {style: 'narrow', type: 'disjunction'}).format(a));
const lower = s => (i18n.language.startsWith('en') ? s[0].toLowerCase() + s.slice(1) : s);
const VIDEO = ['analog', 'hdzero'];

// Pure: what was heard -> what it is, how each channel fares and what to do.
// j: /api/analyser; feeds: [{name, channel, mhz}] in use; channels: [{name, mhz}]; o: {slot: 'feed' | 'pilot', low: the
// quietest noise this adapter has had, gate: antenna 2 may be a gate antenna}
export function read(j, feeds, channels, o = {}) {
  const word = t(o.slot === 'pilot' ? "analyser.word.pilot" : "analyser.word.feed");
  const g5 = j.g5, vid = g5 ? quantile(g5.med.slice(Math.round((5640 - g5.lo) / g5.cell), Math.round((5960 - g5.lo) / g5.cell)), .15) : null,
    noise5 = vid ?? (g5 ? quantile(g5.med, .15) : null),  // of the video band: an adapter's own noise differs by 10 dB from one end of 5 GHz to the other
    noise24 = j.g24 ? quantile(j.g24.med, .15) : null;
  const near = mhz => channels.filter(c => 'RFABEL'.includes(c.name[0]) && Math.abs(c.mhz - mhz) <= 6)
    .sort((a, b) => Math.abs(a.mhz - mhz) - (a.name[0] === 'R') - Math.abs(b.mhz - mhz) + (b.name[0] === 'R'))[0];  // (Raceband when it is as good as level)
  const src = (j.sources || []).filter(s => s.kind !== 'steady' || s.db >= 8).map(  // (less is the adapter's own ripple)
    s => {
    const own = s.mhz > 5000 && [...VIDEO, 'steady', 'tone'].includes(s.kind) ? feeds.find(f => Math.abs(f.mhz - s.mhz) < 7) : null;
    return {...s, own};
  });

  // ---- the list: neighbouring Wi-Fi channels of about the same strength are one network using a wide channel
  const found = [];
  const wifi = src.filter(s => s.kind === 'wifi').sort((a, b) => a.mhz - b.mhz);
  for (const s of wifi) {
    const p = found[found.length - 1];
    if (p && s.mhz > 3000 && s.ch - p.chs[p.chs.length - 1] === 4 && Math.abs(p.db - s.db) < 9) {
      p.chs.push(s.ch), p.hi = s.hi, p.mhz = (p.lo + p.hi) / 2, p.duty = Math.max(p.duty, s.duty), p.db = Math.max(p.db, s.db);
    } else found.push({...s, chs: [s.ch]});
  }
  for (const s of found) {
    const nearWord = s.mhz < 3000 && s.detail !== 'ofdm' ? t("analyser.wifi.near") : '';  // (2.4 GHz channels overlap: only a confirmed one is sure)
    const multi = s.chs.length > 1;
    s.name = multi ? t("analyser.wifi.channels", {near: nearWord, a: s.chs[0], b: s.chs[s.chs.length - 1]})
      : t("analyser.wifi.channel", {near: nearWord, ch: s.chs[0]});
    s.short = multi ? t("analyser.wifi.short_channels", {a: s.chs[0], b: s.chs[s.chs.length - 1]})
      : t("analyser.wifi.short_channel", {ch: s.chs[0]});
    s.what = s.duty < .01 ? t("analyser.wifi.what.light")
      : s.duty < .15 ? t("analyser.wifi.what.lighter") : t("analyser.wifi.what.busy");
  }
  for (const s of src) {
    if (s.kind === 'wifi') continue;
    const ch = near(s.mhz);
    const at = ch ? t("analyser.kind.on_channel", {channel: ch.name}) : '';
    const info = {
      analog: [t("analyser.kind.analog.name", {at}), t("analyser.kind.analog.short", {channel: ch?.name || ''}), s.own ? t("analyser.kind.own", {name: s.own.name, channel: s.own.channel}) : t("analyser.kind.analog.what")],
      hdzero: [t("analyser.kind.hdzero.name", {at}), t("analyser.kind.hdzero.short", {channel: ch?.name || ''}), s.own ? t("analyser.kind.own", {name: s.own.name, channel: s.own.channel}) : t("analyser.kind.hdzero.what")],
      hopping: [t("analyser.kind.hopping.name"), t("analyser.kind.hopping.short"), t("analyser.kind.hopping.what")],
      beacons: [t("analyser.kind.beacons.name"), t("analyser.kind.beacons.short"), t("analyser.kind.beacons.what")],
      microwave: [t("analyser.kind.microwave.name"), t("analyser.kind.microwave.short"), t("analyser.kind.microwave.what")],
      steady: [t("analyser.kind.steady.name", {at}), t("analyser.kind.steady.short"), s.own ? t("analyser.kind.steady.own", {name: s.own.name, channel: s.own.channel}) : t("analyser.kind.steady.what")],
      bursts: [t("analyser.kind.bursts.name"), t("analyser.kind.bursts.short"), t("analyser.kind.bursts.what")],
      noise: [t("analyser.kind.noise.name"), t("analyser.kind.noise.short"), t("analyser.kind.noise.what")],
      tone: [t("analyser.kind.tone.name", {at}), t("analyser.kind.tone.short"), s.own ? t("analyser.kind.tone.own", {name: s.own.name}) : t("analyser.kind.tone.what")],
    }[s.kind];
    if (info) found.push({...s, name: info[0], short: info[1].trim(), what: info[2]});
  }
  // stretches where the noise itself is higher than in the rest of the band
  if (vid != null) {
    const W = Math.round(20 / g5.cell);
    // against the quietest stretch within 100 MHz: the adapter's own noise slopes by some 7 dB over the band
    const around = i => Math.min(...[-5, -4, -3, -2, -1, 0, 1, 2, 3, 4, 5].map(k => i + k * W).filter(a => a >= 0 && a + W <= g5.med.length).map(a => quantile(g5.med.slice(a, a + W), .3) ?? 999));
    for (let i = Math.round((5640 - g5.lo) / g5.cell); i + W <= g5.med.length; i += W) {
      if (g5.lo + i * g5.cell >= 5960) break;
      const lo = g5.lo + i * g5.cell, hi = lo + 20, part = g5.med.slice(i, i + W);
      if (part.filter(v => v != null).length < W * .8) continue;
      const up = quantile(part, .3) - around(i);
      if (up < 7 || found.some(s => s.duty > .4 && s.kind !== 'rise' && s.lo < hi && s.hi > lo)
        || found.some(s => s.kind !== 'rise' && s.db > up + 6 && s.lo - 22 < hi && s.hi + 22 > lo)) continue;  // (a strong signal's own skirts)
      const p = found.find(s => s.kind === 'rise' && s.hi === lo);
      if (p) p.hi = hi, p.db = Math.max(p.db, up), p.mhz = (p.lo + p.hi) / 2;
      else found.push({kind: 'rise', mhz: lo + 10, lo, hi, db: up, duty: 1, name: t("analyser.kind.rise.name"), short: t("analyser.kind.rise.short"), what: t("analyser.kind.rise.what")});
    }
  }

  // ---- each video channel
  const rate = c => {
    const mine = feeds.find(f => Math.abs(f.mhz - c.mhz) < 3);
    const hits = found.filter(s => s.mhz > 3000 && !(s.own && (!mine || s.own === mine)) && (s.kind === 'tone' ? Math.abs(s.mhz - c.mhz) < 9 : VIDEO.includes(s.kind) ? Math.abs(s.mhz - c.mhz) < 18 : s.lo + 2 < c.mhz + 8 && s.hi - 2 > c.mhz - 8));
    const video = hits.filter(s => VIDEO.includes(s.kind));
    const bad = hits.filter(s => !VIDEO.includes(s.kind) && s.kind !== 'tone' && (s.duty >= .02 && s.db >= 12));
    const near2 = found.filter(s => s.own && Math.abs(s.mhz - c.mhz) < 18 && s.own !== mine);
    const seen = g5 && g5.med[Math.floor((c.mhz - g5.lo) / g5.cell)] != null;
    return {...c, mine, hits, state: !seen ? 'unknown' : video.length ? 'taken' : bad.length ? 'busy' : hits.length ? 'some' : near2.length && !mine ? 'near' : 'clear'};
  };
  const chans = channels.filter(c => 'RF'.includes(c.name[0])).map(rate);
  const free = chans.filter(c => c.state === 'clear' && !c.mine);
  // the ones to suggest: Raceband first, the furthest from everything heard
  const room = c => Math.min(999, ...found.filter(s => s.mhz > 3000).map(s => Math.max(s.lo - c.mhz, c.mhz - s.hi)), ...feeds.map(f => Math.abs(f.mhz - c.mhz)));
  const best = [...free].sort((a, b) => (b.name[0] === 'R') - (a.name[0] === 'R') || room(b) - room(a)).slice(0, 3);
  const bestTxt = best.length ? list(best.map(c => c.name)) : '';

  // ---- what to do, the most useful first
  const todo = [];
  const add = (sev, title, text) => todo.push({sev, title, text});
  if (j.overload_mhz) add('bad', t("analyser.todo.overload.title"), t("analyser.todo.overload.text", {mhz: Math.round(j.overload_mhz)}));
  const clash = feeds.map(f => ({f, r: rate({name: f.channel, mhz: f.mhz})})).filter(x => ['busy', 'some', 'taken'].includes(x.r.state));
  for (const {f, r} of clash) {
    const h = r.hits.slice().sort((a, b) => b.duty * 40 + b.db - a.duty * 40 - a.db)[0];
    const what = h.kind === 'wifi' ? h.short : lower(h.name);
    const suffix = h.kind === 'wifi' ? t("analyser.todo.clash.suffix_wifi")
      : h.kind === 'rise' || h.kind === 'noise' ? t("analyser.todo.clash.suffix_noise") : t("analyser.todo.clash.suffix_plain");
    const change = bestTxt
      ? t(best.length > 1 ? "analyser.todo.clash.change_many" : "analyser.todo.clash.change_one", {channels: listOr(best.map(c => c.name))})
      : t("analyser.todo.clash.no_other");
    add(r.state === 'some' ? 'warn' : 'bad', t("analyser.todo.clash.title", {name: f.name, channel: f.channel, what}), change + suffix);
  }
  const w58 = found.filter(s => s.kind === 'wifi' && s.mhz > 3000 && inFpv(s));
  if (w58.length) {
    const strong = Math.max(...w58.map(s => s.db)) > 35;
    const chs = list(w58.map(s => s.chs.length > 1 ? t("analyser.wifi.channels_label", {a: s.chs[0], b: s.chs[s.chs.length - 1]})
      : t("analyser.wifi.channel_label", {ch: s.chs[0]})));
    add(w58.some(s => s.duty >= .02 && s.db >= 12) ? 'warn' : 'info', t("analyser.todo.wifi_band.title", {channels: chs}),
      t("analyser.todo.wifi_band.text", {strong: strong ? t("analyser.todo.wifi_band.strong") : t("analyser.todo.wifi_band.neighbour")}));
  }
  const rise = found.filter(s => (s.kind === 'rise' || s.kind === 'noise') && s.mhz > 3000 && inFpv(s));
  if (rise.length) add('warn', t("analyser.todo.rise.title", {ranges: list(rise.map(s => `${Math.round(s.lo)}–${Math.round(s.hi)} MHz`))}), t("analyser.todo.rise.text"));
  const up = noise5 != null && o.low != null ? noise5 - o.low : 0;
  if (up > 5) add('warn', t("analyser.todo.noisier.title", {db: Math.round(up)}), t("analyser.todo.noisier.text"));
  const others = found.filter(s => VIDEO.includes(s.kind) && !s.own && s.mhz > 3000);
  if (others.length) add('warn', t(others.length > 1 ? "analyser.todo.others.many" : "analyser.todo.others.one", {
    count: others.length,
    channels: list(others.map(s => near(s.mhz)?.name || `${Math.round(s.mhz)} MHz`)),
  }), t("analyser.todo.others.text"));
  const odd = found.filter(s => ['steady', 'bursts', 'tone'].includes(s.kind) && !s.own && s.mhz > 3000 && inFpv(s));
  if (odd.length) add('info', t("analyser.todo.odd.title", {freqs: list(odd.map(s => `${Math.round(s.mhz)} MHz`))}), t("analyser.todo.odd.text"));
  // the two antennas: compare what both hear well
  const both = found.filter(s => s.db_b > -90 && s.mhz > 3000 && Math.max(s.db, s.db_b) > 18);
  const diff = both.length ? quantile(both.map(s => s.db - s.db_b), .5) : 0;
  if (Math.abs(diff) > 12) add('info', t("analyser.todo.antenna.title", {a: diff > 0 ? 2 : 1, b: diff > 0 ? 1 : 2, db: Math.round(Math.abs(diff))}),
    t("analyser.todo.antenna.text") + (o.gate ? t("analyser.todo.antenna.gate") : ''));
  const mw = found.find(s => s.kind === 'microwave');
  const bt = found.find(s => s.kind === 'hopping');
  if (mw) add('info', t("analyser.todo.microwave.title"), t("analyser.todo.microwave.text"));
  if (bt || found.some(s => s.kind === 'wifi' && s.mhz < 3000)) {
    add('info', t(bt ? "analyser.todo.24ghz.bt" : "analyser.todo.24ghz.wifi"), t("analyser.todo.24ghz.text"));
  }
  todo.sort((a, b) => ['bad', 'warn', 'info'].indexOf(a.sev) - ['bad', 'warn', 'info'].indexOf(b.sev));
  const verdict = todo.some(x => x.sev === 'bad') ? 'bad' : todo.some(x => x.sev === 'warn') ? 'warn' : 'good';
  const head = t(verdict === 'bad' ? "analyser.head.bad" : verdict === 'warn' ? "analyser.head.warn" : "analyser.head.good");
  const seen = chans.filter(c => c.state !== 'unknown').length;
  const sum = !seen ? '' : bestTxt ? t("analyser.sum.best", {word, channels: bestTxt}) : t("analyser.sum.none");
  found.sort((a, b) => (b.mhz > 3000 && inFpv(b)) - (a.mhz > 3000 && inFpv(a)) || (b.mhz > 3000) - (a.mhz > 3000) || a.mhz - b.mhz);
  return {found, chans, best, todo, verdict, head, sum, noise5, noise24};
}

const store = (k, v) => { try { if (v === undefined) return JSON.parse(localStorage.getItem('arx.an.' + k) || 'null'); localStorage.setItem('arx.an.' + k, JSON.stringify(v)); } catch { return null; } };
const CH = {
  clear: [t("analyser.ch.clear"), 'pill-good'], some: [t("analyser.ch.some"), 'pill-warn'],
  busy: [t("analyser.ch.busy"), 'pill-bad'], taken: [t("analyser.ch.taken"), 'pill-bad'],
  near: [t("analyser.ch.near"), 'pill-warn'], unknown: ['–', 'plain'],
};
const often = s => (s.duty >= .9 ? t("analyser.often.all") : s.duty < .01 ? t("analyser.often.under_1") : t("analyser.often.pct", {pct: Math.round(s.duty * 100)}));
const colour = v => {
  const st = [[17, 17, 19], [20, 60, 120], [0, 160, 190], [245, 179, 1], [255, 255, 255]];
  const x = Math.max(0, Math.min(.999, v)) * (st.length - 1), i = Math.floor(x), f = x - i;
  return st[i].map((q, k) => Math.round(q + (st[i + 1][k] - q) * f));
};
const ERROR_TEXT = {
  'This adapter is not running. Check it on the Adapters & scan page.': 'analyser.error.not_running',
  'This adapter is still starting. Try again in a few seconds.': 'analyser.error.starting',
  'This adapter is on USB 2, which is too slow for this. Use a USB 3 port.': 'analyser.error.usb2',
};
const NOTE_TEXT = {'the adapter was unplugged': 'analyser.note.unplugged'};
const localizeError = message => (ERROR_TEXT[message] ? t(ERROR_TEXT[message]) : message);
const localizeNote = message => (NOTE_TEXT[message] ? t(NOTE_TEXT[message]) : message);

// app: {S, onState, usedSlots, isRx, adapterName}
export function view(el, app) {
  const {S, onState, usedSlots, isRx, adapterName} = app;
  const wordRaw = isRx() ? 'feed' : 'pilot', word = t(isRx() ? "analyser.word.feed" : "analyser.word.pilot");
  const localizeSlotName = name => {
    const m = /^Pilot (\d+)$/.exec(name || '');
    return m ? t(S.state?.edition === 'rx' ? "app.adapters.feed_n" : "app.adapters.pilot_n", {n: m[1]}) : name;
  };
  let alive = true, j = {}, r = null, band = 'fpv', hold = [], wfAt = -1, adSig = '', pick = store('adapter') || '', busy = false, note = '';
  el.innerHTML = `
    <div class="view-head"><h1>${t("analyser.title")}</h1><span class="sub an-subt">${t("analyser.subtitle")}</span><div class="spacer"></div>
      <select class="select an-ad" id="an-ad" title="${t("analyser.adapter_title")}"></select>
      <button class="btn" id="an-stop">${t("analyser.stop")}</button><button class="btn btn-primary" id="an-go">${t("analyser.check")}</button></div>
    <div class="card an-sum" id="an-sum"></div>
    <div class="card"><div class="card-h"><div class="seg" id="an-band">${Object.entries(BANDS).map(([k, b]) => `<button data-b="${k}">${b.name}</button>`).join('')}</div>
      <div class="spacer"></div><span class="faint an-read" id="an-read"></span>
      <div class="legend"><span><i style="background:var(--series-b)"></i>${t("analyser.average")}</span><span><i style="background:var(--series-a)"></i>${t("analyser.peak")}</span></div></div>
      <div class="card-b stack"><canvas class="graph" id="an-sp" style="height:260px"></canvas><canvas class="graph" id="an-wf" style="height:110px;image-rendering:pixelated"></canvas>
        <div class="hint">${t("analyser.graph_hint")}</div></div></div>
    <div class="grid-2 an-grid"><div>
      <div class="card"><div class="card-h"><h3>${t("analyser.what_to_do")}</h3></div><div class="card-b" id="an-todo"></div></div>
      <div class="card"><div class="card-h"><h3>${t("analyser.what_it_hears")}</h3></div><div class="card-b flush"><table class="table an-src"><thead><tr><th>${t("analyser.source")}</th><th class="r">MHz</th><th class="r">${t("analyser.strength")}</th><th class="r">${t("analyser.on_air")}</th></tr></thead><tbody id="an-src"></tbody></table></div></div>
      </div><div class="card"><div class="card-h"><h3>${t("analyser.video_channels")}</h3></div><div class="card-b flush" id="an-ch"></div></div></div>
    <div class="card"><div class="card-h"><h3>${t("analyser.compare_spots")}</h3><span class="faint">${t("analyser.compare_spots_hint")}</span><div class="spacer"></div><button class="btn btn-sm" id="an-clear">${t("analyser.clear_list")}</button><button class="btn btn-sm" id="an-save">${t("analyser.save_spot")}</button></div>
      <div class="card-b flush"><table class="table"><thead><tr><th>${t("analyser.spot")}</th><th>${t("analyser.adapter")}</th><th class="r">${t("analyser.clear_channels")}</th><th class="r">${t("analyser.noise")}</th><th class="r">${t("analyser.your_quad")}</th><th></th></tr></thead><tbody id="an-spots"></tbody></table></div></div>`;
  const feeds = () => usedSlots().filter(s => !s.video).map(s => ({name: s.name, channel: s.channel, mhz: s.mhz}));
  const lows = () => store('low') || {};

  function render() {
    const on = !!j.running, ads = S.state?.adapters || [];
    // the adapter list: spares first, a feed's own says so
    const slotOf = id => usedSlots().find(s => s.adapter === id);
    const sig = JSON.stringify([ads.map(a => [a.id, a.label, a.user]), on, j.adapter]);
    const sel = $('#an-ad', el);
    if (sig !== adSig && document.activeElement !== sel) {
      adSig = sig;
      const order = [...ads].sort((a, b) => !!slotOf(a.id) - !!slotOf(b.id));
      if (!ads.some(a => a.id === pick)) pick = order[0]?.id || '';
      sel.innerHTML = order.map(a => `<option value="${esc(a.id)}">${esc(adapterName(a.id))} · ${slotOf(a.id) ? esc(localizeSlotName(slotOf(a.id).name)) : t("analyser.spare")}</option>`).join('') || `<option value="">${t("analyser.no_adapter_found")}</option>`;
      sel.value = on ? j.adapter : pick;
    }
    sel.disabled = on || !ads.length;
    $('#an-go', el).disabled = busy || !ads.length || j.checking;
    $('#an-go', el).textContent = j.checking ? t("analyser.checking", {pct: Math.round(100 * j.done / Math.max(1, j.total))})
      : j.checked ? t("analyser.check_again") : t("analyser.check");
    $('#an-stop', el).disabled = !on;
    $$('#an-band button', el).forEach(b => b.classList.toggle('on', b.dataset.b === band));
    const has = r && r.noise5 != null || r && r.noise24 != null;
    const done = has && !j.checking;
    const s = $('#an-sum', el);
    const paused = on && j.slot ? usedSlots().find(x => x.slot === j.slot) : null;
    const pause = paused ? ` <span class="faint">${esc(t("analyser.paused", {name: localizeSlotName(paused.name)}))}</span>` : '';
    s.innerHTML = j.checking ? `<div class="an-bar"><i style="width:${100 * j.done / Math.max(1, j.total)}%"></i></div><b>${t("analyser.listening")}</b><p>${t("analyser.listening_hint")}${pause}</p>`
      : done ? `<b class="an-${r.verdict}">${esc(r.head)}</b><p>${esc(j.checked ? r.sum : t("analyser.partial"))}${pause}</p>`
      : `<b>${t("analyser.intro_title")}</b><p>${t("analyser.intro_text", {word})}</p>`;
    if (j.note || note) s.innerHTML += `<p class="an-warn">${esc(note || t("analyser.stopped", {note: localizeNote(j.note)}))}</p>`;
    $('#an-todo', el).innerHTML = !has || j.checking ? `<div class="empty">${j.checking ? t("analyser.still_listening") : t("analyser.nothing_yet")}</div>`
      : r.todo.length ? r.todo.map(item => `<div class="an-do ${item.sev}"><i></i><div><b>${esc(item.title)}</b><p>${esc(item.text)}</p></div></div>`).join('')
      : `<div class="an-do good"><i></i><div><b>${t("analyser.nothing_to_change")}</b><p>${t("analyser.no_interference")}</p></div></div>`;
    $('#an-src', el).innerHTML = r?.found.length ? r.found.map(f => `<tr><td><b>${esc(f.name)}</b><div class="faint">${esc(f.what)}</div></td><td class="r">${f.kind === 'wifi' || f.hi - f.lo > 21 ? `${Math.round(f.lo)}–${Math.round(f.hi)}` : Math.round(f.mhz)}</td><td class="r">${Math.round(f.db)} dB</td><td class="r">${often(f)}</td></tr>`).join('')
      : `<tr><td colspan="4"><div class="empty">${j.checking ? t("analyser.still_listening") : has ? t("analyser.only_noise") : t("analyser.nothing_yet")}</div></td></tr>`;
    const row = c => `<div class="an-c${c.mine ? ' mine' : ''}" title="${esc(c.hits.map(h => h.name).join(', ') || (c.mine ? c.mine.name : ''))}"><b>${esc(c.name)}</b><span class="faint">${c.mhz}</span><span class="pill plain ${CH[c.state][1]}">${CH[c.state][0]}</span></div>`;
    const cs = r?.chans || [];
    $('#an-ch', el).innerHTML = cs.length ? `<div class="an-chs"><div>${cs.filter(c => c.name[0] === 'R').map(row).join('')}</div><div>${cs.filter(c => c.name[0] === 'F').map(row).join('')}</div></div>` : `<div class="empty">${t("analyser.nothing_yet")}</div>`;
    spots();
    $('#an-save', el).disabled = !j.checked || j.checking;
    $('#an-save', el).title = j.checked ? '' : t("analyser.check_first");
  }

  function spots() {
    const l = store('spots') || [];
    const low = Math.min(...l.map(s => s.noise));
    // with the quad heard at every spot: where it stands highest over the noise; else the most clear channels, then the quietest
    const quad = l.length > 1 && l.every(s => s.quad != null);
    const top = l.length > 1 ? [...l].sort((a, b) => (quad ? b.quad - a.quad : 0) || b.clear - a.clear || a.noise - b.noise)[0] : null;
    const h = l.map((s, i) => `<tr><td><input class="input inline" data-i="${i}" value="${esc(s.name)}" maxlength="40">${s === top ? `<span class="pill pill-good plain">${t("analyser.best_so_far")}</span>` : ''}</td><td>${esc(s.adapter)}</td><td class="r">${t("analyser.clear_of", {clear: s.clear, of: s.of})}</td>
      <td class="r">${s.noise - low < .5 ? t("analyser.quietest") : `+${Math.round(s.noise - low)} dB`}</td><td class="r">${s.quad == null ? '–' : Math.round(s.quad) + ' dB'}</td><td class="r"><button class="btn btn-sm btn-ghost" data-del="${i}">${t("analyser.remove")}</button></td></tr>`).join('')
      || `<tr><td colspan="6"><div class="empty">${t("analyser.spots_hint")}</div></td></tr>`;
    const b = $('#an-spots', el);
    if (b.dataset.h !== h && !b.contains(document.activeElement)) b.dataset.h = h, b.innerHTML = h;
    $('#an-clear', el).disabled = !l.length;
  }

  function draw(fresh) {
    const B = BANDS[band], c = $('#an-sp', el), d = fit(c), g = c.getContext('2d'), w = c.width, h = c.height, G = j[B.grid];
    g.clearRect(0, 0, w, h);
    const top = 30 * d, bot = h - 34 * d, X = m => (m - B.lo) / (B.hi - B.lo) * w, Y = v => bot - Math.max(0, Math.min(60, v)) / 60 * (bot - top);
    g.font = `${11 * d}px ${cssVar('--font')}`;
    const text = (str, x, y, col) => { const tw = g.measureText(str).width; g.fillStyle = col; g.fillText(str, Math.max(3 * d, Math.min(w - tw - 3 * d, x - tw / 2)), y); return tw; };
    g.strokeStyle = '#26262a';
    for (let v = 0; v <= 60; v += 20) { g.beginPath(); g.moveTo(0, Y(v)); g.lineTo(w, Y(v)); g.stroke(); if (v) { g.fillStyle = cssVar('--text-3'); g.fillText(`${v} dB`, 4 * d, Y(v) - 3 * d); } }
    // MHz along the bottom: fewer when it is narrow
    const every = [1, 2, 4].find(k => (B.hi - B.lo) / (B.tick * k) * 48 * d < w) || 4;
    for (let m = Math.ceil(B.lo / B.tick) * B.tick; m <= B.hi; m += B.tick * every) text(String(m), X(m), h - 5 * d, cssVar('--text-3'));
    const mine = feeds();
    const marks = band === '2g' ? [1, 6, 11, 13].map(n => ({name: 'Wi-Fi ' + n, mhz: 2407 + 5 * n})) : S.channels.filter(k => k.name[0] === 'R');
    if (band !== '5g' || w > 700 * d) for (const m of marks) text(m.name, X(m.mhz), h - 20 * d, mine.some(f => Math.abs(f.mhz - m.mhz) < 3) ? cssVar('--accent') : cssVar('--text-2'));
    const ref = r && (band === '2g' ? r.noise24 : r.noise5);
    if (!G || ref == null) { text(j.checking ? t("analyser.still_listening") : t("analyser.press_check"), w / 2, h / 2, cssVar('--text-3')); return; }
    // what is what: a band behind the curve, its name on top (two rows, so neighbours do not run together)
    const ends = [-1e9, -1e9];
    for (const s of [...r.found].sort((a, b) => a.mhz - b.mhz)) {
      if (s.hi < B.lo || s.lo > B.hi) continue;
      const col = s.own ? '74,222,128' : s.kind === 'wifi' ? '57,135,229' : VIDEO.includes(s.kind) ? '248,113,113' : '161,161,170';
      const a = X(Math.max(B.lo, s.lo)), z = X(Math.min(B.hi, s.hi));
      g.fillStyle = `rgba(${col},.14)`; g.fillRect(a, top, Math.max(2 * d, z - a), bot - top);
      const mid = (a + z) / 2, tw = g.measureText(s.short).width, k = mid - tw / 2 > ends[0] ? 0 : mid - tw / 2 > ends[1] ? 1 : -1;
      if (k >= 0) { text(s.short, mid, (12 + 13 * k) * d, `rgb(${col})`); ends[k] = Math.max(mid, tw / 2) + tw / 2 + 8 * d; }
    }
    const i0 = Math.max(0, Math.floor((B.lo - G.lo) / G.cell)), i1 = Math.min(G.mean.length, Math.ceil((B.hi - G.lo) / G.cell));
    const line = (arr, col, fill) => {
      let up = false;
      g.beginPath();
      for (let i = i0; i < i1; i++) {
        if (arr[i] == null) { up = false; continue; }
        const x = X(G.lo + (i + .5) * G.cell), y = Y(arr[i] - ref);
        if (up) g.lineTo(x, y); else g.moveTo(x, y);
        up = true;
      }
      g.strokeStyle = col; g.lineWidth = d * (fill ? 1.5 : 1); g.stroke(); g.lineWidth = d;
    };
    if (hold.length !== G.peak.length) hold = [...G.peak];
    else if (fresh) hold = G.peak.map((v, i) => (v == null ? null : Math.max(v, (hold[i] ?? -200) - 1)));
    line(hold, cssVar('--series-a')); line(G.mean, cssVar('--series-b'), true);
    if (j.running && !j.checking && j.mhz > B.lo && j.mhz < B.hi) { g.fillStyle = cssVar('--accent'); g.fillRect(X(j.mhz) - 8 * d, bot + 1 * d, 16 * d, 2 * d); }
    if (!fresh) return;
    const wf = $('#an-wf', el), n = i1 - i0, wg = wf.getContext('2d');
    if (wf.width !== n || wf.dataset.b !== band) { wf.width = n; wf.height = 110; wf.dataset.b = band; }
    wg.drawImage(wf, 0, 0, n, 109, 0, 1, n, 109);
    const px = wg.createImageData(n, 1);
    for (let i = 0; i < n; i++) px.data.set([...colour(G.peak[i0 + i] == null ? 0 : (G.peak[i0 + i] - ref - 4) / 45), 255], i * 4);
    wg.putImageData(px, 0, 0);
  }

  function take(x) {
    const had = j;
    const full = 'sources' in x;
    j = full ? x : {...had, ...x};
    if (!j.running) j.checking = false;  // stopped half-way: a new check can start
    if (full) {
      const id = j.adapter || pick;
      r = read(j, feeds(), S.channels, {slot: wordRaw, low: lows()[id], gate: !isRx()});
      if (j.running && had.checking && !j.checking && j.checked && r.noise5 != null) {  // the check is done: remember this adapter's quietest
        const l = lows();
        if (l[id] == null || r.noise5 < l[id]) l[id] = r.noise5, store('low', l);
      }
    }
    render();
    draw(full && j.seq !== wfAt && !!j.running);
    if (full) wfAt = j.seq;
  }
  async function send(body) {
    busy = true; note = '';
    try { take(await post('/api/analyser', body)); } catch (e) { note = localizeError(e.body?.error) || t("analyser.no_answer"); }
    busy = false;
    render();
  }
  $('#an-go', el).onclick = async () => {
    const s = usedSlots().find(x => x.adapter === pick);
    if (!j.running && s && s.state === 'locked' && !await ask({
      title: t("analyser.pause.title", {name: localizeSlotName(s.name)}),
      text: t("analyser.pause.text", {name: esc(localizeSlotName(s.name))}),
      ok: t("analyser.pause.ok"),
    })) return;
    hold = [];
    send({do: 'start', adapter: pick, band: 'check'});
  };
  $('#an-stop', el).onclick = () => send({do: 'stop'});
  $('#an-ad', el).onchange = e => { pick = e.target.value; store('adapter', pick); e.target.blur(); };
  $('#an-band', el).onclick = e => {
    const b = e.target.closest('[data-b]');
    if (!b) return;
    band = b.dataset.b;
    if (j.running && !j.checking) send({do: 'band', band});
    render(); draw(false);
  };
  $('#an-sp', el).onmousemove = e => {
    const B = BANDS[band], b = e.target.getBoundingClientRect(), m = B.lo + (e.clientX - b.left) / b.width * (B.hi - B.lo), G = j[B.grid];
    const v = G?.mean[Math.floor((m - G.lo) / G.cell)], ref = band === '2g' ? r?.noise24 : r?.noise5;
    $('#an-read', el).textContent = `${Math.round(m)} MHz` + (v != null ? ` · ${Math.max(0, Math.round(v - ref))} dB` : '');
  };
  $('#an-sp', el).onmouseleave = () => { $('#an-read', el).textContent = ''; };
  $('#an-save', el).onclick = () => {
    const l = store('spots') || [], quads = r.found.filter(s => s.own && VIDEO.includes(s.kind)).map(s => Math.max(s.db, s.db_b));
    let n = l.length + 1;
    let name = t("analyser.spot_name", {n});
    while (l.some(s => s.name === name)) name = t("analyser.spot_name", {n: ++n});
    l.push({name, adapter: adapterName(j.adapter || pick), clear: r.chans.filter(c => c.state === 'clear' || (c.mine && c.state === 'near')).length, of: r.chans.length, noise: r.noise5, quad: quads.length ? Math.max(...quads) : null});
    store('spots', l.slice(-20));
    spots();
    toast(t("analyser.spot_saved"));
  };
  $('#an-clear', el).onclick = async () => {
    if (await ask({title: t("analyser.clear.title"), ok: t("analyser.clear.ok")})) store('spots', []), spots();
  };
  $('#an-spots', el).addEventListener('change', e => { const l = store('spots') || [], s = l[e.target.dataset.i]; if (s) s.name = e.target.value.trim() || s.name, store('spots', l); });
  $('#an-spots', el).addEventListener('keydown', e => { if (e.key === 'Enter') e.target.blur(); });
  $('#an-spots', el).addEventListener('focusout', () => setTimeout(() => alive && spots()));
  $('#an-spots', el).addEventListener('click', e => { const i = e.target.dataset.del; if (i === undefined) return; const l = store('spots') || []; l.splice(i, 1); store('spots', l); e.target.blur(); spots(); });
  const size = () => draw(false);
  addEventListener('resize', size);
  const off = onState(() => { render(); });
  const stop = every(400, async () => take(await get('/api/analyser?since=' + (j.seq || 0))), () => alive);
  render(); draw(false);
  return {unmount() { alive = false; off(); stop(); removeEventListener('resize', size); if (j.running) post('/api/analyser', {do: 'stop'}).catch(() => {}); }};
}
