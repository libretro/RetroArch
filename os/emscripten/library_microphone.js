/* One browser microphone, shared by both playback backends. Worklets
 * publish into the Wasm queue directly on a shared-memory build. On a
 * single-thread build the browser delivers input to the main JS thread. */
mergeInto(LibraryManager.library, {
  $RWebMic: {
    session: null,
    closing: null,

    close: function() {
      var s = RWebMic.session;
      if (!s) return;
      RWebMic.session = null;
      if (s.source) s.source.disconnect();
      if (s.node) {
        s.node.disconnect();
        s.node.onaudioprocess = null;
      }
      if (s.stream) s.stream.getTracks().forEach(function(t) { t.stop(); });
      if (s.context) RWebMic.closing = s.context.close().catch(function() {});
    },

    /* This function is also compiled into the standalone processor.
     * Indices in p are in 32-bit words. Only this producer writes head. */
    write: function(input, p, ints, floats, shared) {
      var tag = shared ? Atomics.load(ints, p.take) : ints[p.take];
      if (tag !== p.tag) return;
      var at = 0;
      while (at < input.length) {
        var head = shared ? Atomics.load(ints, p.head) : ints[p.head];
        var next = (head + 1) % p.count;
        var tail = shared ? Atomics.load(ints, p.tail) : ints[p.tail];
        if (next === tail) return;
        var base = p.blocks + head * p.stride;
        var n = Math.min(input.length - at, p.frames);
        ints[base] = tag;
        ints[base + 1] = n;
        for (var i = 0; i < n; i++) floats[base + 2 + i] = input[at + i];
        if (shared) Atomics.store(ints, p.head, next);
        else ints[p.head] = next;
        at += n;
      }
    }
  },

  RWebMicAvailable__proxy: 'sync',
  RWebMicAvailable: function() {
    return typeof navigator !== 'undefined' && !!navigator.mediaDevices &&
      !!navigator.mediaDevices.getUserMedia && typeof AudioContext !== 'undefined';
  },

  RWebMicState__deps: ['$RWebMic'],
  RWebMicState__proxy: 'async',
  RWebMicState: function(rate, tag, take, head, tail, blocks, stride, count, frames) {
    var shared = typeof SharedArrayBuffer !== 'undefined' &&
      HEAP32.buffer instanceof SharedArrayBuffer;
    var p = {tag: tag, take: take >>> 2, head: head >>> 2, tail: tail >>> 2,
      blocks: blocks >>> 2, stride: stride >>> 2, count: count, frames: frames};
    function current() {
      return (shared ? Atomics.load(HEAP32, p.take) : HEAP32[p.take]) === tag;
    }
    if (!current()) return;
    RWebMic.close();
    if (!(tag & 1)) return;
    var s = {};
    RWebMic.session = s;
    function fail() {
      if (RWebMic.session !== s) return;
      if (shared) Atomics.compareExchange(HEAP32, p.take, tag, (tag + 1) & 0x7fffffff);
      else if (current()) HEAP32[p.take] = (tag + 1) & 0x7fffffff;
      RWebMic.close();
    }
    (async function() {
      if (RWebMic.closing) await RWebMic.closing;
      if (!current() || RWebMic.session !== s) return;
      var stream = await navigator.mediaDevices.getUserMedia({ audio: {
        channelCount: 1, echoCancellation: false, noiseSuppression: false,
        autoGainControl: false
      }});
      if (!current() || RWebMic.session !== s) {
        stream.getTracks().forEach(function(t) { t.stop(); });
        return;
      }
      s.stream = stream;
      var track = stream.getAudioTracks()[0];
      if (!track || track.readyState === 'ended') {
        fail();
        return;
      }
      track.onended = fail;
      var c = s.context = new AudioContext({sampleRate: rate});
      if (c.sampleRate !== rate) throw new Error('Unsupported microphone rate');
      s.source = c.createMediaStreamSource(stream);
      if (shared && c.audioWorklet) {
        var code = 'const write = ' + RWebMic.write.toString() + ';' +
          'class RAMic extends AudioWorkletProcessor {' +
          'constructor(o){super();this.p=o.processorOptions;' +
          'this.i=new Int32Array(this.p.memory);this.f=new Float32Array(this.p.memory);}' +
          'process(inputs){if(inputs[0] && inputs[0][0])' +
          'write(inputs[0][0],this.p,this.i,this.f,true);return true;}}' +
          'registerProcessor("retroarch-mic", RAMic);';
        var url = URL.createObjectURL(new Blob([code], {type:'text/javascript'}));
        try { await c.audioWorklet.addModule(url); }
        finally { URL.revokeObjectURL(url); }
        if (!current() || RWebMic.session !== s) return;
        p['memory'] = HEAP32.buffer;
        s.node = new AudioWorkletNode(c, 'retroarch-mic', {numberOfInputs:1,
          numberOfOutputs:1, channelCount:1, channelCountMode:'explicit',
          outputChannelCount:[1], processorOptions:p});
        s.node.onprocessorerror = fail;
      } else {
        s.node = c.createScriptProcessor(256, 1, 1);
        s.node.onaudioprocess = function(e) {
          RWebMic.write(e.inputBuffer.getChannelData(0), p, HEAP32, HEAPF32, shared);
        };
      }
      s.source.connect(s.node);
      s.node.connect(c.destination);
      await c.resume();
    })().catch(fail);
  }
});
