// ATS Mini Radio - Web Control JavaScript

const POLL_VISIBLE = 1000;
const POLL_HIDDEN = 5000;
const STATUS_TIMEOUT = 5000;
const HISTORY_MS = 120000;
const MEMORY_REFRESH_MS = 15000;
const RSSI_MAX = 80;
const SNR_MAX = 40;
const VOLUME_MAX = 63;
const DASH = '—';

// Device settings exposed by /api/set. `key` = field in /api/status shown next to the
// control (null = the radio does not report it, the value is only visible on the device).
// Step and bandwidth live in the Receiver panel.
const SETTINGS = [
    { name: 'squelch',     label: 'Squelch',     key: 'squelch' },
    { name: 'agc',         label: 'AGC / ATTN',  key: 'agc' },
    { name: 'brightness',  label: 'Brightness',  key: 'brightness' },
    { name: 'theme',       label: 'Theme',       key: 'theme' },
    { name: 'avc',         label: 'AVC',         key: null },
    { name: 'softmute',    label: 'SoftMute',    key: null },
    { name: 'rds',         label: 'RDS',         key: null },
    { name: 'utc',         label: 'UTC Offset',  key: null },
    { name: 'fmregion',    label: 'FM Region',   key: null },
    { name: 'ui',          label: 'UI Layout',   key: null },
    { name: 'sleep',       label: 'Sleep',       key: null },
    { name: 'calibration', label: 'Calibration', key: null },
    { name: 'zoom',        label: 'Zoom',        key: null },
    { name: 'scroll',      label: 'Scroll Dir',  key: null },
];

// `url` builds the request for a direction ('up' | 'down')
const SELECTORS = [
    { label: 'Band',      key: 'band',      url: d => `/api/band?dir=${d}` },
    { label: 'Mode',      key: 'mode',      url: d => `/api/mode?dir=${d}` },
    { label: 'Bandwidth', key: 'bandwidth', url: d => `/api/bandwidth?dir=${d}` },
    { label: 'Step',      key: 'step',      url: d => `/api/set?name=step&dir=${d}` },
];

const MODES = ['FM', 'LSB', 'USB', 'AM']; // order of `mode` in the memory list

// Lists copied from the ats-mini-pro firmware (Menu.cpp); the radio does not send them.
// Position = index for /api/band?index=N, followed by the band limits.
const BANDS = [
    ['VHF', 6400, 10800], ['ALL', 150, 30000], ['11M', 25600, 26100], ['13M', 21500, 21900],
    ['15M', 18900, 19100], ['16M', 17400, 18100], ['19M', 15100, 15900], ['22M', 13500, 13900],
    ['25M', 11000, 13000], ['31M', 9000, 11000], ['41M', 7000, 9000], ['49M', 5000, 7000],
    ['60M', 4000, 5100], ['75M', 3500, 4000], ['90M', 3000, 3500], ['MW3', 1700, 3500],
    ['MW2', 495, 1701], ['MW1', 150, 1800], ['160M', 1800, 2000], ['80M', 3500, 4000],
    ['40M', 7000, 7300], ['30M', 10000, 10200], ['20M', 14000, 14400], ['17M', 18000, 18200],
    ['15M', 21000, 21500], ['12M', 24800, 25000], ['10M', 28000, 29700], ['CB', 25000, 28000],
];
const SSB_BANDWIDTHS = ['0.5k', '1.0k', '1.2k', '2.2k', '3.0k', '4.0k'];
const BANDWIDTHS = {
    FM: ['Auto', '110k', '84k', '60k', '40k'],
    LSB: SSB_BANDWIDTHS,
    USB: SSB_BANDWIDTHS,
    AM: ['1.0k', '1.8k', '2.0k', '2.5k', '3.0k', '4.0k', '6.0k'],
};

const $ = id => document.getElementById(id);

let status = null;          // last status received from the radio
let online = false;
let isSeeking = false;
let history = [];           // { t, rssi, snr, gap }
let historyGap = false;
let pollTimer = null;
let polling = false;
let commandSeq = 0;         // a poll that overlaps a command is stale and ignored
let commandChain = Promise.resolve();
let pendingCommands = 0;
let memoryLoadedAt = 0;
let memoryLoading = false;
let toastTimer = null;
let volumeDragging = false;
let memoryList = [];
let slotTouched = false;    // the user chose a memory slot by hand
let mutedFrom = null;       // volume to restore after mute

// Rapid presses are merged: only the latest value is sent to the radio
const tuneSender = latestSender(f => `/api/tune?freq=${f}`, 'tune',
    () => { if (status) { updateFrequency(status); updateDial(status); } });
const volumeSender = latestSender(v => `/api/volume?level=${v}`, 'change the volume',
    () => { if (status && !volumeDragging) updateVolumeDisplay(volumeSender.value ?? status.volume); });

document.addEventListener('DOMContentLoaded', () => {
    buildSelectors();
    buildChoices();
    buildSettingsPanel();
    bindControls();
    initVolumeKnob();
    initFrequencyEditor();
    initWheel();
    initShortcuts();
    initScope();
    setControlsEnabled(false);
    initTabs();
    // Canvases take the space the layout leaves them, so redraw whenever that changes
    const resized = new ResizeObserver(() => { drawHistory(); drawScope(); });
    ['spectrum', 'history'].forEach(id => resized.observe($(id)));
    document.addEventListener('visibilitychange', () => {
        if (!document.hidden) schedulePoll(0);
    });
    setInterval(drawHistory, 1000);
    poll();
});

// ---- Building the page ----

// Narrow screens show one section at a time (see style.css)
function initTabs() {
    const tabs = [...document.querySelectorAll('.tabs [data-tab]')];
    tabs.forEach(tab => tab.addEventListener('click', () => {
        document.body.dataset.tab = tab.dataset.tab;
        tabs.forEach(t => t.setAttribute('aria-pressed', String(t === tab)));
    }));
    $('settings-button').addEventListener('click', () => $('settings-dialog').showModal());
}

function stepperRow(cls, label, valueId) {
    return `
        <div class="${cls}">
            <span class="setting-label">${label}</span>
            <button type="button" class="btn step-btn" data-ctl data-dir="down" aria-label="${label} previous">&#9664;</button>
            <span class="setting-value" id="${valueId}">${DASH}</span>
            <button type="button" class="btn step-btn" data-ctl data-dir="up" aria-label="${label} next">&#9654;</button>
        </div>`;
}

function buildSelectors() {
    const box = $('selectors');
    box.innerHTML = SELECTORS.map(s => stepperRow('setting-row', s.label, `sel-${s.key}`)).join('');
    [...box.children].forEach((row, i) => {
        row.querySelectorAll('[data-dir]').forEach(btn =>
            btn.addEventListener('click', () => sendControl(SELECTORS[i].url(btn.dataset.dir))));
    });
}

// One-tap buttons for band, mode and bandwidth, placed under their ◀ ▶ rows
function buildChoices() {
    const [bandRow, modeRow, bwRow] = $('selectors').children;
    const group = (row, id, label) => {
        row.insertAdjacentHTML('afterend', `<div class="choices" id="${id}" role="group" aria-label="${label}"></div>`);
        return $(id);
    };
    fillChoices(group(bandRow, 'band-choices', 'Choose band'), BANDS.map(b => b[0]), selectBand);
    fillChoices(group(modeRow, 'mode-choices', 'Choose mode'), MODES, i => selectMode(MODES[i]));
    group(bwRow, 'bw-choices', 'Choose bandwidth');
}

function fillChoices(box, labels, onPick) {
    box.replaceChildren(...labels.map((label, i) => {
        const btn = document.createElement('button');
        btn.type = 'button';
        btn.className = 'btn choice';
        btn.dataset.ctl = '';
        btn.textContent = label;
        btn.addEventListener('click', () => {
            btn.classList.add('pending');
            onPick(i).finally(() => btn.classList.remove('pending'));
        });
        return btn;
    }));
}

async function selectBand(index) {
    const ok = await sendControl(`/api/band?index=${index}`, 'change the band');
    if (ok && status.band !== BANDS[index][0]) {
        toast(`The radio switched to ${status.band}: its band list differs. Use the ◀ ▶ buttons.`, 'error');
    }
}

// The radio only steps through LSB → USB → AM, so any of the other two is one step away
function selectMode(mode) {
    if (!status || status.mode === mode) return Promise.resolve();
    const ring = ['LSB', 'USB', 'AM'];
    const up = ring[(ring.indexOf(status.mode) + 1) % 3] === mode;
    return sendControl(`/api/mode?dir=${up ? 'up' : 'down'}`, 'change the mode');
}

async function selectBandwidth(index) {
    const list = BANDWIDTHS[status.mode];
    const from = list.indexOf(status.bandwidth);
    if (from < 0 || from === index) return;
    let steps = (index - from + list.length) % list.length;
    let dir = 'up';
    if (steps > list.length / 2) { steps = list.length - steps; dir = 'down'; }
    while (steps--) {
        if (!await sendControl(`/api/bandwidth?dir=${dir}`, 'change the bandwidth')) return;
    }
}

function updateChoices(data) {
    const mark = (btn, on) => btn.setAttribute('aria-pressed', String(on));
    // "15M" exists twice, so the band limits are compared too
    const exact = BANDS.findIndex(b => b[0] === data.band && b[1] === data.bandMin && b[2] === data.bandMax);
    const band = exact >= 0 ? exact : BANDS.findIndex(b => b[0] === data.band);
    [...$('band-choices').children].forEach((btn, i) => mark(btn, i === band));
    [...$('mode-choices').children].forEach((btn, i) => {
        const mode = MODES[i];
        mark(btn, mode === data.mode);
        btn.toggleAttribute('data-unavailable', data.mode === 'FM' ? mode !== 'FM' : mode === 'FM');
    });
    const list = BANDWIDTHS[data.mode] || [];
    const box = $('bw-choices');
    if (box.dataset.mode !== data.mode) {
        box.dataset.mode = data.mode;
        fillChoices(box, list, selectBandwidth);
    }
    [...box.children].forEach((btn, i) => mark(btn, list[i] === data.bandwidth));
}

function buildSettingsPanel() {
    const panel = $('settings-panel');
    panel.innerHTML = SETTINGS.map(s => stepperRow('setting-row', s.label, `set-val-${s.name}`)).join('');
    [...panel.children].forEach((row, i) => {
        const s = SETTINGS[i];
        if (!s.key) {
            const value = row.querySelector('.setting-value');
            value.textContent = 'on radio';
            value.classList.add('muted');
        }
        row.querySelectorAll('[data-dir]').forEach(btn => btn.addEventListener('click',
            () => sendControl(`/api/set?name=${encodeURIComponent(s.name)}&dir=${btn.dataset.dir}`)));
    });
}

function bindControls() {
    document.querySelectorAll('[data-seek]').forEach(btn =>
        btn.addEventListener('click', () => seekStation(btn.dataset.seek)));
    document.querySelectorAll('[data-tune]').forEach(btn =>
        btn.addEventListener('click', () => tuneByStep(Number(btn.dataset.tune))));
    document.querySelectorAll('[data-vol]').forEach(btn =>
        btn.addEventListener('click', () => changeVolume(Number(btn.dataset.vol))));
    $('mute').addEventListener('click', toggleMute);
    $('autoscan').addEventListener('click', autoScan);
    $('tune-form').addEventListener('submit', e => { e.preventDefault(); tuneToFreq(); });
    $('memory-form').addEventListener('submit', e => { e.preventDefault(); saveMemory(); });
    $('memory-slot').addEventListener('input', () => { slotTouched = true; });
}

// ---- Polling ----

async function fetchJson(url, timeout) {
    const abort = new AbortController();
    const timer = timeout ? setTimeout(() => abort.abort(), timeout) : null;
    try {
        const response = await fetch(url, { cache: 'no-store', signal: abort.signal });
        let data;
        try {
            data = await response.json();
        } catch (e) {
            if (e.name === 'AbortError') throw e;
            throw new Error(`HTTP ${response.status}`);
        }
        if (!response.ok || data.error) {
            const error = new Error(String(data.error || `HTTP ${response.status}`));
            error.status = response.status;
            throw error;
        }
        return data;
    } finally {
        clearTimeout(timer);
    }
}

function schedulePoll(delay) {
    clearTimeout(pollTimer);
    if (!polling) pollTimer = setTimeout(poll, delay);
}

async function poll() {
    if (polling) return;
    polling = true;
    const seq = commandSeq;
    try {
        // The radio cannot answer while it is seeking or running a command
        if (!isSeeking && !pendingCommands) {
            const data = await fetchJson('/api/status', STATUS_TIMEOUT);
            if (seq === commandSeq && !isSeeking) {
                applyStatus(data, true);
                if (Date.now() - memoryLoadedAt > MEMORY_REFRESH_MS) loadMemory();
            }
        }
    } catch (error) {
        if (seq === commandSeq && !isSeeking) setOnline(false);
    } finally {
        polling = false;
        schedulePoll(document.hidden ? POLL_HIDDEN : POLL_VISIBLE);
    }
}

function setOnline(value) {
    const changed = value !== online;
    online = value;
    document.body.classList.toggle('offline', !value);
    $('connection-status').classList.toggle('disconnected', !value);
    $('connection-text').textContent = value ? 'Connected' : 'No connection to radio';
    $('offline-banner').hidden = value;
    if (!value) {
        historyGap = true;
        if (!status) $('offline-banner').textContent = 'No connection to radio. Retrying automatically.';
    } else if (changed) {
        memoryLoadedAt = 0;
        $('offline-banner').textContent =
            'No connection to radio. Showing the last received values, retrying automatically.';
    }
    setControlsEnabled(value);
}

function setControlsEnabled(enabled) {
    const ssb = status && /SB$/.test(status.mode);
    document.querySelectorAll('[data-ctl], [data-mem], .memory-list button').forEach(el => {
        el.disabled = !enabled || isSeeking || el.hasAttribute('data-unavailable');
    });
    $('frequency-value').setAttribute('aria-disabled', String(!enabled || isSeeking));
    if (!enabled || isSeeking) closeFrequencyEditor();
    updateMute();
    $('scan-span').disabled = !enabled || isSeeking;
    document.querySelectorAll('[data-seek]').forEach(btn => {
        btn.disabled = !enabled || isSeeking || Boolean(ssb);
        btn.title = ssb ? 'Seek is not available in SSB mode' : '';
    });
    $('volume-control').setAttribute('aria-disabled', String(!enabled || isSeeking));
}

// ---- Display ----

const has = v => v !== undefined && v !== null && v !== '';
const text = (id, value) => { $(id).textContent = has(value) ? value : DASH; };
const isNumber = v => has(v) && Number.isFinite(Number(v));

function applyStatus(data, sample) {
    status = data;
    updateChoices(data);
    setOnline(true);
    updateMemoryMarks();

    $('firmware').textContent = data.firmware || '';
    $('updated').textContent = new Date().toLocaleTimeString([], { hour12: false });

    const station = $('station-name');
    station.textContent = data.stationName || DASH;

    updateFrequency(data);
    text('band-value', data.band);
    text('mode-value', data.mode);
    text('step-value', data.step);
    text('bw-value', data.bandwidth);
    text('agc-value', data.agc);
    text('squelch-value', data.squelch);
    text('bfo-value', /SB$/.test(data.mode) && has(data.bfo) ? data.bfo : null);
    text('vol-readout', data.volume);

    SELECTORS.forEach(s => text(`sel-${s.key}`, data[s.key]));
    SETTINGS.forEach(s => { if (s.key) text(`set-val-${s.name}`, data[s.key]); });

    updateDial(data);
    updateMeters(data);
    updateTopbar(data);
    updateTuneControls(data);
    updateScope(data);

    if (!volumeDragging && volumeSender.value === null) updateVolumeDisplay(data.volume);
    if (Number(data.volume) > 0 && volumeSender.value === null) mutedFrom = null;
    updateMute();

    // Only polled readings go into the graph
    if (sample && isNumber(data.rssi) && isNumber(data.snr)) {
        history.push({ t: Date.now(), rssi: Number(data.rssi), snr: Number(data.snr), gap: historyGap });
        historyGap = false;
        drawHistory();
    }
}

// Frequency in FM is reported in 10 kHz units, otherwise in kHz (plus BFO in Hz)
function updateFrequency(data) {
    const isFM = data.mode === 'FM';
    let value = DASH;
    const frequency = tuneSender.value ?? data.frequency;
    if (isNumber(frequency)) {
        value = isFM
            ? (frequency / 100).toFixed(2)
            : (Number(frequency) + (Number(data.bfo) || 0) / 1000).toFixed(3);
    }
    const el = $('frequency-value');
    if (el.dataset.value !== value) {
        el.dataset.value = value;
        el.setAttribute('aria-label', `Frequency ${value} ${isFM ? 'MHz' : 'kHz'}. Press to type a new one`);
        el.innerHTML = [...value].map(c =>
            `<span class="${/\d/.test(c) ? 'freq-digit' : 'freq-separator'}">${c}</span>`).join('');
    }
    $('frequency-unit').textContent = value === DASH ? '' : (isFM ? 'MHz' : 'kHz');
}

function updateDial(data) {
    const { bandMin: min, bandMax: max } = data;
    const frequency = tuneSender.value ?? data.frequency;
    const valid = isNumber(min) && isNumber(max) && isNumber(frequency) && max > min;
    const show = v => data.mode === 'FM' ? (v / 100).toFixed(1) : String(Math.round(v));
    $('dial-min').textContent = valid ? show(min) : DASH;
    $('dial-mid').textContent = valid ? show((min + max) / 2) : '';
    $('dial-max').textContent = valid ? show(max) : DASH;
    const pointer = $('dial-pointer');
    pointer.hidden = !valid;
    if (valid) pointer.style.left = `${Math.min(100, Math.max(0, (frequency - min) / (max - min) * 100))}%`;
}

function updateMeters(data) {
    for (const [name, max] of [['rssi', RSSI_MAX], ['snr', SNR_MAX]]) {
        const valid = isNumber(data[name]);
        const percent = valid ? Math.min(100, Math.max(0, data[name] / max * 100)) : 0;
        // The bar is revealed from the left so the colour zones stay in place on the scale
        $(`${name}-fill`).style.clipPath = `inset(0 ${100 - percent}% 0 0)`;
        text(`${name}-value`, data[name]);
    }
}

function updateTopbar(data) {
    // wifiStatus: 2 = joined a network, 1 = own access point with a client
    const wifi = $('wifi-chip');
    const showWifi = Boolean(data.ssid) && data.wifiStatus > 0;
    wifi.hidden = !showWifi;
    if (showWifi) {
        wifi.textContent = `${data.wifiStatus === 1 ? 'AP' : 'Wi-Fi'} ${data.ssid}`;
        wifi.title = data.ip || '';
    }

    const volts = Number(data.battery);
    const chip = $('battery-chip');
    chip.hidden = !(volts > 0);
    if (volts > 0) {
        const percent = Math.min(100, Math.max(0, (volts - 3.2) * 100)); // 3.2 V = 0%, 4.2 V = 100%
        $('battery-voltage').textContent = `${volts.toFixed(2)} V`;
        $('battery-level').style.width = `${percent}%`;
        chip.classList.toggle('low', percent <= 20);
        chip.classList.toggle('mid', percent > 20 && percent <= 50);
    }
}

// Step text from the radio ("10k", "1M", "25") -> size of one STEP press in tuning units.
// /api/tune takes whole units only, so finer SSB steps move by 1 kHz.
function stepUnits(data) {
    const match = /^([\d.]+)\s*([kM]?)/.exec(data.step || '');
    if (!match) return null;
    const hz = Number(match[1]) * ({ k: 1000, M: 1000000 }[match[2]] || 1);
    return Math.max(1, Math.round(hz / (data.mode === 'FM' ? 10000 : 1000)));
}

function updateTuneControls(data) {
    const isFM = data.mode === 'FM';
    const units = stepUnits(data);
    const khz = units === null ? null : units * (isFM ? 10 : 1);
    const label = khz === null ? 'STEP' : khz >= 1000 ? `${khz / 1000} MHz` : `${khz} kHz`;
    $('tune-down').textContent = `− ${label}`;
    $('tune-up').textContent = `+ ${label}`;
    $('tune-input').placeholder = isFM ? 'MHz' : 'kHz';
}

// ---- Signal history ----

function drawHistory() {
    const canvas = $('history');
    const width = canvas.clientWidth;
    const height = canvas.clientHeight;
    if (!width || !height) return;

    const ratio = window.devicePixelRatio || 1;
    if (canvas.width !== Math.round(width * ratio) || canvas.height !== Math.round(height * ratio)) {
        canvas.width = Math.round(width * ratio);
        canvas.height = Math.round(height * ratio);
    }
    const ctx = canvas.getContext('2d');
    ctx.setTransform(ratio, 0, 0, ratio, 0, 0);
    ctx.clearRect(0, 0, width, height);

    const css = getComputedStyle(document.documentElement);
    ctx.strokeStyle = css.getPropertyValue('--grid');
    ctx.lineWidth = 1;
    ctx.beginPath();
    for (let i = 1; i < 4; i++) {
        const y = Math.round(height * i / 4) + 0.5;
        ctx.moveTo(0, y);
        ctx.lineTo(width, y);
        const x = Math.round(width * i / 4) + 0.5;  // every 30 s
        ctx.moveTo(x, 0);
        ctx.lineTo(x, height);
    }
    ctx.stroke();

    // While offline the graph is frozen at the last reading
    const now = online || !history.length ? Date.now() : history[history.length - 1].t;
    history = history.filter(p => now - p.t <= HISTORY_MS);

    for (const [name, max, color] of [['rssi', RSSI_MAX, '--accent'], ['snr', SNR_MAX, '--snr']]) {
        ctx.strokeStyle = ctx.fillStyle = css.getPropertyValue(color).trim();
        ctx.lineWidth = 1.5;
        ctx.lineJoin = 'round';
        ctx.beginPath();
        let prev = null;
        for (const p of history) {
            const x = width - (now - p.t) / HISTORY_MS * width;
            const y = height - 2 - Math.min(1, Math.max(0, p[name] / max)) * (height - 4);
            if (!prev || p.gap || p.t - prev.t > 12000) {
                ctx.moveTo(x, y);
                ctx.lineTo(x + 1, y);
            } else {
                ctx.lineTo(x, y);
            }
            prev = p;
        }
        ctx.stroke();
    }
}

// ---- Commands ----

function toast(message, type, ms = 4000) {
    const el = $('status-message');
    clearTimeout(toastTimer);
    el.textContent = message;
    el.className = `toast show ${type || ''}`;
    if (ms) toastTimer = setTimeout(() => { el.className = 'toast'; }, ms);
}

const canControl = () => online && !isSeeking && Boolean(status);

function reason(error) {
    if (error.name === 'AbortError') return 'the radio did not answer in time';
    if (error.name === 'TypeError') return 'the radio cannot be reached';
    if (error.status === 503) return 'no connection to the radio';
    return error.message;
}

// Commands run one at a time; each reply is the new status of the radio
function enqueue(endpoint, action) {
    commandSeq++;
    pendingCommands++;
    const run = async () => {
        try {
            applyStatus(await fetchJson(endpoint, 35000), false);
            return true;
        } catch (error) {
            toast(`Could not ${action}: ${reason(error)}`, 'error');
            tuneSender.cancel();
            volumeSender.cancel();
            schedulePoll(0); // show what the radio is really set to
            return false;
        } finally {
            pendingCommands--;
            commandSeq++;
        }
    };
    commandChain = commandChain.then(run);
    return commandChain;
}

// Values still waiting to be sent go first, so the order of actions is kept
function sendControl(endpoint, action = 'change the setting') {
    tuneSender.flush(true);
    volumeSender.flush(true);
    return enqueue(endpoint, action);
}

function latestSender(url, action, redraw) {
    let target = null, sent = null, timer = null, since = 0, busy = 0;

    function flush(force) {
        clearTimeout(timer);
        timer = null;
        if (target === null || target === sent || (busy && !force)) return commandChain;
        const value = sent = target;
        busy++;
        return enqueue(url(value), action).then(ok => {
            busy--;
            if (target === value) {
                target = sent = null;
                redraw();
            } else if (!timer) {
                flush();
            }
            return ok;
        });
    }

    return {
        get value() { return target; },
        set(value) {
            if (target === null || target === sent) since = Date.now();
            target = value;
            redraw();
            clearTimeout(timer);
            // Wait for a short pause, but never longer than 0.8 s while the wheel keeps turning
            timer = setTimeout(flush, Math.max(0, Math.min(250, since + 800 - Date.now())));
        },
        flush,
        cancel() {
            clearTimeout(timer);
            timer = null;
            target = sent = null;
            redraw();
        },
    };
}

async function seekStation(direction) {
    if (!canControl() || /SB$/.test(status.mode)) return;
    const flushed = [tuneSender.flush(true), volumeSender.flush(true)];
    isSeeking = true;
    commandSeq++;
    setControlsEnabled(online);
    document.body.classList.add('seeking');
    const label = direction === 'next' ? 'up' : 'down';
    const started = Date.now();
    const tick = () => {
        const s = Math.floor((Date.now() - started) / 1000);
        $('seek-time').textContent = `${Math.floor(s / 60)}:${String(s % 60).padStart(2, '0')}`;
    };
    $('seek-label').textContent = `Seeking ${label}…`;
    $('seek-state').hidden = false;
    tick();
    const seekTimer = setInterval(tick, 500);
    toast(`Seeking ${label}… The radio does not answer until it finishes.`, 'seeking');
    try {
        await Promise.all(flushed);
        await commandChain;
        // Seek may block for minutes
        const result = await fetchJson(`/api/seek?dir=${direction}`, 600000);
        applyStatus(result, false);
        toast(`Seek finished: ${result.frequencyDisplay || $('frequency-value').dataset.value}`, 'success');
    } catch (error) {
        toast(`Seek failed: ${reason(error)}`, 'error');
    } finally {
        clearInterval(seekTimer);
        $('seek-state').hidden = true;
        isSeeking = false;
        commandSeq++;
        document.body.classList.remove('seeking');
        setControlsEnabled(online);
        schedulePoll(0);
    }
}

function tuneByStep(direction) {
    const units = status && stepUnits(status);
    if (!canControl() || units === null || !isNumber(status.frequency)) return;
    const from = tuneSender.value ?? status.frequency;
    const freq = Math.min(status.bandMax, Math.max(status.bandMin, from + direction * units));
    if (freq === from) return toast('Band edge reached', '', 2000);
    tuneSender.set(freq);
}

// Typed value (MHz in FM, kHz otherwise) -> send it, or explain what is wrong
function submitFrequency(raw) {
    if (!canControl() || !raw.trim()) return false;
    const value = Number(raw.trim().replace(',', '.'));
    const isFM = status.mode === 'FM';
    const unit = isFM ? 'MHz' : 'kHz';
    if (!Number.isFinite(value)) {
        toast(`Enter a number in ${unit}`, 'error');
        return false;
    }
    // In SSB the radio keeps its fine offset (BFO), so it is taken out of the typed value
    const freq = Math.round(isFM ? value * 100 : value - (Number(status.bfo) || 0) / 1000);
    if (isNumber(status.bandMin) && isNumber(status.bandMax) &&
        (freq < status.bandMin || freq > status.bandMax)) {
        const show = v => isFM ? (v / 100).toFixed(1) : String(v);
        toast(`Out of band: enter ${show(status.bandMin)} – ${show(status.bandMax)} ${unit}`, 'error');
        return false;
    }
    tuneSender.set(freq);
    tuneSender.flush();
    return true;
}

function tuneToFreq() {
    const input = $('tune-input');
    if (submitFrequency(input.value)) {
        input.value = '';
        input.blur();
    }
}

function initFrequencyEditor() {
    const display = $('frequency-value');
    const form = $('freq-editor');
    const input = $('freq-edit');
    const open = () => {
        if (!canControl()) return;
        input.value = display.dataset.value;
        display.hidden = true;
        form.hidden = false;
        input.focus();
        input.select();
    };
    display.addEventListener('click', open);
    display.addEventListener('keydown', e => {
        if (e.key !== 'Enter' && e.key !== ' ') return;
        e.preventDefault();
        open();
    });
    form.addEventListener('submit', e => {
        e.preventDefault();
        if (submitFrequency(input.value)) closeFrequencyEditor(true);
    });
    input.addEventListener('keydown', e => { if (e.key === 'Escape') closeFrequencyEditor(true); });
    // Keep the focus in the field while OK is pressed
    form.querySelector('button').addEventListener('pointerdown', e => e.preventDefault());
    form.addEventListener('focusout', e => { if (!form.contains(e.relatedTarget)) closeFrequencyEditor(); });
}

function closeFrequencyEditor(refocus) {
    const form = $('freq-editor');
    if (form.hidden) return;
    form.hidden = true;
    $('frequency-value').hidden = false;
    if (refocus) $('frequency-value').focus();
}

function initWheel() {
    const wheel = (element, onStep) => {
        let sum = 0;
        element.addEventListener('wheel', e => {
            if (e.ctrlKey || !canControl()) return; // leave page zoom alone
            e.preventDefault();
            sum += e.deltaY * (e.deltaMode === 1 ? 40 : 1);
            if (Math.abs(sum) < 40) return;
            onStep(sum < 0 ? 1 : -1);
            sum = 0;
        }, { passive: false });
    };
    wheel(document.querySelector('.frequency-display'), tuneByStep);
    wheel($('volume-control'), changeVolume);
}

// ---- Auto-scan ----

// Sweep the current band and store found stations into memory; the radio is busy meanwhile
async function autoScan() {
    if (!canControl()) return;
    if (!confirm('Auto-scan the current band and save found stations to memory?')) return;
    const flushed = [tuneSender.flush(true), volumeSender.flush(true)];
    isSeeking = true;
    commandSeq++;
    setControlsEnabled(online);
    toast('Auto-scanning band → memory… The radio does not answer until it finishes.', 'seeking', 0);
    try {
        await Promise.all(flushed);
        await commandChain;
        const result = await fetchJson('/api/autoscan', 600000);
        toast(`Auto-scan done: ${result.found} station(s) saved`, 'success');
        memoryLoadedAt = 0;
    } catch (error) {
        toast(`Auto-scan failed: ${reason(error)}`, 'error');
    } finally {
        isSeeking = false;
        commandSeq++;
        setControlsEnabled(online);
        schedulePoll(0);
    }
}

// ---- Spectrum and found signals ----
// The SI4732 is not an SDR: the radio steps through the range, measuring one
// frequency at a time (/api/scan), and the page draws what it has measured so far.

const SCAN_MAX_POINTS = 500;        // SWEEP_MAX in the firmware
const SCAN_STEPS = [1, 2, 5, 10, 20, 25, 50, 100, 200, 500];
const ZOOM_MIN_STEPS = 10;          // the closest view shows this many scan steps
const PEAK_OVER_FLOOR = 6;          // dB above the local noise that count as a signal

let sweep = null;                   // { key, from, step, count, rssi, snr }
let view = null;                    // zoomed part [lo, hi] of the sweep, in tuning units
let sweepRun = null;                // promise of the running scan
let sweepStopAsked = false;
let hoverIndex = null;

const unitText = (units, mode) => mode === 'FM' ? (units / 100).toFixed(2) : String(Math.round(units));
const rangeKey = (from, step, count) => `${status.band}/${status.mode}/${from}/${step}/${count}`;

function fullRange() {
    const { from, step, count } = sweep || scanRange();
    return [from, from + (step * (count - 1) || 1)];
}

const viewRange = () => view || fullRange();

// Scale the visible part, keeping the frequency `anchor` where it is on screen
function zoomAt(anchor, factor) {
    if (!sweep) return;
    const [min, max] = fullRange();
    const [lo, hi] = viewRange();
    const width = Math.max(Math.min(max - min, sweep.step * ZOOM_MIN_STEPS), (hi - lo) * factor);
    if (width >= max - min) view = null;
    else {
        const start = Math.max(min, Math.min(max - width, anchor - (anchor - lo) * width / (hi - lo)));
        view = [start, start + width];
    }
    drawScope();
}

function zoomButton(factor) {
    const [lo, hi] = viewRange();
    const tuned = tuneSender.value ?? status.frequency;
    if (tuned < lo || tuned > hi) return zoomAt((lo + hi) / 2, factor);
    // Bring the tuned frequency to the middle while zooming
    const half = (hi - lo) / 2;
    view = [tuned - half, tuned + half];
    zoomAt(tuned, factor);
}

function initScope() {
    $('scan-start').addEventListener('click', startScan);
    $('scan-stop').addEventListener('click', stopScan);
    $('zoom-in').addEventListener('click', () => zoomButton(0.5));
    $('zoom-out').addEventListener('click', () => zoomButton(2));
    $('zoom-all').addEventListener('click', () => { view = null; drawScope(); });
    window.addEventListener('pagehide', () => { if (sweepRun) navigator.sendBeacon('/api/scan?stop=1'); });
    $('found-list').addEventListener('click', e => {
        const item = e.target.closest('.found-item');
        if (item && online && status) tuneFromScope(Number(item.dataset.freq));
    });

    const canvas = $('spectrum');
    const pointers = new Map();     // fingers or the pressed mouse button: id -> x
    let dragged = false;            // a drag or a pinch must not end as a click
    let startX = 0;
    const freqAt = clientX => {
        const rect = canvas.getBoundingClientRect();
        const [lo, hi] = viewRange();
        return lo + (clientX - rect.left) / rect.width * (hi - lo);
    };
    const indexAt = e => Math.max(0, Math.min(sweep.count - 1,
        Math.round((freqAt(e.clientX) - sweep.from) / sweep.step)));
    const pan = dx => {
        if (!view) return;
        const [min, max] = fullRange();
        const width = view[1] - view[0];
        const start = Math.max(min, Math.min(max - width, view[0] - dx / canvas.clientWidth * width));
        view = [start, start + width];
    };
    const release = e => pointers.delete(e.pointerId);

    canvas.addEventListener('pointerdown', e => {
        if (e.button) return;
        if (!pointers.size) { dragged = false; startX = e.clientX; }
        pointers.set(e.pointerId, e.clientX);
        canvas.setPointerCapture(e.pointerId);
    });
    canvas.addEventListener('pointerup', release);
    canvas.addEventListener('pointercancel', release);
    canvas.addEventListener('lostpointercapture', release);
    canvas.addEventListener('pointermove', e => {
        if (!sweep) return;
        const before = pointers.get(e.pointerId);
        if (before !== undefined) {
            if (pointers.size === 2) {
                const other = [...pointers].find(([id]) => id !== e.pointerId)[1];
                const was = Math.max(20, Math.abs(before - other));
                const now = Math.max(20, Math.abs(e.clientX - other));
                dragged = true;
                pointers.set(e.pointerId, e.clientX);
                zoomAt(freqAt((e.clientX + other) / 2), was / now);
            } else {
                if (Math.abs(e.clientX - startX) > 6) dragged = true;
                if (dragged) {
                    pan(e.clientX - before);
                    pointers.set(e.pointerId, e.clientX);
                }
            }
        }
        hoverIndex = indexAt(e);
        drawScope();
    });
    canvas.addEventListener('pointerleave', () => { hoverIndex = null; drawScope(); });
    canvas.addEventListener('wheel', e => {
        if (!sweep) return;
        e.preventDefault();
        const unit = e.deltaMode ? 30 : 1;
        if (Math.abs(e.deltaX) > Math.abs(e.deltaY)) {
            pan(-e.deltaX * unit);
            drawScope();
        } else zoomAt(freqAt(e.clientX), Math.exp(e.deltaY * unit * 0.002));
    }, { passive: false });
    canvas.addEventListener('click', e => {
        if (dragged || !sweep || !online || !status) return;
        // A finger or a mouse rarely hits the top: take the strongest point nearby
        const [lo, hi] = viewRange();
        const reach = Math.ceil((hi - lo) / sweep.step * 8 / canvas.clientWidth);
        let best = indexAt(e);
        const at = best;
        for (let i = Math.max(0, at - reach); i <= Math.min(sweep.rssi.length - 1, at + reach); i++) {
            if (!(sweep.rssi[best] >= sweep.rssi[i])) best = i;
        }
        tuneFromScope(sweep.from + best * sweep.step);
    });
}

// Local maxima that stand out above the noise around them
function findSignals(levels) {
    const found = [];
    levels.forEach((v, i) => {
        for (let k = 1; k <= 2; k++) {
            if (levels[i - k] >= v || levels[i + k] > v) return;
        }
        const around = levels.slice(Math.max(0, i - 15), i + 16).sort((a, b) => a - b);
        if (v - around[Math.floor(around.length / 2)] >= PEAK_OVER_FLOOR) found.push(i);
    });
    return found;
}

// Buttons are updated in place, so a tap is not lost while the scan is running
function listSignals(signals, total) {
    const list = $('found-list');
    const unit = status.mode === 'FM' ? 'MHz' : 'kHz';
    const tuned = tuneSender.value ?? status.frequency;
    while (list.children.length > signals.length) list.lastChild.remove();
    while (list.children.length < signals.length) {
        const item = document.createElement('button');
        item.type = 'button';
        item.className = 'found-item';
        item.innerHTML = '<b></b><span></span><i></i>';
        list.append(item);
    }
    const top = Math.max(1, ...signals.map(i => sweep.rssi[i]));
    signals.forEach((i, n) => {
        const item = list.children[n];
        const freq = sweep.from + i * sweep.step;
        const [name, level, bar] = item.children;
        item.dataset.freq = freq;
        item.setAttribute('aria-current', String(freq === tuned));
        name.textContent = `${unitText(freq, status.mode)} ${unit}`;
        level.textContent = `${sweep.rssi[i]} dBµV · SNR ${sweep.snr[i]}`;
        bar.style.width = `${Math.max(0, sweep.rssi[i]) / top * 100}%`;
    });
    $('found-head').textContent = !sweep ? 'Signals found on the band are listed here'
        : signals.length < total ? `Signals in view: ${signals.length} of ${total}`
        : total ? `Signals found: ${total} · tap one to listen`
        : sweepRun ? 'Looking for signals…' : 'No signals stand out above the noise';
}

async function tuneFromScope(freq) {
    if (sweepRun) {
        sweepStopAsked = true;
        await stopScan();
        await sweepRun;
    }
    if (!canControl()) return;
    if (freq < status.bandMin || freq > status.bandMax) {
        return toast('This point is outside the current band', 'error');
    }
    tuneSender.set(freq);
    tuneSender.flush();
    toast(`Tuned to ${unitText(freq, status.mode)} ${status.mode === 'FM' ? 'MHz' : 'kHz'}`, 'success', 2000);
}

// Span choices depend on the mode (FM tuning units are 10 kHz, otherwise 1 kHz)
function updateScope(data) {
    const select = $('scan-span');
    const fm = data.mode === 'FM';
    if (select.dataset.fm !== String(fm)) {
        select.dataset.fm = String(fm);
        const spans = fm ? [[0, 'Whole band'], [600, '6 MHz'], [200, '2 MHz']]
            : [[0, 'Whole band'], [1000, '1 MHz'], [200, '200 kHz'], [50, '50 kHz']];
        select.replaceChildren(...spans.map(([v, label]) => new Option(label, v)));
    }
    // A picture of another band or mode would tune to the wrong place
    if (sweep && !sweepRun && sweep.key.split('/').slice(0, 2).join('/') !== `${data.band}/${data.mode}`) {
        sweep = null;
        view = null;
        $('scan-info').textContent = 'Press SCAN to draw the band';
    }
    drawScope();
}

function scanRange() {
    const { bandMin: min, bandMax: max, mode } = status;
    const span = Number($('scan-span').value);
    let lo = min, hi = max;
    if (span && span < max - min) {
        lo = Math.max(min, Math.min(max - span, status.frequency - Math.round(span / 2)));
        hi = lo + span;
    }
    // FM stations sit 100 kHz apart or more, so 50 kHz is fine enough
    const finest = mode === 'FM' ? 5 : 1;
    const step = SCAN_STEPS.find(s => s >= finest && (hi - lo) / s < SCAN_MAX_POINTS) || 500;
    const aligned = Math.ceil(lo / step) * step;
    const from = hi - aligned >= step ? aligned : lo;
    const count = Math.min(SCAN_MAX_POINTS, Math.floor((hi - from) / step) + 1);
    return { from, step, count };
}

function startScan() {
    if (!canControl() || sweepRun) return;
    sweepStopAsked = false;
    $('scan-stop').disabled = false;
    sweepRun = runScan().finally(() => {
        sweepRun = null;
        $('scan-stop').disabled = true;
    });
}

async function stopScan() {
    sweepStopAsked = true;
    try {
        await fetchJson('/api/scan?stop=1', STATUS_TIMEOUT);
    } catch (error) {
        toast(`Could not stop the scan: ${reason(error)}`, 'error');
    }
}

async function runScan() {
    const flushed = [tuneSender.flush(true), volumeSender.flush(true)];
    isSeeking = true;               // the radio takes no commands while it sweeps
    commandSeq++;
    setControlsEnabled(online);
    $('scan-note').classList.add('active');
    try {
        await Promise.all(flushed);
        await commandChain;
        do {
            const { from, step, count } = scanRange();
            const key = rangeKey(from, step, count);
            if (!sweep || sweep.key !== key) view = null;
            sweep = { key, from, step, count, rssi: [], snr: [] };
            let reply = await fetchJson(`/api/scan?from=${from}&step=${step}&count=${count}`, STATUS_TIMEOUT);
            let failures = 0;
            for (;;) {
                sweep.rssi.splice(reply.since, Infinity, ...reply.rssi);
                sweep.snr.splice(reply.since, Infinity, ...reply.snr);
                $('scan-info').textContent =
                    `Scanning ${Math.round(sweep.rssi.length / count * 100)}% · step ${step * (status.mode === 'FM' ? 10 : 1)} kHz`;
                drawScope();
                if (reply.state !== 'running') break;
                await new Promise(resolve => setTimeout(resolve, 500));
                if (sweepStopAsked) await fetchJson('/api/scan?stop=1', STATUS_TIMEOUT).catch(() => {});
                try {
                    reply = await fetchJson(`/api/scan?since=${sweep.rssi.length}`, STATUS_TIMEOUT);
                    failures = 0;
                } catch (error) {
                    if (++failures > 5) throw error;
                    reply = { state: 'running', since: sweep.rssi.length, rssi: [], snr: [] };
                }
            }
            if (reply.state !== 'done') sweepStopAsked = true;
            $('scan-info').textContent = `${reply.state === 'done' ? 'Scanned' : 'Stopped'} at ${
                new Date().toLocaleTimeString([], { hour12: false })} · step ${step * (status.mode === 'FM' ? 10 : 1)} kHz`;
        } while ($('scan-repeat').checked && !sweepStopAsked && !document.hidden && online);
    } catch (error) {
        const old = error.message === 'HTTP 404';
        toast(old ? 'Scan needs newer radio firmware' : `Scan failed: ${reason(error)}`, 'error');
        $('scan-info').textContent = 'Scan failed';
    } finally {
        isSeeking = false;
        commandSeq++;
        $('scan-note').classList.remove('active');
        setControlsEnabled(online);
        drawScope();
        schedulePoll(0);
    }
}

function fitCanvas(canvas) {
    const ratio = window.devicePixelRatio || 1;
    const width = canvas.clientWidth, height = canvas.clientHeight;
    if (canvas.width !== Math.round(width * ratio) || canvas.height !== Math.round(height * ratio)) {
        canvas.width = Math.round(width * ratio);
        canvas.height = Math.round(height * ratio);
    }
    const ctx = canvas.getContext('2d');
    ctx.setTransform(ratio, 0, 0, ratio, 0, 0);
    ctx.clearRect(0, 0, width, height);
    return { ctx, width, height };
}

function drawScope() {
    const { ctx, width, height } = fitCanvas($('spectrum'));
    if (!status) return;

    // Before the first scan the axis shows the range that SCAN would cover
    const { from, step } = sweep || scanRange();
    const [lo, hi] = viewRange();
    const span = hi - lo;
    const levels = sweep ? sweep.rssi : [];
    const ceil = Math.max(40, Math.ceil((levels.length ? Math.max(...levels) : 0) / 10 + 0.5) * 10);

    const base = height - 16;
    const xf = f => (f - lo) / span * width;
    const x = i => xf(from + i * step);
    const y = v => base - v / ceil * (base - 16);

    ctx.font = '10px ui-monospace, Menlo, Consolas, monospace';
    ctx.lineWidth = 1;
    ctx.strokeStyle = '#34343a';
    ctx.fillStyle = '#9a9aa2';
    ctx.beginPath();
    for (let v = 0; v < ceil; v += 10) {
        ctx.moveTo(0, Math.round(y(v)) + 0.5);
        ctx.lineTo(width, Math.round(y(v)) + 0.5);
        if (v) ctx.fillText(`${v}`, 3, y(v) - 2);
    }
    const ticks = width < 500 ? 4 : 8;
    for (let t = 0; t <= ticks; t++) {
        const tx = Math.round(t / ticks * (width - 1)) + 0.5;
        ctx.moveTo(tx, 0);
        ctx.lineTo(tx, base);
        ctx.textAlign = t === 0 ? 'left' : t === ticks ? 'right' : 'center';
        ctx.fillText(unitText(lo + span * t / ticks, status.mode), tx, height - 3);
    }
    ctx.stroke();

    if (levels.length) {
        const fill = ctx.createLinearGradient(0, 0, 0, base);
        fill.addColorStop(0, 'rgba(62, 166, 255, 0.75)');
        fill.addColorStop(1, 'rgba(62, 166, 255, 0.05)');
        ctx.beginPath();
        levels.forEach((v, i) => ctx[i ? 'lineTo' : 'moveTo'](x(i), y(v)));
        ctx.strokeStyle = '#d6ecff';
        ctx.stroke();
        ctx.lineTo(x(levels.length - 1), base);
        ctx.lineTo(x(0), base);
        ctx.fillStyle = fill;
        ctx.fill();
    }

    const at = xf(tuneSender.value ?? status.frequency);
    if (at >= 0 && at <= width) {
        ctx.fillStyle = 'rgba(255, 255, 255, 0.12)';
        ctx.fillRect(at - 6, 0, 12, base);
        ctx.fillStyle = '#ff3b30';
        ctx.fillRect(at - 0.5, 0, 1, base);
    }

    // Marks over the signals; the strongest ones get their frequency while there is room
    const all = findSignals(levels);
    const shown = all.filter(i => from + i * step >= lo && from + i * step <= hi);
    const taken = [];
    ctx.textAlign = 'center';
    ctx.fillStyle = '#ffd34d';
    [...shown].sort((a, b) => levels[b] - levels[a]).forEach(i => {
        const px = x(i), py = y(levels[i]) - 2;
        ctx.beginPath();
        ctx.moveTo(px, py);
        ctx.lineTo(px - 4, py - 5);
        ctx.lineTo(px + 4, py - 5);
        ctx.fill();
        const text = unitText(from + i * step, status.mode);
        const half = ctx.measureText(text).width / 2 + 3;
        const tx = Math.max(half, Math.min(width - half, px));
        const box = [tx - half, tx + half, Math.max(9, py - 7)];
        if (taken.some(t => box[0] < t[1] && box[1] > t[0] && Math.abs(box[2] - t[2]) < 11)) return;
        taken.push(box);
        ctx.fillText(text, tx, box[2]);
    });
    ctx.textAlign = 'left';

    const hovered = sweep && hoverIndex !== null && hoverIndex < levels.length;
    if (hovered) ctx.fillRect(x(hoverIndex), 0, 1, base);
    $('scan-cursor').textContent = hovered
        ? `${unitText(from + hoverIndex * step, status.mode)} ${status.mode === 'FM' ? 'MHz' : 'kHz'} · ${
            levels[hoverIndex]} dBµV · SNR ${sweep.snr[hoverIndex]}`
        : '';

    $('zoom-in').disabled = !sweep || span <= step * ZOOM_MIN_STEPS;
    $('zoom-out').disabled = $('zoom-all').disabled = !view;
    listSignals(shown, all.length);
}

// ---- Keyboard ----

function initShortcuts() {
    const help = $('shortcuts');
    $('help-button').addEventListener('click', () => help.showModal());
    document.addEventListener('keydown', e => {
        if (e.defaultPrevented || e.ctrlKey || e.metaKey || e.altKey || document.querySelector('dialog[open]')) return;
        if (e.target.closest('input, textarea, select, [contenteditable]')) return;
        if (e.key === '?') {
            e.preventDefault();
            help.showModal();
            return;
        }
        // The memory list scrolls with these keys
        if (e.target.closest('.memory-box') && /^(Arrow(Up|Down)|Page)/.test(e.key)) return;
        const action = {
            ArrowLeft: () => tuneByStep(-1),
            ArrowRight: () => tuneByStep(1),
            ArrowUp: () => changeVolume(1),
            ArrowDown: () => changeVolume(-1),
            PageUp: () => { if (!e.repeat) seekStation('next'); },
            PageDown: () => { if (!e.repeat) seekStation('prev'); },
            Enter: e.target === document.body ? () => $('frequency-value').click() : null,
        }[e.key];
        if (!action) return;
        e.preventDefault();
        action();
    });
}

// ---- Volume ----

function updateVolumeDisplay(volume) {
    const valid = isNumber(volume);
    const v = valid ? Math.max(0, Math.min(VOLUME_MAX, Number(volume))) : 0;
    text('volume-value', valid ? v : null);
    // pathLength=100, 270° track = 75 units
    $('volume-arc-fill').style.strokeDasharray = `${(v / VOLUME_MAX * 75).toFixed(2)} 100`;
    $('volume-arc-fill').style.visibility = v ? '' : 'hidden';
    $('volume-knob').style.transform = `translate(-50%, -50%) rotate(${v / VOLUME_MAX * 270 - 135}deg)`;
    const box = $('volume-control');
    if (valid) box.setAttribute('aria-valuenow', v);
}

const currentVolume = () => volumeSender.value ?? (Number(status && status.volume) || 0);

function setVolume(level) {
    if (!canControl()) return;
    volumeSender.set(Math.max(0, Math.min(VOLUME_MAX, level)));
}

function changeVolume(delta) {
    setVolume(currentVolume() + delta);
}

function toggleMute() {
    if (!canControl()) return;
    const volume = currentVolume();
    if (volume > 0) {
        setVolume(0);
        mutedFrom = volume;
    } else if (mutedFrom) {
        setVolume(mutedFrom);
    }
    updateMute();
}

function updateMute() {
    const button = $('mute');
    const muted = currentVolume() === 0 && Boolean(mutedFrom);
    button.textContent = muted ? `UNMUTE (${mutedFrom})` : 'MUTE';
    button.setAttribute('aria-pressed', String(muted));
    button.disabled = !canControl() || (currentVolume() === 0 && !muted);
}

function initVolumeKnob() {
    const box = $('volume-control');
    let level = 0;
    const disabled = () => box.getAttribute('aria-disabled') === 'true';

    const fromPointer = e => {
        const rect = box.getBoundingClientRect();
        let angle = Math.atan2(e.clientX - rect.left - rect.width / 2,
            rect.top + rect.height / 2 - e.clientY) * 180 / Math.PI; // 0 = top, clockwise
        angle = Math.max(-135, Math.min(135, angle));
        const next = Math.round((angle + 135) / 270 * VOLUME_MAX);
        // Do not jump from one end to the other through the gap at the bottom
        if (Math.abs(next - level) < VOLUME_MAX * 0.75) level = next;
        updateVolumeDisplay(level);
    };

    box.addEventListener('pointerdown', e => {
        if (disabled()) return;
        volumeDragging = true;
        box.setPointerCapture(e.pointerId);
        const rect = box.getBoundingClientRect();
        // A first touch may land anywhere on the scale
        level = e.clientX < rect.left + rect.width / 2 ? 0 : VOLUME_MAX;
        fromPointer(e);
    });
    box.addEventListener('pointermove', e => { if (volumeDragging) fromPointer(e); });
    box.addEventListener('pointerup', () => {
        if (!volumeDragging) return;
        volumeDragging = false;
        setVolume(level);
        volumeSender.flush();
    });
    box.addEventListener('pointercancel', () => {
        volumeDragging = false;
        if (status) updateVolumeDisplay(status.volume);
    });

    box.addEventListener('keydown', e => {
        const delta = { ArrowUp: 1, ArrowRight: 1, ArrowDown: -1, ArrowLeft: -1, PageUp: 8, PageDown: -8 }[e.key];
        if (!delta || disabled()) return;
        e.preventDefault();
        changeVolume(delta);
    });
}

// ---- Memory ----
// The radio numbers slots from 0, the page shows them from 1

async function loadMemory() {
    if (memoryLoading) return false;
    memoryLoading = true;
    memoryLoadedAt = Date.now();
    try {
        const list = await fetchJson('/api/memory', STATUS_TIMEOUT);
        if (!Array.isArray(list)) return false;
        renderMemory(list);
        return true;
    } catch (error) {
        const empty = $('memory-empty');
        if (!$('memory-list').children.length) {
            empty.hidden = false;
            empty.textContent = 'Memory list is not available';
        }
        return false;
    } finally {
        memoryLoading = false;
    }
}

let memoryJson = '';

function renderMemory(list) {
    const json = JSON.stringify(list);
    if (json === memoryJson) return;
    memoryJson = json;
    memoryList = list;

    $('memory-count').textContent = list.length;
    $('memory-empty').hidden = list.length > 0;
    $('memory-empty').textContent = 'No saved stations yet. Tune to a station and press SAVE to keep it here.';

    $('memory-list').replaceChildren(...list.map(m => {
        const slot = Number(m.slot);
        const mode = MODES[m.mode] || '';
        const freq = mode === 'FM' ? `${(m.freq / 1e6).toFixed(2)} MHz` : `${(m.freq / 1e3).toFixed(3)} kHz`;
        const li = document.createElement('li');
        li.innerHTML = `
            <button type="button" class="btn recall">
                <span class="slot">${String(slot + 1).padStart(2, '0')}</span>
                <span class="mem-freq">${freq}</span>
                <span class="mem-mode">${mode}</span>
                <span class="mem-name"></span>
            </button>
            <button type="button" class="btn clear" aria-label="Clear slot ${slot + 1}">&times;</button>`;
        li.querySelector('.mem-name').textContent = m.name || '';
        li.querySelector('.recall').addEventListener('click',
            () => sendControl(`/api/memory?slot=${slot}&action=recall`, 'recall the station'));
        li.querySelector('.clear').addEventListener('click', async () => {
            if (!confirm(`Clear memory slot ${slot + 1}?`)) return;
            await sendControl(`/api/memory?slot=${slot}&action=clear`, 'clear the slot');
            loadMemory();
        });
        return li;
    }));
    // Suggest the first free slot
    if (!slotTouched) {
        let free = 0;
        while (list.some(m => m.slot === free)) free++;
        $('memory-slot').value = free < 99 ? free + 1 : '';
    }
    updateMemoryMarks();
    setControlsEnabled(online);
}

// Highlight the saved station the radio is tuned to
function updateMemoryMarks() {
    if (!status) return;
    const hz = status.mode === 'FM' ? status.frequency * 10000 : status.frequency * 1000 + (Number(status.bfo) || 0);
    [...$('memory-list').children].forEach((li, i) => {
        const m = memoryList[i];
        li.querySelector('.recall').setAttribute('aria-current', String(m.freq === hz && MODES[m.mode] === status.mode));
    });
}

async function saveMemory() {
    if (!canControl()) return;
    const slot = Number($('memory-slot').value);
    if (!Number.isInteger(slot) || slot < 1 || slot > 99) return toast('Slot must be 1–99', 'error');
    const name = $('memory-name').value.trim();
    // Read the list again: the slot may have been filled on the radio itself
    if (!await loadMemory()) return toast('Could not check the slot, nothing was saved. Try again.', 'error');
    const old = memoryList.find(m => m.slot === slot - 1);
    if (old && !confirm(`Slot ${slot} is in use${old.name ? ` (${old.name})` : ''}. Overwrite it?`)) return;
    const query = new URLSearchParams({ slot: slot - 1, action: 'save', name });
    if (await sendControl(`/api/memory?${query}`, 'save the station')) {
        toast(`Saved to slot ${slot}`, 'success');
        $('memory-name').value = '';
        slotTouched = false;
        memoryJson = '';
        loadMemory();
    }
}
