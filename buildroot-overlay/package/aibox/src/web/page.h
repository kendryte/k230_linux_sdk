/*
 * The built-in page, as one string.
 *
 * It lives in the binary rather than on the filesystem so that a box with a
 * blank data partition still serves something. It is small on purpose: what
 * it has to prove is that a browser can play the camera's own bitstream
 * without the box re-encoding anything, and still see what the box found.
 *
 * The detections arrive on a data channel and are drawn on a canvas over the
 * video, because the picture underneath is the camera's and cannot be drawn
 * on - see web/overlay.h.
 *
 * Several channels at once are several connections, one per tile, not one
 * connection carrying several pictures: the box forwards each camera's own
 * bitstream untouched, so there is nothing that could compose them into a
 * single picture without re-encoding, which the VPU has no room for.
 *
 * Everything that talks to the box goes through the Transport object at the
 * top. Pointing the page at a cloud service later means replacing that one
 * object and nothing else.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef AIBOX_WEB_PAGE_H
#define AIBOX_WEB_PAGE_H

static const char kAiboxPage[] = R"HTML(<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>AI Box</title>
<style>
*{box-sizing:border-box}
body{margin:0;font:14px/1.5 system-ui,-apple-system,"Segoe UI",sans-serif;
     background:#111418;color:#e6e8ea}
header{display:flex;align-items:center;gap:12px;padding:10px 16px;
       background:#1a1e24;border-bottom:1px solid #272c34}
header h1{font-size:15px;font-weight:600;margin:0;letter-spacing:.3px}
.spacer{flex:1}
a{color:#7fb3ff;text-decoration:none}
a:hover{text-decoration:underline}
select,button{font:inherit;color:#e6e8ea;background:#252b33;border:1px solid #3a424d;
              border-radius:6px;padding:5px 12px;cursor:pointer}
button:hover:not(:disabled){background:#2f3741}
button:disabled{opacity:.45;cursor:default}
label.chk{display:flex;align-items:center;gap:5px;cursor:pointer;user-select:none;
          font-size:13px;color:#aab2bd}
.badge{font-size:12px;padding:3px 10px;border-radius:10px;background:#3a424d}
.sys{font-size:12px;color:#8b94a0;white-space:nowrap}
.badge.live{background:#1f6f43}
.badge.wait{background:#7a5a16}
.badge.bad{background:#7a2626}
main{padding:16px}
.ctl{display:flex;align-items:center;gap:12px}
.grid{display:grid;gap:10px;margin:0 auto}
.grid.n1{grid-template-columns:1fr;max-width:1280px}
.grid.n2{grid-template-columns:repeat(2,1fr);max-width:1600px}
.grid.n3,.grid.n4{grid-template-columns:repeat(2,1fr);max-width:1600px}
.grid.n5,.grid.n6{grid-template-columns:repeat(3,1fr);max-width:1800px}
.stage{position:relative;background:#000;border:1px solid #272c34;border-radius:8px;
       overflow:hidden;aspect-ratio:16/9}
.grid.n1 .stage{cursor:default}
.grid .stage{cursor:zoom-in}
video{width:100%;height:100%;display:block;object-fit:contain;background:#000}
canvas{position:absolute;left:0;top:0;width:100%;height:100%;pointer-events:none}
.hint{position:absolute;inset:0;display:flex;align-items:center;justify-content:center;
      color:#6b7480;font-size:13px;text-align:center;padding:16px}
.spin{width:34px;height:34px;border:3px solid #2f3741;border-top-color:#7fb3ff;
      border-radius:50%;animation:spin .8s linear infinite}
@keyframes spin{to{transform:rotate(360deg)}}
@media (prefers-reduced-motion:reduce){.spin{animation-duration:2.4s}}
.tag{position:absolute;left:10px;top:10px;font-size:12px;padding:3px 10px;
     border-radius:999px;background:rgba(0,0,0,.55);color:#e6e8ea;
     pointer-events:none;backdrop-filter:blur(3px)}
.note{max-width:1800px;margin:12px auto 0;color:#6b7480;font-size:12px}

/*
 * On a phone the pictures are the page: one above another, edge to edge, with
 * nothing between them, and the controls move to a bar at the bottom where a
 * thumb reaches them.
 */
@media (max-width:700px){
  body{padding-bottom:64px}
  header{padding:8px 12px;gap:8px}
  header h1{font-size:14px}
  /* The header is already full at this width. The same numbers are still
     one tap away on the configuration page, and the per channel rate stays
     on the tiles where it is worth more. */
  .sys{display:none}
  main{padding:0}
  .grid,.grid.n1,.grid.n2,.grid.n3,.grid.n4,.grid.n5,.grid.n6{
    grid-template-columns:1fr;gap:0;max-width:none}
  .stage{border:0;border-radius:0}
  .ctl{position:fixed;left:0;right:0;bottom:0;z-index:5;gap:10px;
       background:#1a1e24;border-top:1px solid #272c34;
       padding:8px 12px calc(8px + env(safe-area-inset-bottom,0px))}
  .ctl select{flex:1;min-width:0}
  .ctl button{flex:0 0 auto}
  .note{margin:12px;font-size:12px}
}
</style>
</head>
<body>

<header>
  <h1>AI Box</h1>
  <div class="ctl">
    <select id="ch"></select>
    <button id="go">连接</button>
    <button id="off" disabled>断开</button>
    <label class="chk"><input type="checkbox" id="ovon" checked>检测框</label>
  </div>
  <div class="spacer"></div>
  <span class="sys" id="sys">—</span>
  <a href="/config">配置</a>
  <span class="badge" id="dets">检测 0</span>
  <span class="badge" id="state">未连接</span>
</header>

<main>
  <div class="grid n1" id="grid"></div>
  <div class="note" id="note"></div>
</main>

<script>
/* ---- Transport: the only part that knows where the box is ---- */
var Transport = {
  channels: function () {
    return fetch('/api/channels').then(function (r) { return r.json(); });
  },
  /* What the box is doing to itself - load, memory, how fast each channel is
     actually going. The configuration page polls the same thing. */
  state: function () {
    return fetch('/api/state').then(function (r) { return r.json(); });
  },
  offer: function (ch) {
    return fetch('/api/offer?ch=' + ch).then(function (r) {
      if (!r.ok) throw new Error('offer ' + r.status);
      return r.json();          /* {id, sdp} */
    });
  },
  answer: function (id, sdp) {
    return fetch('/api/answer?id=' + id,
                 { method: 'POST', headers: { 'Content-Type': 'application/sdp' },
                   body: sdp });
  },
  stop: function (id) {
    /* keepalive so it still goes out while the tab is closing */
    return fetch('/api/stop?id=' + id, { keepalive: true });
  }
};

/* ---- Page ---- */

/* The box takes eight viewers at once and a tile is one of them, so a grid
   wider than this would leave nothing for a second browser. */
var MAX_TILES = 6;

var elCh = document.getElementById('ch');
var elGo = document.getElementById('go');
var elOff = document.getElementById('off');
var elState = document.getElementById('state');
var elNote = document.getElementById('note');
var elDets = document.getElementById('dets');
var elOvOn = document.getElementById('ovon');
var elGrid = document.getElementById('grid');
var elSys = document.getElementById('sys');

var channels = [];     /* what /api/channels last said */
var tiles = [];        /* one per picture on screen, each its own connection */
var generation = 0;    /* so a late handshake cannot revive a torn-down tile */

/* Five facial keypoints come back in a fixed order, so they get fixed
   colours the way the local display does. Anything else stays green. */
var KPCOL = ['#ff4d4f', '#40a9ff', '#ffd666', '#73d13d', '#b37feb'];
var GREEN = '#2ecc71';

function setState(text, kind) {
  elState.textContent = text;
  elState.className = 'badge' + (kind ? ' ' + kind : '');
}

/* ---- one tile: one channel, one connection, one picture ---- */

function Tile(info) {
  var self = this;
  this.ch = info.id;
  this.pc = null;
  this.dc = null;
  this.sid = null;
  this.live = false;
  this.done = false;     /* handshake finished, one way or the other */

  /* The two halves of the corner label, kept apart because they are set
     from different places: the handshake writes the first, the box's own
     status poll writes the second. */
  this.status = '连接中';
  this.fps = null;       /* null while the box is not showing this channel */

  /*
   * Detections waiting for the picture they belong to, oldest first.
   *
   * Not a single latest-wins slot: inference runs behind the stream and
   * skips frames, while the video arrives late through a jitter buffer the
   * detections do not pass through, so what has just arrived describes a
   * picture this tile has not shown yet. Each set names its picture and
   * waits here until that picture is on screen.
   */
  this.results = [];
  /* The pair the box last sent tying an access unit's timestamp to the RTP
     clock of this session. Null until the first one arrives. */
  this.sync = null;
  /* True once a video frame has come with an RTP timestamp on it and there
     is a mapping to compare it against. Until then the boxes are drawn the
     old way, newest wins, which is all an older browser can do. */
  this.aligned = false;
  /* What draw() is currently putting on the canvas, and when it was picked. */
  this.shown = [];
  this.shownAt = 0;

  this.root = document.createElement('div');
  this.root.className = 'stage';

  this.video = document.createElement('video');
  this.video.autoplay = true;
  this.video.muted = true;
  this.video.setAttribute('playsinline', '');

  this.canvas = document.createElement('canvas');

  /* A spinner while the picture is on its way; the hint turns back into text
     only to say why it stopped. */
  this.hint = document.createElement('div');
  this.hint.className = 'hint';
  this.spin = document.createElement('div');
  this.spin.className = 'spin';
  this.hint.appendChild(this.spin);

  this.tag = document.createElement('div');
  this.tag.className = 'tag';

  this.root.appendChild(this.video);
  this.root.appendChild(this.canvas);
  this.root.appendChild(this.hint);
  this.root.appendChild(this.tag);

  this.video.addEventListener('playing', function () {
    self.hint.style.display = 'none';
  });

  /*
   * Fires once per picture actually presented, just before it is painted,
   * and says which RTP timestamp that picture carried. That is the only
   * thing on this side that names the frame on screen, so it is what the
   * boxes are matched against. Browsers without it fall back to newest
   * wins; browsers that have it but leave rtpTimestamp out do too.
   */
  if (this.video.requestVideoFrameCallback) {
    var onFrame = function (now, meta) {
      if (self.video) self.video.requestVideoFrameCallback(onFrame);
      self.onVideoFrame(meta);
    };
    this.video.requestVideoFrameCallback(onFrame);
  }

  /* Clicking a tile in a grid shows that channel alone; the select is the
     single place the mode lives, so it is what gets changed. */
  this.root.addEventListener('click', function () {
    if (tiles.length < 2) return;
    elCh.value = String(self.ch);
    connectAll();
  });

  this.say('连接中');
}

Tile.prototype.say = function (text) {
  this.status = text;
  this.renderTag();
};

/*
 * The rate is the box's, not this browser's.
 *
 * It counts pictures the box put on its own screen, so it says whether the
 * camera and the decoder are keeping up - which is the thing that is usually
 * wrong. A browser dropping frames on a bad link would not show up here; that
 * would have to come from pc.getStats() and is a different question.
 */
Tile.prototype.renderTag = function () {
  var s = '通道 ' + this.ch + ' · ' + this.status;
  if (this.fps !== null) s += ' · ' + this.fps.toFixed(0) + 'fps';
  this.tag.textContent = s;
};

/* One set of detections, kept until its picture comes round. */
Tile.prototype.take = function (m) {
  this.results.push({ pts: m.pts, boxes: m.boxes || [], at: Date.now() });

  /* Two bounds, because either can be the one that matters: a stalled
     inference leaves a short list of old results, a stalled video leaves a
     long list of recent ones. */
  var cut = Date.now() - 3000;
  while (this.results.length > 64 ||
         (this.results.length > 1 && this.results[0].at < cut))
    this.results.shift();
};

/*
 * Where an access unit's timestamp lands on this session's RTP clock.
 *
 * The box sends one pair of the two now and then; everything else follows
 * from it, because both clocks run at a fixed ratio - microseconds against
 * 90 kHz. Returns null while no pair has arrived.
 */
Tile.prototype.ptsToRtp = function (pts) {
  if (!this.sync) return null;
  return (this.sync.rtp + Math.round((pts - this.sync.pts) * 0.09)) >>> 0;
};

/* RTP timestamps are 32 bits and wrap about every 13 hours, so "older than"
   is a signed difference and not a comparison. */
function rtpBefore(a, b) {
  return ((a - b) | 0) <= 0;
}

/*
 * Pick the detections that belong to the picture just presented.
 *
 * The newest set that is not for a later picture: inference skips frames, so
 * one set usually spans several of them and holding it is right. Nothing
 * qualifying means the results for this picture have not arrived yet, and
 * keeping what is already up beats blanking the overlay for a frame.
 */
Tile.prototype.onVideoFrame = function (meta) {
  var rtp = meta && meta.rtpTimestamp;
  if (typeof rtp !== 'number' || !this.sync) return;

  this.aligned = true;

  var pick = -1;
  for (var i = 0; i < this.results.length; i++) {
    var r = this.ptsToRtp(this.results[i].pts);
    if (r === null || !rtpBefore(r, rtp >>> 0)) break;
    pick = i;
  }
  if (pick < 0) return;

  /* Everything before the one chosen is for a picture already gone. */
  this.results.splice(0, pick);
  this.shown = this.results[0].boxes;
  /* When the box found them, not when they were put up: a selection held
     because nothing newer arrived has to be allowed to go stale. */
  this.shownAt = this.results[0].at;
  this.draw();
};

/* What a browser that cannot name the frame on screen is left with. */
Tile.prototype.pickLatest = function () {
  if (!this.results.length) return;
  var last = this.results[this.results.length - 1];
  this.results.length = 0;
  this.shown = last.boxes;
  this.shownAt = last.at;
};

Tile.prototype.connect = async function () {
  var self = this;
  var my = generation;

  this.pc = new RTCPeerConnection({ iceServers: [] });

  /*
   * Opened here rather than by the box: data channel stream numbers are
   * split by DTLS role, and the box is the server, so the even numbers its
   * library would use are this side's to hand out.
   */
  this.dc = this.pc.createDataChannel('ai');
  this.dc.onmessage = function (e) {
    try {
      var m = JSON.parse(e.data);
      if (m.t === 'sync') { self.sync = m; return; }
      if (m.t !== 'ai') return;
      self.take(m);
    } catch (err) { /* a line that did not parse is not worth a page error */ }
  };

  this.pc.ontrack = function (ev) {
    var ms = new MediaStream();
    ms.addTrack(ev.track);
    self.video.srcObject = ms;
  };

  this.pc.oniceconnectionstatechange = function () {
    if (my !== generation || !self.pc) return;
    var s = self.pc.iceConnectionState;
    if (s === 'connected' || s === 'completed') {
      self.live = true;
      self.say('直播中');
    } else if (s === 'failed' || s === 'closed' || s === 'disconnected') {
      self.live = false;
      self.say(s === 'failed' ? '连接失败' : '已断开');
      self.hint.textContent = s === 'failed' ?
        '连不上。页面能打开说明 TCP 通，画面走 UDP，多半是被中间网络挡了' :
        '已断开';
      self.hint.style.display = 'flex';
      self.close();
    } else {
      self.say(s);
    }
    refreshState();
  };

  try {
    var o = await Transport.offer(this.ch);
    if (my !== generation) { this.pc.close(); this.pc = null; return; }
    this.sid = o.id;
    await this.pc.setRemoteDescription({ type: 'offer', sdp: o.sdp });
    await this.pc.setLocalDescription(await this.pc.createAnswer());

    /* The box does not do trickle ICE, so the answer has to be complete. */
    await new Promise(function (ready) {
      if (self.pc.iceGatheringState === 'complete') return ready();
      self.pc.onicegatheringstatechange = function () {
        if (self.pc && self.pc.iceGatheringState === 'complete') ready();
      };
      setTimeout(ready, 3000);
    });

    if (my !== generation) return;
    /* Sent as it stands, mDNS names and all: the box replaces those with the
       address this request arrives from, which is the one they stand for. */
    await Transport.answer(this.sid, this.pc.localDescription.sdp);
  } catch (e) {
    this.say('连接失败');
    /* 503 is the box saying it already has all the viewers it takes. */
    this.hint.textContent = String(e).indexOf('503') !== -1 ?
      '盒子的观众名额已满（最多 8 个）' : '连接失败';
    this.hint.style.display = 'flex';
    await this.close();
  }
  this.done = true;
};

Tile.prototype.close = async function () {
  this.live = false;
  if (this.dc) { try { this.dc.close(); } catch (e) { /* already gone */ } this.dc = null; }
  if (this.pc) { this.pc.close(); this.pc = null; }
  if (this.sid !== null) {
    var id = this.sid;
    this.sid = null;
    try { await Transport.stop(id); } catch (e) { /* box may be gone */ }
  }
  this.video.srcObject = null;
  this.fps = null;
  this.results = [];
  this.shown = [];
  this.shownAt = 0;
  /* The next session starts its RTP clock afresh, so the old mapping would
     put every box on the wrong picture. */
  this.sync = null;
  this.aligned = false;
};

/*
 * Where the picture actually is inside the element.
 *
 * The video is letterboxed into a fixed 16:9 tile, so a camera of another
 * shape leaves black down the sides, and a box placed against the element
 * rather than against the picture would sit next to what it describes.
 */
Tile.prototype.pictureRect = function (w, h) {
  var vw = this.video.videoWidth, vh = this.video.videoHeight;
  if (!vw || !vh) return null;
  var s = Math.min(w / vw, h / vh);
  return { x: (w - vw * s) / 2, y: (h - vh * s) / 2, w: vw * s, h: vh * s };
};

/* Draws this tile's boxes and returns how many of them still count. */
Tile.prototype.draw = function () {
  var cv = this.canvas;
  var w = cv.clientWidth, h = cv.clientHeight;
  if (!w || !h) return 0;

  var dpr = window.devicePixelRatio || 1;
  if (cv.width !== Math.round(w * dpr) ||
      cv.height !== Math.round(h * dpr)) {
    cv.width = Math.round(w * dpr);
    cv.height = Math.round(h * dpr);
  }

  var g = cv.getContext('2d');
  g.setTransform(dpr, 0, 0, dpr, 0, 0);
  g.clearRect(0, 0, w, h);

  /* Boxes that stopped arriving are boxes that no longer describe anything:
     a stalled inference should leave the picture clean, not frozen. */
  if (!this.shown.length || Date.now() - this.shownAt > 2000) return 0;
  var n = this.shown.length;
  if (!elOvOn.checked) return n;

  var r = this.pictureRect(w, h);
  if (!r) return n;

  g.lineWidth = 2;
  g.font = '13px system-ui,sans-serif';
  g.textBaseline = 'top';

  this.shown.forEach(function (b) {
    var x = r.x + b.x * r.w, y = r.y + b.y * r.h;
    var bw = b.w * r.w, bh = b.h * r.h;

    g.strokeStyle = GREEN;
    g.strokeRect(x, y, bw, bh);

    if (b.k) {
      var five = b.k.length === 10;
      for (var p = 0; p + 1 < b.k.length; p += 2) {
        g.fillStyle = five ? KPCOL[p / 2] : GREEN;
        g.fillRect(r.x + b.k[p] * r.w - 2, r.y + b.k[p + 1] * r.h - 2, 4, 4);
      }
    }

    if (b.txt) {
      var tw = g.measureText(b.txt).width + 8;
      var ty = y - 19;
      if (ty < r.y) ty = y + bh + 2;
      g.fillStyle = 'rgba(0,0,0,.65)';
      g.fillRect(x, ty, tw, 18);
      g.fillStyle = GREEN;
      g.fillText(b.txt, x + 4, ty + 2);
    }
  });
  return n;
};

/* ---- the grid ---- */

function placeholder(text) {
  elGrid.className = 'grid n1';
  elGrid.innerHTML = '';
  var st = document.createElement('div');
  st.className = 'stage';
  var h = document.createElement('div');
  h.className = 'hint';
  h.textContent = text;
  st.appendChild(h);
  elGrid.appendChild(st);
}

function loadChannels() {
  Transport.channels().then(function (list) {
    channels = list;
    var keep = elCh.value;
    elCh.innerHTML = '';

    var running = list.filter(function (c) { return c.state === 'running'; });
    if (running.length > 1) {
      var all = document.createElement('option');
      all.value = 'all';
      all.textContent = '全部 ' + Math.min(running.length, MAX_TILES) + ' 路分屏';
      elCh.appendChild(all);
    }

    list.forEach(function (c) {
      var o = document.createElement('option');
      o.value = String(c.id);
      o.textContent = '通道 ' + c.id + ' · ' + c.state +
                      (c.width ? ' · ' + c.width + 'x' + c.height : '') +
                      (c.codec ? ' · ' + c.codec : '');
      o.disabled = c.state !== 'running';
      elCh.appendChild(o);
    });

    if (!list.length) {
      elCh.innerHTML = '<option>没有通道</option>';
      elGo.disabled = true;
      if (!tiles.length)
        placeholder('还没有配置通道。点右上角的「配置」添加一路摄像机或本地文件。');
      return;
    }
    elGo.disabled = false;
    if (keep) elCh.value = keep;
    if (!elCh.value) elCh.selectedIndex = 0;
  }).catch(function () { setState('取不到通道', 'bad'); });
}

function refreshState() {
  if (!tiles.length) { setState('未连接', ''); return; }
  var live = 0, done = 0;
  tiles.forEach(function (t) {
    if (t.live) live++;
    if (t.done) done++;
  });
  if (live === tiles.length)
    setState(tiles.length > 1 ? '直播中 ' + live + '/' + tiles.length : '直播中',
             'live');
  else if (live)
    setState('直播中 ' + live + '/' + tiles.length, 'wait');
  else if (done === tiles.length)
    setState('连接失败', 'bad');
  else
    setState('连接中', 'wait');
}

/*
 * What the box says about itself, once a second.
 *
 * Polled whether or not anything is connected: the load and the memory are
 * the box's, not this viewer's, and they are worth seeing before deciding to
 * add a fifth camera to a box that is already full.
 */
function pollState() {
  Transport.state().then(function (s) {
    var bits = [];

    if (s.cpu !== undefined) bits.push('CPU ' + s.cpu.toFixed(0) + '%');
    if (s.mem_avail_mb) bits.push('可用 ' + s.mem_avail_mb.toFixed(0) + 'M');
    if (s.cma_total_mb) bits.push('CMA ' + s.cma_free_mb.toFixed(0) + '/' +
                                  s.cma_total_mb.toFixed(0) + 'M');
    if (s.viewers !== undefined) bits.push('观众 ' + s.viewers);
    elSys.textContent = bits.join(' · ') || '—';

    /*
     * The two lists are numbered differently. /api/state has one entry per
     * configured channel, disabled ones included, because the configuration
     * page shows a row for those too; a tile's number is a position among
     * the channels that were actually built. Dropping the disabled entries
     * turns the first into the second - the order is the same either way.
     */
    var built = (s.channels || []).filter(function (c) {
      return c.state !== 'disabled';
    });

    tiles.forEach(function (t) {
      var c = built[t.ch];

      /* Only while it is running: a stopped channel's last rate is not
         what it is doing now, it is what it was doing when it stopped. */
      t.fps = (c && c.state === 'running' && typeof c.fps === 'number') ?
              c.fps : null;
      t.renderTag();
    });
  }).catch(function () { elSys.textContent = '—'; });
}

async function connectAll() {
  await disconnectAll();
  var my = ++generation;

  var want = channels.filter(function (c) { return c.state === 'running'; });
  if (elCh.value !== 'all')
    want = want.filter(function (c) { return String(c.id) === elCh.value; });
  if (!want.length) { setState('没有可用通道', 'bad'); return; }
  if (want.length > MAX_TILES) want = want.slice(0, MAX_TILES);

  elGo.disabled = true;
  elOff.disabled = false;
  setState('连接中', 'wait');

  elGrid.className = 'grid n' + want.length;
  elGrid.innerHTML = '';
  tiles = want.map(function (c) { return new Tile(c); });
  tiles.forEach(function (t) { elGrid.appendChild(t.root); });

  elNote.textContent = '画面是源的原始码流，盒子没有重新编码；' +
                       '检测框由浏览器按收到的坐标绘制。' +
                       (want.length > 1 ?
                        '分屏的每一格是一条独立连接，各占一个观众名额，点某一格可放大。' :
                        '');

  /* All at once: the box does not trickle, so each handshake waits for its
     own candidates, and doing that one after another would take as many
     gathering rounds as there are tiles. */
  await Promise.all(tiles.map(function (t) { return t.connect(); }));
  if (my !== generation) return;
  elGo.disabled = false;
  refreshState();
}

async function disconnectAll() {
  generation++;
  var old = tiles;
  tiles = [];
  await Promise.all(old.map(function (t) { return t.close(); }));
  elDets.textContent = '检测 0';
  elOff.disabled = true;
  elGo.disabled = false;
}

/*
 * The housekeeping pass: resizes, staleness and the count in the header.
 *
 * An aligned tile has already drawn itself on the video frame callback, and
 * this redraw only repeats it - but it is what notices that the tile changed
 * size, and what wipes boxes once they have stopped arriving, neither of
 * which a stalled video would ever get round to.
 */
function drawAll() {
  requestAnimationFrame(drawAll);
  var n = 0;
  for (var i = 0; i < tiles.length; i++) {
    if (!tiles[i].aligned) tiles[i].pickLatest();
    n += tiles[i].draw();
  }
  var s = '检测 ' + n;
  if (elDets.textContent !== s) elDets.textContent = s;
}

elGo.onclick = connectAll;
elOff.onclick = async function () {
  await disconnectAll();
  setState('未连接', '');
  placeholder('选择通道后点连接');
};
window.addEventListener('pagehide', function () {
  tiles.forEach(function (t) { if (t.sid !== null) Transport.stop(t.sid); });
});

placeholder('选择通道后点连接');
loadChannels();
setInterval(function () { if (!tiles.length) loadChannels(); }, 5000);
pollState();
setInterval(pollState, 1000);
requestAnimationFrame(drawAll);
</script>
</body>
</html>
)HTML";

#endif /* AIBOX_WEB_PAGE_H */
