// pocket.js — the browser side of Pinguus Pocket (a --pre-js of build_web.sh).
// The C++ app calls Module.PP.*:
//   files / camera / photo / microphone  -> files in /data/media (IndexedDB), then pp_picked(path)
//   YOUTUBE: the video plays in a panel and a piece of it is grabbed from this tab
//            (getDisplayMedia + Region Capture), random YouTube with your API key
//   RANDOM:  a free clip from the Internet Archive (a random 30 s window of it)
//   media(): decodes a clip (decodeAudioData + a <video> seeked frame by frame) -> pp_media
//   writer*: the video, WebCodecs H.264 + AAC (or Opus), put in an MP4 here
Module.PP = (function () {
    const PP = {};
    const SR = 44100;

    // ------------------------------------------------------------ the project in the browser's storage
    Module.preRun = Module.preRun || [];
    Module.preRun.push(function () {
        FS.mkdir('/data');
        FS.mount(IDBFS, {}, '/data');
        addRunDependency('pp-idb');
        FS.syncfs(true, function () { removeRunDependency('pp-idb'); });
        try { if (navigator.storage && navigator.storage.persist) navigator.storage.persist(); } catch (e) { }
        if (/[?&]test\b/.test(location.search)) {   // self test: the clips of _test/clips.txt go to /test
            FS.mkdir('/test');
            addRunDependency('pp-test');
            (async () => {
                try {
                    const list = await (await fetch('_test/clips.txt')).text();
                    for (const n of list.split(/\r?\n/).map(x => x.trim()).filter(Boolean)) FS.writeFile('/test/' + n, new Uint8Array(await (await fetch('_test/' + n)).arrayBuffer()));
                    FS.writeFile('/test/clips.txt', list);
                    try {   // more test files (not clips): the transparent PNG / GIF
                        const extra = await (await fetch('_test/extra.txt')).text();
                        for (const n of extra.split(/\r?\n/).map(x => x.trim()).filter(Boolean)) FS.writeFile('/test/' + n, new Uint8Array(await (await fetch('_test/' + n)).arrayBuffer()));
                    } catch (e) { }
                } catch (e) { console.log('TEST: no test clips: ' + e); }
                removeRunDependency('pp-test');
            })();
        }
    });
    let syncTimer = 0, syncing = false, syncAgain = false;
    function doSync() {
        if (syncing) { syncAgain = true; return; }
        syncing = true;
        FS.syncfs(false, function () { syncing = false; if (syncAgain) { syncAgain = false; doSync(); } });
    }
    PP.sync = function () { clearTimeout(syncTimer); syncTimer = setTimeout(doSync, 500); };

    // ------------------------------------------------------------ fingers and the mouse
    // Kept here so a quick tap (down and up between two frames) is still seen once.
    const ptrs = new Map();
    (function () {
        const c = Module.canvas;
        if (!c) return;
        const pos = e => { const r = c.getBoundingClientRect(); return [(e.clientX - r.left) * c.width / r.width, (e.clientY - r.top) * c.height / r.height]; };
        c.addEventListener('pointerdown', e => {
            if (e.button > 0) return;
            e.preventDefault();
            try { c.setPointerCapture(e.pointerId); } catch (err) { }
            const [x, y] = pos(e);
            ptrs.set(e.pointerId, { x, y, up: false, seen: false });
            c.focus();
        });
        c.addEventListener('pointermove', e => { const p = ptrs.get(e.pointerId); if (p && !p.up) { const q = pos(e); p.x = q[0]; p.y = q[1]; } });
        const end = e => { const p = ptrs.get(e.pointerId); if (!p) return; if (p.seen) ptrs.delete(e.pointerId); else p.up = true; };
        c.addEventListener('pointerup', end);
        c.addEventListener('pointercancel', end);
    })();
    PP.pollPointers = function (out, max) {   // [id, x, y] per finger, in canvas pixels
        let n = 0;
        for (const [id, p] of ptrs) {
            if (n >= max) break;
            HEAP32[(out >> 2) + n * 3] = id; HEAPF32[(out >> 2) + n * 3 + 1] = p.x; HEAPF32[(out >> 2) + n * 3 + 2] = p.y;
            p.seen = true; n++;
        }
        for (const [id, p] of Array.from(ptrs)) if (p.up && p.seen) ptrs.delete(id);
        return n;
    };

    // ------------------------------------------------------------ talking to the app
    function cstr(s, fn) { const p = stringToNewUTF8(s); try { fn(p); } finally { _free(p); } }
    const toast = s => cstr(String(s), p => _pp_toast(p));
    const picked = path => cstr(path, p => _pp_picked(p));
    PP.toast = toast;
    // ------------------------------------------------------------ MIDI (WebMIDI with SysEx: Chrome, Edge, Opera, Firefox)
    // Every byte in goes to the C++ side (notes, clock, the EP-133 K.O. II SysEx); out goes
    // to the K.O. II (or the first output). The clock, when Pocket leads, is scheduled here
    // with WebMIDI timestamps (exact, whatever the frame rate).
    let midi = null, midiOut = null, midiAsked = false;
    const isKo = n => /EP-?133|K\.O\./i.test(n || '');
    function midiRescan() {
        if (!midi) return;
        let best = null;
        for (const o of midi.outputs.values()) if (!best || (isKo(o.name) && !isKo(best.name))) best = o;
        midiOut = best;
        for (const i of midi.inputs.values()) if (!i._pp) {
            i._pp = true;
            i.onmidimessage = e => {
                const d = e.data; const ptr = _malloc(d.length);
                HEAPU8.set(d, ptr); _pp_midi_bytes(ptr, d.length); _free(ptr);
            };
        }
        let ko = null; for (const i of midi.inputs.values()) if (isKo(i.name)) ko = i.name;
        cstr(midiOut ? midiOut.name : (ko || ''), q => _pp_midi_name(q));
    }
    PP.midiStart = async function () {
        if (midi || midiAsked) return;
        midiAsked = true;
        if (!navigator.requestMIDIAccess) { toast('No MIDI in this browser (Safari): use Chrome, Edge, Opera or Firefox'); return; }
        try {
            midi = await navigator.requestMIDIAccess({ sysex: true });
            midi.onstatechange = () => midiRescan();
            midiRescan();
        } catch (e) { midiAsked = false; toast('MIDI was not allowed (' + e.name + ')'); }
    };
    PP.midiSend = function (bytes) {
        if (!midiOut) return 0;
        try { midiOut.send(bytes); return 1; } catch (e) { console.warn('midi send', e); return 0; }
    };
    // clock: mode 2 = Pocket leads. beat = where the song is now (in beats).
    const clk = { mode: 0, playing: false, bpm: 120, anchorBeat: 0, anchorT: 0, nextTick: 0, freeT0: 0, freeN: 0 };
    PP.clockState = function (mode, playing, bpm, beat) {
        const now = performance.now();
        if (mode !== 2 || !midiOut) { if (clk.mode === 2 && clk.playing && midiOut) midiOut.send([0xFC]); clk.mode = mode; clk.playing = false; return; }
        if (clk.mode !== 2) { clk.freeT0 = now; clk.freeN = 0; }
        clk.mode = 2;
        if (playing && !clk.playing) { midiOut.send([0xFA]); clk.nextTick = 0; clk.anchorBeat = beat; clk.anchorT = now; }
        if (!playing && clk.playing) { midiOut.send([0xFC]); clk.freeT0 = now; clk.freeN = 0; }
        clk.playing = playing;
        if (playing && (Math.abs(bpm - clk.bpm) > 0.01 || Math.abs((clk.anchorBeat + (now - clk.anchorT) * clk.bpm / 60000) - beat) > 0.05)) { clk.anchorBeat = beat; clk.anchorT = now; }
        clk.bpm = bpm;
    };
    setInterval(() => {   // ticks for the next 60 ms, sent with their exact time
        if (clk.mode !== 2 || !midiOut) return;
        const now = performance.now(), ahead = now + 60, msPerTick = 60000 / clk.bpm / 24;
        if (clk.playing) {
            const tickAt = k => clk.anchorT + (k / 24 - clk.anchorBeat) * 60000 / clk.bpm;
            if (clk.nextTick < Math.ceil(clk.anchorBeat * 24)) clk.nextTick = Math.ceil(clk.anchorBeat * 24);
            while (tickAt(clk.nextTick) < now - 20) clk.nextTick++;   // late (a busy frame): skip, do not flood
            while (tickAt(clk.nextTick) < ahead) { midiOut.send([0xF8], Math.max(now, tickAt(clk.nextTick))); clk.nextTick++; }
        } else {
            while (clk.freeT0 + clk.freeN * msPerTick < now - 20) clk.freeN++;
            while (clk.freeT0 + clk.freeN * msPerTick < ahead) { midiOut.send([0xF8], Math.max(now, clk.freeT0 + clk.freeN * msPerTick)); clk.freeN++; }
        }
    }, 15);

    let testWait = null;
    PP.testDone = function () { (testWait || Promise.resolve()).then(() => console.log('TEST: DONE')); };
    async function testVerify(path) {   // the exported MP4: size, and does the browser play it?
        testWait = (testWait || Promise.resolve()).then(async () => {
            try {
                const b = await PP.exports.get(path);
                const v = document.createElement('video'); v.muted = true;
                const ok = new Promise((res, rej) => { v.onloadedmetadata = res; v.onerror = () => rej(new Error('cannot play it')); });
                v.src = URL.createObjectURL(b);
                await ok;
                console.log('TEST: mp4 ' + b.size + ' bytes, ' + v.videoWidth + 'x' + v.videoHeight + ', ' + v.duration.toFixed(2) + ' s, codecs ' + caps.v + ' + ' + (caps.a ? caps.a.codec : 'no sound'));
                PP.lastExport = b;
                v.currentTime = Math.min(2, v.duration / 2);
                await once(v, 'seeked', 5000);
                const cv = document.createElement('canvas'); cv.width = 480; cv.height = Math.round(480 * v.videoHeight / v.videoWidth);
                cv.getContext('2d').drawImage(v, 0, 0, cv.width, cv.height);
                console.log('TEST: frame ' + cv.toDataURL('image/jpeg', 0.8));
                const ab = await new OfflineAudioContext(2, 1, SR).decodeAudioData(await b.arrayBuffer());
                let sum = 0; const ch = ab.getChannelData(0); for (let i = 0; i < ch.length; i++) sum += ch[i] * ch[i];
                console.log('TEST: mp4 sound ' + ab.duration.toFixed(2) + ' s, rms ' + Math.sqrt(sum / Math.max(1, ch.length)).toFixed(4));
            } catch (e) { console.log('TEST: mp4 FAILED ' + (e && e.message || e)); }
        });
    }
    PP.call = function (what, arg) {
        const f = { testVerify, pickMedia, captureVideo, pickPicture, takePhoto, startMic, stopMic, download, share, youtube, randomClip, sync: PP.sync }[what];
        if (f) Promise.resolve(f(arg)).catch(e => { console.error(e); toast('Error: ' + (e && e.message || e)); });
    };

    // ------------------------------------------------------------ files
    const safe = n => String(n).replace(/[^A-Za-z0-9._-]/g, '_').slice(-80);
    async function saveFile(data, name) {
        const buf = data instanceof Blob ? new Uint8Array(await data.arrayBuffer()) : new Uint8Array(data);
        const path = '/data/media/' + Date.now() + '_' + safe(name);
        FS.writeFile(path, buf);
        PP.sync();
        return path;
    }
    function chooser(accept, multiple, capture) {
        return new Promise(res => {
            const i = document.createElement('input');
            i.type = 'file'; i.accept = accept; i.multiple = !!multiple;
            if (capture) i.setAttribute('capture', capture);
            i.style.display = 'none';
            document.body.appendChild(i);
            let done = false;
            const end = files => { if (done) return; done = true; i.remove(); res(files); };
            i.onchange = () => end(Array.from(i.files || []));
            i.addEventListener('cancel', () => end([]));
            i.click();
        });
    }
    async function addFiles(files, forPicture) {
        let n = 0;
        for (const f of files) {
            if (f.size > 250e6) { toast(f.name + ': too big (250 MB at most)'); continue; }
            picked(await saveFile(f, f.name)); n++;
            if (forPicture) break;
        }
        if (forPicture && !n) picked('');   // cancelled: the editor stops waiting
    }
    async function pickMedia() { await addFiles(await chooser('video/*,audio/*,image/*,.gif,.mkv,.flac,.opus', true)); }
    async function captureVideo() { await addFiles(await chooser('video/*', false, 'environment')); }
    async function pickPicture() { await addFiles(await chooser('image/*,video/*,.gif', false), true); }
    async function takePhoto() { await addFiles(await chooser('image/*', false, 'environment'), true); }

    // ------------------------------------------------------------ microphone
    let micRec = null;
    async function startMic(dev) {
        try {
            const raw = { echoCancellation: false, noiseSuppression: false, autoGainControl: false };
            let st = await navigator.mediaDevices.getUserMedia({ audio: raw });
            if (dev) {   // a named input (the KO II's USB sound): the labels are known once the microphone is allowed
                const ins = (await navigator.mediaDevices.enumerateDevices()).filter(d => d.kind === 'audioinput' && d.label.toUpperCase().includes(dev.toUpperCase()));
                st.getTracks().forEach(t => t.stop());
                if (!ins.length) { toast('No ' + dev + ' sound input: plug the KO II with USB'); _pp_mic(0); return; }
                st = await navigator.mediaDevices.getUserMedia({ audio: Object.assign({ deviceId: { exact: ins[0].deviceId }, channelCount: 2 }, raw) });
            }
            const chunks = [];
            micRec = new MediaRecorder(st);
            micRec.ondataavailable = e => { if (e.data && e.data.size) chunks.push(e.data); };
            micRec.onstop = async () => {
                st.getTracks().forEach(t => t.stop());
                const type = micRec.mimeType || 'audio/webm';
                const ext = type.includes('mp4') ? 'm4a' : type.includes('ogg') ? 'ogg' : 'webm';
                if (chunks.length) picked(await saveFile(new Blob(chunks, { type }), 'mic.' + ext));
                micRec = null;
            };
            micRec.start(200);
            _pp_mic(1);
        } catch (e) { toast('The microphone is needed to record a sound'); _pp_mic(0); }
    }
    function stopMic() { _pp_mic(0); if (micRec && micRec.state !== 'inactive') micRec.stop(); }

    // ------------------------------------------------------------ reading clips
    const MIME = { mp4: 'video/mp4', m4v: 'video/mp4', mov: 'video/quicktime', webm: 'video/webm', mkv: 'video/x-matroska', ogv: 'video/ogg', avi: 'video/x-msvideo',
        mp3: 'audio/mpeg', wav: 'audio/wav', ogg: 'audio/ogg', oga: 'audio/ogg', opus: 'audio/ogg', m4a: 'audio/mp4', aac: 'audio/aac', flac: 'audio/flac' };
    const mimeOf = p => MIME[p.split('.').pop().toLowerCase()] || '';
    function startOf(path) {   // RANDOM clips start somewhere inside the file
        try { return parseFloat(new TextDecoder().decode(FS.readFile(path + '.start'))) || 0; } catch (e) { return 0; }
    }
    const urls = new Map();
    function urlOf(path) {
        let u = urls.get(path);
        if (!u) { u = URL.createObjectURL(new Blob([FS.readFile(path)], { type: mimeOf(path) })); urls.set(path, u); if (urls.size > 24) { const k = urls.keys().next().value; URL.revokeObjectURL(urls.get(k)); urls.delete(k); } }
        return u;
    }
    function once(el, ev, ms) {
        return new Promise(r => { let t = 0; const f = () => { clearTimeout(t); el.removeEventListener(ev, f); r(true); }; el.addEventListener(ev, f); t = setTimeout(() => { el.removeEventListener(ev, f); r(false); }, ms); });
    }
    async function openMedia(url) {
        const v = document.createElement('video');
        v.muted = true; v.playsInline = true; v.preload = 'auto';
        const ok = new Promise((res, rej) => { v.onloadedmetadata = () => res(); v.onerror = () => rej(new Error('cannot open')); });
        v.src = url;
        await ok;
        if (!isFinite(v.duration)) {   // recordings (MediaRecorder) do not say how long they are
            const got = once(v, 'durationchange', 5000);
            v.currentTime = 1e7;
            await got;
            for (let k = 0; k < 20 && !isFinite(v.duration); k++) await once(v, 'durationchange', 300);
            v.currentTime = 0;
            await once(v, 'seeked', 3000);
        }
        return v;
    }
    async function seek(v, t) {
        t = Math.max(0, Math.min(t, (isFinite(v.duration) ? v.duration : t) - 0.01));
        if (Math.abs(v.currentTime - t) < 0.0005 && v.readyState >= 2) return;
        const done = once(v, 'seeked', 4000);
        v.currentTime = t;
        await done;
        if (v.readyState < 2) await once(v, 'canplay', 1000);
    }
    let decodeCtx = null;
    let chain = Promise.resolve();
    PP.media = function (id, path, wantAudio, maxSec, wantFrames, t0, t1, outW, fps) {
        chain = chain.then(() => mediaJob(id, path, wantAudio, maxSec, wantFrames, t0, t1, outW, fps)).catch(e => console.error(e));
    };
    async function mediaJob(id, path, wantAudio, maxSec, wantFrames, t0, t1, outW, fps) {
        let ok = 0, hasV = 0, hasA = 0, w = 0, h = 0, dur = 0, aPtr = 0, aFrames = 0, vPtr = 0, fw = 0, fh = 0, fn = 0;
        const off = startOf(path);
        let v = null;
        try {
            v = await openMedia(urlOf(path));
            ok = 1; w = v.videoWidth; h = v.videoHeight; hasV = w > 0 ? 1 : 0;
            dur = Math.max(0, (isFinite(v.duration) ? v.duration : 0) - off);
        } catch (e) { v = null; }
        if (wantAudio) {
            try {
                const data = FS.readFile(path);
                if (!decodeCtx) decodeCtx = new OfflineAudioContext(2, 1, SR);
                const buf = await decodeCtx.decodeAudioData(data.buffer.slice(data.byteOffset, data.byteOffset + data.byteLength));
                const s0 = Math.min(buf.length, Math.floor(off * SR)), n = Math.min(buf.length - s0, Math.floor(maxSec * SR));
                if (n > 0) {
                    const L = buf.getChannelData(0).subarray(s0, s0 + n), R = buf.numberOfChannels > 1 ? buf.getChannelData(1).subarray(s0, s0 + n) : L;
                    aPtr = _malloc(n * 8);
                    const out = HEAPF32.subarray(aPtr >> 2, (aPtr >> 2) + n * 2);
                    for (let i = 0; i < n; i++) { out[2 * i] = L[i]; out[2 * i + 1] = R[i]; }
                    aFrames = n; hasA = 1; ok = 1;
                    if (!dur) dur = buf.duration - off;
                }
            } catch (e) { /* a video without sound, or a picture */ }
        }
        if (wantFrames && v && hasV) {
            try {
                fw = Math.max(2, Math.min(outW, w) & ~1); fh = Math.max(2, Math.round(fw * h / w) & ~1);
                const end = Math.min(t1, dur > 0 ? dur : t1);
                const count = Math.max(1, Math.min(600, Math.ceil((end - t0) * fps)));
                const cv = PP._cv || (PP._cv = document.createElement('canvas'));
                cv.width = fw; cv.height = fh;
                const g = cv.getContext('2d', { willReadFrequently: true });
                const rgb = new Uint8Array(fw * fh * 3 * count);
                for (let k = 0; k < count; k++) {
                    await seek(v, off + Math.min(t0 + k / fps, Math.max(0, end - 0.02)));
                    g.drawImage(v, 0, 0, fw, fh);
                    const px = g.getImageData(0, 0, fw, fh).data;
                    let o = k * fw * fh * 3;
                    for (let i = 0; i < px.length; i += 4) { rgb[o++] = px[i]; rgb[o++] = px[i + 1]; rgb[o++] = px[i + 2]; }
                    fn++;
                }
                vPtr = _malloc(rgb.length);
                HEAPU8.set(rgb, vPtr);
            } catch (e) { console.warn('frames', e); fn = 0; }
        }
        if (v) { v.removeAttribute('src'); v.load(); }
        if (PP.testing && path.includes('youtube_')) console.log('TEST: grabbed clip read: ok ' + ok + ', picture ' + hasV + ' ' + w + 'x' + h + ', sound ' + hasA + ' (' + (aFrames / SR).toFixed(2) + ' s), length ' + dur.toFixed(2) + ' s, frames ' + fn);
        try { _pp_media(id, ok, hasV, hasA, w, h, dur, aPtr, aFrames, vPtr, fw, fh, fn, fps); }
        finally { if (aPtr) _free(aPtr); if (vPtr) _free(vPtr); }
    }

    // ------------------------------------------------------------ the video writer: WebCodecs -> MP4
    const caps = { v: null, a: null };
    PP.caps = (async function () {
        try {
            for (const c of ['avc1.640028', 'avc1.4d0028', 'avc1.42001f']) {
                const r = await VideoEncoder.isConfigSupported({ codec: c, width: 1280, height: 720, bitrate: 6e6, framerate: 30, avc: { format: 'avc' } });
                if (r.supported) { caps.v = c; break; }
            }
        } catch (e) { }
        try {
            const aac = { codec: 'mp4a.40.2', sampleRate: SR, numberOfChannels: 2, bitrate: 192000 };
            if ((await AudioEncoder.isConfigSupported(aac)).supported) caps.a = aac;
            else {
                const op = { codec: 'opus', sampleRate: 48000, numberOfChannels: 2, bitrate: 160000 };
                if ((await AudioEncoder.isConfigSupported(op)).supported) caps.a = op;
            }
        } catch (e) { }
    })();
    const writers = new Map();
    let writerId = 0;
    PP.exports = new Map();
    PP.writerOpen = function (path, w, h, fps) {
        if (!caps.v) { toast(typeof VideoEncoder === 'undefined' ? 'This browser cannot make videos: use Chrome or Edge' : 'No H.264 encoder in this browser'); return 0; }
        const W = { path, w, h, fps, vs: [], as: [], vdesc: null, adesc: null, frame: 0, err: null, aenc: null, aT: 0, rbuf: null, rpos: 0 };
        W.venc = new VideoEncoder({
            output: (chunk, meta) => {
                if (meta && meta.decoderConfig && meta.decoderConfig.description) W.vdesc = new Uint8Array(meta.decoderConfig.description.buffer || meta.decoderConfig.description).slice();
                const d = new Uint8Array(chunk.byteLength); chunk.copyTo(d);
                W.vs.push({ d, key: chunk.type === 'key' });
            },
            error: e => { W.err = e; console.error(e); }
        });
        W.venc.configure({ codec: caps.v, width: w, height: h, bitrate: w * h > 1e6 ? 6e6 : 4e6, framerate: fps, avc: { format: 'avc' } });
        if (caps.a) {
            W.acfg = caps.a;
            W.aenc = new AudioEncoder({
                output: (chunk, meta) => {
                    if (meta && meta.decoderConfig && meta.decoderConfig.description) W.adesc = new Uint8Array(meta.decoderConfig.description.buffer || meta.decoderConfig.description).slice();
                    const d = new Uint8Array(chunk.byteLength); chunk.copyTo(d);
                    W.as.push({ d, dur: chunk.duration || 0 });
                },
                error: e => { W.err = e; console.error(e); }
            });
            W.aenc.configure(caps.a);
        } else toast('No sound encoder in this browser: the video will be silent');
        writers.set(++writerId, W);
        return writerId;
    };
    PP.writerBusy = function () { for (const W of writers.values()) if (W.venc.encodeQueueSize > 6) return 1; return 0; };
    PP.writerFrame = function (id, rgba) {
        const W = writers.get(id);
        if (!W || W.err) return 0;
        const vf = new VideoFrame(new Uint8Array(rgba), { format: 'RGBA', codedWidth: W.w, codedHeight: W.h, timestamp: Math.round(W.frame * 1e6 / W.fps), duration: Math.round(1e6 / W.fps) });
        W.venc.encode(vf, { keyFrame: W.frame % (W.fps * 2) === 0 });
        vf.close();
        W.frame++;
        return 1;
    };
    function resample48(W, inp) {   // 44100 -> 48000, linear, for Opus
        let buf = inp;
        if (W.rbuf && W.rbuf.length) { buf = new Float32Array(W.rbuf.length + inp.length); buf.set(W.rbuf); buf.set(inp, W.rbuf.length); }
        const nIn = buf.length / 2, step = SR / 48000;
        const out = [];
        let p = W.rpos;
        while (p + 1 < nIn) { const i = Math.floor(p), f = p - i; out.push(buf[2 * i] * (1 - f) + buf[2 * i + 2] * f, buf[2 * i + 1] * (1 - f) + buf[2 * i + 3] * f); p += step; }
        const keep = Math.floor(p);
        W.rbuf = buf.slice(keep * 2); W.rpos = p - keep;
        return new Float32Array(out);
    }
    PP.writerAudio = function (id, st, frames) {
        const W = writers.get(id);
        if (!W || W.err) return 0;
        if (!W.aenc) return 1;
        let data = new Float32Array(st), rate = SR;
        if (W.acfg.sampleRate === 48000) { data = resample48(W, data); rate = 48000; }
        const n = data.length / 2;
        if (!n) return 1;
        const ad = new AudioData({ format: 'f32', sampleRate: rate, numberOfFrames: n, numberOfChannels: 2, timestamp: Math.round(W.aT * 1e6 / rate), data });
        W.aenc.encode(ad); ad.close();
        W.aT += n;
        return 1;
    };
    PP.writerClose = function (id) {
        const W = writers.get(id);
        if (!W) return 0;
        writers.delete(id);
        const done = (async () => {
            await W.venc.flush(); W.venc.close();
            if (W.aenc) { await W.aenc.flush(); W.aenc.close(); }
            if (W.err) throw W.err;
            return muxMp4(W);
        })();
        done.catch(e => toast('The video could not be written: ' + (e && e.message || e)));
        PP.exports.set(W.path, done);
        return 1;
    };

    // ---- a small MP4 muxer: ftyp, mdat (all video, then all sound), moov
    const enc = new TextEncoder();
    function cat(parts) {
        let n = 0; for (const p of parts) n += p.length;
        const o = new Uint8Array(n); let k = 0; for (const p of parts) { o.set(p, k); k += p.length; } return o;
    }
    const u8 = v => new Uint8Array([v & 255]);
    const u16 = v => new Uint8Array([(v >> 8) & 255, v & 255]);
    const u24 = v => new Uint8Array([(v >> 16) & 255, (v >> 8) & 255, v & 255]);
    const u32 = v => { const b = new Uint8Array(4); new DataView(b.buffer).setUint32(0, v >>> 0); return b; };
    const zeros = n => new Uint8Array(n);
    function box(type, ...parts) { const body = cat(parts); const head = cat([u32(body.length + 8), enc.encode(type)]); return cat([head, body]); }
    function fbox(type, v, flags, ...parts) { return box(type, u8(v), u24(flags), ...parts); }
    const MATRIX = cat([u32(0x00010000), u32(0), u32(0), u32(0), u32(0x00010000), u32(0), u32(0), u32(0), u32(0x40000000)]);
    function desc(tag, ...parts) { const b = cat(parts); return cat([u8(tag), u8(b.length), b]); }
    function stts(durs) {
        const runs = [];
        for (const d of durs) { if (runs.length && runs[runs.length - 1][1] === d) runs[runs.length - 1][0]++; else runs.push([1, d]); }
        return fbox('stts', 0, 0, u32(runs.length), ...runs.map(r => cat([u32(r[0]), u32(r[1])])));
    }
    function trak(id, kind, scale, durs, sizes, keys, offset, entry, movieDur, w, h) {
        const total = durs.reduce((a, b) => a + b, 0);
        const stbl = box('stbl',
            fbox('stsd', 0, 0, u32(1), entry),
            stts(durs),
            ...(keys ? [fbox('stss', 0, 0, u32(keys.length), ...keys.map(k => u32(k)))] : []),
            fbox('stsc', 0, 0, u32(1), u32(1), u32(sizes.length), u32(1)),
            fbox('stsz', 0, 0, u32(0), u32(sizes.length), ...sizes.map(s => u32(s))),
            fbox('stco', 0, 0, u32(1), u32(offset)));
        const vid = kind === 'vide';
        return box('trak',
            fbox('tkhd', 0, 3, u32(0), u32(0), u32(id), u32(0), u32(movieDur), zeros(8), u16(0), u16(vid ? 0 : 1), u16(vid ? 0 : 0x0100), u16(0), MATRIX, u32(vid ? w * 65536 : 0), u32(vid ? h * 65536 : 0)),
            box('mdia',
                fbox('mdhd', 0, 0, u32(0), u32(0), u32(scale), u32(total), u16(0x55c4), u16(0)),
                fbox('hdlr', 0, 0, u32(0), enc.encode(kind), zeros(12), enc.encode(vid ? 'VideoHandler\0' : 'SoundHandler\0')),
                box('minf',
                    vid ? fbox('vmhd', 0, 1, zeros(8)) : fbox('smhd', 0, 0, zeros(4)),
                    box('dinf', fbox('dref', 0, 0, u32(1), fbox('url ', 0, 1))),
                    stbl)));
    }
    function muxMp4(W) {
        if (!W.vs.length || !W.vdesc) throw new Error('no video came out');
        const vScale = 90000, vDelta = Math.round(vScale / W.fps);
        const ftyp = box('ftyp', enc.encode('isom'), u32(512), enc.encode('isom'), enc.encode('iso2'), enc.encode('avc1'), enc.encode('mp41'));
        let vBytes = 0; for (const s of W.vs) vBytes += s.d.length;
        let aBytes = 0; for (const s of W.as) aBytes += s.d.length;
        const mdatHead = cat([u32(8 + vBytes + aBytes), enc.encode('mdat')]);
        const vOff = ftyp.length + 8, aOff = vOff + vBytes;
        const vDur = W.vs.length / W.fps;
        const tracks = [];
        const avc1 = box('avc1', zeros(6), u16(1), zeros(16), u16(W.w), u16(W.h), u32(0x00480000), u32(0x00480000), u32(0), u16(1), zeros(32), u16(0x18), u16(0xffff), box('avcC', W.vdesc));
        const keys = []; W.vs.forEach((s, i) => { if (s.key) keys.push(i + 1); });
        let movieDur = Math.round(vDur * 1000);
        let aTrak = null;
        if (W.as.length) {
            const opus = W.acfg.codec === 'opus', rate = W.acfg.sampleRate;
            let entry;
            if (opus) {
                let preskip = 312;
                if (W.adesc && W.adesc.length >= 12) preskip = W.adesc[10] | (W.adesc[11] << 8);
                entry = box('Opus', zeros(6), u16(1), zeros(8), u16(2), u16(16), u16(0), u16(0), u32(rate * 65536),
                    box('dOps', u8(0), u8(2), u16(preskip), u32(rate), u16(0), u8(0)));
            } else {
                const asc = W.adesc || new Uint8Array([0x12, 0x10]);
                const esds = fbox('esds', 0, 0, desc(3, u16(1), u8(0), desc(4, u8(0x40), u8(0x15), u24(0), u32(192000), u32(192000), desc(5, asc)), desc(6, u8(2))));
                entry = box('mp4a', zeros(6), u16(1), zeros(8), u16(2), u16(16), u16(0), u16(0), u32(rate * 65536), esds);
            }
            const durs = W.as.map(s => opus ? Math.max(1, Math.round(s.dur * rate / 1e6)) : 1024);
            const aDur = durs.reduce((a, b) => a + b, 0) / rate;
            movieDur = Math.max(movieDur, Math.round(aDur * 1000));
            aTrak = [rate, durs, W.as.map(s => s.d.length), aOff, entry, Math.round(aDur * 1000)];
        }
        tracks.push(trak(1, 'vide', vScale, W.vs.map(() => vDelta), W.vs.map(s => s.d.length), keys, vOff, avc1, Math.round(vDur * 1000), W.w, W.h));
        if (aTrak) tracks.push(trak(2, 'soun', aTrak[0], aTrak[1], aTrak[2], null, aTrak[3], aTrak[4], aTrak[5]));
        const mvhd = fbox('mvhd', 0, 0, u32(0), u32(0), u32(1000), u32(movieDur), u32(0x00010000), u16(0x0100), zeros(10), MATRIX, zeros(24), u32(tracks.length + 1));
        const moov = box('moov', mvhd, ...tracks);
        return new Blob([ftyp, mdatHead, ...W.vs.map(s => s.d), ...W.as.map(s => s.d), moov], { type: 'video/mp4' });
    }

    // ------------------------------------------------------------ saving / sharing the video
    async function videoBlob(path) {
        const p = PP.exports.get(path);
        if (p) { toast('Finishing the video...'); return await p; }
        return new Blob([FS.readFile(path)], { type: 'video/mp4' });
    }
    const nameOf = path => path.split('/').pop();
    async function download(path) {
        const b = await videoBlob(path);
        const a = document.createElement('a');
        a.href = URL.createObjectURL(b); a.download = nameOf(path);
        document.body.appendChild(a); a.click(); a.remove();
        setTimeout(() => URL.revokeObjectURL(a.href), 60000);
        toast('Saved: ' + nameOf(path) + ' (in your downloads)');
    }
    async function share(path) {
        const b = await videoBlob(path);
        const f = new File([b], nameOf(path), { type: 'video/mp4' });
        if (navigator.canShare && navigator.canShare({ files: [f] })) {
            try { await navigator.share({ files: [f], title: 'Pinguus Pocket' }); return; }
            catch (e) { if (e && e.name === 'AbortError') return; }
        }
        await download(path);
    }

    // ------------------------------------------------------------ RANDOM: a free clip from the Internet Archive
    const IA = [
        { mt: 'movies', q: 'collection:(classic_tv_commercials OR prelinger OR animationandcartoons OR classic_cartoons OR feature_films OR ephemera)', max: 30e6, ext: /\.(mp4|m4v)$/i },
        { mt: 'audio', q: 'collection:(oldtimeradio OR georgeblood OR netlabels)', max: 15e6, ext: /\.(mp3|ogg)$/i }];
    async function fetchJson(u) { const r = await fetch(u); if (!r.ok) throw new Error('HTTP ' + r.status); return r.json(); }
    async function fetchBytes(url, size, label) {
        const r = await fetch(url);
        if (!r.ok) throw new Error('HTTP ' + r.status);
        const total = +r.headers.get('content-length') || size || 0;
        if (!r.body || !total) return new Uint8Array(await r.arrayBuffer());
        const rd = r.body.getReader(); const parts = []; let got = 0, shown = 0;
        for (;;) {
            const { done, value } = await rd.read();
            if (done) break;
            parts.push(value); got += value.length;
            const pc = Math.floor(got * 100 / total);
            if (pc >= shown + 20) { shown = pc; toast(label + ' ' + pc + '%'); }
        }
        return cat(parts);
    }
    const parseLen = s => { if (!s) return 0; if (String(s).includes(':')) return String(s).split(':').reduce((a, b) => a * 60 + parseFloat(b), 0); return parseFloat(s) || 0; };
    let randomBusy = false;
    async function randomClip() {   // one at a time (a double tap does not fetch two)
        if (randomBusy) { toast('Still looking for the last random clip...'); return; }
        randomBusy = true;
        try { await randomOnce(); } finally { randomBusy = false; }
    }
    async function randomOnce() {
        toast('Looking for a random clip...');
        for (let tries = 0; tries < 6; tries++) {
            try {
                const set = Math.random() < 0.7 ? IA[0] : IA[1];
                const base = 'https://archive.org/advancedsearch.php?q=' + encodeURIComponent('mediatype:' + set.mt + ' AND ' + set.q) + '&fl[]=identifier&output=json';
                if (!set.n) set.n = (await fetchJson(base + '&rows=0')).response.numFound;
                const page = 1 + Math.floor(Math.random() * Math.max(1, Math.min(Math.floor(set.n / 50), 199)));
                const docs = (await fetchJson(base + '&rows=50&page=' + page)).response.docs;
                if (!docs.length) continue;
                const id = docs[Math.floor(Math.random() * docs.length)].identifier;
                const md = await fetchJson('https://archive.org/metadata/' + encodeURIComponent(id));
                const files = (md.files || []).filter(f => set.ext.test(f.name) && +f.size > 30e3 && +f.size < set.max);
                if (!files.length) continue;
                const f = files[Math.floor(Math.random() * files.length)];
                const url = 'https://archive.org/cors/' + encodeURIComponent(id) + '/' + f.name.split('/').map(encodeURIComponent).join('/');   // the CORS door of the archive
                const bytes = await fetchBytes(url, +f.size, 'Downloading');
                const path = await saveFile(bytes, id + '.' + f.name.split('.').pop());
                const len = parseLen(f.length);
                if (len > 40) FS.writeFile(path + '.start', String(Math.floor(Math.random() * (len - 30))));
                PP.sync();
                picked(path);
                toast('Random: ' + String(md.metadata && md.metadata.title || id).slice(0, 60));
                return;
            } catch (e) { console.warn('random', e); }
        }
        toast('No random clip this time (check the connection)');
    }

    // ------------------------------------------------------------ YOUTUBE: play it here, grab a piece of this tab
    let yt = null, ytRec = null, ytStream = null, ytTimer = 0, ytId = '';
    const ls = { get: k => { try { return localStorage.getItem(k) || ''; } catch (e) { return ''; } }, set: (k, v) => { try { localStorage.setItem(k, v); } catch (e) { } } };
    function ytIdOf(s) {
        s = String(s).trim();
        if (/^[A-Za-z0-9_-]{11}$/.test(s)) return s;
        const m = s.match(/(?:v=|youtu\.be\/|shorts\/|embed\/|live\/)([A-Za-z0-9_-]{11})/);
        return m ? m[1] : '';
    }
    function youtube() {
        if (!yt) buildYT();
        yt.root.style.display = 'flex';
        status(navigator.mediaDevices && navigator.mediaDevices.getDisplayMedia ? 'Paste a YouTube link, play it, then GRAB the piece you want.' : 'Paste a YouTube link. Here GRAB takes the sound with the microphone (volume up) and the thumbnail.');
    }
    function status(s) { if (yt) yt.status.textContent = s; }
    function loadYT(id) {
        ytId = id;
        yt.frame.innerHTML = '';
        const f = document.createElement('iframe');
        f.src = 'https://www.youtube-nocookie.com/embed/' + id + '?playsinline=1&rel=0';
        f.allow = 'autoplay; encrypted-media; picture-in-picture';
        f.referrerPolicy = 'strict-origin-when-cross-origin';
        yt.frame.appendChild(f);
        status('Play it, then GRAB. Chrome asks what to share: choose THIS tab and keep "share tab audio" on.');
    }
    const WORDS = ['commercial 1989', 'vhs', 'karaoke', 'infomercial', 'public access tv', 'cartoon intro', 'news bloopers', 'organ cover', 'cooking show', 'exercise video', 'magic trick', 'talent show', 'weather report', 'toy commercial', 'anime opening', 'sermon', 'game show', 'accordion', 'yodel', 'synth demo'];
    // ---- the Undertuber way (M:\PinguusMV\neocities-undertubertv): strange searches nobody types,
    // sent to public Piped mirrors (no key), keeping the videos almost nobody has watched
    const CAMERA_PREFIXES = ['IMG_', 'MVI_', 'DSC_', 'DSCN', 'MOV0', 'PIC_', 'WP_', 'VID_', 'CIMG', 'P10', '100_', 'PICT',
        'SDV_', 'MOV_', 'DVC_', 'CAM_', 'P00', 'P_20', 'GOPR', 'GH01', 'GX01', 'clip_', 'video_', 'capture_', 'rec_', 'take_'];
    const DEFAULT_TITLES = ['untitled video', 'my video', 'test upload', 'video (2)', 'video (1)', 'untitled project 1', 'my movie', 'new video',
        'first video', 'test', 'untitled', 'video0001', 'home video', 'birthday video', 'vacation video', 'funny video', 'upload', 'vid0001',
        'untitled1', 'movie', 'video clip', 'new recording', 'untitled movie', 'personal video', 'family video'];
    const LEGACY_TERMS = ['.rmvb', '.flv', '.lbm', 'MiniDV', 'Game Boy camera', 'Amiga 500', 'capture.avi', 'DVCPRO', 'webcam.wmv'];
    const AUTOTAG_TERMS = ['"Sent from my BlackBerry"', '"Uploaded via Pixelpipe"', '"Kinect Video"', '"IP Camera"', '"Record by webcam"', '"Uploaded from my mobile phone"'];
    const TESTLOG_TERMS = ['audio sync test', 'render test', 'webcam test', 'do not watch', 'test 00', 'test upload', 'mic test'];
    const EMOJI_RANGES = [[0x1F300, 0x1F5FF], [0x1F600, 0x1F64F], [0x1F680, 0x1F6FF], [0x1F900, 0x1F9FF]];
    const UNICODE_RANGES = [[0x0370, 0x05FF], [0x0600, 0x06FF], [0x0900, 0x097F], [0x10A0, 0x10FF], [0x16A0, 0x16FF]];
    const rnd = a => a[Math.floor(Math.random() * a.length)];
    const digits = n => Array.from({ length: n }, () => Math.floor(Math.random() * 10)).join('');
    const fromRanges = (R, n) => { let t = ''; for (let i = 0; i < n; i++) { const r = rnd(R); t += String.fromCodePoint(r[0] + Math.floor(Math.random() * (r[1] - r[0] + 1))); } return t; };
    function voidQuery() {
        const y = 2005 + Math.floor(Math.random() * (new Date().getFullYear() - 2004)), mo = String(1 + Math.floor(Math.random() * 12)).padStart(2, '0'), d = String(1 + Math.floor(Math.random() * 28)).padStart(2, '0');
        return rnd([
            () => rnd([`${y}${mo}${d}`, `${y}-${mo}-${d}`, `${d}-${mo}-${y}`, `${y}_${mo}_${d}`]),
            () => '0x' + Math.random().toString(16).substring(2, 10).toUpperCase(),
            () => `Lat ${(Math.random() * 180 - 90).toFixed(4)}`,
            () => rnd(LEGACY_TERMS), () => rnd(AUTOTAG_TERMS),
            () => rnd(TESTLOG_TERMS) + ' ' + digits(2),
            () => rnd(CAMERA_PREFIXES) + digits(4), () => rnd(CAMERA_PREFIXES) + digits(4),
            () => fromRanges(UNICODE_RANGES, 2 + Math.floor(Math.random() * 4)),
            () => fromRanges(EMOJI_RANGES, 2 + Math.floor(Math.random() * 3)),
            () => rnd(DEFAULT_TITLES),
            () => rnd([digits(4), digits(3) + ' ' + digits(3), '0' + digits(3)])
        ])();
    }
    const MIRRORS = ['https://api.piped.private.coffee', 'https://pipedapi.ducks.party', 'https://pipedapi.leptons.xyz', 'https://pipedapi.reallyaweso.me', 'https://pipedapi.orangenet.cc'];
    const deadMirror = {};
    async function jgetT(url, ms) {
        const ctl = new AbortController(); const t = setTimeout(() => ctl.abort(), ms);
        try { const r = await fetch(url, { signal: ctl.signal }); if (!r.ok) throw new Error('HTTP ' + r.status); return await r.json(); }
        finally { clearTimeout(t); }
    }
    async function searchPiped(q) {   // the mirror that answered last first, then the others raced
        const path = '/search?q=' + encodeURIComponent(q) + '&filter=videos';
        let order = MIRRORS.filter(m => !deadMirror[m]);
        if (!order.length) { for (const m of MIRRORS) delete deadMirror[m]; order = MIRRORS.slice(); }
        const last = ls.get('pp_mirror');
        if (last && order.indexOf(last) > 0) order = [last].concat(order.filter(m => m !== last));
        let data = null;
        try { data = await jgetT(order[0] + path, 5000); ls.set('pp_mirror', order[0]); }
        catch (e) {
            if (order.length < 2) throw e;
            data = await Promise.any(order.slice(1).map(m => jgetT(m + path, 6000).then(d => { ls.set('pp_mirror', m); return d; }, err => { deadMirror[m] = 1; throw err; })));
        }
        return ((data && data.items) || []).filter(it => it.url && it.duration > 0 && !it.isShort).map(it => ({
            id: it.url.split('v=')[1], title: it.title || 'untitled', views: typeof it.views === 'number' ? it.views : -1, secs: it.duration }));
    }
    let seenIds = (() => { try { return JSON.parse(ls.get('pp_seen') || '[]'); } catch (e) { return []; } })();
    async function randomRare() {   // a few casts into the void; settles for the least watched only at the end
        for (let cast = 0; cast < 6; cast++) {
            const q = voidQuery();
            status('Casting: ' + q + ' ...');
            let res;
            try { res = await searchPiped(q); } catch (e) { if (cast >= 2) return null; continue; }
            res = res.filter(v => /^[A-Za-z0-9_-]{11}$/.test(v.id) && seenIds.indexOf(v.id) < 0 && v.secs <= 1800);
            if (!res.length) continue;
            const rare = res.filter(v => v.views >= 0 && v.views <= 1000);
            let pick = rare.length ? rnd(rare) : null;
            if (!pick && cast >= 4) pick = res.slice().sort((a, b) => (a.views < 0 ? 1e12 : a.views) - (b.views < 0 ? 1e12 : b.views))[0];
            if (!pick) continue;
            seenIds.push(pick.id); if (seenIds.length > 600) seenIds = seenIds.slice(-600); ls.set('pp_seen', JSON.stringify(seenIds));
            return pick;
        }
        return null;
    }
    let wdCount = 0;
    async function aliveYT(id) {   // deleted / private videos are skipped (noembed answers an error for them)
        try { const j = await fetchJson('https://noembed.com/embed?url=' + encodeURIComponent('https://www.youtube.com/watch?v=' + id)); return j.error ? null : (j.title || ''); }
        catch (e) { return ''; }   // cannot ask: try it anyway
    }
    async function randomWikidata() {   // no key: a random one of the YouTube videos Wikidata knows
        const ask = async q => (await fetchJson('https://query.wikidata.org/sparql?format=json&query=' + encodeURIComponent(q))).results.bindings;
        if (!wdCount) { try { wdCount = +(await ask('SELECT (COUNT(*) AS ?n) WHERE { ?i wdt:P1651 ?v }'))[0].n.value; } catch (e) { wdCount = 90000; } }
        for (let tries = 0; tries < 4; tries++) {
            const off = Math.floor(Math.random() * Math.max(1, wdCount - 40));
            const rows = await ask('SELECT ?v ?l WHERE { ?i wdt:P1651 ?v . OPTIONAL { ?i rdfs:label ?l FILTER(LANG(?l) = "en") } } OFFSET ' + off + ' LIMIT 40');
            for (let k = 0; k < 6 && rows.length; k++) {
                const r = rows.splice(Math.floor(Math.random() * rows.length), 1)[0];
                const id = r.v.value;
                if (!/^[A-Za-z0-9_-]{11}$/.test(id)) continue;
                const title = await aliveYT(id);
                if (title === null) continue;
                return { id, title: title || (r.l ? r.l.value : '') };
            }
        }
        return null;
    }
    async function randomYouTube() {
        const key = yt.key.value.trim();
        if (!key) {
            status('Looking for a random video...');
            try {
                const rare = await randomRare();
                if (rare) {
                    yt.url.value = 'https://youtu.be/' + rare.id;
                    loadYT(rare.id);
                    status('Random: ' + rare.title.slice(0, 60) + (rare.views >= 0 ? ' (' + rare.views + ' views)' : '') + '. Play it, then GRAB.');
                    return;
                }
                status('The mirrors are quiet: asking Wikidata...');
                const got = await randomWikidata();
                if (!got) { status('Nothing this time, press RANDOM again.'); return; }
                yt.url.value = 'https://youtu.be/' + got.id;
                loadYT(got.id);
                if (got.title) status('Random: ' + got.title.slice(0, 70) + '. Play it, then GRAB.');
            } catch (e) { status('Could not look (check the connection): ' + e.message); }
            return;
        }
        ls.set('pp_ytkey', key);
        const d = () => String(Math.floor(Math.random() * 10000)).padStart(4, '0');
        const pool = ['IMG ' + d(), 'DSC ' + d(), 'MVI ' + d(), 'MOV ' + d(), WORDS[Math.floor(Math.random() * WORDS.length)]];
        const q = pool[Math.floor(Math.random() * pool.length)];
        status('Looking: "' + q + '"...');
        try {
            const j = await fetchJson('https://www.googleapis.com/youtube/v3/search?part=snippet&type=video&videoEmbeddable=true&maxResults=50&q=' + encodeURIComponent(q) + '&key=' + encodeURIComponent(key));
            const items = j.items || [];
            if (!items.length) { status('Nothing for "' + q + '", try again.'); return; }
            const it = items[Math.floor(Math.random() * items.length)];
            yt.url.value = 'https://youtu.be/' + it.id.videoId;
            loadYT(it.id.videoId);
        } catch (e) { status('YouTube said no (check the key): ' + e.message); }
    }
    // ---- GRAB in any browser. The picture: this tab cut to the video (Chrome / Edge),
    // or the screen / window cut to the magenta frame put around the video while it
    // grabs (Firefox, Safari), or the video's thumbnail where there is no screen
    // capture (phones). The sound: the tab's own, or the microphone (volume up).
    const micAudio = () => navigator.mediaDevices.getUserMedia({ audio: { echoCancellation: false, noiseSuppression: false, autoGainControl: false } });
    function loadThumb(id) {
        return new Promise(res => { const im = new Image(); im.crossOrigin = 'anonymous'; im.onload = () => res(im); im.onerror = () => res(null); im.src = 'https://i.ytimg.com/vi/' + id + '/hqdefault.jpg'; });
    }
    function findMarker(v, an) {   // the magenta frame in the grabbed picture -> the video inside it
        const W = 400, H = Math.max(2, Math.round(400 * v.videoHeight / v.videoWidth));
        an.width = W; an.height = H;
        const g = an.getContext('2d', { willReadFrequently: true });
        g.drawImage(v, 0, 0, W, H);
        const d = g.getImageData(0, 0, W, H).data;
        const mag = (x, y) => { const i = (y * W + x) * 4; return d[i] > 190 && d[i + 1] < 90 && d[i + 2] > 190; };
        let x0 = W, y0 = H, x1 = -1, y1 = -1, n = 0;
        for (let y = 0; y < H; y++) for (let x = 0; x < W; x++) if (mag(x, y)) { n++; if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y; }
        if (n < 60 || x1 - x0 < 30 || y1 - y0 < 16) return null;
        const my = (y0 + y1) >> 1, mx = (x0 + x1) >> 1;
        let l = x0; while (l < mx && mag(l, my)) l++;
        let r = x1; while (r > mx && mag(r, my)) r--;
        let t = y0; while (t < my && mag(mx, t)) t++;
        let bt = y1; while (bt > my && mag(mx, bt)) bt--;
        if (r - l < 20 || bt - t < 12) return null;
        const sx = v.videoWidth / W, sy = v.videoHeight / H;
        return { x: (l + 1) * sx, y: (t + 1) * sy, w: (r - l - 1) * sx, h: (bt - t - 1) * sy };
    }
    let grabInfo = '';
    async function grab() {
        if (ytRec) { ytRec.stop(); return; }
        if (!ytId) { status('Load a video first.'); return; }
        if (typeof MediaRecorder === 'undefined') { status('This browser cannot record (no MediaRecorder).'); return; }
        const canScreen = !!(navigator.mediaDevices && navigator.mediaDevices.getDisplayMedia) && !/[?&]nodisplay/.test(location.search);
        yt.frame.classList.add('grabbing');
        let st = null, cut = false, why = '';
        if (canScreen) {
            // Chrome / Edge / Opera can give this tab with its sound; Firefox and Safari only the picture
            // (asked first and only once: a refused ask can use up the click that allows the next one)
            const chromium = !!(navigator.userAgentData && navigator.userAgentData.brands && navigator.userAgentData.brands.some(x => /Chromium/.test(x.brand)));
            const asks = chromium ? [{ video: { frameRate: 30 }, audio: { suppressLocalAudioPlayback: false }, preferCurrentTab: true, selfBrowserSurface: 'include', surfaceSwitching: 'exclude', systemAudio: 'exclude' },
                                     { video: true, audio: true }]
                                  : [{ video: true }];
            for (const o of asks) {
                try { st = await navigator.mediaDevices.getDisplayMedia(o); break; }
                catch (e) { why = e.name; console.warn('grab', e); if (e && e.name === 'NotAllowedError') break; }
            }
            if (st && !/[?&]nocrop/.test(location.search)) {
                const vt0 = st.getVideoTracks()[0];
                try { if (window.CropTarget && vt0 && vt0.cropTo) { await vt0.cropTo(await CropTarget.fromElement(yt.frame)); cut = true; } } catch (e) { console.warn('crop', e); if (PP.testing) console.log('TEST: cropTo failed: ' + e.name + ' ' + e.message); }
            }
        }
        // the sound
        let audio = st ? st.getAudioTracks()[0] : null, mic = null;
        if (!audio) { try { mic = await micAudio(); audio = mic.getAudioTracks()[0]; } catch (e) { } }
        if (!st && !audio) { yt.frame.classList.remove('grabbing'); status('Grab needs the screen or the microphone: allow one of them' + (why ? ' (' + why + ')' : '') + '.'); return; }
        // the picture, drawn into a canvas that is recorded
        const cv = document.createElement('canvas'); cv.width = 640; cv.height = 360;
        const g = cv.getContext('2d');
        const an = document.createElement('canvas');
        let v = null, thumb = null, crop = null, lastFind = -1e9, running = true;
        if (st) { v = document.createElement('video'); v.muted = true; v.playsInline = true; v.srcObject = st; try { await v.play(); } catch (e) { } }
        else thumb = await loadThumb(ytId);
        const t0 = performance.now();
        const draw = () => {
            if (!running) return;
            const t = performance.now();
            g.fillStyle = '#000'; g.fillRect(0, 0, 640, 360);
            if (v && v.videoWidth) {
                if (!cut && !crop && t - lastFind > 300) { lastFind = t; crop = findMarker(v, an); }
                const r = cut || !crop ? { x: 0, y: 0, w: v.videoWidth, h: v.videoHeight } : crop;
                const k = Math.min(640 / r.w, 360 / r.h), dw = r.w * k, dh = r.h * k;
                g.drawImage(v, r.x, r.y, r.w, r.h, (640 - dw) / 2, (360 - dh) / 2, dw, dh);
            } else if (thumb) {   // the thumbnail, slowly closer
                const z = 1 + Math.min(0.15, (t - t0) / 200000), k = Math.max(640 / thumb.width, 360 / thumb.height) * z, dw = thumb.width * k, dh = thumb.height * k;
                g.drawImage(thumb, (640 - dw) / 2, (360 - dh) / 2, dw, dh);
            } else { g.fillStyle = '#ff6f9a'; g.font = '28px monospace'; g.fillText('sound only', 220, 190); }
            requestAnimationFrame(draw);
        };
        requestAnimationFrame(draw);
        const pic = cv.captureStream(30);
        const tracks = [pic.getVideoTracks()[0]];
        if (audio) tracks.push(audio);
        const mime = ['video/webm;codecs=vp9,opus', 'video/webm;codecs=vp8,opus', 'video/webm', 'video/mp4;codecs=avc1,mp4a', 'video/mp4'].find(m => MediaRecorder.isTypeSupported(m)) || '';
        const chunks = [];
        const stopAll = () => { running = false; for (const x of [st, mic, pic]) if (x) x.getTracks().forEach(tr => tr.stop()); yt.frame.classList.remove('grabbing'); };
        ytStream = st;
        try { ytRec = new MediaRecorder(new MediaStream(tracks), mime ? { mimeType: mime, videoBitsPerSecond: 4e6 } : {}); }
        catch (e) { stopAll(); status('This browser cannot record that (' + e.name + ').'); return; }
        const mode = st ? (cut ? 'tab cut' : 'screen + magenta frame') : 'thumbnail';
        const sound = st && st.getAudioTracks().length ? 'tab sound' : mic ? 'microphone' : 'no sound';
        ytRec.ondataavailable = e => { if (e.data && e.data.size) chunks.push(e.data); };
        ytRec.onstop = async () => {
            clearTimeout(ytTimer);
            stopAll();
            ytRec = null; ytStream = null;
            yt.grab.textContent = '\u25CF GRAB'; yt.grab.classList.remove('on');
            if (!chunks.length) { status('Nothing was grabbed.'); return; }
            const type = chunks[0].type || mime || 'video/webm';
            const path = await saveFile(new Blob(chunks, { type }), 'youtube_' + ytId + (type.includes('mp4') ? '.mp4' : '.webm'));
            grabInfo = mode + ', ' + sound + (crop ? ', frame found ' + Math.round(crop.w) + 'x' + Math.round(crop.h) : '');
            picked(path);
            status('Grabbed (' + grabInfo + ')! It is on a pad now. Grab another piece or CLOSE.');
            if (PP.testing) console.log('TEST: grabbed ' + path + ' ' + FS.stat(path).size + ' bytes, type ' + type + ', ' + grabInfo);
        };
        if (st) st.getVideoTracks()[0].addEventListener('ended', () => { if (ytRec) ytRec.stop(); });
        ytRec.start(250);
        yt.grab.textContent = '\u25A0 STOP'; yt.grab.classList.add('on');
        status(st ? (sound === 'tab sound' ? 'Grabbing... play the part you want, then STOP (30 s at most).'
                                            : 'Grabbing the picture; the sound comes from the microphone: volume up. Play it, then STOP.')
                  : 'No screen grab here: the sound comes from the microphone (volume up), the picture is the thumbnail. Play it, then STOP.');
        ytTimer = setTimeout(() => { if (ytRec) ytRec.stop(); }, 30000);
    }
    // self test of the grab: index.html?grabtest (Chrome: tab cut), &nocrop (the magenta frame), &nodisplay (microphone + thumbnail)
    PP.grabTest = async function () {
        PP.testing = true;
        console.log('TEST: grab test begins');
        youtube();
        ytId = /[?&]nodisplay/.test(location.search) ? 'jNQXAC9IVRw' : 'selftest';
        yt.frame.innerHTML = '<div style="position:absolute;inset:0;background:linear-gradient(45deg,#f06,#06f)"></div>';
        await grab();
        console.log('TEST: grab started: ' + (ytRec ? 'YES' : 'NO') + ' / ' + yt.status.textContent);
        setTimeout(() => { if (ytRec) ytRec.stop(); }, 3000);   // then the pad loads it (TEST: grabbed clip read)
    };
    // self test of the magenta frame finder, on a made-up picture (no screen is grabbed): index.html?markertest
    PP.markerTest = function () {
        const c = document.createElement('canvas'); c.width = 1600; c.height = 900;
        const g = c.getContext('2d');
        g.fillStyle = '#16151f'; g.fillRect(0, 0, 1600, 900);
        g.fillStyle = '#ff6f9a'; g.fillRect(100, 60, 300, 40);   // other things on the page
        g.fillStyle = '#ff00ff'; g.fillRect(392, 192, 816, 475);  // the frame (8 px) ...
        g.fillStyle = '#204080'; g.fillRect(400, 200, 800, 459);  // ... around the video
        c.videoWidth = c.width; c.videoHeight = c.height;
        const r = findMarker(c, document.createElement('canvas'));
        const ok = r && Math.abs(r.x - 400) < 12 && Math.abs(r.y - 200) < 12 && Math.abs(r.w - 800) < 16 && Math.abs(r.h - 459) < 16;
        console.log('TEST: magenta frame found ' + (r ? Math.round(r.x) + ',' + Math.round(r.y) + ' ' + Math.round(r.w) + 'x' + Math.round(r.h) : 'none') + ' (expect 400,200 800x459): ' + (ok ? 'YES' : 'NO'));
        console.log('TEST: DONE');
    };
    if (/[?&]markertest/.test(location.search)) PP.onReady = () => setTimeout(() => PP.markerTest(), 500);
    if (/[?&]grabtest/.test(location.search)) PP.onReady = () => setTimeout(() => PP.grabTest(), 2000);   // main never returns: started from the shell's onRuntimeInitialized
    function buildYT() {
        const root = document.createElement('div');
        root.id = 'yt';
        root.innerHTML = `
<div class="ytbox">
  <div class="ythead"><span>YOUTUBE GRAB</span><button class="ytx">CLOSE</button></div>
  <div class="ytrow"><input class="yturl" placeholder="Paste a YouTube link" spellcheck="false"><button class="ytload">LOAD</button><button class="ytrand">RANDOM</button></div>
  <div class="ytframe"></div>
  <div class="ytrow"><button class="ytgrab">● GRAB</button><span class="ytstatus"></span></div>
  <details class="ytkeybox"><summary>Random YouTube: more random with an API key (optional)</summary>
    <p>Without a key, RANDOM works like Undertuber: strange searches (IMG_0431, dates, codes, emoji...) on public Piped mirrors, keeping videos with under 1000 views; if the mirrors are down it picks one of the ~90,000 YouTube videos listed on Wikidata. With a YouTube Data API v3 key (free, Google Cloud console) it looks for home videos (IMG 1234, DSC...) and odd words instead. The key stays in this browser only.</p>
    <input class="ytkey" placeholder="YouTube Data API key" spellcheck="false"></details>
</div>`;
        document.body.appendChild(root);
        const q = s => root.querySelector(s);
        yt = { root, frame: q('.ytframe'), url: q('.yturl'), status: q('.ytstatus'), grab: q('.ytgrab'), key: q('.ytkey'), keyBox: q('.ytkeybox') };
        yt.key.value = ls.get('pp_ytkey');
        for (const ev of ['keydown', 'keyup', 'keypress']) root.addEventListener(ev, e => e.stopPropagation());   // typing here is not for the pads
        q('.ytx').onclick = () => { if (ytRec) ytRec.stop(); yt.frame.innerHTML = ''; ytId = ''; root.style.display = 'none'; };
        q('.ytload').onclick = () => { const id = ytIdOf(yt.url.value); if (id) loadYT(id); else status('That is not a YouTube link.'); };
        yt.url.addEventListener('keydown', e => { if (e.key === 'Enter') q('.ytload').click(); });
        q('.ytrand').onclick = () => randomYouTube();
        yt.grab.onclick = () => grab();
        yt.key.addEventListener('change', () => ls.set('pp_ytkey', yt.key.value.trim()));
    }
    return PP;
})();
