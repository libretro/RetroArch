/* os/emscripten/library_rwebcam.js under Node, against a mock video
 * element: a paused video is asked to play each time the camera is
 * polled, and a play() the browser rejects or throws from is handled
 * and leaves the camera not ready.
 *
 * A core gets its frames as XRGB8888 and the texture gets them as RGBA,
 * on the page's own thread and off it, once a picture where the browser
 * reports new ones and at every poll where it does not. Stopping deletes the texture and
 * ends every stream, whichever order the browser hands streams over. */
"use strict";
const fs = require("fs");
const path = require("path");
const vm = require("vm");

let failures = 0;
function check(cond, msg) { if (!cond) { console.log("      FAIL: " + msg); failures++; } }

let unhandled = 0;
process.on("unhandledRejection", () => { unhandled++; });

let lib = null;
const HEAP32 = new Int32Array(4096);
const HEAPU32 = new Uint32Array(HEAP32.buffer);
const HEAPU8 = new Uint8Array(HEAP32.buffer);
/* A 2x1 picture: orange, then a blue. */
const RGBA = [0xF0, 0x80, 0x10, 0xFF, 0x01, 0x02, 0xE3, 0xFF];
const XRGB = [0xF08010, 0x0102E3];

let top = 1024;
let textures = new Set();
let uploaded = null;
let raw = null;
let asked = [];
let reports = null;
function mock_video() {
   const v = { classList: { add() {} }, paused: false, srcObject: null, videoWidth: 2, videoHeight: 1, pause() {} };
   if (reports) v.requestVideoFrameCallback = (cb) => { reports.push(cb); };
   return v;
}
const upload = (...a) => { uploaded = a[a.length - 1]; };
const context2d = { drawImage() {}, getImageData: () => ({ data: new Uint8ClampedArray(RGBA) }) };
const sandbox = vm.createContext({
   autoAddDeps() {},
   addToLibrary(l) { lib = l; },
   HEAP32, HEAPU32, HEAPU8, console,
   Module: { ctx: { texImage2D: upload, texSubImage2D: upload } },
   document: { createElement: (type) => type === "canvas"
      ? { classList: { add() {} }, getContext: () => context2d }
      : mock_video() },
   navigator: { mediaDevices: { getUserMedia: () => new Promise((r) => asked.push(r)) } },
   _malloc(n) { const p = top; top += (n + 15) & ~15; return p; },
   _free() {},
   _glGenTextures(n, p) { HEAP32[p >> 2] = 77; textures.add(77); },
   _glDeleteTextures(n, p) { textures.delete(HEAP32[p >> 2]); },
   _glGetIntegerv(e, p) { HEAP32[p >> 2] = 0; },
   _glBindTexture() {}, _glTexParameteri() {},
   dynCall: (cb) => cb
});
/* The library is a template: emcc fills in the {{{ }}} parts. */
const macros = vm.createContext({
   makeGetValue: (p, o) => `HEAP32[((${p}) + (${o})) >> 2]`,
   makeSetValue: (p, o, v) => `HEAP32[((${p}) + (${o})) >> 2] = ${v}`,
   makeDynCall: (sig, cb) => `dynCall(${cb})`
});
vm.runInContext(fs.readFileSync(path.join(__dirname, "../../../os/emscripten/library_rwebcam.js"), "utf8")
      .replace(/\{\{\{([\s\S]*?)\}\}\}/g, (m, code) => vm.runInContext(code, macros)), sandbox);
for (const k in lib)
   if (!k.includes("__")) sandbox[k[0] === "$" ? k.slice(1) : "_" + k] = lib[k];

async function run(name, video, plays, ready) {
   let calls = 0;
   const play = video.play;
   console.log("   " + name);
   video.play = () => { calls++; return play(); };
   lib.$RWC.contexts[1] = { cameraRunning: true, videoElement: video };
   unhandled = 0;
   check(!!lib.$RWebCamReady(1) === ready, `the camera is ${ready ? "not " : ""}ready`);
   await new Promise((r) => setImmediate(r));
   check(calls === plays, `play() called ${calls} times, ${plays} expected`);
   check(unhandled === 0, `${unhandled} rejected play() left unhandled`);
}

const settle = () => new Promise((r) => setImmediate(r));
let tracks = [];
async function answer() {
   while (asked.length) {
      const track = { live: true, stop() { this.live = false; } };
      tracks.push(track);
      asked.shift()({ getVideoTracks: () => [track] });
      await settle();
   }
}
const on_raw = (p, w, h, pitch) => {
   raw = Array.from(HEAPU32.subarray(p >> 2, (p >> 2) + w * h), (v) => v & 0xFFFFFF);
   check(w === 2 && h === 1 && pitch === 8, `a ${w}x${h} frame of pitch ${pitch}`);
};

async function run_frames(name, caps, proxied) {
   console.log("   " + name);
   const c = sandbox._RWebCamInit(caps, 0, 0, false);
   const cx = sandbox.RWC.contexts[c];
   cx.proxied = proxied;
   sandbox._RWebCamStart(c);
   await answer();
   for (let i = 0; i < 2; i++) {
      raw = uploaded = null;
      check(!!sandbox._RWebCamPoll(c, caps & 2 ? on_raw : 0, caps & 1 ? () => {
         if (proxied) check(uploaded && Array.from(uploaded).join() === RGBA.join(),
               "the texture was not given RGBA");
         else check(uploaded === cx.videoElement, "the texture was not given the video");
      } : 0), "no frame");
      check(caps & 2 ? raw && raw.join() === XRGB.join() : raw === null,
            `the core read ${raw && raw.map((v) => v.toString(16))}`);
      check(!!(caps & 1) === (uploaded !== null), "the texture upload");
   }
   sandbox._RWebCamStop(c);
   check(textures.size === 0, "the texture outlived the stop");
   sandbox._RWebCamFree(c);
}

async function run_new_frames(proxied) {
   console.log("   each picture once, " + (proxied ? "off" : "on") + " the page's thread");
   let frames = 0;
   const c = sandbox._RWebCamInit(2, 0, 0, false);
   const cx = sandbox.RWC.contexts[c];
   const poll = (expect, when) => {
      const before = frames;
      const got = !!sandbox._RWebCamPoll(c, () => { frames++; }, 0);
      check(got === expect && frames - before === (expect ? 1 : 0),
            `${frames - before} frames ${when}, ${expect ? 1 : 0} expected`);
   };
   cx.proxied = proxied;
   reports = [];
   sandbox._RWebCamStart(c);
   await answer();
   poll(true, "before the browser reports any");
   poll(true, "before the browser reports any");
   for (let i = 0; i < 3; i++) {
      reports.shift()();
      check(!sandbox._RWebCamPoll(c, 0, 0), "a poll nobody listens to returned a frame");
      poll(true, "with a new picture");
      poll(false, "with the same picture");
   }
   sandbox._RWebCamStop(c);
   reports.shift()();
   check(reports.length === 0, "a stopped camera still asks for pictures");
   sandbox._RWebCamStart(c);
   await answer();
   poll(true, "after a restart");
   sandbox._RWebCamStop(c);
   sandbox._RWebCamFree(c);
   reports = null;
}

async function run_restart() {
   console.log("   stopped and started before the stream comes");
   tracks = [];
   const c = sandbox._RWebCamInit(2, 0, 0, false);
   sandbox._RWebCamStart(c);
   await answer();
   sandbox._RWebCamStop(c);
   sandbox._RWebCamStart(c);
   sandbox._RWebCamStop(c);
   sandbox._RWebCamStart(c);
   await answer();
   check(tracks.map((t) => t.live).join() === "false,false,true",
         `streams live: ${tracks.map((t) => t.live)}`);
   sandbox._RWebCamStop(c);
   check(tracks.every((t) => !t.live), "a stream outlived the stop");
   sandbox._RWebCamFree(c);
}

(async () => {
   const size = { videoWidth: 640, videoHeight: 480 };
   console.log("rwebcam (javascript):");
   await run("a playing video is left alone",
         { ...size, paused: false, play: () => Promise.resolve() }, 0, true);
   await run("a rejected play() is handled",
         { ...size, paused: true, play: () => Promise.reject(new Error("AbortError")) }, 1, false);
   await run("a play() that throws is handled",
         { ...size, paused: true, play: () => { throw new Error("NotSupportedError"); } }, 1, false);
   for (const proxied of [false, true]) {
      const where = proxied ? "off the page's thread" : "on the page's thread";
      await run_frames("raw frames, " + where, 2, proxied);
      await run_frames("texture frames, " + where, 1, proxied);
      await run_frames("both, " + where, 3, proxied);
   }
   await run_new_frames(false);
   await run_new_frames(true);
   await run_restart();
   if (failures) { console.log(failures + " failure(s)"); process.exit(1); }
   console.log("rwebcam (javascript): a paused video is played again, and a rejected play() is handled; frames are XRGB8888, each picture once; a stop leaves no texture or stream");
})().catch((e) => { console.log(e); process.exit(1); });
