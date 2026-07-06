// ATS Mini Radio - Modern Web Control JavaScript

let statusUpdateInterval = null;
const STATUS_UPDATE_INTERVAL = 2000;
let isSeeking = false;

// Full list of device settings exposed by /api/set. `key` = field in /api/status whose
// value we display next to the control (null = value only visible on the device).
const SETTINGS = [
    { name: 'step',        label: 'Step',        key: 'step' },
    { name: 'bandwidth',   label: 'Bandwidth',   key: 'bandwidth' },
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

// Initialize on page load
document.addEventListener('DOMContentLoaded', () => {
    buildSettingsPanel();
    updateStatus();
    statusUpdateInterval = setInterval(updateStatus, STATUS_UPDATE_INTERVAL);
    initVolumeKnob();
});

function buildSettingsPanel() {
    const panel = document.getElementById('settings-panel');
    if (!panel) return;
    panel.innerHTML = SETTINGS.map(s => `
        <div class="setting-row">
            <span class="setting-label">${s.label}</span>
            <span class="setting-value" id="set-val-${s.name}">${s.key ? '—' : ''}</span>
            <div class="setting-buttons">
                <button class="tc-btn" onclick="changeSetting('${s.name}','down')">&#9664;</button>
                <button class="tc-btn" onclick="changeSetting('${s.name}','up')">&#9654;</button>
            </div>
        </div>`).join('');
}

function changeSetting(name, dir) {
    sendControl(`/api/set?name=${encodeURIComponent(name)}&dir=${dir}`);
}

function updateSettingsValues(data) {
    for (const s of SETTINGS) {
        if (!s.key) continue;
        const el = document.getElementById(`set-val-${s.name}`);
        if (el && data[s.key] !== undefined) el.textContent = data[s.key];
    }
}

// Update receiver status from API
async function updateStatus() {
    try {
        const response = await fetch('/api/status', {
            method: 'GET',
            headers: { 'Accept': 'application/json' },
            cache: 'no-cache'
        });

        if (!response.ok) {
            throw new Error(`HTTP ${response.status}: ${response.statusText}`);
        }

        const data = await response.json();

        if (data.error) {
            showConnectionError(data.message || 'Failed to connect');
            return;
        }

        updateConnectionStatus(true, data);
        displayStatus(data);
    } catch (error) {
        console.error('Error fetching status:', error);
        showConnectionError(error.message || 'Unknown error');
    }
}

// Display receiver status
function displayStatus(data) {
    // Update firmware
    const firmwareEl = document.getElementById('firmware');
    if (firmwareEl && data.firmware) {
        firmwareEl.textContent = data.firmware;
    }

    // Update station name
    const stationNameEl = document.getElementById('station-name');
    if (stationNameEl) {
        const stationName = data.stationName || '—';
        stationNameEl.textContent = stationName || '—';

        // Show/hide live indicator
        const liveIndicator = document.querySelector('.station-indicator');
        if (liveIndicator) {
            liveIndicator.style.display = stationName && stationName !== '—' ? 'flex' : 'none';
        }
    }

    // Update frequency display
    updateFrequencyDisplay(data);

    // Update band and mode
    const bandEl = document.getElementById('band-value');
    if (bandEl) bandEl.textContent = data.band || 'VHF';

    const modeEl = document.getElementById('mode-value');
    if (modeEl) modeEl.textContent = data.mode || 'FM';

    // Update dial/scale
    updateDial(data);

    // Update meters
    updateMeters(data);

    // Update volume
    updateVolumeDisplay(data.volume || 0);

    // Update battery
    updateBattery(data.battery || 0);

    // Update the settings-panel values
    updateSettingsValues(data);
}

// Update frequency display with animated digits
function updateFrequencyDisplay(data) {
    const frequency = data.frequency || 0;
    const mode = data.mode || 'FM';
    const isFM = mode === 'FM';

    let freqString;
    if (isFM) {
        freqString = (frequency / 100.0).toFixed(2);
    } else {
        freqString = (frequency + (data.bfo || 0) / 1000.0).toFixed(3);
    }

    // Update unit
    const unitEl = document.getElementById('frequency-unit');
    if (unitEl) {
        unitEl.textContent = isFM ? 'MHz' : 'kHz';
    }

    // Update frequency digits
    const freqValueEl = document.getElementById('frequency-value');
    if (freqValueEl) {
        const parts = freqString.split('.');
        const intPart = parts[0];
        const decPart = parts[1] || '00';

        // Build digit elements
        let html = '';
        for (let i = 0; i < intPart.length; i++) {
            html += `<span class="freq-digit">${intPart[i]}</span>`;
        }
        html += '<span class="freq-separator">.</span>';
        for (let i = 0; i < decPart.length; i++) {
            html += `<span class="freq-digit">${decPart[i]}</span>`;
        }

        // Only update if changed
        const currentDigits = freqValueEl.querySelectorAll('.freq-digit');
        const newDigits = html.match(/\d/g) || [];
        const oldDigits = Array.from(currentDigits).map(el => el.textContent);

        if (JSON.stringify(newDigits) !== JSON.stringify(oldDigits)) {
            freqValueEl.innerHTML = html;
            // Add animation to changed digits
            freqValueEl.querySelectorAll('.freq-digit').forEach((digit, i) => {
                if (oldDigits[i] !== newDigits[i]) {
                    digit.classList.add('changing');
                    setTimeout(() => digit.classList.remove('changing'), 300);
                }
            });
        }
    }
}

// Update dial/scale position
function updateDial(data) {
    const frequency = data.frequency || 0;
    const bandMin = data.bandMin || 6400;
    const bandMax = data.bandMax || 10800;
    const mode = data.mode || 'FM';
    const isFM = mode === 'FM';

    // Update labels
    const minEl = document.getElementById('dial-min');
    const maxEl = document.getElementById('dial-max');
    const midEl = document.getElementById('dial-mid');

    if (isFM) {
        if (minEl) minEl.textContent = (bandMin / 100).toFixed(1);
        if (maxEl) maxEl.textContent = (bandMax / 100).toFixed(1);
        if (midEl) midEl.textContent = ((bandMin + bandMax) / 200).toFixed(0);
    } else {
        if (minEl) minEl.textContent = (bandMin / 1000).toFixed(0);
        if (maxEl) maxEl.textContent = (bandMax / 1000).toFixed(0);
        if (midEl) midEl.textContent = ((bandMin + bandMax) / 2000).toFixed(0);
    }

    // Update pointer position
    const pointerEl = document.getElementById('dial-pointer');
    if (pointerEl) {
        const range = bandMax - bandMin;
        const position = ((frequency - bandMin) / range) * 100;
        pointerEl.style.left = `${Math.min(100, Math.max(0, position))}%`;
    }
}

// Update signal meters
function updateMeters(data) {
    const rssi = data.rssi || 0;
    const snr = data.snr || 0;

    // RSSI meter (0-127 typical range)
    const rssiFill = document.getElementById('rssi-fill');
    const rssiValue = document.getElementById('rssi-value');
    if (rssiFill) {
        const rssiPercent = Math.min(100, (rssi / 60) * 100);
        rssiFill.style.width = `${rssiPercent}%`;
    }
    if (rssiValue) rssiValue.textContent = rssi;

    // SNR meter (0-50 typical range)
    const snrFill = document.getElementById('snr-fill');
    const snrValue = document.getElementById('snr-value');
    if (snrFill) {
        const snrPercent = Math.min(100, (snr / 30) * 100);
        snrFill.style.width = `${snrPercent}%`;
    }
    if (snrValue) snrValue.textContent = snr;
}

// Update volume display
function updateVolumeDisplay(volume) {
    const volumeValue = document.getElementById('volume-value');
    if (volumeValue) volumeValue.textContent = volume;

    // Update arc fill: pathLength=100, 270° track = 75 units. Grow the dash length from a
    // fixed start (no dashoffset), so only the end moves as volume changes.
    const arcFill = document.getElementById('volume-arc-fill');
    if (arcFill) {
        const frac = Math.max(0, Math.min(63, volume)) / 63;
        arcFill.style.strokeDasharray = (frac * 75).toFixed(2) + ' 100';
    }

    // Update knob rotation
    const knob = document.getElementById('volume-knob');
    if (knob) {
        const rotation = (volume / 63) * 270 - 135;
        knob.style.transform = `translate(-50%, -50%) rotate(${rotation}deg)`;
    }
}

// Update battery display
function updateBattery(voltage) {
    const batteryVoltage = parseFloat(voltage) || 0;

    const batteryVoltageEl = document.getElementById('battery-voltage');
    if (batteryVoltageEl) {
        batteryVoltageEl.textContent = batteryVoltage.toFixed(2) + 'V';
    }

    const batteryLevel = document.getElementById('battery-level');
    if (batteryLevel) {
        // Calculate percentage (3.2V = 0%, 4.2V = 100%)
        const percent = Math.min(100, Math.max(0, ((batteryVoltage - 3.2) / 1.0) * 100));
        batteryLevel.style.width = `${percent}%`;

        // Update color based on level
        if (percent > 50) {
            batteryLevel.style.background = 'linear-gradient(90deg, #00ff88, #00ff88)';
            batteryLevel.style.boxShadow = '0 0 10px #00ff88';
        } else if (percent > 20) {
            batteryLevel.style.background = 'linear-gradient(90deg, #ffcc00, #ffcc00)';
            batteryLevel.style.boxShadow = '0 0 10px #ffcc00';
        } else {
            batteryLevel.style.background = 'linear-gradient(90deg, #ff3355, #ff3355)';
            batteryLevel.style.boxShadow = '0 0 10px #ff3355';
        }

        // Update voltage text color
        if (batteryVoltageEl) {
            if (percent > 50) {
                batteryVoltageEl.style.color = '#00ff88';
            } else if (percent > 20) {
                batteryVoltageEl.style.color = '#ffcc00';
            } else {
                batteryVoltageEl.style.color = '#ff3355';
            }
        }
    }
}

// Seek station
async function seekStation(direction) {
    if (isSeeking) {
        console.log('Seek operation already in progress');
        return;
    }

    const statusMessage = document.getElementById('status-message');
    const prevBtn = document.getElementById('seek-prev');
    const nextBtn = document.getElementById('seek-next');

    isSeeking = true;

    // Disable buttons
    if (prevBtn) prevBtn.disabled = true;
    if (nextBtn) nextBtn.disabled = true;

    // Show seeking status
    if (statusMessage) {
        statusMessage.textContent = `Scanning for ${direction === 'next' ? 'next' : 'previous'} station...`;
        statusMessage.className = 'status-message seeking';
    }

    const seekStartTime = Date.now();
    const MIN_SEEK_DISPLAY_TIME = 3000;

    let seekResult = null;
    let seekError = null;

    try {
        const response = await fetch(`/api/seek?dir=${direction}`, {
            method: 'GET',
            headers: { 'Content-Type': 'application/json' }
        });

        if (!response.ok) {
            const errorData = await response.json();
            throw new Error(errorData.error || `HTTP ${response.status}`);
        }

        seekResult = await response.json();
    } catch (error) {
        console.error('Error seeking station:', error);
        seekError = error;
    }

    // Wait for minimum display time
    const elapsedTime = Date.now() - seekStartTime;
    const remainingTime = Math.max(0, MIN_SEEK_DISPLAY_TIME - elapsedTime);

    setTimeout(() => {
        // Re-enable buttons
        if (prevBtn) prevBtn.disabled = false;
        if (nextBtn) nextBtn.disabled = false;
        isSeeking = false;

        if (seekError) {
            if (statusMessage) {
                statusMessage.textContent = `Error: ${seekError.message}`;
                statusMessage.className = 'status-message error';
            }
            setTimeout(() => {
                if (statusMessage) {
                    statusMessage.textContent = 'Ready';
                    statusMessage.className = 'status-message';
                }
            }, 4000);
        } else if (seekResult) {
            const freqDisplay = seekResult.frequencyDisplay || `${seekResult.frequency / 100} MHz`;
            if (statusMessage) {
                statusMessage.textContent = `Found: ${freqDisplay}`;
                statusMessage.className = 'status-message success';
            }
            displayStatus(seekResult);
            setTimeout(() => {
                if (statusMessage) {
                    statusMessage.textContent = 'Ready';
                    statusMessage.className = 'status-message';
                }
            }, 4000);
        }
    }, remainingTime);
}

// Update connection status
function updateConnectionStatus(connected, data) {
    const connectionStatus = document.getElementById('connection-status');
    const wifiBars = document.querySelectorAll('.wifi-bar');

    if (connected) {
        if (connectionStatus) connectionStatus.classList.remove('disconnected');
        wifiBars.forEach(bar => bar.style.background = '#00ff88');
    } else {
        if (connectionStatus) connectionStatus.classList.add('disconnected');
        wifiBars.forEach(bar => bar.style.background = '#ff3355');
    }
}

// Show connection error
function showConnectionError(message) {
    updateConnectionStatus(false);
    const statusMessage = document.getElementById('status-message');
    if (statusMessage) {
        statusMessage.textContent = `Connection Error: ${message}`;
        statusMessage.className = 'status-message error';
    }
    console.error('Connection error:', message);
}

// Initialize volume knob interaction (optional)
function initVolumeKnob() {
    const knob = document.getElementById('volume-knob');
    if (!knob) return;

    // Note: This is a visual-only knob for now
    // Could be extended to send volume commands to the device
    knob.style.cursor = 'grab';
}

// ---- ats-mini-pro control API ----
// Send a control command, then refresh the UI from the returned status JSON.
async function sendControl(endpoint) {
    const statusMessage = document.getElementById('status-message');
    try {
        const response = await fetch(endpoint, { method: 'GET' });
        const data = await response.json();
        if (!response.ok) throw new Error(data.error || `HTTP ${response.status}`);
        displayStatus(data);
    } catch (error) {
        console.error('Control error:', error);
        if (statusMessage) {
            statusMessage.textContent = `Error: ${error.message}`;
            statusMessage.className = 'status-message error';
            setTimeout(() => {
                statusMessage.textContent = 'Ready';
                statusMessage.className = 'status-message';
            }, 3000);
        }
    }
}

function changeBand(dir) { sendControl(`/api/band?dir=${dir}`); }
function changeMode(dir) { sendControl(`/api/mode?dir=${dir}`); }
function changeVolume(dir) { sendControl(`/api/volume?dir=${dir}`); }
function changeBandwidth(dir) { sendControl(`/api/bandwidth?dir=${dir}`); }

function tuneToFreq() {
    const input = document.getElementById('tune-input');
    if (!input || !input.value) return;
    sendControl(`/api/tune?freq=${encodeURIComponent(input.value)}`);
}

// Sweep the current band and store found stations into memory (blocks while scanning).
async function autoScan() {
    const status = document.getElementById('status-message');
    const setMsg = (t, c) => { if (status) { status.textContent = t; status.className = 'status-message' + (c ? ' ' + c : ''); } };
    if (!confirm('Auto-scan the current band and save found stations to memory?')) return;
    setMsg('Auto-scanning band → memory…', 'seeking');
    try {
        const r = await fetch('/api/autoscan', { method: 'GET' });
        const d = await r.json();
        if (!r.ok) throw new Error(d.error || `HTTP ${r.status}`);
        setMsg(`Auto-scan done: ${d.found} station(s) saved`, 'success');
        setTimeout(() => setMsg('Ready'), 5000);
    } catch (e) {
        setMsg(`Error: ${e.message}`, 'error');
        setTimeout(() => setMsg('Ready'), 5000);
    }
}

// Show the status bar only when there is an actual message; hide the idle "Ready" state.
function refreshStatusBarVisibility() {
    const bar = document.querySelector('.status-bar');
    const msg = document.getElementById('status-message');
    if (!bar || !msg) return;
    const t = (msg.textContent || '').trim();
    bar.style.display = (t === '' || t === 'Ready') ? 'none' : 'block';
}

document.addEventListener('DOMContentLoaded', () => {
    const msg = document.getElementById('status-message');
    if (msg) {
        new MutationObserver(refreshStatusBarVisibility)
            .observe(msg, { childList: true, characterData: true, subtree: true });
        refreshStatusBarVisibility();
    }
});
