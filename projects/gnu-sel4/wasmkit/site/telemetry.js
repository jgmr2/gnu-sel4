// telemetry.js: the usage log of a test session (TODO item 24). Events go in batches to the page's
// own server (/_log, serve.py), which keeps one file of JSON lines for each session. What the
// user types is never recorded, only how many keys, and no personal data: counts, timings and
// failures. ?test=<name> labels the session. Where there is no such server, nothing is sent.
// SPDX-License-Identifier: BSD-2-Clause
const sid = Date.now().toString(36) + '-' + crypto.getRandomValues(new Uint32Array(1))[0].toString(36);
const params = new URLSearchParams(location.search);
const t0 = performance.now();
let buf = [], dead = false;

export const track = (ev, data = {}) => {
    buf.push(JSON.stringify({ t: Math.round(performance.now() - t0), ev, ...data }));
    if (buf.length > 200) flush();
};
const flush = () => {
    if (!buf.length || dead) return;
    const body = buf.join('\n'); buf = [];
    fetch(`/_log?sid=${sid}`, { method: 'POST', body, keepalive: true })
        .then(r => { if (!r.ok) dead = true; }).catch(() => { dead = true; });
};
setInterval(flush, 2000);
addEventListener('pagehide', flush);
document.addEventListener('visibilitychange', () => { track('visibility', { hidden: document.hidden }); flush(); });
addEventListener('error', e => track('js-error', { msg: e.message, at: `${e.filename?.split('/').pop()}:${e.lineno}` }));
addEventListener('unhandledrejection', e => track('js-rejection', { msg: String(e.reason) }));

track('start', {
    test: params.get('test') || '', url: location.search, ua: navigator.userAgent,
    screen: `${screen.width}x${screen.height}@${devicePixelRatio}`, cores: navigator.hardwareConcurrency,
    memGB: navigator.deviceMemory || 0, isolated: crossOriginIsolated,
});

// Input and frames: counted, and the time from an input to the next frame the system drew
const c = { move: 0, click: 0, key: 0, wheel: 0 };
let pending = 0, lat = [], framesSeen = 0, rafs = 0, last = performance.now(), lastSeq = 0;
export const input = kind => { c[kind]++; if (!pending) pending = performance.now(); };
export const frame = seq => {                       // each animation frame, with the system's frame counter
    rafs++;
    if (seq !== lastSeq) {
        framesSeen += (seq - lastSeq) >>> 0;
        lastSeq = seq;
        if (pending) { lat.push(performance.now() - pending); pending = 0; }
    }
    const now = performance.now();
    if (now - last >= 5000) {
        const s = now - last; last = now;
        lat.sort((a, b) => a - b);
        const q = p => lat.length ? Math.round(lat[Math.min(lat.length - 1, Math.floor(lat.length * p))]) : null;
        track('stats', { secs: Math.round(s / 1000), raf: Math.round(rafs * 1000 / s), drawn: Math.round(framesSeen * 1000 / s),
                         ...c, lat_n: lat.length, lat_p50: q(0.5), lat_p95: q(0.95), lat_max: q(1) });
        rafs = framesSeen = 0; lat = []; for (const k in c) c[k] = 0;
    }
};
export const sessionId = sid;
