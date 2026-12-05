// browse.mjs: drives the wasmkit page in headless Chrome for tests and screenshots (CDP over
// Node's WebSocket, no npm packages).
//   node browse.mjs URL [--type "text\n"]... [--wait MS] [--shot FILE.png] [--text]
// Steps run in order: --type sends keys to the page, --wait sleeps, --shot saves a screenshot,
// --text prints what the page shows (the terminal's rows, or the page's text). Exit 0.
//
// SPDX-License-Identifier: BSD-2-Clause
import { spawn } from 'node:child_process';
import { writeFileSync, mkdtempSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const args = process.argv.slice(2);
const url = args.shift();
const dir = process.env.PROFILE || mkdtempSync(join(tmpdir(), 'wk-chrome-'));   // PROFILE: keep the browser's storage between runs
const chrome = spawn(process.env.CHROME || 'google-chrome', [
    '--headless=new', '--no-sandbox', '--disable-gpu', '--remote-debugging-port=0',
    `--user-data-dir=${dir}`, '--window-size=1280,900', '--enable-unsafe-webgpu', 'about:blank',
], { stdio: ['ignore', 'ignore', 'pipe'] });

const wsUrl = await new Promise((ok, fail) => {
    let buf = '';
    chrome.stderr.on('data', d => { buf += d; const m = buf.match(/DevTools listening on (ws:\S+)/); if (m) ok(m[1]); });
    chrome.on('exit', c => fail(new Error('chrome exited ' + c)));
});
const browser = new WebSocket(wsUrl);
await new Promise(r => browser.addEventListener('open', r));
let nextId = 1;
const pending = new Map(), listeners = [];
browser.addEventListener('message', ({ data }) => {
    const m = JSON.parse(data);
    if (m.id && pending.has(m.id)) { pending.get(m.id)(m); pending.delete(m.id); }
    else listeners.forEach(l => l(m));
});
const send = (method, params = {}, sessionId) => new Promise(r => {
    const id = nextId++;
    pending.set(id, r);
    browser.send(JSON.stringify({ id, method, params, sessionId }));
});
const { result: { targetId } } = await send('Target.createTarget', { url: 'about:blank' });
const { result: { sessionId } } = await send('Target.attachToTarget', { targetId, flatten: true });
const cdp = (m, p) => send(m, p, sessionId).then(r => { if (r.error) throw new Error(m + ': ' + r.error.message); return r.result; });
listeners.push(m => {
    if (m.method === 'Runtime.consoleAPICalled' && process.env.CONSOLE)
        console.error('[console]', m.params.args.map(a => a.value ?? a.description).join(' '));
    if (m.method === 'Runtime.exceptionThrown') console.error('[exception]', m.params.exceptionDetails.text, m.params.exceptionDetails.exception?.description || '');
});
await cdp('Runtime.enable');
await cdp('Page.enable');
await cdp('Page.navigate', { url });

const KEYS = { '\n': ['Enter', 13], '\t': ['Tab', 9], '\x7f': ['Backspace', 8], '\x1b': ['Escape', 27] };
async function type(s) {
    for (const ch of s) {
        const k = KEYS[ch];
        if (k) {
            const o = { key: k[0], code: k[0], windowsVirtualKeyCode: k[1], nativeVirtualKeyCode: k[1] };
            await cdp('Input.dispatchKeyEvent', { type: 'keyDown', ...o, text: ch === '\n' ? '\r' : undefined });
            await cdp('Input.dispatchKeyEvent', { type: 'keyUp', ...o });
        } else {
            await cdp('Input.dispatchKeyEvent', { type: 'keyDown', key: ch, text: ch });
            await cdp('Input.dispatchKeyEvent', { type: 'keyUp', key: ch });
        }
        await new Promise(r => setTimeout(r, 15));
    }
}
const evalJs = async expr => (await cdp('Runtime.evaluate', { expression: expr, returnByValue: true, awaitPromise: true })).result.value;

while (args.length) {
    const a = args.shift();
    if (a === '--wait') await new Promise(r => setTimeout(r, +args.shift()));
    else if (a === '--type') {
        await evalJs(`(document.querySelector('canvas:not([hidden])')||document.querySelector('.xterm-helper-textarea')||document.body).focus()`);
        await type(JSON.parse(`"${args.shift().replace(/"/g, '\\"')}"`));
    } else if (a === '--shot') {
        const { data } = await cdp('Page.captureScreenshot', { format: 'png' });
        writeFileSync(args.shift(), Buffer.from(data, 'base64'));
    } else if (a === '--text') {
        console.log(await evalJs(`(document.querySelector('.xterm-rows') ? [...document.querySelectorAll('.xterm-rows > div')].map(r => r.textContent.replace(/\\s+$/, '')).join('\\n').replace(/\\n+$/, '') : document.body.innerText)`));
    } else if (a === '--say') {                            // --say "ls -l\n": typed on the screen (letters, digits, space, - . / | ; \n)
        const txt = JSON.parse('"' + args.shift().replace(/"/g, '\\"') + '"');
        const sym = { ' ': 'Space', '\n': 'Enter', '-': 'Minus', '.': 'Period', '/': 'Slash', ';': 'Semicolon', '=': 'Equal' };
        for (const ch of txt) {
            const shift = ch === '|' || /[A-Z]/.test(ch);
            const code = ch === '|' ? 'Backslash' : sym[ch] || (/[a-z]/i.test(ch) ? 'Key' + ch.toUpperCase() : /[0-9]/.test(ch) ? 'Digit' + ch : null);
            if (!code) continue;
            const send = t => evalJs(`document.querySelector('canvas').dispatchEvent(new KeyboardEvent('${t}', { code: '${code}', bubbles: true, cancelable: true }))`);
            if (shift) await evalJs(`document.querySelector('canvas').dispatchEvent(new KeyboardEvent('keydown', { code: 'ShiftLeft', bubbles: true, cancelable: true }))`);
            await send('keydown'); await send('keyup');
            if (shift) await evalJs(`document.querySelector('canvas').dispatchEvent(new KeyboardEvent('keyup', { code: 'ShiftLeft', bubbles: true, cancelable: true }))`);
            await new Promise(r => setTimeout(r, 60));
        }
    } else if (a === '--key') {                            // --key KeyA: a key down and up on the screen
        const code = args.shift();
        for (const t of ['keydown', 'keyup']) {
            await evalJs(`document.querySelector('canvas').dispatchEvent(new KeyboardEvent('${t}', { code: '${code}', bubbles: true, cancelable: true }))`);
            await new Promise(r => setTimeout(r, 80));
        }
    } else if (a === '--drag') {                           // --drag X1 Y1 X2 Y2: press, move in 30 steps, release
        const [x1, y1, x2, y2] = args.splice(0, 4).map(Number);
        const r = JSON.parse(await evalJs(`JSON.stringify(document.querySelector('canvas').getBoundingClientRect())`));
        const ev = (t, x, y) => evalJs(`document.querySelector('canvas').dispatchEvent(new MouseEvent('${t}', { clientX: ${r.left + x * r.width / 1280}, clientY: ${r.top + y * r.height / 800}, button: 0, bubbles: true }))`);
        await ev('mousemove', x1, y1); await new Promise(q => setTimeout(q, 150));
        await ev('mousedown', x1, y1);
        for (let i = 1; i <= 30; i++) { await ev('mousemove', x1 + (x2 - x1) * i / 30, y1 + (y2 - y1) * i / 30); await new Promise(q => setTimeout(q, 33)); }
        await ev('mouseup', x2, y2);
    } else if (a === '--click' || a === '--move') {       // canvas pixels (1280x800): --click X Y
        const r = JSON.parse(await evalJs(`JSON.stringify(document.querySelector('canvas').getBoundingClientRect())`));
        const x = r.left + +args.shift() * r.width / 1280, y = r.top + +args.shift() * r.height / 800;
        const ev = t => evalJs(`document.querySelector('canvas').dispatchEvent(new MouseEvent('${t}', { clientX: ${x}, clientY: ${y}, button: 0, bubbles: true }))`);
        await ev('mousemove');
        if (a === '--click') { await new Promise(r => setTimeout(r, 150)); await ev('mousedown'); await new Promise(r => setTimeout(r, 150)); await ev('mouseup'); }
    } else if (a === '--eval') {
        console.log(JSON.stringify(await evalJs(args.shift())));
    }
}
browser.close();
chrome.kill();
process.exit(0);
