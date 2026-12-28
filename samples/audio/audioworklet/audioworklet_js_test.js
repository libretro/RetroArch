/* The JavaScript in audio/drivers/audioworklet.c under Node, against a
 * mock AudioContext whose promises are rejected, as a browser does when
 * the context is closed while it resumes: each of resume(), suspend()
 * and close() is called, and handles its rejection. */
"use strict";
const fs = require("fs");
const path = require("path");

let failures = 0;
function check(cond, msg) { if (!cond) { console.log("      FAIL: " + msg); failures++; } }

let calls = [];
let unhandled = 0;
process.on("unhandledRejection", () => { unhandled++; });

function reject(name) {
   calls.push(name);
   return Promise.reject(new Error("InvalidStateError"));
}
const context = {
   resume:  () => reject("resume"),
   suspend: () => reject("suspend"),
   close:   () => reject("close")
};

(async () => {
   const src = fs.readFileSync(path.join(__dirname, "../../../audio/drivers/audioworklet.c"), "utf8");
   const re = /MAIN_THREAD_(?:ASYNC_)?EM_ASM\(\{([\s\S]*?)\}, audioworklet->context\);/g;
   console.log("audioworklet (javascript):");
   for (const m of src.matchAll(re)) {
      const before = calls.length;
      unhandled = 0;
      new Function("emscriptenGetAudioObject", "$0", m[1])(() => context, 1);
      await new Promise((r) => setImmediate(r));
      const name = calls.slice(before).join(", ");
      console.log("   a rejected " + name + " is handled");
      check(unhandled === 0, `${unhandled} rejected ${name} left unhandled`);
   }
   check(calls.slice().sort().join() === "close,resume,suspend",
         `the driver called ${calls.join() || "nothing"}`);
   if (failures) { console.log(failures + " failure(s)"); process.exit(1); }
   console.log("audioworklet (javascript): a rejected resume, suspend or close is handled");
})().catch((e) => { console.log(e); process.exit(1); });
