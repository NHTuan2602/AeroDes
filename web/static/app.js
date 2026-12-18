// C:\Users\tuan\Desktop\AeroDes\web\static\app.js
(() => {
  const loginScreen = document.getElementById('login-screen');
  const viewerScreen = document.getElementById('viewer-screen');
  const connectForm = document.getElementById('connect-form');
  const inpPass = document.getElementById('inp-pass');
  const inpPreset = document.getElementById('inp-preset');
  const inpFps = document.getElementById('inp-fps');
  const inpBitrate = document.getElementById('inp-bitrate');
  const inpMode = document.getElementById('inp-mode');
  const loginError = document.getElementById('login-error');
  const envHint = document.getElementById('env-hint');

  const stage = document.getElementById('stage');
  const canvas = document.getElementById('video-canvas');
  const ctx = canvas.getContext('2d', { alpha: false });
  const videoEl = document.getElementById('video-el');
  const vCursor = document.getElementById('virtual-cursor');

  const pillToggle = document.getElementById('pill-toggle');
  const statDot = document.getElementById('stat-dot');
  const statText = document.getElementById('stat-text');
  const toolbar = document.getElementById('toolbar');
  const btnModeTouch = document.getElementById('btn-mode-touch');
  const btnKbd = document.getElementById('btn-kbd');
  const btnRClick = document.getElementById('btn-rclick');
  const btnClip = document.getElementById('btn-clip');
  const btnKeyframe = document.getElementById('btn-keyframe');
  const btnFs = document.getElementById('btn-fs');
  const btnDisc = document.getElementById('btn-disc');
  const softKbd = document.getElementById('soft-kbd');

  const hasWebCodecs = typeof window.VideoDecoder === 'function';
  const MseCtor = window.ManagedMediaSource || window.MediaSource || null;
  const isSecure = window.isSecureContext;

  if (hasWebCodecs) {
    envHint.textContent = 'Trình duyệt hỗ trợ WebCodecs phần cứng (độ trễ thấp nhất). Bấm "Thêm vào màn hình chính" để dùng như app toàn màn hình.';
  } else if (MseCtor) {
    envHint.textContent = 'Đang mở qua HTTP: tự dùng bộ giải mã phần cứng fMP4 (tương thích iOS 17.1+ Safari & Android Chrome). Để độ trễ thấp hơn nữa, mở cổng HTTPS :48443 hoặc dùng tailscale serve.';
  } else {
    envHint.textContent = 'Trình duyệt hiện tại không hỗ trợ fMP4 trên HTTP. Hãy mở qua HTTPS (cổng :48443 hoặc tailscale serve) để kích hoạt WebCodecs.';
  }

  const presetSpecs = {
    strong: { fps: 60, bitrate: 8000, maxHeight: 1080 },
    weak:   { fps: 30, bitrate: 1500, maxHeight: 480 },
    game:   { fps: 60, bitrate: 4500, maxHeight: 720 },
  };
  let activePreset = inpPreset ? inpPreset.value : 'game';

  function syncPresetButtons() {
    document.querySelectorAll('.preset-btn').forEach((b) => {
      b.classList.toggle('active', b.dataset.preset === activePreset);
    });
  }

  if (inpPreset) {
    inpPreset.addEventListener('change', () => {
      activePreset = inpPreset.value;
      const spec = presetSpecs[activePreset];
      if (spec) {
        inpFps.value = String(spec.fps);
        inpBitrate.value = String(spec.bitrate);
      }
      syncPresetButtons();
    });
  }
  syncPresetButtons();

  let ws = null;
  let activeMode = 'fmp4';
  let remoteW = 1920;
  let remoteH = 1080;
  let trackpadMode = true;

  // Normalized remote cursor position (0..65535)
  let curX = 32768;
  let curY = 32768;

  // Stats
  let framesThisSec = 0;
  let currentFps = 0;
  let rttMs = 0;
  let statTimer = null;
  let pingTimer = null;

  // WebCodecs state
  let decoder = null;
  let decoderCodec = '';
  let waitingForKey = true;

  // fMP4 MSE / ManagedMediaSource state
  let mediaSource = null;
  let sourceBuffer = null;
  let mseQueue = [];
  let mseInitSeg = null;
  let mseCodec = '';
  let mseReady = false;

  // Sticky modifier keys
  const stickyMods = { ctrl: false, alt: false, shift: false };
  const modCodes = {
    ctrl:  { scan: 29, vk: 17, ext: false },
    alt:   { scan: 56, vk: 18, ext: false },
    shift: { scan: 42, vk: 16, ext: false },
  };

  function sendJson(obj) {
    if (ws && ws.readyState === WebSocket.OPEN) {
      ws.send(JSON.stringify(obj));
    }
  }

  function showError(msg) {
    loginError.textContent = msg;
    loginError.classList.remove('hidden');
  }

  function clearError() {
    loginError.classList.add('hidden');
    loginError.textContent = '';
  }

  function resolveMode() {
    const pick = inpMode.value;
    if (pick === 'webcodecs' && hasWebCodecs) return 'webcodecs';
    if (pick === 'fmp4' && MseCtor) return 'fmp4';
    if (hasWebCodecs) return 'webcodecs';
    return 'fmp4';
  }

  function getMediaRect() {
    const sw = stage.clientWidth || window.innerWidth;
    const sh = stage.clientHeight || window.innerHeight;
    const aspect = remoteW / Math.max(1, remoteH);
    const stageAspect = sw / Math.max(1, sh);
    let rw = sw, rh = sh;
    if (stageAspect > aspect) {
      rw = sh * aspect;
    } else {
      rh = sw / aspect;
    }
    return {
      left: (sw - rw) / 2,
      top: (sh - rh) / 2,
      width: rw,
      height: rh,
    };
  }

  function updateVirtualCursorVisual() {
    if (!trackpadMode) {
      vCursor.classList.add('hidden');
      return;
    }
    const r = getMediaRect();
    const px = r.left + (curX / 65535) * r.width;
    const py = r.top + (curY / 65535) * r.height;
    vCursor.style.left = `${px}px`;
    vCursor.style.top = `${py}px`;
    vCursor.classList.remove('hidden');
  }

  function clientToNorm(clientX, clientY) {
    const r = getMediaRect();
    const nx = Math.max(0, Math.min(1, (clientX - r.left) / Math.max(1, r.width)));
    const ny = Math.max(0, Math.min(1, (clientY - r.top) / Math.max(1, r.height)));
    return {
      x: Math.round(nx * 65535),
      y: Math.round(ny * 65535),
    };
  }

  // =========================================================================
  // WebCodecs VideoDecoder Pipeline
  // =========================================================================
  function resetWebCodecs() {
    if (decoder) {
      try { decoder.close(); } catch (_) {}
      decoder = null;
    }
    decoderCodec = '';
    waitingForKey = true;
  }

  function configureWebCodecs(codec) {
    if (!hasWebCodecs) return;
    if (decoder && decoderCodec === codec && decoder.state === 'configured') return;
    resetWebCodecs();
    decoderCodec = codec || 'avc1.42e01f';
    decoder = new VideoDecoder({
      output: (frame) => {
        if (canvas.width !== frame.displayWidth || canvas.height !== frame.displayHeight) {
          canvas.width = frame.displayWidth;
          canvas.height = frame.displayHeight;
          remoteW = frame.displayWidth;
          remoteH = frame.displayHeight;
          updateVirtualCursorVisual();
        }
        ctx.drawImage(frame, 0, 0);
        frame.close();
        framesThisSec++;
      },
      error: () => {
        waitingForKey = true;
        sendJson({ type: 'keyframe' });
      },
    });
    decoder.configure({
      codec: decoderCodec,
      optimizeForLatency: true,
      hardwareAcceleration: 'prefer-hardware',
    });
    waitingForKey = true;
  }

  function handleWebCodecsChunk(view) {
    const isKey = view.getUint8(1) === 1;
    const tsUs = Number(view.getBigUint64(2, true));
    const data = new Uint8Array(view.buffer, view.byteOffset + 10, view.byteLength - 10);

    if (!decoder || decoder.state !== 'configured') {
      configureWebCodecs(decoderCodec || 'avc1.42e01f');
    }
    if (waitingForKey) {
      if (!isKey) return;
      waitingForKey = false;
    }
    if (decoder.decodeQueueSize > 4 && !isKey) {
      return; // drop stale delta frames under congestion
    }
    try {
      decoder.decode(new EncodedVideoChunk({
        type: isKey ? 'key' : 'delta',
        timestamp: tsUs,
        data,
      }));
    } catch (_) {
      waitingForKey = true;
      sendJson({ type: 'keyframe' });
    }
  }

  // =========================================================================
  // fMP4 MSE / iOS ManagedMediaSource Pipeline (works over plain HTTP!)
  // =========================================================================
  function resetMse() {
    mseQueue = [];
    mseReady = false;
    sourceBuffer = null;
    if (mediaSource) {
      try {
        if (mediaSource.readyState === 'open') mediaSource.endOfStream();
      } catch (_) {}
      mediaSource = null;
    }
    if (videoEl.src) {
      URL.revokeObjectURL(videoEl.src);
      videoEl.removeAttribute('src');
    }
    videoEl.srcObject = null;
  }

  function pumpMseQueue() {
    if (!sourceBuffer || sourceBuffer.updating || mseQueue.length === 0) return;
    if (mseQueue.length > 20) {
      // Keep init + drop backlog if congested
      mseQueue = mseQueue.slice(-4);
      sendJson({ type: 'keyframe' });
    }
    const chunk = mseQueue.shift();
    try {
      sourceBuffer.appendBuffer(chunk);
    } catch (_) {
      mseQueue = [];
      if (mseInitSeg) {
        initMse(mseCodec, mseInitSeg);
        sendJson({ type: 'keyframe' });
      }
    }
  }

  function initMse(codec, initSeg) {
    if (!MseCtor) return;
    resetMse();
    mseCodec = codec || 'avc1.42e01f';
    mseInitSeg = initSeg;

    const ms = new MseCtor();
    mediaSource = ms;
    videoEl.disableRemotePlayback = true;
    videoEl.muted = true;
    videoEl.playsInline = true;

    const mime = `video/mp4; codecs="${mseCodec}"`;
    ms.addEventListener('sourceopen', () => {
      if (mediaSource !== ms) return;
      try {
        const sb = ms.addSourceBuffer(mime);
        sb.mode = 'segments';
        sourceBuffer = sb;
        mseReady = true;

        sb.addEventListener('updateend', () => {
          // Keep playback pinned near live edge and trim old buffer
          try {
            if (videoEl.buffered.length > 0) {
              const start = videoEl.buffered.start(0);
              const end = videoEl.buffered.end(videoEl.buffered.length - 1);
              if (end - videoEl.currentTime > 0.35) {
                videoEl.currentTime = Math.max(start, end - 0.05);
              }
              if (end - start > 10 && !sb.updating) {
                sb.remove(start, end - 3);
                return;
              }
            }
          } catch (_) {}
          pumpMseQueue();
        });

        if (mseInitSeg) {
          mseQueue.unshift(mseInitSeg);
        }
        pumpMseQueue();
        videoEl.play().catch(() => {});
      } catch (e) {
        statText.textContent = 'Lỗi MSE: ' + (e.message || mime);
      }
    });

    if (window.ManagedMediaSource && ms instanceof window.ManagedMediaSource) {
      videoEl.srcObject = ms;
    } else {
      videoEl.src = URL.createObjectURL(ms);
    }
    videoEl.play().catch(() => {});
  }

  function handleMsePacket(pktType, bytes) {
    if (pktType === 0x02) {
      mseInitSeg = bytes;
      initMse(mseCodec || 'avc1.42e01f', bytes);
    } else if (pktType === 0x03) {
      framesThisSec++;
      mseQueue.push(bytes);
      if (mseReady) pumpMseQueue();
    }
  }

  // =========================================================================
  // Session Lifecycle
  // =========================================================================
  function disconnect(reasonMsg) {
    if (statTimer) { clearInterval(statTimer); statTimer = null; }
    if (pingTimer) { clearInterval(pingTimer); pingTimer = null; }
    if (ws) {
      try { ws.close(); } catch (_) {}
      ws = null;
    }
    resetWebCodecs();
    resetMse();
    releaseStickyMods();
    viewerScreen.classList.add('hidden');
    loginScreen.classList.remove('hidden');
    if (reasonMsg) showError(reasonMsg);
  }

  function startSession(password) {
    clearError();
    activeMode = resolveMode();
    if (activeMode === 'webcodecs' && !hasWebCodecs) {
      showError('WebCodecs cần HTTPS (cổng :48443 hoặc tailscale serve). Hãy chọn bộ giải mã fMP4.');
      return;
    }
    if (activeMode === 'fmp4' && !MseCtor) {
      showError('Trình duyệt không hỗ trợ MSE/ManagedMediaSource trên HTTP. Hãy mở bằng HTTPS :48443.');
      return;
    }

    // Unlock video playback inside user click gesture (critical for iOS Safari)
    videoEl.muted = true;
    videoEl.playsInline = true;
    videoEl.play().catch(() => {});

    const wsProto = location.protocol === 'https:' ? 'wss:' : 'ws:';
    const url = `${wsProto}//${location.host}/ws`;
    ws = new WebSocket(url);
    ws.binaryType = 'arraybuffer';

    loginScreen.classList.add('hidden');
    viewerScreen.classList.remove('hidden');
    toolbar.classList.add('hidden');
    statDot.className = 'dot';
    statText.textContent = 'Đang kết nối...';

    canvas.classList.toggle('hidden', activeMode !== 'webcodecs');
    videoEl.classList.toggle('hidden', activeMode !== 'fmp4');

    ws.onopen = () => {
      const preset = inpPreset ? inpPreset.value : 'custom';
      activePreset = preset;
      syncPresetButtons();
      const spec = presetSpecs[preset];
      sendJson({
        type: 'auth',
        password,
        preset,
        fps: spec ? spec.fps : (parseInt(inpFps.value, 10) || 30),
        bitrate: spec ? spec.bitrate : (parseInt(inpBitrate.value, 10) || 3000),
        maxHeight: spec ? spec.maxHeight : 0,
        mode: activeMode,
      });
    };

    ws.onmessage = (ev) => {
      if (typeof ev.data === 'string') {
        let msg;
        try { msg = JSON.parse(ev.data); } catch (_) { return; }
        if (msg.type === 'error') {
          disconnect(msg.message || 'Kết nối thất bại');
        } else if (msg.type === 'ready') {
          remoteW = msg.width || 1920;
          remoteH = msg.height || 1080;
          statDot.className = 'dot ok';
          updateVirtualCursorVisual();
        } else if (msg.type === 'codec') {
          if (msg.width) remoteW = msg.width;
          if (msg.height) remoteH = msg.height;
          if (activeMode === 'webcodecs') {
            configureWebCodecs(msg.codec);
          } else {
            mseCodec = msg.codec;
          }
          updateVirtualCursorVisual();
        } else if (msg.type === 'display') {
          remoteW = msg.width || remoteW;
          remoteH = msg.height || remoteH;
          updateVirtualCursorVisual();
        } else if (msg.type === 'pong' && msg.t) {
          const now = Date.now();
          if (now >= msg.t) rttMs = now - msg.t;
        }
        return;
      }

      const view = new DataView(ev.data);
      if (view.byteLength < 2) return;
      const pktType = view.getUint8(0);
      if (pktType === 0x01 && activeMode === 'webcodecs') {
        handleWebCodecsChunk(view);
      } else if ((pktType === 0x02 || pktType === 0x03) && activeMode === 'fmp4') {
        const bytes = new Uint8Array(ev.data, 1);
        handleMsePacket(pktType, bytes);
      }
    };

    ws.onclose = () => {
      if (!viewerScreen.classList.contains('hidden')) {
        disconnect('Đã ngắt kết nối với máy Host.');
      }
    };

    ws.onerror = () => {
      statDot.className = 'dot err';
    };

    statTimer = setInterval(() => {
      currentFps = framesThisSec;
      framesThisSec = 0;
      const modeTag = trackpadMode ? 'Trackpad' : 'Touch';
      const decTag = activeMode === 'webcodecs' ? 'WC' : 'fMP4';
      statText.textContent = `${remoteW}x${remoteH} · ${currentFps}fps · ${rttMs}ms · ${decTag} · ${modeTag}`;
    }, 1000);

    pingTimer = setInterval(() => {
      sendJson({ type: 'ping', t: Date.now() });
    }, 2000);
  }

  connectForm.addEventListener('submit', (e) => {
    e.preventDefault();
    startSession(inpPass.value);
  });

  // =========================================================================
  // Touch & Trackpad Gestures (iOS & Android optimized)
  // =========================================================================
  let tStartTime = 0;
  let tMoved = false;
  let tLastX = 0;
  let tLastY = 0;
  let tTwoFinger = false;
  let tDraggingLeft = false;
  let longPressTimer = null;
  let lastTapTime = 0;

  function clearLongPress() {
    if (longPressTimer) { clearTimeout(longPressTimer); longPressTimer = null; }
  }

  function sendMove(x, y) {
    curX = Math.max(0, Math.min(65535, Math.round(x)));
    curY = Math.max(0, Math.min(65535, Math.round(y)));
    sendJson({ type: 'mm', x: curX, y: curY });
    updateVirtualCursorVisual();
  }

  function sendBtn(b, down, x = curX, y = curY) {
    sendJson({ type: 'mb', b, d: down, x, y });
  }

  stage.addEventListener('touchstart', (e) => {
    e.preventDefault();
    clearLongPress();
    const touches = e.touches;
    tStartTime = Date.now();
    tMoved = false;

    if (touches.length === 2) {
      tTwoFinger = true;
      tLastX = (touches[0].clientX + touches[1].clientX) / 2;
      tLastY = (touches[0].clientY + touches[1].clientY) / 2;
      return;
    }

    if (touches.length === 1) {
      tTwoFinger = false;
      const t = touches[0];
      tLastX = t.clientX;
      tLastY = t.clientY;

      if (trackpadMode) {
        // Double-tap-and-hold starts left mouse drag
        if (tStartTime - lastTapTime < 280) {
          tDraggingLeft = true;
          sendBtn(1, true);
        }
      } else {
        const pt = clientToNorm(t.clientX, t.clientY);
        sendMove(pt.x, pt.y);
        longPressTimer = setTimeout(() => {
          if (!tMoved) {
            sendBtn(2, true, curX, curY);
            sendBtn(2, false, curX, curY);
            tMoved = true;
          }
        }, 460);
      }
    }
  }, { passive: false });

  stage.addEventListener('touchmove', (e) => {
    e.preventDefault();
    const touches = e.touches;

    if (touches.length === 2) {
      const cx = (touches[0].clientX + touches[1].clientX) / 2;
      const cy = (touches[0].clientY + touches[1].clientY) / 2;
      const dy = cy - tLastY;
      if (Math.abs(dy) > 4) {
        tMoved = true;
        sendJson({ type: 'mw', dy: Math.round(dy * 4), dx: 0, x: curX, y: curY });
        tLastX = cx;
        tLastY = cy;
      }
      return;
    }

    if (touches.length === 1 && !tTwoFinger) {
      const t = touches[0];
      const dx = t.clientX - tLastX;
      const dy = t.clientY - tLastY;
      if (Math.abs(dx) > 3 || Math.abs(dy) > 3) {
        tMoved = true;
        clearLongPress();
      }
      tLastX = t.clientX;
      tLastY = t.clientY;

      if (trackpadMode) {
        const r = getMediaRect();
        const speed = Math.hypot(dx, dy) > 14 ? 1.85 : 1.15;
        const stepX = (dx * speed / Math.max(1, r.width)) * 65535;
        const stepY = (dy * speed / Math.max(1, r.height)) * 65535;
        sendMove(curX + stepX, curY + stepY);
      } else {
        if (!tDraggingLeft && tMoved) {
          tDraggingLeft = true;
          sendBtn(1, true);
        }
        const pt = clientToNorm(t.clientX, t.clientY);
        sendMove(pt.x, pt.y);
      }
    }
  }, { passive: false });

  stage.addEventListener('touchend', (e) => {
    e.preventDefault();
    clearLongPress();
    const dt = Date.now() - tStartTime;

    if (e.touches.length === 0) {
      if (tDraggingLeft) {
        sendBtn(1, false);
        tDraggingLeft = false;
      } else if (tTwoFinger && !tMoved && dt < 280) {
        sendBtn(2, true);
        sendBtn(2, false);
      } else if (!tTwoFinger && !tMoved && dt < 260) {
        sendBtn(1, true);
        sendBtn(1, false);
        lastTapTime = Date.now();
      }
      tTwoFinger = false;
    }
  }, { passive: false });

  // Desktop mouse support when opened in PC/Mac browser
  stage.addEventListener('mousemove', (e) => {
    if (e.pointerType === 'touch') return;
    const pt = clientToNorm(e.clientX, e.clientY);
    sendMove(pt.x, pt.y);
  });
  stage.addEventListener('mousedown', (e) => {
    const pt = clientToNorm(e.clientX, e.clientY);
    sendMove(pt.x, pt.y);
    const map = { 0: 1, 1: 3, 2: 2 };
    if (map[e.button]) sendBtn(map[e.button], true, pt.x, pt.y);
  });
  stage.addEventListener('mouseup', (e) => {
    const pt = clientToNorm(e.clientX, e.clientY);
    const map = { 0: 1, 1: 3, 2: 2 };
    if (map[e.button]) sendBtn(map[e.button], false, pt.x, pt.y);
  });
  stage.addEventListener('contextmenu', (e) => e.preventDefault());
  stage.addEventListener('wheel', (e) => {
    e.preventDefault();
    const pt = clientToNorm(e.clientX, e.clientY);
    sendJson({ type: 'mw', dy: Math.round(-e.deltaY), dx: Math.round(e.deltaX), x: pt.x, y: pt.y });
  }, { passive: false });

  // =========================================================================
  // Keyboard & Shortcuts
  // =========================================================================
  function sendKey(scan, vk, isUp, ext = false) {
    let flags = 0;
    if (isUp) flags |= 1;
    if (ext) flags |= 2;
    sendJson({ type: 'key', scan, flags, vk });
  }

  function tapKey(scan, vk, ext = false) {
    sendKey(scan, vk, false, ext);
    sendKey(scan, vk, true, ext);
  }

  function releaseStickyMods() {
    for (const m of Object.keys(stickyMods)) {
      if (stickyMods[m]) {
        stickyMods[m] = false;
        const c = modCodes[m];
        sendKey(c.scan, c.vk, true, c.ext);
      }
    }
    document.querySelectorAll('.tb-key.mod').forEach((el) => el.classList.remove('active'));
  }

  const asciiToVkShift = (ch) => {
    const code = ch.charCodeAt(0);
    if (code >= 97 && code <= 122) return { vk: code - 32, shift: false }; // a-z
    if (code >= 65 && code <= 90)  return { vk: code, shift: true };       // A-Z
    if (code >= 48 && code <= 57)  return { vk: code, shift: false };      // 0-9
    const map = {
      ' ': [0x20, false], '-': [0xBD, false], '_': [0xBD, true], '=': [0xBB, false], '+': [0xBB, true],
      '[': [0xDB, false], '{': [0xDB, true], ']': [0xDD, false], '}': [0xDD, true],
      '\\': [0xDC, false], '|': [0xDC, true], ';': [0xBA, false], ':': [0xBA, true],
      '\'': [0xDE, false], '"': [0xDE, true], ',': [0xBC, false], '<': [0xBC, true],
      '.': [0xBE, false], '>': [0xBE, true], '/': [0xBF, false], '?': [0xBF, true],
      '`': [0xC0, false], '~': [0xC0, true], '!': [0x31, true], '@': [0x32, true],
      '#': [0x33, true], '$': [0x34, true], '%': [0x35, true], '^': [0x36, true],
      '&': [0x37, true], '*': [0x38, true], '(': [0x39, true], ')': [0x30, true],
    };
    if (map[ch]) return { vk: map[ch][0], shift: map[ch][1] };
    return null;
  };

  function sendUnicodeViaClipboard(text) {
    sendJson({ type: 'clip', text });
    setTimeout(() => {
      sendKey(29, 17, false, false);
      tapKey(0, 86, false); // Ctrl+V
      sendKey(29, 17, true, false);
    }, 60);
  }

  softKbd.addEventListener('input', () => {
    const val = softKbd.value;
    softKbd.value = '';
    if (!val) return;
    let allAscii = true;
    for (const ch of val) {
      if (!asciiToVkShift(ch)) { allAscii = false; break; }
    }
    if (!allAscii) {
      sendUnicodeViaClipboard(val);
      return;
    }
    for (const ch of val) {
      const m = asciiToVkShift(ch);
      if (!m) continue;
      if (m.shift) sendKey(42, 16, false, false);
      tapKey(0, m.vk, false);
      if (m.shift) sendKey(42, 16, true, false);
    }
    releaseStickyMods();
  });

  softKbd.addEventListener('keydown', (e) => {
    if (e.key === 'Backspace') { e.preventDefault(); tapKey(14, 8); }
    else if (e.key === 'Enter') { e.preventDefault(); tapKey(28, 13); }
    else if (e.key === 'Tab') { e.preventDefault(); tapKey(15, 9); }
    else if (e.key === 'Escape') { e.preventDefault(); tapKey(1, 27); }
  });

  // Toolbar controls
  pillToggle.addEventListener('click', () => {
    toolbar.classList.toggle('hidden');
  });

  btnModeTouch.addEventListener('click', () => {
    trackpadMode = !trackpadMode;
    btnModeTouch.textContent = trackpadMode ? 'Trackpad' : 'Chạm trực tiếp';
    btnModeTouch.classList.toggle('active', trackpadMode);
    updateVirtualCursorVisual();
  });

  btnKbd.addEventListener('click', () => {
    softKbd.focus();
  });

  btnRClick.addEventListener('click', () => {
    sendBtn(2, true);
    sendBtn(2, false);
  });

  btnClip.addEventListener('click', async () => {
    let text = '';
    try {
      if (navigator.clipboard && navigator.clipboard.readText) {
        text = await navigator.clipboard.readText();
      }
    } catch (_) {}
    if (!text) {
      text = window.prompt('Nhập / dán chữ muốn gửi sang máy tính:') || '';
    }
    if (text) sendUnicodeViaClipboard(text);
  });

  btnKeyframe.addEventListener('click', () => {
    sendJson({ type: 'keyframe' });
  });

  btnFs.addEventListener('click', () => {
    if (!document.fullscreenElement && document.documentElement.requestFullscreen) {
      document.documentElement.requestFullscreen().catch(() => {});
    } else if (document.fullscreenElement && document.exitFullscreen) {
      document.exitFullscreen().catch(() => {});
    }
  });

  btnDisc.addEventListener('click', () => disconnect());

  document.querySelectorAll('.preset-btn').forEach((btn) => {
    btn.addEventListener('click', () => {
      const p = btn.dataset.preset;
      const spec = presetSpecs[p];
      if (!spec) return;
      activePreset = p;
      syncPresetButtons();
      sendJson({
        type: 'quality',
        preset: p,
        fps: spec.fps,
        bitrate: spec.bitrate,
        maxHeight: spec.maxHeight,
      });
    });
  });

  document.querySelectorAll('.tb-key').forEach((btn) => {
    btn.addEventListener('click', () => {
      const mod = btn.dataset.mod;
      if (mod && modCodes[mod]) {
        stickyMods[mod] = !stickyMods[mod];
        btn.classList.toggle('active', stickyMods[mod]);
        const c = modCodes[mod];
        sendKey(c.scan, c.vk, !stickyMods[mod], c.ext);
        return;
      }
      const combo = btn.dataset.combo;
      if (combo === 'win+tab') {
        sendKey(91, 91, false, true); tapKey(15, 9, false); sendKey(91, 91, true, true);
        return;
      }
      if (combo === 'win+d') {
        sendKey(91, 91, false, true); tapKey(32, 68, false); sendKey(91, 91, true, true);
        return;
      }
      if (combo === 'ctrl+c') {
        sendKey(29, 17, false); tapKey(0, 67); sendKey(29, 17, true);
        return;
      }
      if (combo === 'ctrl+v') {
        sendKey(29, 17, false); tapKey(0, 86); sendKey(29, 17, true);
        return;
      }
      if (combo === 'alt+tab') {
        sendKey(56, 18, false); tapKey(15, 9); sendKey(56, 18, true);
        return;
      }
      const vk = parseInt(btn.dataset.vk || '0', 10);
      const scan = parseInt(btn.dataset.scan || '0', 10);
      const ext = btn.dataset.ext === '1';
      if (vk || scan) {
        tapKey(scan, vk, ext);
        releaseStickyMods();
      }
    });
  });

  window.addEventListener('resize', updateVirtualCursorVisual);
})();
