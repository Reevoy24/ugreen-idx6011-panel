import { STRINGS, pickLang } from "./i18n.js";

const POLL_MS = 2500;
const MODE_GRACE_MS = 6000;          // optimistic-highlight grace, mirrors the panel
const RPM_MAX = { cpu: 2400, sys: 2200 };
const TIMEOUTS = [15, 30, 60, 300, 900, 1800, 0];
const LANG_NAMES = { en: "English", de: "Deutsch", es: "Español", fr: "Français", pt: "Português", id: "Indonesia" };
const TIMEZONES = [
  "UTC",
  "Europe/London", "Europe/Berlin", "Europe/Paris", "Europe/Madrid", "Europe/Rome",
  "Europe/Amsterdam", "Europe/Zurich", "Europe/Lisbon", "Europe/Warsaw", "Europe/Athens",
  "Europe/Moscow", "Europe/Istanbul",
  "America/New_York", "America/Chicago", "America/Denver", "America/Los_Angeles",
  "America/Sao_Paulo", "America/Mexico_City", "America/Toronto",
  "Asia/Dubai", "Asia/Kolkata", "Asia/Jakarta", "Asia/Singapore", "Asia/Shanghai",
  "Asia/Tokyo", "Asia/Seoul",
  "Australia/Sydney", "Pacific/Auckland"
];

let lang = pickLang();
let last = null;
let optimisticMode = null, lastModeClick = 0;
let authHeader = sessionStorage.getItem("ugpaneld_auth") || "";
let toastTimer = null;
let pendingPower = null;
let pveOpen = false; // remember the Proxmox expand state across polls
let hasPanel = true; // false when served by ug-fand (no display): hide display-only controls
let brandFixed = false;
let editing = false, editDomain = "cpu", editMode = "default", editPoints = [];
let identBay = 0, identUntil = 0; // the bay whose LED is blinking for "identify"
let identSecs = 10; // how long it blinks; the panel reports it, ug-fand has no LEDs
const checkHold = {}; // switch id -> when polls may set it again after a click
let langHold = 0; // the same for the language
const BAYS = 6;

const t = (k) => (STRINGS[lang] || STRINGS.en)[k] ?? STRINGS.en[k] ?? k;
const $ = (id) => document.getElementById(id);
const setText = (id, v) => { const e = $(id); if (e) e.textContent = v; };
const toggle = (id, show) => { const e = $(id); if (e) e.hidden = !show; };
const num = (v) => (v == null ? null : v);
const esc = (s) => String(s).replace(/[<>&]/g, (c) => ({ "<": "&lt;", ">": "&gt;", "&": "&amp;" }[c]));

function applyI18n() {
  document.documentElement.lang = lang;
  document.querySelectorAll("[data-i18n]").forEach((e) => { e.textContent = t(e.dataset.i18n).replace("{s}", identSecs); });
  for (const o of $("set-timeout").options) o.textContent = timeoutLabel(parseInt(o.value, 10));   /* "Never" */
}

/* One-time rebrand when served by ug-fand (no display): the shared markup reads
 * "iDX6011 Pro · Panel · Web", which is wrong on a fan-only non-Pro unit. Strip
 * the i18n bindings so applyI18n() won't revert it when the language changes. */
function fixBrandForFand() {
  if (brandFixed) return;
  brandFixed = true;
  const strong = document.querySelector(".brand .bt strong");
  const small = document.querySelector(".brand .bt small");
  if (strong) { strong.removeAttribute("data-i18n"); strong.textContent = "UGREEN iDX6011"; }
  if (small) { small.removeAttribute("data-i18n"); small.textContent = "Fan control"; }
  document.title = "iDX6011 — Fan control";
}

/* ---------- fetch ---------- */
/* btoa() alone fails on "€" and sends "ü" as Latin-1; the daemon compares UTF-8 */
const basicAuth = (pw) => "Basic " + btoa(String.fromCharCode(...new TextEncoder().encode(":" + pw)));

/* Resolves to null when the user cancels the password prompt: nothing was sent. */
async function authed(url, opts) {
  opts = opts || {};
  const send = (auth) => fetch(url, { ...opts, headers: { ...(opts.headers || {}), ...(auth ? { Authorization: auth } : {}) } });
  let r = await send(authHeader);
  if (r.status === 401) {
    const pw = prompt(t("password_prompt"));
    if (pw == null) return null;
    authHeader = basicAuth(pw);
    sessionStorage.setItem("ugpaneld_auth", authHeader);
    r = await send(authHeader);
  }
  let data = {};
  try { data = await r.json(); } catch { /* ignore */ }
  if (!r.ok) throw new Error(data.error || "error " + r.status);
  return data;
}
const postJSON = (url, obj) =>
  authed(url, { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(obj) });
const postSettings = (obj) => postJSON("/api/settings", obj).catch((e) => toast(e.message));

function toast(msg, ok) {
  const el = $("toast");
  el.textContent = msg;
  el.className = "toast" + (ok ? " ok" : "");
  el.hidden = false;
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => (el.hidden = true), 3500);
}

/* ---------- rendering ---------- */
function rate(bps) { // bps = bits/sec
  if (bps == null) return "--";
  const Bps = bps / 8;
  if (Bps >= 1048576) return (Bps / 1048576).toFixed(1) + " MB/s";
  return (Bps / 1024).toFixed(1) + " KB/s";
}
function uptimeStr(sec) {
  if (sec == null) return "--";
  const d = Math.floor(sec / 86400), h = Math.floor((sec % 86400) / 3600), m = Math.floor((sec % 3600) / 60);
  return `${d}d ${h}h ${m}m`;
}
// same rule as the panel (gui.c): GB below 1 TB, so a 128 GB drive is not "0.1 TB"
const sizeStr = (tb) => (tb >= 1 ? tb.toFixed(1) + " TB" : Math.round(tb * 1000) + " GB");
function metric(k, v) { return `<div class="m"><div class="k">${k}</div><div class="v">${v}</div></div>`; }
function setBar(id, rpm, dom, stalled) {
  setText(id, rpm == null ? "--" : rpm);
  const b = $(id + "-bar");
  if (b) b.style.width = (rpm == null ? 0 : Math.max(0, Math.min(100, (rpm / RPM_MAX[dom]) * 100))) + "%";
  const row = $(id) && $(id).closest(".fr");
  if (row) {
    row.classList.toggle("stalled", !!stalled);
    const lbl = row.querySelector(".lbl");
    if (lbl) lbl.dataset.stall = t("stalled");   /* read by the CSS ::after */
  }
}

/* "CPU fan 1" / "System fan 2" for the stall warning */
function fanLabel(name) {
  const m = /^(cpu|sys)fan(\d)$/.exec(name);
  return m ? `${t(m[1] === "cpu" ? "cpu" : "system")} · ${t("fan")} ${m[2]}` : name;
}

function setOnline(on) {
  document.body.classList.toggle("offline", !on);
}

/* The footer version opens the changelog that ug-paneld has built in
 * (/api/changelog), so it works without internet. ug-fand has none, so there
 * the version links to its release notes, opened by the browser only. A beta's
 * release is deleted once the stable ships, so betas link to the release list. */
const RELEASES = "https://github.com/Reevoy24/ugreen-idx6011-panel/releases";
function setVersion(ver, fand) {
  const v = $("appver");
  if (!v) return;
  let a = v.querySelector("a");
  if (!a) {
    v.textContent = " · ";
    a = document.createElement("a");
    a.target = "_blank";
    a.rel = "noopener noreferrer";
    a.addEventListener("click", openChangelog);
    v.appendChild(a);
  }
  a.textContent = "v" + ver;
  a.href = /^\d+\.\d+\.\d+$/.test(ver) ? RELEASES + "/tag/" + (fand ? "ug-fand-v" : "v") + ver : RELEASES;
  a.title = t(fand ? "release_notes" : "whats_new");
}

/* Just enough Markdown for CHANGELOG.md: "## " version headings, "### ",
 * "- " bullets, paragraphs, `code`, **bold** and https links. Everything is
 * escaped first, so the text cannot inject markup. */
function mdInline(s) {
  return esc(s).replace(/"/g, "&quot;") // quotes too: link URLs end up in href="…"
    .replace(/`([^`]+)`/g, "<code>$1</code>")
    .replace(/\*\*([^*]+)\*\*/g, "<b>$1</b>")
    .replace(/\[([^\]]+)\]\((https:\/\/[^)\s]+)\)/g, '<a href="$2" target="_blank" rel="noopener noreferrer">$1</a>');
}
function changelogHtml(md) {
  const lines = md.replace(/\r/g, "").split("\n");
  const first = lines.findIndex((l) => l.startsWith("## ")); // skip the title and intro
  let h = "", inList = false;
  const endList = () => { if (inList) { h += "</ul>"; inList = false; } };
  for (const l of lines.slice(Math.max(first, 0))) {
    if (l.startsWith("## ")) {
      endList();
      const ver = (l.match(/^## v(\d+\.\d+\.\d+)/) || [])[1] || "";
      h += `<h3 data-ver="${ver}">${mdInline(l.slice(3))}</h3>`;
    } else if (l.startsWith("### ")) {
      endList();
      h += `<h4>${mdInline(l.slice(4))}</h4>`;
    } else if (/^[-*] /.test(l)) {
      if (!inList) { h += "<ul>"; inList = true; }
      h += `<li>${mdInline(l.slice(2))}`;
    } else if (inList && /^\s+\S/.test(l)) {
      h += " " + mdInline(l.trim()); // continuation of a bullet
    } else if (l.trim()) {
      endList();
      h += `<p>${mdInline(l)}</p>`;
    } else endList();
  }
  endList();
  return h;
}

async function openChangelog(e) {
  if (!hasPanel) return; // ug-fand: plain link to the release notes
  if (e) e.preventDefault();
  const body = $("changelog-body");
  try {
    const r = await fetch("/api/changelog", { cache: "no-cache" });
    if (!r.ok) throw new Error(r.status);
    body.innerHTML = changelogHtml(await r.text());
  } catch {
    body.innerHTML = `<p>${esc(t("changelog_error"))}</p>`;
  }
  $("changelog").hidden = false;
  /* start at the installed version; for a beta, the version it leads to */
  const base = ((last && last.version) || "").split("-")[0];
  const cur = base && body.querySelector(`h3[data-ver="${base}"]`);
  if (cur) { cur.classList.add("cur"); body.scrollTop = cur.offsetTop - body.offsetTop; }
  else body.scrollTop = 0;
  $("changelog-close").focus();
}
function closeChangelog() { $("changelog").hidden = true; }

/* Open the changelog once per version, on the first visit after an update.
 * Remembered per browser. A browser that has no record yet sees it too:
 * otherwise the release that brings this would show it to nobody. Without
 * storage (private mode, blocked site data) it never opens on its own. */
let whatsNewChecked = false;
function maybeShowWhatsNew(ver) {
  if (whatsNewChecked || !hasPanel) return;
  whatsNewChecked = true;
  let seen;
  try {
    seen = localStorage.getItem("ugpaneld_seen_version");
    localStorage.setItem("ugpaneld_seen_version", ver);
  } catch { return; }
  if (seen !== ver) openChangelog();
}

function render(s) {
  last = s;
  if (s.valid === false) return; // daemon up but no snapshot yet

  if (s.version) setVersion(s.version, (s.caps || {}).has_panel === false);

  /* capability gating — ug-fand (non-Pro, no display) sets has_panel:false, so
   * hide every display-only control (the settings panel + the power buttons) and
   * keep just the monitoring + fan-control sections. */
  const caps = s.caps || {};
  hasPanel = caps.has_panel !== false;
  if (s.version) maybeShowWhatsNew(s.version);
  const hasPower = caps.has_power !== false;   /* both the panel and ug-fand expose /api/power */
  toggle("block-settings", hasPanel);
  toggle("btn-restart", hasPower);
  toggle("btn-shutdown", hasPower);
  if (!hasPanel) fixBrandForFand();

  /* dashboard follows the device's language setting — but only when there IS one
   * to follow. ug-fand has no persisted language, so its picker stays purely
   * client-side and the server's default "en" must not clobber the user choice. */
  const stx = s.settings || {};
  if (hasPanel && stx.language && STRINGS[stx.language] && stx.language !== lang && Date.now() > langHold) {
    lang = stx.language;
    localStorage.setItem("ugpaneld_lang", lang);
    applyI18n();
  }

  /* overview */
  const sys = s.system || {}, gpu = s.gpu || {};
  let ov = "";
  ov += metric(t("cpu"), `${Math.round(sys.cpu_usage ?? 0)}<small>%</small>`);
  ov += metric(t("temp"), sys.temp_c != null ? `${Math.round(sys.temp_c)}<small>°C</small>` : "--");
  if (sys.ram_total_mb)
    ov += metric(t("ram"), `${Math.round(sys.ram_usage ?? 0)}<small>% · ${(sys.ram_used_mb / 1024).toFixed(1)}/${Math.round(sys.ram_total_mb / 1024)} GB</small>`);
  if (sys.disk_total_gb)
    ov += metric(t("storage"), `${Math.round(sys.disk_usage ?? 0)}<small>% · ${Math.round(sys.disk_used_gb)}/${Math.round(sys.disk_total_gb)} GB</small>`);
  if (gpu.available) ov += metric(t("gpu"), `${Math.round(gpu.usage ?? 0)}<small>%</small>`);
  ov += metric(t("uptime"), `<span style="font-size:16px">${uptimeStr(s.uptime_seconds)}</span>`);
  $("overview").innerHTML = ov;

  /* fan */
  const fan = s.fan || {}, rpm = fan.rpm || {};
  setText("fan-cpu-temp", num(fan.cpu_temp) ?? "--");
  setText("fan-sys-temp", num(fan.sys_temp) ?? "--");
  const stalled = Array.isArray(fan.stalled) ? fan.stalled : [];
  setBar("cpufan1", num(rpm.cpufan1), "cpu", stalled.includes("cpufan1"));
  setBar("cpufan2", num(rpm.cpufan2), "cpu", stalled.includes("cpufan2"));
  setBar("sysfan1", num(rpm.sysfan1), "sys", stalled.includes("sysfan1"));
  setBar("sysfan2", num(rpm.sysfan2), "sys", stalled.includes("sysfan2"));
  const alertEl = $("fan-alert");
  if (alertEl) {
    const daemonDown = fan.running === false;
    alertEl.hidden = !daemonDown && stalled.length === 0;
    if (daemonDown) alertEl.textContent = t("daemon_offline");
    else if (stalled.length) alertEl.textContent = `${t("fan_stalled_alert")} ${stalled.map(fanLabel).join(", ")}. ${t("fan_stalled_hint")}`;
  }
  setText("cpu-pct", num(fan.cpu_pct) ?? "--");
  setText("sys-pct", num(fan.sys_pct) ?? "--");
  let activeMode = fan.mode;
  if (optimisticMode && Date.now() - lastModeClick < MODE_GRACE_MS) activeMode = optimisticMode;
  document.querySelectorAll("#modes .seg").forEach((b) => b.classList.toggle("on", b.dataset.mode === activeMode));
  if (!editing) drawPlot(fan);

  /* storage: on an iDX6011 the front bays get a tile each; the list below
   * keeps whatever does not sit in a bay (NVMe, externally reported drives) */
  const dk = s.disks || { items: [] };
  const items = dk.items || [];
  const showBays = !!caps.bay_layout;
  if (caps.identify_secs && caps.identify_secs !== identSecs) { identSecs = caps.identify_secs; applyI18n(); }
  toggle("bays", showBays);
  if (showBays) renderBays(items, !!caps.has_identify, dk.bays_passthrough || []);
  const listed = showBays ? items.filter((x) => !(x.bay > 0)) : items;
  $("disks").innerHTML = listed.map((x) =>
    `<div class="row"><span class="l"><span class="gdot${x.online ? "" : " off"}"></span>${esc(x.dev)}${x.size_tb > 0 ? " · " + sizeStr(x.size_tb) : ""}</span><span>${x.temp_c == null ? "--" : Math.round(x.temp_c) + " °C"}</span></div>`
  ).join("") || (showBays ? "" : `<div class="row"><span class="l">—</span></div>`);
  toggle("disks", !showBays || listed.length > 0);

  /* network */
  const net = s.net || { ifaces: [] };
  $("net").innerHTML = (net.ifaces || []).map((f) =>
    `<div class="row"><span class="l"><span class="gdot${f.link_up ? "" : " off"}"></span>${f.name} · ${f.ipv4 || "—"}</span><span>↓ ${rate(f.rx_bps)} · ↑ ${rate(f.tx_bps)}</span></div>`
  ).join("") || `<div class="row"><span class="l">—</span></div>`;

  /* services */
  const showSvc = caps.has_pve || caps.has_opnsense;
  toggle("block-services", showSvc);
  if (showSvc) {
    let h = "";
    const pve = s.pve || {}, opn = s.opnsense || {};
    if (pve.available) {
      const guests = (pve.guests || []).map((g) =>
        `<div class="subrow"><span class="l"><span class="gdot${g.running ? "" : " off"}"></span>${esc(g.name)}</span>` +
        `<span class="sub-id">${g.is_lxc ? "LXC" : "VM"} ${g.vmid}</span></div>`
      ).join("");
      h += `<details class="exp" id="pve-exp"${pveOpen ? " open" : ""}>` +
        `<summary class="row"><span class="l"><span class="chev"></span>${t("proxmox")}</span>` +
        `<span>${pve.vm_running}/${pve.vm_total} ${t("vms")} · ${pve.lxc_running}/${pve.lxc_total} ${t("containers")}</span></summary>` +
        `<div class="sublist">${guests}</div></details>`;
    }
    if (opn.available) {
      h += `<div class="row"><span class="l">${t("opnsense")} · ${t("gateway")}</span><span>${opn.gw_rtt_ms < 0 ? "--" : opn.gw_rtt_ms + " ms"} · ${esc(opn.gw_status || "")}</span></div>`;
      h += `<div class="row"><span class="l">${t("dns_blocked")} · ${t("leases")}</span><span>${opn.dns_blocked_pct}% · ${opn.dhcp_leases}</span></div>`;
    }
    $("services").innerHTML = h;
    const ex = $("pve-exp");
    if (ex) ex.addEventListener("toggle", () => { pveOpen = ex.open; });
  }

  /* settings (skip controls the user is interacting with) */
  syncRange("set-brightness", stx.brightness);
  syncTimeoutSelect(stx.backlight_timeout);
  syncSelect("lang", lang);
  syncCheck("set-leds", stx.leds_on);
  syncCheck("set-night", stx.led_night);
  toggle("row-leds", caps.has_leds);
  toggle("row-night", caps.has_leds);
  if (!caps.has_leds) { const ne = $("night-edit"); if (ne) ne.hidden = true; }
  paintNightWindow(stx);
  toggle("row-led-colors", !!stx.has_led_colors);
  if (!stx.has_led_colors) { const ce = $("colors-edit"); if (ce) ce.hidden = true; }
  paintLedColors(stx);
  const serverIs24 = stx.clock_24h !== false;
  const fmtEl = $("set-format");
  if (fmtEl && document.activeElement !== fmtEl) { fmtEl.value = serverIs24 ? "24" : "12"; setClockFormat(serverIs24); }
  setTimeValue("night-start", stx.led_night_start);
  setTimeValue("night-end", stx.led_night_end);
  syncTzSelect(stx.timezone);
  syncStorageSelect(s.storage);
  toggle("storage-pick", !!(s.storage && (s.storage.options || []).length));

  renderWallpapers(s.wallpapers || { options: [], current: "" });
}

function syncRange(id, v) {
  if (v == null) return;
  const el = $(id);
  if (!el || document.activeElement === el) return;
  el.value = v;
  setText(id + "-v", v + "%");
}
function syncSelect(id, v) {
  if (v == null) return;
  const el = $(id);
  if (!el || document.activeElement === el) return;
  el.value = String(v);
}
function syncCheck(id, v) {
  if (v == null) return;
  const el = $(id);
  if (!el || Date.now() < (checkHold[id] || 0)) return;   // that poll may predate the click
  el.checked = !!v;
}
function syncTzSelect(v) {
  const el = $("set-tz");
  if (!el || document.activeElement === el) return;
  v = v || "";
  if (v && ![...el.options].some((o) => o.value === v)) {
    const o = document.createElement("option");
    o.value = v; o.textContent = v;
    el.insertBefore(o, el.firstChild);
  }
  el.value = v;
}

const timeoutLabel = (s) => (s === 0 ? t("never") : s % 60 === 0 ? s / 60 + " min" : s + " s");

/* Like syncTzSelect: show the configured screen-off timeout even when it is not
 * one of the presets (e.g. a sub-minute value set in config.json), inserted in
 * numeric order with "Never" (0) kept last, so the dropdown never reads blank. */
function syncTimeoutSelect(v) {
  if (v == null) return;
  const el = $("set-timeout");
  if (!el || document.activeElement === el) return;
  const val = String(v);
  if (![...el.options].some((o) => o.value === val)) {
    const o = document.createElement("option");
    o.value = val;
    o.textContent = timeoutLabel(v);
    const ref = [...el.options].find((x) => x.value !== "0" && Number(x.value) > v) ||
                [...el.options].find((x) => x.value === "0") || null;
    el.insertBefore(o, ref);
  }
  el.value = val;
}

/* Storage mountpoint picker: options + current come from the snapshot's storage
 * block (the server always includes the current value). Rebuild only when the
 * option set changes, so a non-focused select is not reset every poll. */
function syncStorageSelect(st) {
  const el = $("set-storage");
  if (!el || document.activeElement === el || !st) return;
  const opts = st.options || [];
  const cur = st.current || "/";
  const list = opts.includes(cur) ? opts : [cur, ...opts];
  const sig = list.join("\n");
  if (el.dataset.sig !== sig) {
    el.innerHTML = list.map((m) => `<option value="${esc(m)}">${esc(m)}</option>`).join("");
    el.dataset.sig = sig;
  }
  el.value = cur;
}

/* ---------- custom 12h/24h time pickers ----------
   A native <input type=time> can't be forced to AM/PM (it follows the browser
   locale), so we roll our own hour/minute(/AM-PM) selects that follow the Clock
   dropdown. The canonical value stored in dataset.val is always 24h "HH:MM". */
let clock24 = true;
const TIME_IDS = ["night-start", "night-end"];
const pad2 = (n) => String(n).padStart(2, "0");

function buildTimePickers() {
  for (const id of TIME_IDS) {
    const el = $(id);
    if (!el) continue;
    const m = el.querySelector(".t-m");
    if (m && !m.options.length)
      m.innerHTML = Array.from({ length: 60 }, (_, i) => `<option value="${pad2(i)}">${pad2(i)}</option>`).join("");
    const ap = el.querySelector(".t-ap");
    if (ap && !ap.options.length) ap.innerHTML = `<option value="AM">AM</option><option value="PM">PM</option>`;
    if (!el.dataset.val) el.dataset.val = "00:00";
    el.querySelectorAll("select").forEach((s) =>
      s.addEventListener("change", () => { el.dataset.val = readPicker(el); }));
  }
  renderTimePickers();
}

function renderTimePickers() {
  const hours = clock24
    ? Array.from({ length: 24 }, (_, i) => pad2(i))
    : [12, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11].map(String);
  for (const id of TIME_IDS) {
    const el = $(id);
    if (!el) continue;
    el.querySelector(".t-h").innerHTML = hours.map((v) => `<option value="${v}">${v}</option>`).join("");
    const ap = el.querySelector(".t-ap");
    if (ap) ap.hidden = clock24;
    writePicker(el, el.dataset.val || "00:00");
  }
}

function readPicker(el) {
  const mm = el.querySelector(".t-m").value || "00";
  if (clock24) return `${pad2(parseInt(el.querySelector(".t-h").value, 10) || 0)}:${mm}`;
  let h = parseInt(el.querySelector(".t-h").value, 10) % 12;
  if (el.querySelector(".t-ap").value === "PM") h += 12;
  return `${pad2(h)}:${mm}`;
}

function writePicker(el, val) {
  const [hh, mm] = (val || "00:00").split(":");
  const H = parseInt(hh, 10) || 0;
  el.querySelector(".t-m").value = pad2(parseInt(mm, 10) || 0);
  const h = el.querySelector(".t-h"), ap = el.querySelector(".t-ap");
  if (clock24) { h.value = pad2(H); }
  else { let h12 = H % 12 || 12; h.value = String(h12); if (ap) ap.value = H < 12 ? "AM" : "PM"; }
}

function getTimeValue(id) {
  const el = $(id);
  return el ? (el.dataset.val = readPicker(el)) : "00:00";
}

function setTimeValue(id, val) {
  if (val == null) return;
  const el = $(id);
  const editor = $("night-edit");
  if (!el || (editor && !editor.hidden)) return;   // don't fight the user mid-edit
  el.dataset.val = val;
  writePicker(el, val);
}

function setClockFormat(is24) {
  if (is24 === clock24) return;
  for (const id of TIME_IDS) { const el = $(id); if (el) el.dataset.val = readPicker(el); }  // capture in old mode
  clock24 = is24;
  renderTimePickers();
}

/* "HH:MM" → "21:00" (24h) or "9:00 PM" (12h) — follows the Clock dropdown */
function fmtTime(hhmm) {
  if (!hhmm) return "";
  const [h, m] = hhmm.split(":");
  const H = parseInt(h, 10) || 0, M = m || "00";
  if (clock24) return pad2(H) + ":" + M;
  return (H % 12 || 12) + ":" + M + " " + (H < 12 ? "AM" : "PM");
}

/* the "(start–end)" label next to the night-mode toggle, in the current format */
// LED colors travel as "R G B" (the format both LED configs use), while the
// browser's color input speaks hex.
function rgbToHex(rgb) {
  const p = String(rgb || "").trim().split(/\s+/).map((n) => parseInt(n, 10));
  if (p.length !== 3 || p.some((n) => !(n >= 0 && n <= 255))) return "#ffffff";
  return "#" + p.map((n) => n.toString(16).padStart(2, "0")).join("");
}
function hexToRgb(hex) {
  const m = /^#?([0-9a-f]{6})$/i.exec(String(hex || "").trim());
  if (!m) return "255 255 255";
  const n = parseInt(m[1], 16);
  return [(n >> 16) & 255, (n >> 8) & 255, n & 255].join(" ");
}
// A picked colour must survive until the user saves it: the 2.5 s poll would
// otherwise paint the server's values back over an unsaved choice. Focus is
// not enough of a guard here, because closing the native colour dialog can
// take focus off the input.
let colorsDirty = false;
function paintLedColors(stx) {
  if (colorsDirty) return;
  const map = { "power": stx.led_color_power, "disk": stx.led_color_disk, "netdev": stx.led_color_netdev };
  for (const k in map) {
    const hex = rgbToHex(map[k]);
    const inp = $("color-" + k);
    if (inp) inp.value = hex;
    const sw = $("cs-" + k);
    if (sw) sw.style.background = hex;
  }
}
function paintNightWindow(stx) {
  const w = stx && stx.led_night_window;
  if (!w) { setText("night-window", ""); return; }
  const p = w.split("-");
  setText("night-window", p[0] === p[1] ? "(24 h)" : "(" + fmtTime(p[0]) + "–" + fmtTime(p[1]) + ")");
}
function renderWallpapers(wp) {
  const box = $("wp-options");
  if (!box) return;
  box.innerHTML = (wp.options || []).map((name) => {
    const bg = name === "none" ? "" : ` style="background-image:url('/wp/${encodeURIComponent(name)}')"`;
    const cls = "wp" + (name === wp.current ? " on" : "") + (name === "none" ? " none" : "");
    const del = name === "custom" ? `<button class="wpdel" aria-label="delete">×</button>` : "";
    return `<div class="${cls}" data-wp="${esc(name)}"${bg}><span class="wpname">${esc(name)}</span>${del}</div>`;
  }).join("");
}

/* ---------- curve plot (matches the device geometry) ---------- */
function drawPlot(fan) {
  const svg = $("plot");
  if (!svg) return;
  svg.replaceChildren();
  const L = 36, R = 16, T = 12, B = 26, W = 600, H = 180, tmin = 20, tmax = 90;
  const NS = "http://www.w3.org/2000/svg";
  const px = (x) => L + (Math.max(tmin, Math.min(tmax, x)) - tmin) / (tmax - tmin) * (W - L - R);
  const py = (p) => T + (1 - p / 100) * (H - T - B);
  const el = (n, a) => { const e = document.createElementNS(NS, n); for (const k in a) e.setAttribute(k, a[k]); return e; };
  for (const p of [0, 50, 100]) {
    const y = py(p);
    svg.appendChild(el("line", { x1: L, y1: y, x2: W - R, y2: y, stroke: "#2c2c2e" }));
    const x = el("text", { x: L - 6, y: y + 3, fill: "#8e8e93", "font-size": 11, "text-anchor": "end" }); x.textContent = p; svg.appendChild(x);
  }
  for (const tp of [20, 40, 60, 80]) {
    const x = px(tp);
    svg.appendChild(el("line", { x1: x, y1: T, x2: x, y2: H - B, stroke: "#2c2c2e" }));
    const tx = el("text", { x, y: H - B + 15, fill: "#8e8e93", "font-size": 11, "text-anchor": "middle" }); tx.textContent = tp + "°"; svg.appendChild(tx);
  }
  const poly = (pts, c) => {
    if (!pts || !pts.length) return;
    svg.appendChild(el("polyline", { points: pts.map((p) => `${px(p.t)},${py(p.p)}`).join(" "), fill: "none", stroke: c, "stroke-width": 2.5, "stroke-linejoin": "round", "stroke-linecap": "round", "vector-effect": "non-scaling-stroke" }));
  };
  const at = (pts, x) => {
    if (!pts || !pts.length || x == null) return null;
    if (x <= pts[0].t) return pts[0].p;
    const lastp = pts[pts.length - 1];
    if (x >= lastp.t) return lastp.p;
    for (let i = 1; i < pts.length; i++) if (x <= pts[i].t) { const a = pts[i - 1], b = pts[i]; return b.t === a.t ? b.p : a.p + (b.p - a.p) * (x - a.t) / (b.t - a.t); }
    return lastp.p;
  };
  const mark = (pts, x, c) => { const p = at(pts, x); if (p == null) return; svg.appendChild(el("circle", { cx: px(x), cy: py(p), r: 4, fill: c, stroke: "#0a0a0c", "stroke-width": 1.5 })); };
  poly(fan.sys_curve, "#34c759");
  poly(fan.cpu_curve, "#35d1e2");
  mark(fan.sys_curve, fan.sys_temp, "#34c759");
  mark(fan.cpu_curve, fan.cpu_temp, "#35d1e2");
}

/* ---------- wiring ---------- */
function buildSelects() {
  const ts = $("set-timeout");
  ts.innerHTML = TIMEOUTS.map((s) => `<option value="${s}">${timeoutLabel(s)}</option>`).join("");
  const langOpts = Object.keys(STRINGS).map((c) => `<option value="${c}">${LANG_NAMES[c] || c}</option>`).join("");
  const tl = $("lang"); if (tl) tl.innerHTML = langOpts;
  const tz = $("set-tz");
  if (tz) tz.innerHTML = TIMEZONES.map((z) => `<option value="${z}">${z}</option>`).join("");
}

function bayTile(n, d, canIdentify, passedThrough) {
  const tag = canIdentify ? "button" : "div";
  const blinking = identBay === n && Date.now() < identUntil;
  // behind a SATA controller handed to a VM the host sees no disk, yet the bay is not empty
  const vm = !d && passedThrough;
  const cls = "bay" + (d ? "" : vm ? " vm" : " empty") + (blinking ? " blink" : "");
  const temp = d && d.temp_c != null ? Math.round(d.temp_c) + " °C" : "";
  const name = d ? esc(d.model || d.dev) : t(vm ? "bay_vm" : "bay_empty");
  const sub = d ? (d.size_tb > 0 ? sizeStr(d.size_tb) + " · " : "") + esc(d.dev) : "";
  const tip = (d ? esc(d.model || d.dev) + "&#10;" : "") + (canIdentify ? t("identify_hint").replace("{s}", identSecs) : "");
  const attrs = (canIdentify ? ` type="button"` : "") + (tip ? ` title="${tip.replace(/"/g, "&quot;")}"` : "");
  return `<${tag} class="${cls}" data-bay="${n}"${attrs}>` +
    `<span class="bh"><span class="bn">${t("bay")} ${n}</span><span>${temp}</span></span>` +
    `<span class="bm">${name}</span><span class="bs">${sub}</span></${tag}>`;
}

function renderBays(items, canIdentify, passthrough) {
  let h = "";
  for (let n = 1; n <= BAYS; n++) h += bayTile(n, items.find((x) => x.bay === n), canIdentify, passthrough.includes(n));
  $("bays-grid").innerHTML = h;
  toggle("bays-hint", canIdentify);
}

async function identifyBay(n) {
  try {
    if (!(await postJSON("/api/leds/identify", { bay: n }))) return; // password prompt cancelled
    identBay = n;
    identUntil = Date.now() + identSecs * 1000;
    toast(t("identify_on").replace("{n}", n), true);
    if (last) render(last);
    setTimeout(() => { if (last && Date.now() >= identUntil) render(last); }, identSecs * 1000 + 100);
  } catch (e) { toast(e.message); }
}

function wireControls() {
  $("bays-grid").addEventListener("click", (e) => {
    const b = e.target.closest("button.bay");
    if (b) identifyBay(parseInt(b.dataset.bay, 10));
  });
  $("set-brightness").addEventListener("input", (e) => setText("set-brightness-v", e.target.value + "%"));
  $("set-brightness").addEventListener("change", (e) => postSettings({ brightness: parseInt(e.target.value, 10) }));
  $("set-timeout").addEventListener("change", (e) => postSettings({ backlight_timeout: parseInt(e.target.value, 10) }));
  const changeLanguage = (v) => {
    if (STRINGS[v]) { lang = v; localStorage.setItem("ugpaneld_lang", lang); applyI18n(); }
    const a = $("lang");
    if (a) a.value = v;
    if (!hasPanel) return; // ug-fand does not store a language
    langHold = Date.now() + MODE_GRACE_MS; // a poll may still carry the old one
    postSettings({ language: v }).then((r) => { if (!r) langHold = 0; });
  };
  const tl2 = $("lang"); if (tl2) tl2.addEventListener("change", (e) => changeLanguage(e.target.value));
  const postSwitch = (e, key) => {
    checkHold[e.target.id] = Date.now() + 3000;
    postSettings({ [key]: e.target.checked ? 1 : 0 });
  };
  $("set-leds").addEventListener("change", (e) => postSwitch(e, "leds_on"));
  $("set-night").addEventListener("change", (e) => postSwitch(e, "led_night"));

  ["power", "disk", "netdev"].forEach((k) => {
    const inp = $("color-" + k);
    if (!inp) return;
    inp.addEventListener("input", () => {
      colorsDirty = true;
      const sw = $("cs-" + k);            // keep the collapsed row's dots in sync
      if (sw) sw.style.background = inp.value;
    });
  });
  const cx = $("colors-x");
  if (cx) cx.addEventListener("click", () => {
    const e = $("colors-edit");
    if (e) { e.hidden = !e.hidden; cx.classList.toggle("open", !e.hidden); }
  });
  // all three colors go in one request: they share a config file and one re-apply
  const csv = $("colors-save");
  if (csv) csv.addEventListener("click", async () => {
    try {
      const r = await postJSON("/api/settings", {
        led_color_power:  hexToRgb($("color-power").value),
        led_color_disk:   hexToRgb($("color-disk").value),
        led_color_netdev: hexToRgb($("color-netdev").value),
      });
      if (!r) return;
      colorsDirty = false;
      toast(t("saved"), true);
    } catch (err) { toast(err.message); }
  });
  const nx = $("night-x");
  if (nx) nx.addEventListener("click", () => {
    const e = $("night-edit");
    if (e) { e.hidden = !e.hidden; nx.classList.toggle("open", !e.hidden); }
  });
  // clock format + timezone apply immediately on change (like the language
  // dropdown); the poll then confirms the server value instead of reverting it.
  const sf = $("set-format");
  if (sf) sf.addEventListener("change", (e) => {
    const is24 = e.target.value === "24";
    setClockFormat(is24);                          // reformat the time pickers live
    if (last) paintNightWindow(last.settings);     // and the "(start–end)" label
    postSettings({ clock_24h: is24 ? 1 : 0 });
  });
  const stz = $("set-tz");
  if (stz) stz.addEventListener("change", (e) => postSettings({ timezone: e.target.value.trim() }));
  const sstor = $("set-storage");
  if (sstor) sstor.addEventListener("change", (e) => postSettings({ storage_path: e.target.value }));

  // the Save button only commits the start/end times (a paired range).
  const nsv = $("night-save");
  if (nsv) nsv.addEventListener("click", async () => {
    try {
      const r = await postJSON("/api/settings", {
        led_night_start: getTimeValue("night-start"),
        led_night_end: getTimeValue("night-end"),
      });
      if (r) toast(t("saved"), true);
    } catch (err) { toast(err.message); }
  });

  $("wp-options").addEventListener("click", async (e) => {
    if (e.target.classList.contains("wpdel")) {
      e.stopPropagation();
      try { if (await authed("/api/wallpaper", { method: "DELETE" })) toast(t("deleted"), true); }
      catch (err) { toast(err.message); }
      return;
    }
    const el = e.target.closest("[data-wp]");
    if (el) postSettings({ wallpaper: el.dataset.wp });
  });
  $("wp-upload").addEventListener("change", async (e) => {
    const file = e.target.files[0];
    if (!file) return;
    try {
      const buf = await file.arrayBuffer();
      const r = await authed("/api/wallpaper", { method: "POST", headers: { "Content-Type": "image/png" }, body: buf });
      if (r) toast(t("upload_image") + " ✓", true);
    } catch (err) { toast(err.message); }
    e.target.value = "";
  });

  document.querySelectorAll("#modes .seg").forEach((b) => {
    b.addEventListener("click", async () => {
      const mode = b.dataset.mode;
      optimisticMode = mode; lastModeClick = Date.now();
      document.querySelectorAll(".seg").forEach((x) => x.classList.toggle("on", x === b));
      try { if (await postJSON("/api/fan/mode", { mode })) return; } catch (err) { toast(err.message); }
      optimisticMode = null; // not changed: show the real mode again
      if (last) render(last);
    });
  });

  $("changelog-close").addEventListener("click", closeChangelog);
  $("changelog").addEventListener("click", (e) => { if (e.target === e.currentTarget) closeChangelog(); });
  document.addEventListener("keydown", (e) => { if (e.key === "Escape" && !$("changelog").hidden) closeChangelog(); });

  $("btn-restart").addEventListener("click", () => openConfirm("reboot"));
  $("btn-shutdown").addEventListener("click", () => openConfirm("poweroff"));
  $("confirm-cancel").addEventListener("click", () => { $("confirm").hidden = true; pendingPower = null; });
  $("confirm-ok").addEventListener("click", async () => {
    $("confirm").hidden = true;
    if (!pendingPower) return;
    try { if (await postJSON("/api/power", { action: pendingPower, confirm: true })) toast("OK", true); }
    catch (err) { toast(err.message); }
    pendingPower = null;
  });
}
function openConfirm(action) {
  pendingPower = action;
  setText("confirm-text", t(action === "poweroff" ? "confirm_shutdown" : "confirm_restart"));
  $("confirm").hidden = false;
}

/* ---------- curve editor (edits the active mode's CPU or System curve) ---------- */
function setEditDomainButtons() {
  $("ed-cpu").classList.toggle("on", editDomain === "cpu");
  $("ed-sys").classList.toggle("on", editDomain === "sys");
}
function renderEditPoints() {
  $("ed-points").innerHTML = editPoints.map((pt, i) =>
    `<div class="ptrow" data-i="${i}">` +
    `<input type="number" class="pt-t" min="0" max="120" value="${pt.t}"><span class="u">°C</span>` +
    `<input type="number" class="pt-p" min="0" max="100" value="${pt.p}"><span class="u">%</span>` +
    `<button class="rm" aria-label="remove">×</button></div>`
  ).join("");
}
function drawEditPreview() {
  if (!last || !last.fan) return;
  drawPlot({
    cpu_curve: editDomain === "cpu" ? editPoints : (last.fan.cpu_curve || []),
    sys_curve: editDomain === "sys" ? editPoints : (last.fan.sys_curve || []),
    cpu_temp: last.fan.cpu_temp, sys_temp: last.fan.sys_temp,
  });
}
function loadEditPoints() {
  const c = last && last.fan ? (editDomain === "cpu" ? last.fan.cpu_curve : last.fan.sys_curve) : null;
  editPoints = (c && c.length ? c : [{ t: 0, p: 20 }, { t: 80, p: 100 }]).map((p) => ({ t: p.t, p: p.p }));
  renderEditPoints();
  drawEditPreview();
}
function enterEdit() {
  if (!last || !last.fan) return;
  editing = true;
  editMode = last.fan.mode || "default";
  editDomain = "cpu";
  setEditDomainButtons();
  loadEditPoints();
  $("curve-editor").hidden = false;
  $("curve-edit").hidden = true;
}
function exitEdit() {
  editing = false;
  $("curve-editor").hidden = true;
  $("curve-edit").hidden = false;
  if (last && last.fan) drawPlot(last.fan);
}
function wireEditor() {
  $("curve-edit").addEventListener("click", enterEdit);
  $("curve-cancel").addEventListener("click", exitEdit);
  $("ed-cpu").addEventListener("click", () => { editDomain = "cpu"; setEditDomainButtons(); loadEditPoints(); });
  $("ed-sys").addEventListener("click", () => { editDomain = "sys"; setEditDomainButtons(); loadEditPoints(); });
  $("ed-add").addEventListener("click", () => {
    if (editPoints.length >= 12) { toast(t("curve_invalid")); return; }
    const lp = editPoints[editPoints.length - 1] || { t: 40, p: 50 };
    editPoints.push({ t: Math.min(120, lp.t + 5), p: lp.p });
    renderEditPoints();
    drawEditPreview();
  });
  $("ed-points").addEventListener("input", (e) => {
    const row = e.target.closest(".ptrow");
    if (!row) return;
    const i = +row.dataset.i;
    if (e.target.classList.contains("pt-t")) editPoints[i].t = parseInt(e.target.value || "0", 10);
    else if (e.target.classList.contains("pt-p")) editPoints[i].p = parseInt(e.target.value || "0", 10);
    drawEditPreview();
  });
  $("ed-points").addEventListener("click", (e) => {
    if (!e.target.classList.contains("rm")) return;
    if (editPoints.length <= 1) return;
    editPoints.splice(+e.target.closest(".ptrow").dataset.i, 1);
    renderEditPoints();
    drawEditPreview();
  });
  $("curve-save").addEventListener("click", async () => {
    const pts = editPoints.map((p) => ({ t: p.t | 0, p: p.p | 0 }));
    pts.sort((a, b) => a.t - b.t);
    const bad = pts.length < 1 || pts.length > 12 ||
      pts.some((p) => p.t < 0 || p.t > 120 || p.p < 0 || p.p > 100) ||
      pts.some((p, i) => i > 0 && p.t === pts[i - 1].t);
    if (bad) { toast(t("curve_invalid")); return; }
    try {
      if (!(await postJSON("/api/fan/mode", { mode: editMode, domain: editDomain, points: pts }))) return;
      toast(t("saved"), true);
      exitEdit();
    } catch (err) { toast(err.message); }
  });
}

/* ---------- poll ---------- */
async function tick() {
  try {
    const r = await fetch("/api/stats", { cache: "no-store" });
    if (!r.ok) throw new Error();
    const s = await r.json();
    setOnline(true);
    render(s);
  } catch {
    setOnline(false);
  }
}
function startPolling() {
  tick();
  setInterval(() => { if (!document.hidden) tick(); }, POLL_MS);
  document.addEventListener("visibilitychange", () => { if (!document.hidden) tick(); });
}

buildSelects();
buildTimePickers();
applyI18n();
wireControls();
wireEditor();
startPolling();
