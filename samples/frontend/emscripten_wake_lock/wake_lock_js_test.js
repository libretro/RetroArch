/* os/emscripten/library_platform_emscripten.js under Node, against a
 * mock navigator: whatever order the frontend's requests, the browser's
 * answers and the page being hidden come in, the screen ends up locked
 * by one wake lock if the last request was for one and the page is
 * shown, and by none otherwise. A request the browser refuses, and a
 * battery it will not report, are handled. */
"use strict";
const fs = require("fs");
const path = require("path");
const vm = require("vm");

let failures = 0;
function check(cond, msg) { if (!cond) { console.log("      FAIL: " + msg); failures++; } }

let unhandled = 0;
process.on("unhandledRejection", () => { unhandled++; });

/* The browser: requests are answered only when answer() is called, and
 * hiding the page takes every lock away. */
let locks = [];
let pending = [];
const doc = { visibilityState: "visible" };
class Sentinel {
   constructor() { this.released = false; locks.push(this); }
   release() { this.released = true; return Promise.resolve(); }
}
const nav = {
   wakeLock: { request: () => new Promise((resolve, reject) => pending.push({ resolve, reject })) },
   getBattery: () => Promise.reject(new Error("NotAllowedError"))
};
const settle = () => new Promise((r) => setImmediate(r));
async function answer() {
   while (pending.length) {
      const p = pending.shift();
      if (doc.visibilityState === "hidden") p.reject(new Error("NotAllowedError"));
      else p.resolve(new Sentinel());
      await settle();
   }
}
async function show(visible) {
   doc.visibilityState = visible ? "visible" : "hidden";
   if (!visible) locks.forEach((l) => { l.released = true; });
   sandbox.PlatformEmscriptenOnVisibilityChange();
   await settle();
}

/* The library is a template: emcc fills in the {{{ }}} parts, none of
 * which are on the paths run here. */
let lib = null;
const sandbox = vm.createContext({ navigator: nav, document: doc, setTimeout,
   autoAddDeps() {}, addToLibrary(l) { lib = l; },
   _platform_emscripten_update_window_hidden_cb() {} });
vm.runInContext(fs.readFileSync(path.join(__dirname, "../../../os/emscripten/library_platform_emscripten.js"), "utf8")
      .replace(/\{\{\{[\s\S]*?\}\}\}/g, "(0)"), sandbox);
for (const k in lib)
   if (!k.includes("__")) sandbox[k[0] === "$" ? k.slice(1) : "_" + k] = lib[k];
const initial = { ...sandbox.RPE };
const set = (on) => sandbox._PlatformEmscriptenSetWakeLock(on);

async function run(name, held, steps) {
   console.log("   " + name);
   locks = []; pending = []; unhandled = 0;
   doc.visibilityState = "visible";
   Object.assign(sandbox.RPE, initial);
   await steps();
   await settle();
   await answer();
   const n = locks.filter((l) => !l.released).length;
   check(n === held, `${n} wake locks held, ${held} expected`);
   check(unhandled === 0, `${unhandled} rejections left unhandled`);
}

(async () => {
   console.log("platform (javascript):");
   await run("on", 1, async () => { set(true); });
   await run("on, off", 0, async () => { set(true); await answer(); set(false); });
   await run("on twice", 1, async () => { set(true); set(true); await answer(); set(true); });
   await run("off before the browser answers", 0, async () => { set(true); set(false); });
   await run("off and on again before the browser answers", 1,
         async () => { set(true); set(false); set(true); });
   await run("off and on again at once", 1,
         async () => { set(true); await answer(); set(false); set(true); });
   await run("hidden and shown", 1,
         async () => { set(true); await answer(); await show(false); await show(true); });
   await run("turned off while hidden", 0,
         async () => { set(true); await answer(); await show(false); set(false); await show(true); });
   await run("turned on while hidden", 1,
         async () => { await show(false); set(true); await answer(); await show(true); });
   await run("hidden before the browser answers, then shown", 1,
         async () => { set(true); await show(false); await answer(); await show(true); });
   await run("hidden and shown before the browser refuses", 1, async () => {
      set(true);
      await show(false);
      await show(true);
      pending.shift().reject(new Error("NotAllowedError"));
   });
   await run("shown again, and off before the browser answers", 0,
         async () => { set(true); await answer(); await show(false); await show(true); set(false); });
   await run("shown twice before the browser answers", 1,
         async () => { set(true); await show(true); await show(true); });
   await run("a battery the browser will not report", 0,
         async () => { sandbox._PlatformEmscriptenPowerStateInit(); });
   if (failures) { console.log(failures + " failure(s)"); process.exit(1); }
   console.log("platform (javascript): one wake lock when it is wanted, none when not; a refusal is handled");
})().catch((e) => { console.log(e); process.exit(1); });
