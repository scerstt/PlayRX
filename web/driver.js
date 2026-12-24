// Adapter troubleshooting (Windows): the steps, and the box where the driver file goes, which fills in the commands.
// The steps are README.md's "Adapter stopped working after a Windows update": change both together.
import {$, $$, esc, toast} from './arx.js';
import {t} from './i18n.js';

export const SEE = "Get-CimInstance Win32_PnPSignedDriver | Where-Object DeviceID -match 'VID_0BDA&PID_B812|VID_2357&PID_(0115|0116|012D|0138)' | Format-List DeviceName, DriverProviderName, DriverVersion, InfName";
export const uses = inf => `Get-CimInstance Win32_PnPSignedDriver | Where-Object InfName -eq '${inf}' | Format-List DeviceName, DeviceID`;
export const remove = inf => `pnputil /delete-driver ${inf} /uninstall /force`;

// What was typed -> {inf: 'oem106.inf'} or {why: what is wrong with it} ('' = nothing typed yet).
// "106", "oem106", "OEM106.INF", "InfName : oem106.inf" are all fine. receivers: the files the receivers need.
// Only ever oem<number>.inf comes out, so nothing else can get into a command that runs as administrator.
export function readInf(text, receivers = []) {
  const value = String(text || '').trim().toLowerCase().replace(/^.*(infname|published name)\s*:\s*/, '').replace(/^["']|["']$/g, '').trim();
  if (!value) return {why: ''};
  const m = value.match(/^(?:oem)?(\d{1,5})(?:\.inf)?$/);
  if (m) {
    const inf = `oem${Number(m[1])}.inf`;
    if (receivers.includes(inf)) return {why: t("driver.read_inf.receiver_driver_found", {inf})};
    return {inf};
  }
  if (/rtl8812bu_winusb|802\.11ac_nic/.test(value)) return {why: t("driver.read_inf.receiver_driver")};
  if (/^oemn+(\.inf)?$/.test(value)) return {why: t("driver.read_inf.placeholder_nn")};
  if (/^[\w.-]+\.inf$/.test(value)) return {why: t("driver.read_inf.windows_copy", {name: value})};
  return {why: t("driver.read_inf.invalid")};
}

let S = {}, typed = null;  // typed: null = nothing changed by hand, the file the app found is used
// What the app found. Kept while the adapters are unplugged (step 4 asks for that): step 5 still needs it.
let kept = [], keptGood = [];
export function driverFiles(st = S.state) {
  const now = [...new Set((st?.driver_problems || []).map(p => p.inf.toLowerCase()).filter(f => /^oem\d+\.inf$/.test(f)))];
  if (st?.receiver_infs?.length) keptGood = st.receiver_infs;
  if (now.length || st?.adapters?.length) kept = now;
  return kept.filter(f => !keptGood.includes(f));
}
const found = () => driverFiles();
const good = () => (driverFiles(), keptGood);
const value = () => typed ?? found()[0] ?? '';
const app = () => esc(S.state?.product || t("driver.the_app"));

const copyRow = c => `<div class="drv-cmd"><code class="mono">${esc(c)}</code><button class="btn btn-sm" data-copy="${esc(c)}">${t("driver.copy")}</button></div>`;
const fillRow = k => `<div class="drv-cmd" data-fill="${k}"><code class="mono"></code><button class="btn btn-sm">${t("driver.copy")}</button></div>`;
const step = (n, title, body) => `<section class="drv-step"><h4><i>${n}</i>${title}</h4><div>${body}</div></section>`;
const list = (...a) => `<ol>${a.map(x => `<li>${x}</li>`).join('')}</ol>`;
// what they see -> what it means
const then = (...rows) => `<table class="table drv-then"><thead><tr><th>${t("driver.then.you_see")}</th><th>${t("driver.then.what_to_do")}</th></tr></thead><tbody>${rows.map(([a, b, bad]) => `<tr${bad ? ' class="bad"' : ''}><td>${a}</td><td>${b}</td></tr>`).join('')}</tbody></table>`;

export function driverSteps() {
  const f = found();
  return `
    <p>${t("driver.steps.intro", {wrong: `<b>${t("driver.steps.wrong_driver")}</b>`, usb2: `<b>${t("driver.steps.usb2_too_slow")}</b>`})}</p>
    <div class="row drv-tools"><button class="btn btn-sm" data-copy-steps>${t("driver.steps.copy_all_steps")}</button><span class="faint">${t("driver.steps.close_note", {app: app()})}</span></div>
    ${step(1, t("driver.steps.step1.title"), list(
      t("driver.steps.step1.item1", {start: `<b>${t("driver.steps.start")}</b>`}),
      t("driver.steps.step1.item2", {terminal: `<b>${t("driver.steps.terminal_admin")}</b>`, powershell: `<b>${t("driver.steps.windows_powershell_admin")}</b>`}),
      t("driver.steps.step1.item3", {yes: `<b>${t("driver.steps.yes")}</b>`})))}
    ${step(2, t("driver.steps.step2.title"), list(
      t("driver.steps.step2.item1"),
      t("driver.steps.step2.item2", {enter: `<b>${t("driver.steps.enter")}</b>`}) + copyRow(SEE),
      t("driver.steps.step2.item3", {field: `<b>DriverProviderName</b>`})) + then(
      [`<span class="mono">libwdi</span>`, t("driver.steps.step2.good")],
      [t("driver.steps.step2.other"), t("driver.steps.step2.wrong")],
      [t("driver.steps.step2.nothing"), t("driver.steps.step2.nothing_help")]))}
    ${step(3, t("driver.steps.step3.title"), `
      <p>${f.length ? t("driver.steps.step3.found", {app: app(), files: `<b class="mono">${f.map(esc).join(', ')}</b>`, infname: `<b>InfName</b>`})
        : t("driver.steps.step3.manual", {infname: `<b>InfName</b>`})}${f.length > 1 ? ' ' + t("driver.steps.step3.more_than_one") : ''}</p>
      <div class="drv-field"><label class="field"><span>${t("driver.steps.step3.label")}</span><input class="input mono" data-inf placeholder="oem106.inf" maxlength="60" spellcheck="false" autocomplete="off" value="${esc(value())}"></label>
        ${f.length ? `<button class="btn" data-inf-reset>${t("driver.steps.step3.use_found")}</button>` : ''}<div class="drv-said" data-said aria-live="polite"></div></div>`)}
    ${step(4, t("driver.steps.step4.title"), `<p>${t("driver.steps.step4.laptop_note")}</p>` + list(
      t("driver.steps.step4.item1"),
      t("driver.steps.step4.item2", {enter: `<b>${t("driver.steps.enter")}</b>`}) + fillRow('uses')) + then(
      [t("driver.steps.step4.nothing"), t("driver.steps.step4.nothing_help")],
      [t("driver.steps.step4.any"), t("driver.steps.step4.any_help"), true]))}
    ${step(5, t("driver.steps.step5.title"), list(
      t("driver.steps.step5.item1") + fillRow('remove'),
      t("driver.steps.step5.item2", {app: app()}),
      t("driver.steps.step5.item3", {enter: `<b>${t("driver.steps.enter")}</b>`})) + then(
      [t("driver.steps.step5.deleted"), t("driver.steps.step5.deleted_help")],
      [t("driver.steps.step5.denied"), t("driver.steps.step5.denied_help")],
      [t("driver.steps.step5.not_found"), t("driver.steps.step5.not_found_help")]))}
    ${step(6, t("driver.steps.step6.title"), list(
      t("driver.steps.step6.item1", {app: app()}),
      t("driver.steps.step6.item2", {start: `<b>${t("driver.steps.start")}</b>`, setup: `<b>${t("driver.steps.setup_adapters")}</b>`, command: `<b>${app()} - ${t("driver.steps.setup_adapters")}</b>`, yes: `<b>${t("driver.steps.yes")}</b>`}),
      t("driver.steps.step6.item3", {y: `<b>Y</b>`, enter: `<b>${t("driver.steps.enter")}</b>`}),
      t("driver.steps.step6.item4", {done: `<b>${t("driver.steps.done")}</b>`})))}
    ${step(7, t("driver.steps.step7.title"), list(
      t("driver.steps.step7.item1", {app: app(), adapters: `<b>${t("driver.steps.adapters_scan")}</b>`}),
      t("driver.steps.step7.item2", {link: `<b>${t("driver.steps.link")}</b>`})) + then(
      ['USB 3', t("driver.steps.step7.fixed")],
      [t("driver.steps.wrong_driver"), t("driver.steps.step7.wrong_help")],
      [t("driver.steps.usb2_too_slow"), t("driver.steps.step7.usb2_help")]))}
    <section class="drv-step"><h4>${t("driver.steps.coming_back.title")}</h4><div><p>${t("driver.steps.coming_back.note", {pro: `<b>${t("driver.steps.windows_pro")}</b>`})}</p>${list(
      t("driver.steps.coming_back.item1", {start: `<b>${t("driver.steps.start")}</b>`, gpedit: `<b>gpedit.msc</b>`, enter: `<b>${t("driver.steps.enter")}</b>`}),
      t("driver.steps.coming_back.item2"),
      t("driver.steps.coming_back.item3", {setting: `<b>${t("driver.steps.do_not_include")}</b>`, enabled: `<b>${t("driver.steps.enabled")}</b>`, ok: `<b>${t("driver.steps.ok")}</b>`}))}</div></section>
    <section class="drv-step"><h4>${t("driver.steps.wifi_broken.title")}</h4><div><p>${t("driver.steps.wifi_broken.note")}</p>${list(
      t("driver.steps.wifi_broken.item1", {tethering: `<b>${t("driver.steps.usb_tethering")}</b>`}),
      t("driver.steps.wifi_broken.item2"),
      t("driver.steps.wifi_broken.item3", {start: `<b>${t("driver.steps.start")}</b>`, manager: `<b>${t("driver.steps.device_manager")}</b>`}),
      t("driver.steps.wifi_broken.item4", {usb: `<b>${t("driver.steps.usb_devices")}</b>`, uninstall: `<b>${t("driver.steps.uninstall_device")}</b>`, uninstall2: `<b>${t("driver.steps.uninstall")}</b>`}),
      t("driver.steps.wifi_broken.item5", {action: `<b>${t("driver.steps.action_scan")}</b>`}),
      t("driver.steps.wifi_broken.item6"))}</div></section>`;
}

// Puts the file into the commands of steps 4 and 5; without a good one they can't be copied.
function fill(root) {
  const input = $('[data-inf]', root);
  if (!input) return;
  const r = readInf(input.value, good()), said = $('[data-said]', root);
  for (const row of $$('[data-fill]', root)) {
    const b = $('button', row), c = (row.dataset.fill === 'uses' ? uses : remove)(r.inf || 'oemNN.inf');
    $('code', row).textContent = c;
    row.classList.toggle('off', !r.inf);
    b.disabled = !r.inf;
    b.title = r.inf ? '' : t("driver.fill.enter_first");
    if (r.inf) b.dataset.copy = c; else delete b.dataset.copy;
  }
  said.className = 'drv-said ' + (r.inf ? 'good' : r.why ? 'bad' : '');
  said.textContent = r.inf ? t("driver.fill.said", {inf: r.inf}) : r.why || t("driver.fill.empty");
  const back = $('[data-inf-reset]', root);
  if (back) back.disabled = r.inf === found()[0];
}

// Draws the steps into box (again only when what the app found has changed)
export function showDriverSteps(box, state) {
  S = state;
  const sig = JSON.stringify([found(), good()]);
  if (box.dataset.sig === sig || box.contains(document.activeElement) && document.activeElement.matches('[data-inf]')) return;
  box.dataset.sig = sig;
  box.innerHTML = driverSteps();
  fill(box);
  if (box.dataset.wired) return;
  box.dataset.wired = 1;
  box.addEventListener('input', e => { if (e.target.matches('[data-inf]')) typed = e.target.value, fill(box); });
  box.addEventListener('click', e => {
    if (e.target.closest('[data-inf-reset]')) typed = null, $('[data-inf]', box).value = value(), fill(box);
    if (e.target.closest('[data-copy-steps]')) copyText(stepsText(box), t("driver.steps_copied"));
  });
}
export async function copyText(text, said = t("driver.copied")) {
  try { await navigator.clipboard.writeText(text); toast(said); } catch { prompt(t("driver.copy_this"), text); }
}

// The steps as plain text, with the file already in the commands.
export function stepsText(box) {
  const out = [], line = n => n.textContent.replace(/\s+/g, ' ').trim();
  const walk = n => {
    for (const c of n.children) {
      if (c.matches('.drv-tools, .drv-field')) { if (c.matches('.drv-field')) out.push(t("driver.steps_text.driver_file") + ' ' + (readInf($('input', c).value, good()).inf || t("driver.steps_text.placeholder"))); }
      else if (c.matches('section')) {
        const h = $('h4', c), num = $('i', h);
        out.push('', num ? t("driver.steps_text.step", {n: num.textContent, title: line(h).slice(num.textContent.length).trim()}) : line(h));
        walk($('div', c));
      } else if (c.matches('ol')) [...c.children].forEach((li, i) => {
        const cmd = $('code', li), clone = li.cloneNode(true);
        for (const x of $$('.drv-cmd', clone)) x.remove();
        out.push(`  ${i + 1}. ${line(clone)}`);
        if (cmd) out.push('', cmd.textContent, '');
      });
      else if (c.matches('table')) for (const r of $$('tbody tr', c)) out.push(`     - ${line(r.cells[0])}: ${line(r.cells[1])}`);
      else out.push(line(c));
    }
  };
  walk(box);
  return out.join('\r\n').trim() + '\r\n';
}

// The two simpler problems, for the Adapters page
export const simpleSteps = (state) => {
  S = state;
  return {
    none: list(t("driver.simple.none.item1", {usb3: `<b>USB 3</b>`}),
      t("driver.simple.none.item2", {app: app()}),
      t("driver.simple.none.item3", {start: `<b>${t("driver.steps.start")}</b>`, setup: `<b>${t("driver.steps.setup_adapters")}</b>`, command: `<b>${app()} - ${t("driver.steps.setup_adapters")}</b>`, yes: `<b>${t("driver.steps.yes")}</b>`}),
      t("driver.simple.none.item4", {y: `<b>Y</b>`, enter: `<b>${t("driver.steps.enter")}</b>`}),
      t("driver.simple.none.item5", {done: `<b>${t("driver.steps.done")}</b>`, app: app()}),
      t("driver.simple.none.item6", {none: `<b>${t("driver.simple.none_word")}</b>`, chip: `<b>RTL8812BU</b>`})),
    slow: list(t("driver.simple.slow.item1", {usb3: `<b>USB 3</b>`}),
      t("driver.simple.slow.item2", {rescan: `<b>${t("driver.simple.rescan_usb")}</b>`, link: `<b>${t("driver.steps.link")}</b>`}),
      t("driver.simple.slow.item3", {usb2: `<b>USB 2</b>`}),
      t("driver.simple.slow.item4", {usb2: `<b>USB 2</b>`, wrong: `<b>${t("driver.steps.wrong_driver")}</b>`})),
  };
};
