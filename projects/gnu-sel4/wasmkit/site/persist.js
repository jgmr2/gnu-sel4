// persist.js: the RAM disk kept in the browser (TODO item 24). A worker with the system's memory
// compares the disk's region with what it last wrote every two seconds (and when the page is
// hidden) and writes the chunks that changed to a file of the origin's private file system
// (OPFS), through a synchronous handle: whatever the system's fs_ext2 wrote survives a reload.
// The page (wasmkit.js) reads the file back at the next boot, if it is of the same build.
// SPDX-License-Identifier: BSD-2-Clause
const CHUNK = 1 << 20;
onmessage = async ({ data: { memory, addr, size, initial } }) => {
    let h;
    try {
        const root = await navigator.storage.getDirectory();
        h = await (await root.getFileHandle('disk.img', { create: true })).createSyncAccessHandle();
    } catch (e) { postMessage({ type: 'off', why: String(e) }); return; }       // another tab has it, or no OPFS
    const disk = new Uint8Array(memory.buffer, addr, size), shadow = new Uint8Array(size);
    if (initial) { shadow.fill(0); } else shadow.set(disk);                      // from the file: equal already
    if (initial) h.truncate(size);                                               // the whole size, zeros as they come
    const flush = () => {
        const t = performance.now();
        let chunks = 0;
        for (let off = 0; off < size; off += CHUNK) {
            const n = Math.min(CHUNK, size - off), a = disk.subarray(off, off + n), b = shadow.subarray(off, off + n);
            const x = new Uint32Array(a.buffer, a.byteOffset, n >> 2), y = new Uint32Array(b.buffer, b.byteOffset, n >> 2);
            let i = 0;
            while (i < x.length && x[i] === y[i]) i++;
            if (i === x.length) continue;
            const copy = new Uint8Array(a);                                      // a private copy: the system keeps running
            h.write(copy, { at: off });
            b.set(copy);
            chunks++;
        }
        if (chunks) { h.flush(); postMessage({ type: 'saved', chunks, ms: Math.round(performance.now() - t) }); }
        return chunks;
    };
    if (initial) { flush(); postMessage({ type: 'ready' }); } else postMessage({ type: 'ready' });
    setInterval(flush, 2000);
    onmessage = ({ data }) => { if (data === 'flush') flush(); };
};
