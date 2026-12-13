// Node stand-ins for the DOM the canvas size watcher reads.
var CanvasTest = { observer: null, laidOut: false };
globalThis.window = {
   devicePixelRatio: 1,
   addEventListener: function() {},
   getComputedStyle: function() { return { display: "block" }; }
};
globalThis.ResizeObserver = function(cb) {
   CanvasTest.observer = cb;
   this.observe = function() {};
   this.unobserve = function() {};
};
Module.canvas = {
   width: 640, height: 480,
   get clientWidth() { return CanvasTest.laidOut ? this.width : 0; },
   get clientHeight() { return CanvasTest.laidOut ? this.height : 0; },
   style: { setProperty: function() {}, removeProperty: function() {} },
   getAttribute: function() { return "-1"; },
   setAttribute: function() {},
   focus: function() {}
};
CanvasTest.resize = function(w, h) {
   CanvasTest.observer([{ target: Module.canvas,
      contentRect: { width: w, height: h } }]);
};
