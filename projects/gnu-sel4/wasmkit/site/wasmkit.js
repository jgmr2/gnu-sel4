// wasmkit.js: boots a wasmkit system in the page (TODO item 24). What Microkit's tool and loader
// do: the one shared memory, the regions with their contents, the control block of every
// protection domain (wasmkit.h: its channels and name), then one Web Worker per PD (worker.js),
// each told the addresses of its setvars. Then the devices: the terminal (xterm.js) for the
// console PD, and the processes posix_server starts (proc.js), a worker each.
// ?system=<name> picks <name>.json (default: system.json); ?debug tells when processes start and end.
// SPDX-License-Identifier: BSD-2-Clause
import { track, input, frame as seen } from './telemetry.js';
const CTL = 0x10000, PD_SIZE = 1024, PD0 = CTL + 1024, CH_OFF = 560, NAME_OFF = 688;
const CONSOLE_IN = 0x04220000, CONSOLE_IN_SIZE = 0x1000, CONSOLE_KEYS = 2;

// KeyboardEvent.code to Linux's key codes (input-event-codes.h)
const KEYS = { Escape: 1, Digit1: 2, Digit2: 3, Digit3: 4, Digit4: 5, Digit5: 6, Digit6: 7, Digit7: 8, Digit8: 9, Digit9: 10,
    Digit0: 11, Minus: 12, Equal: 13, Backspace: 14, Tab: 15, KeyQ: 16, KeyW: 17, KeyE: 18, KeyR: 19, KeyT: 20, KeyY: 21,
    KeyU: 22, KeyI: 23, KeyO: 24, KeyP: 25, BracketLeft: 26, BracketRight: 27, Enter: 28, ControlLeft: 29, KeyA: 30,
    KeyS: 31, KeyD: 32, KeyF: 33, KeyG: 34, KeyH: 35, KeyJ: 36, KeyK: 37, KeyL: 38, Semicolon: 39, Quote: 40,
    Backquote: 41, ShiftLeft: 42, Backslash: 43, KeyZ: 44, KeyX: 45, KeyC: 46, KeyV: 47, KeyB: 48, KeyN: 49, KeyM: 50,
    Comma: 51, Period: 52, Slash: 53, ShiftRight: 54, NumpadMultiply: 55, AltLeft: 56, Space: 57, CapsLock: 58,
    F1: 59, F2: 60, F3: 61, F4: 62, F5: 63, F6: 64, F7: 65, F8: 66, F9: 67, F10: 68, Numpad7: 71, Numpad8: 72,
    Numpad9: 73, NumpadSubtract: 74, Numpad4: 75, Numpad5: 76, Numpad6: 77, NumpadAdd: 78, Numpad1: 79, Numpad2: 80,
    Numpad3: 81, Numpad0: 82, NumpadDecimal: 83, IntlBackslash: 86, F11: 87, F12: 88, NumpadEnter: 96,
    ControlRight: 97, NumpadDivide: 98, AltRight: 100, Home: 102, ArrowUp: 103, PageUp: 104, ArrowLeft: 105,
    ArrowRight: 106, End: 107, ArrowDown: 108, PageDown: 109, Insert: 110, Delete: 111, MetaLeft: 125, MetaRight: 126,
    ContextMenu: 127 };
const out = document.getElementById('out');
const log = s => { out.textContent += s; };
const t0 = performance.now();
if (!crossOriginIsolated) log('not cross-origin isolated: no shared memory (serve with COOP/COEP)\n');

const params = new URLSearchParams(location.search);
const name = params.get('system') || 'system', debug = params.has('debug');   // ?debug: processes' lives
track('boot-begin');
const sys = await (await fetch(`${name}.json`)).json();
// The disk: the one of the last visit if it is of this build (OPFS, persist.js), else the image
// served; ?fresh starts again. The programs of a new build bring a new disk: a visit's files
// are kept only between builds that do not change the image.
let persisted = false, buildId = '';
try { buildId = (await (await fetch('build-id')).text()).trim(); } catch (e) {}
const opfs = async name => { try { return await (await (await navigator.storage.getDirectory()).getFileHandle(name)).getFile(); } catch (e) { return null; } };
for (const r of sys.regions)
    if (r.file) {
        const saved = r.name === 'ramdisk' && !params.has('fresh') && buildId ? await opfs('disk.id') : null;
        const disk = saved && (await saved.text()).trim() === buildId ? await opfs('disk.img') : null;
        if (disk && disk.size > 0) { r.data = new Uint8Array(await disk.arrayBuffer()); persisted = true; }
        else r.data = new Uint8Array(await (await fetch(r.file)).arrayBuffer());
        r.size = r.data.length;
    }
const end = Math.max(...sys.regions.map(r => r.addr + r.size));
const memory = new WebAssembly.Memory({ initial: Math.ceil(end / 65536) + 16, maximum: sys.memory_pages, shared: true });
const mem = new Uint8Array(memory.buffer), dv = new DataView(memory.buffer), i32 = new Int32Array(memory.buffer);
for (const r of sys.regions) if (r.data) mem.set(r.data, r.addr);
if (sys.regions.some(r => r.name === 'ramdisk') && buildId && !params.has('nosave')) {
    const r = sys.regions.find(x => x.name === 'ramdisk'), pw = new Worker('persist.js');
    pw.onmessage = async ({ data: m }) => {
        if (m.type === 'ready') {                            // the file holds this build's disk: say so
            const f = await (await (await navigator.storage.getDirectory()).getFileHandle('disk.id', { create: true })).createWritable();
            await f.write(buildId); await f.close();
            track('persist-ready', { restored: persisted });
        } else if (m.type === 'saved') track('persist-saved', m); else track('persist-off', m);
    };
    pw.postMessage({ memory, addr: r.addr, size: r.size, initial: !persisted });
    document.addEventListener('visibilitychange', () => { if (document.hidden) pw.postMessage('flush'); });
    addEventListener('pagehide', () => pw.postMessage('flush'));
}

const idx = Object.fromEntries(sys.pds.map((p, i) => [p.name, i]));
dv.setUint32(CTL, 0x54494b57, true);                 // "WKIT"
dv.setUint32(CTL + 4, sys.pds.length, true);
sys.pds.forEach((p, i) => {
    const base = PD0 + i * PD_SIZE;
    mem.fill(0xff, base + CH_OFF, base + CH_OFF + 128);   // every channel leads nowhere (WK_NONE)
    mem.set(new TextEncoder().encode(p.name.slice(0, 63)), base + NAME_OFF);
});
const link = (from, id, to, their) => { const b = PD0 + idx[from] * PD_SIZE + CH_OFF + id * 2; mem[b] = idx[to]; mem[b + 1] = their; };
for (const c of sys.channels) { link(c.a, c.a_id, c.b, c.b_id); link(c.b, c.b_id, c.a, c.a_id); }

// A notification from the page (a device): the bit in the PD's notes, then its wake
const notify = (pd, ch) => {
    const b = PD0 + idx[pd] * PD_SIZE;
    Atomics.or(new BigInt64Array(memory.buffer, b + 8, 1), 0, 1n << BigInt(ch));
    Atomics.add(i32, b / 4, 1);
    Atomics.notify(i32, b / 4);
};

// The terminal, when there is a console
let term;
if (idx.console !== undefined) {
    out.remove();
    term = new Terminal({ rows: 36, cols: 110, convertEol: false });
    term.open(document.getElementById('terminal'));
    const ring = new Uint32Array(memory.buffer, CONSOLE_IN, 2), cap = CONSOLE_IN_SIZE - 8, enc = new TextEncoder();
    term.onData(s => {
        let tail = Atomics.load(ring, 1);
        for (const b of enc.encode(s)) {
            if (tail - Atomics.load(ring, 0) >= cap) break;          // full: the rest is dropped
            mem[CONSOLE_IN + 8 + tail % cap] = b;
            tail++;
        }
        Atomics.store(ring, 1, tail);
        notify('console', CONSOLE_KEYS);
    });
}
const say = s => term ? term.write(s.replace(/\n/g, '\r\n')) : log(s);

const region = Object.fromEntries(sys.regions.map(r => [r.name, r]));

// The display, when the system has one (regions fbcon_ipc and fb): the page plays fbcon's part,
// as the console PD does on seL4. It tells the geometry, turns the keyboard and the mouse into
// the rings' events (fbcon_ipc.h) and draws the screen onto a canvas while a program owns it
// (fb_owner = 1, set by writing /dev/fb0); until then the terminal shows. ?text: no display.
if (region.fbcon_ipc && region.fb && !params.has('text')) {
    const W = 1280, H = 800, IPC = region.fbcon_ipc.addr, FB = region.fb.addr;
    const ipc = new Uint32Array(memory.buffer, IPC, 1032 / 4 + 2 * 1040 / 4);
    ipc.set([0x46424330, W, H, W, 32, 0, 0, 0]);
    const RING = [32 / 4, (32 + 1032) / 4];                  // kbd and mouse rings, in words
    const push = (ring, type, code, value) => {
        const r = RING[ring], head = Atomics.load(ipc, r), next = (head + 1) & 127;
        if (next === Atomics.load(ipc, r + 1)) return;
        const e = r + 2 + head * 2;
        ipc[e] = type | code << 16; ipc[e + 1] = value >>> 0;
        Atomics.store(ipc, r, next);
    };
    const canvas = document.createElement('canvas');
    canvas.width = W; canvas.height = H; canvas.id = 'screen'; canvas.tabIndex = 0; canvas.hidden = true;
    document.body.append(canvas);
    const g = canvas.getContext('2d', { alpha: false });
    const img = new ImageData(W, H), px = new Uint8Array(img.data.buffer), fb = new Uint8Array(memory.buffer, FB, W * H * 4);
    let shown = false, drawn = -1;
    const src = new Uint32Array(memory.buffer, FB, W * H), dst = new Uint32Array(img.data.buffer);
    const frame = () => {
        const on = Atomics.load(ipc, 5) === 1;
        if (on !== shown) {
            shown = on; drawn = -1; canvas.hidden = !on; document.getElementById('terminal').hidden = on;
            if (on) canvas.focus(); else term?.focus();
        }
        const seq = Atomics.load(ipc, 7);
        if (on && seq !== drawn) {                           // a new frame: BGRA to RGBA, whole
            drawn = seq;
            for (let i = 0; i < src.length; i++) { const v = src[i]; dst[i] = (v & 0xff00ff00) | (v & 0xff) << 16 | (v >>> 16) & 0xff | 0xff000000; }
            g.putImageData(img, 0, 0);
        }
        seen(Atomics.load(ipc, 7));
        requestAnimationFrame(frame);
    };
    requestAnimationFrame(frame);
    window.wasmkitScreen = { push, ipc };
    const send = () => notify('posix_server', 25);           // FBCON_CH
    const down = (e, v) => {
        const k = KEYS[e.code]; if (!k) return;
        e.preventDefault(); if (v) input('key'); push(0, 1, k, v); push(0, 0, 0, 0); send();
    };
    canvas.addEventListener('keydown', e => down(e, e.repeat ? 2 : 1));
    canvas.addEventListener('keyup', e => down(e, 0));
    const pos = e => { const r = canvas.getBoundingClientRect();
        push(1, 3, 0, Math.round((e.clientX - r.left) / r.width * 32767));
        push(1, 3, 1, Math.round((e.clientY - r.top) / r.height * 32767)); };
    canvas.addEventListener('mousemove', e => { input('move'); pos(e); push(1, 0, 0, 0); send(); });
    const BTN = [0x110, 0x112, 0x111];
    canvas.addEventListener('mousedown', e => { input('click'); canvas.focus(); pos(e); push(1, 1, BTN[e.button] ?? 0x110, 1); push(1, 0, 0, 0); send(); });
    canvas.addEventListener('mouseup', e => { pos(e); push(1, 1, BTN[e.button] ?? 0x110, 0); push(1, 0, 0, 0); send(); });
    canvas.addEventListener('wheel', e => { input('wheel'); e.preventDefault(); push(1, 2, 8, e.deltaY < 0 ? 1 : -1); push(1, 0, 0, 0); send(); }, { passive: false });
    canvas.addEventListener('contextmenu', e => e.preventDefault());
}
const procs = [], info = [];                         // the workers of the processes, and what each runs
window.wasmkit = { memory };                         // for inspection from the console
track('boot', { pds: sys.pds.length, mib: end >> 20, ms: Math.round(performance.now() - t0) });
say(`wasmkit: ${sys.pds.length} protection domains, ${(end >> 20)} MiB of shared memory, loaded in ${Math.round(performance.now() - t0)} ms\n`);
sys.pds.forEach((p, i) => {
    const w = new Worker('worker.js');
    w.onmessage = ({ data: m }) => {
        if (m.type === 'log') { say(m.text); for (const l of m.text.split('\n')) if (l.startsWith('{') && /"l":"(warn|err)/.test(l)) track('server', { line: l.slice(0, 300) }); }
        else if (m.type === 'term') term.write(m.bytes);
        else if (m.type === 'spawn') {
            if (debug) say(`wasmkit: slot ${m.slot}: a ${m.bytes.length}-byte module, ${m.argc} arguments\n`);
            track('spawn', { slot: m.slot, bytes: m.bytes.length, argc: m.argc });
            info[m.slot] = { bytes: m.bytes, args: m.args, argc: m.argc, envc: m.envc };
            procs[m.slot]?.terminate();
            const pw = procs[m.slot] = new Worker('proc.js');
            pw.onerror = e => { track('proc-error', { slot: m.slot, msg: e.message }); say(`wasmkit: process in slot ${m.slot}: ${e.message}\n`); };
            pw.onmessage = ({ data: c }) => say(`wasmkit: process in slot ${m.slot}: ${c.text}\n`);
            pw.postMessage({ ...m, sys: memory, server: i, procBufs: region.proc_bufs.addr, debug });
        } else if (m.type === 'fork') {
            const parent = info[m.parent];
            track('fork', { slot: m.slot, parent: m.parent });
            info[m.slot] = parent;
            procs[m.slot]?.terminate();
            const pw = procs[m.slot] = new Worker('proc.js');
            pw.onerror = e => { track('proc-error', { slot: m.slot, msg: e.message }); say(`wasmkit: process in slot ${m.slot}: ${e.message}\n`); };
            pw.onmessage = ({ data: c }) => { track('proc-crash', { slot: m.slot, text: String(c.text).slice(0, 300) }); say(`wasmkit: process in slot ${m.slot}: ${c.text}\n`); };
            pw.postMessage({ ...parent, memory: m.memory, slot: m.slot, fork: { buf: m.buf }, sys: memory, server: i, procBufs: region.proc_bufs.addr, debug });
        } else if (m.type === 'end') {
            track('end', { slot: m.slot });
            if (debug) say(`wasmkit: slot ${m.slot}: ended\n`);
            procs[m.slot]?.terminate(); procs[m.slot] = undefined;
        }
    };
    w.onerror = e => { track('pd-error', { pd: p.name, msg: e.message }); say(`wasmkit: ${p.name}: ${e.message}\n`); };
    const setvars = sys.setvars.filter(v => v.pd === p.name)
        .map(v => ({ symbol: v.symbol, value: region[v.region].addr + (v.end ? region[v.region].size : 0) }));
    w.postMessage({ memory, wasm: p.wasm, id: i, setvars });
});
