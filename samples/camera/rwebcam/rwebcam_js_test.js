/* os/emscripten/library_rwebcam.js under Node, against a mock video
 * element: a paused video is asked to play each time the camera is
 * polled, and a play() the browser rejects or throws from is handled
 * and leaves the camera not ready. */
"use strict";
const fs = require("fs");
const path = require("path");
const vm = require("vm");

let failures = 0;
function check(cond, msg) { if (!cond) { console.log("      FAIL: " + msg); failures++; } }

let unhandled = 0;
process.on("unhandledRejection", () => { unhandled++; });

let lib = null;
const sandbox = vm.createContext({
   autoAddDeps() {},
   addToLibrary(l) { lib = l; }
});
/* The library is a template: emcc fills in the {{{ }}} parts, none of
 * which are on the path run here. */
vm.runInContext(fs.readFileSync(path.join(__dirname, "../../../os/emscripten/library_rwebcam.js"), "utf8")
      .replace(/\{\{\{[\s\S]*?\}\}\}/g, "(0)"), sandbox);
sandbox.RWC = lib.$RWC;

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

(async () => {
   const size = { videoWidth: 640, videoHeight: 480 };
   console.log("rwebcam (javascript):");
   await run("a playing video is left alone",
         { ...size, paused: false, play: () => Promise.resolve() }, 0, true);
   await run("a rejected play() is handled",
         { ...size, paused: true, play: () => Promise.reject(new Error("AbortError")) }, 1, false);
   await run("a play() that throws is handled",
         { ...size, paused: true, play: () => { throw new Error("NotSupportedError"); } }, 1, false);
   if (failures) { console.log(failures + " failure(s)"); process.exit(1); }
   console.log("rwebcam (javascript): a paused video is played again, and a rejected play() is handled");
})().catch((e) => { console.log(e); process.exit(1); });
