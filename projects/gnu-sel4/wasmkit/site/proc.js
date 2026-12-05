// proc.js: one posix_server process on wasmkit (TODO item 24, 1b): its module on a memory of its
// own, and its calls to the server. A call: the process's shared buffer (PROC_BUF_BASE in its
// memory) copied to its megabyte of the system's (proc_bufs, where the server sees it), the
// message registers in its block (wasmkit.h: wk_proc), the server's call lock and call word as
// wasmkit.c's ppcall uses them, then the buffer copied back.
// SPDX-License-Identifier: BSD-2-Clause
const PD0 = 0x10000 + 1024, PD_SIZE = 1024, PROCS = 0x18000, FROM_PROC = 0x100;
const BUF = 0x10000, BUF_SIZE = 0x100000, PATH2 = 0x8000;
const NR = { read: 0, write: 1, pread64: 17, pwrite64: 18, readv: 19, writev: 20, getdents64: 217,
             readlink: 89, readlinkat: 267, getcwd: 79, execve: 59, exit: 60, exit_group: 231, recvfrom: 45, sendto: 44 };
const RETRY = -0x7000n;

onmessage = async ({ data: { sys, memory, bytes, slot, server, procBufs, args, argc, envc, debug, fork } }) => {
    const trace = debug ? t => postMessage({ type: 'log', text: t }) : () => {};
    const sv = PD0 + server * PD_SIZE, me = PROCS + slot * 256, stage = procBufs + slot * BUF_SIZE;
    const i32 = new Int32Array(sys.buffer), mr = new BigInt64Array(sys.buffer, me + 16, 16);
    const sysU8 = new Uint8Array(sys.buffer);
    let wake0 = 0;
    const SEQ = sv / 4, LOCK = sv / 4 + 1, CALL = sv / 4 + 4, FROM = sv / 4 + 5, CH = sv / 4 + 6;
    const INFO = new BigInt64Array(sys.buffer, sv + 32, 2), WAKE = me / 4;

    // how much of the buffer a call reads, and its answer fills (the rest is never looked at)
    const inLen = (n, a3, a4) => (n === NR.write || n === NR.pwrite64 || n === NR.sendto) && !a4 ? Math.min(a3, BUF_SIZE)
        : n === NR.execve || n === NR.writev ? BUF_SIZE : PATH2 + 0x1000;
    const outLen = (n, r) => r > 0 && [NR.read, NR.pread64, NR.readv, NR.getdents64, NR.readlink, NR.readlinkat,
                                       NR.getcwd, NR.recvfrom].includes(n) ? Math.min(r, BUF_SIZE) : 0x1000;

    // A call to the server: the registers n, a1..a6 in, the reply's 7 out (POSIX_NUM_MRS)
    const call = regs => {
        const N = Number(regs[0]), mem = new Uint8Array(memory.buffer);
        sysU8.set(mem.subarray(BUF, BUF + inLen(N, Number(regs[3]), Number(regs[4]))), stage);
        for (let i = 0; i < 7; i++) mr[i] = regs[i];
        while (Atomics.compareExchange(i32, LOCK, 0, 1) !== 0) Atomics.wait(i32, LOCK, 1);
        wake0 = Atomics.load(i32, WAKE);
        i32[FROM] = FROM_PROC + slot; i32[CH] = slot;
        INFO[0] = 0n; INFO[1] = 7n;
        Atomics.store(i32, CALL, 1);
        Atomics.add(i32, SEQ, 1); Atomics.notify(i32, SEQ);
        for (let k = 0; Atomics.load(i32, CALL) !== 2; k++) if (k > 20000) Atomics.wait(i32, CALL, 1);
        const r = mr[0];
        if (r === RETRY) trace(`call ${N}: retry (wake ${wake0})`);
        for (let i = 0; i < 7; i++) regs[i] = mr[i];
        Atomics.store(i32, CALL, 0);
        Atomics.store(i32, LOCK, 0); Atomics.notify(i32, LOCK, 1);
        // A successful execve, or exit: this slot is another program's now (a worker of its own,
        // or init again); this one never runs again (musl calls exit again if exit_group
        // returns: the server would take it for the new program's), and the page ends its worker
        if ((N === NR.execve && r === 0n) || N === NR.exit || N === NR.exit_group)
            for (;;) Atomics.wait(i32, WAKE, Atomics.load(i32, WAKE));
        if (r !== RETRY) new Uint8Array(memory.buffer).set(sysU8.subarray(stage, stage + outLen(N, Number(r))), BUF);
        return r;
    };
    // fork (runtime/syscall.c, wasm.h): asyncify unwinds the process's stack into the runtime's buffer,
    // the server copies the memory for a child (mem_fork) and both rewind: the call returns the
    // child's pid (or -errno) in the parent and 0 in the child's copy
    let inst, forkBuf = 0, forkRet = 0n;
    const SYS_FORK = 57n;
    const wk_fork = (buf, size) => {
        if (inst.exports.asyncify_get_state() === 2) {              // rewinding: the call returns
            inst.exports.asyncify_stop_rewind();
            return Number(forkRet);
        }
        const dv = new DataView(memory.buffer);
        dv.setUint32(buf, buf + 12, true); dv.setUint32(buf + 4, buf + size, true);   // asyncify's data: cursor, end
        forkBuf = buf;
        inst.exports.asyncify_start_unwind(buf);
        return 0;
    };
    const env = {
        memory, wk_fork,
        wk_ipc: p => { call(new BigInt64Array(memory.buffer, p, 7)); },        // the runtime (runtime/wasm.h)
        wk_call: (...a) => call(a),                                           // wasmkit/hello.c, no libc
        wk_wait() { trace(`wait from ${wake0}`); const w = Atomics.wait(i32, WAKE, wake0); trace(`woken: ${w}, wake ${Atomics.load(i32, WAKE)}`); },
        wk_mr: i => mr[i],
        wk_now_ns: () => BigInt(Math.round((performance.timeOrigin + performance.now()) * 1e6)),
        wk_random: () => crypto.getRandomValues(new Uint32Array(1))[0],
        // The startup block as on a 32-bit Linux: argc, argv[], 0, envp[], 0, auxv, then the strings
        wk_startup(block, size) {
            const strs = [], dec = new TextDecoder();
            for (let o = 0; strs.length < argc + envc; ) { const e = args.indexOf(0, o); strs.push(args.subarray(o, e + 1)); o = e + 1; }
            const words = 1 + argc + 1 + envc + 1 + 4, dv = new DataView(memory.buffer), mem = new Uint8Array(memory.buffer);
            let at = block + words * 4, w = block;
            const put = v => { dv.setUint32(w, v, true); w += 4; };
            const ptrs = strs.map(b => { const p = at; mem.set(b, at); at += b.length; return p; });
            if (at > block + size) throw new Error('arguments too long');
            put(argc);
            ptrs.slice(0, argc).forEach(put); put(0);
            ptrs.slice(argc).forEach(put); put(0);
            put(6); put(4096); put(0); put(0);                                // AT_PAGESZ, AT_NULL
        },
    };
    try {
        const { instance } = await WebAssembly.instantiate(bytes, { env });
        inst = instance;
        const x = instance.exports;
        if (fork) {                                                 // a child: its stack from the buffer, its call returns 0
            x.wk_set_sp(new DataView(memory.buffer).getUint32(fork.buf + 8, true));
            forkRet = 0n;
            x.asyncify_start_rewind(fork.buf);
        }
        x._start();
        while (x.asyncify_get_state && x.asyncify_get_state() === 1) {   // unwound for a fork
            x.asyncify_stop_unwind();
            new DataView(memory.buffer).setUint32(forkBuf + 8, x.wk_get_sp(), true);   // for the child
            const regs = new BigInt64Array(7); regs[0] = SYS_FORK; regs[1] = BigInt(forkBuf);
            forkRet = call(regs);
            x.asyncify_start_rewind(forkBuf);
            x._start();
        }
    } catch (e) {                                  // a trap, or a module it cannot load: to the page
        postMessage({ type: 'crash', text: `${e}\n${e.stack || ''}` });
    }
};
