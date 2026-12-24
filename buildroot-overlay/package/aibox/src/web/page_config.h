/*
 * The configuration page, as one string.
 *
 * In the binary for the same reason the preview page is: a box that has
 * never been configured has nothing on its data partition to serve, and this
 * is the page that configures it.
 *
 * A separate page rather than a second tab on the preview, because the
 * preview's WebRTC handshake works and is not worth disturbing for the sake
 * of a layout.
 *
 * The whole document is sent back on every save. Adding, editing, deleting
 * and reordering channels are all edits to one array in this file, and the
 * box replaces what it has with what arrives - so there is no half-applied
 * state to reason about, and two browsers cannot interleave changes into
 * something neither of them asked for. The last save wins, whole.
 *
 * Fields this page does not show - the font, the decoder's spare slots, the
 * web port - are carried through untouched, because what is edited is the
 * object that came from the box rather than one built here.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef AIBOX_WEB_PAGE_CONFIG_H
#define AIBOX_WEB_PAGE_CONFIG_H

static const char kAiboxConfigPage[] = R"HTML(<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>AI Box · 配置</title>
<style>
*{box-sizing:border-box}
body{margin:0;font:14px/1.5 system-ui,-apple-system,"Segoe UI",sans-serif;
     background:#111418;color:#e6e8ea}
header{display:flex;align-items:center;gap:12px;padding:10px 16px;
       background:#1a1e24;border-bottom:1px solid #272c34;position:sticky;top:0;z-index:5}
header h1{font-size:15px;font-weight:600;margin:0;letter-spacing:.3px}
.spacer{flex:1}
a{color:#7fb3ff;text-decoration:none}
a:hover{text-decoration:underline}
select,button,input{font:inherit;color:#e6e8ea;background:#252b33;border:1px solid #3a424d;
                    border-radius:6px;padding:5px 10px}
button{cursor:pointer}
button:hover:not(:disabled){background:#2f3741}
button:disabled{opacity:.45;cursor:default}
button.primary{background:#1f6f43;border-color:#2a8a55}
button.primary:hover:not(:disabled){background:#268052}
button.icon{padding:3px 8px;font-size:13px}
.badge{font-size:12px;padding:3px 10px;border-radius:10px;background:#3a424d}
.badge.live{background:#1f6f43}
.badge.wait{background:#7a5a16}
.badge.bad{background:#7a2626}
main{padding:16px;max-width:1280px;margin:0 auto}
h2{font-size:13px;font-weight:600;color:#8d97a3;text-transform:uppercase;
   letter-spacing:.6px;margin:22px 0 8px}
table{width:100%;border-collapse:collapse;background:#171b21;border:1px solid #272c34;
      border-radius:8px;overflow:hidden}
th{text-align:left;font-size:12px;font-weight:600;color:#8d97a3;padding:8px 10px;
   background:#1a1e24;border-bottom:1px solid #272c34;white-space:nowrap}
td{padding:7px 10px;border-bottom:1px solid #20252c;vertical-align:middle}
tr:last-child td{border-bottom:none}
td.num{color:#6b7480;width:32px}
input[type=text]{width:100%}
input.sm{width:70px}
tr.adv td{background:#13171c;color:#aab2bd;font-size:13px}
.advgrid{display:grid;grid-template-columns:auto 1fr;gap:6px 10px;align-items:center;
         padding:4px 0 6px 0}
.advgrid label{color:#8d97a3;font-size:12px;white-space:nowrap}
.row{display:flex;align-items:center;gap:16px;flex-wrap:wrap;padding:10px 12px;
     background:#171b21;border:1px solid #272c34;border-radius:8px}
.row label{display:flex;align-items:center;gap:6px;color:#aab2bd;font-size:13px}
.empty{padding:26px;text-align:center;color:#6b7480;background:#171b21;
       border:1px dashed #333a44;border-radius:8px}
.msg{margin:12px 0;padding:10px 12px;border-radius:8px;font-size:13px;display:none}
.msg.ok{display:block;background:#15371f;border:1px solid #1f6f43;color:#a9e6c1}
.msg.err{display:block;background:#3a1b1b;border:1px solid #7a2626;color:#f0b4b4}
.msg ul{margin:6px 0 0 18px;padding:0}
.note{color:#6b7480;font-size:12px;margin:12px 0 0}

/*
 * A phone has room for about two of these eight columns, so on a narrow
 * screen the table stops being a table: every row becomes a card with one
 * field per line, each line labelled by the heading that is no longer above
 * it. The markup is the same either way - what changes is only how it is
 * laid out, which keeps one copy of the row-building code.
 */
@media (max-width:700px){
  header{flex-wrap:wrap;padding:8px 12px;gap:8px}
  header h1{font-size:14px;white-space:nowrap}
  header .spacer{display:none}
  header button{white-space:nowrap}
  /* Last in the header and on a line of its own: it is the one thing there
     that is read rather than pressed. */
  #sys{order:9;flex-basis:100%;background:none;padding:0;color:#8d97a3}
  main{padding:12px}
  table,tbody,tr,td{display:block;width:100%}
  thead{display:none}
  tbody tr{padding:10px 12px;border-bottom:1px solid #272c34}
  tbody tr:last-child{border-bottom:none}
  td{display:flex;align-items:center;gap:10px;padding:4px 0;border:none}
  td::before{content:attr(data-label);flex:0 0 42px;color:#8d97a3;font-size:12px}
  td>input,td>select{flex:1;min-width:0}
  td>input.sm{flex:0 0 80px}
  td>input[type=checkbox]{flex:0 0 auto}
  td.num{color:#e6e8ea;font-weight:600;width:auto;padding-bottom:8px}
  td.num::before{flex:0 0 auto}
  td.ops{gap:8px;flex-wrap:wrap;padding-top:8px}
  td.ops::before{display:none}
  /* The advanced panel is its own row with no column of its own, so it
     takes neither the card's labels nor its indent. */
  tr.adv{padding:0}
  tr.adv td{display:block;padding:4px 12px 10px}
  tr.adv td::before{display:none}
  .advgrid{grid-template-columns:1fr;gap:4px}
  .row{flex-direction:column;align-items:flex-start;gap:12px}
}
</style>
</head>
<body>

<header>
  <h1>AI Box · 配置</h1>
  <a href="/">预览</a>
  <div class="spacer"></div>
  <span class="badge" id="sys">—</span>
  <button id="reload">放弃修改</button>
  <button id="save" class="primary">保存并生效</button>
</header>

<main>
  <div class="msg" id="msg"></div>
  <div class="msg err" id="ro" style="display:none">
    配置文件所在目录不可写，保存只能生效到下次重启为止。
    检查一下根文件系统是不是只读挂载的。
  </div>

  <h2>通道</h2>
  <div id="chwrap"></div>
  <p class="note" id="chnote"></p>
  <p><button id="add">+ 添加通道</button></p>

  <h2>全局</h2>
  <div class="row">
    <label>分屏
      <select id="layout">
        <option value="auto">自动</option>
        <option value="fixed">手动</option>
      </select>
    </label>
    <label id="rcwrap" style="display:none">行列
      <input type="text" class="sm" id="rows_" inputmode="numeric"> ×
      <input type="text" class="sm" id="cols_" inputmode="numeric">
    </label>
    <label>填充 <input type="text" class="sm" id="fill" inputmode="decimal"></label>
    <label><input type="checkbox" id="boxes"> 屏幕上画检测框</label>
    <label>屏幕显示网址
      <select id="osdurl">
        <option value="always">一直显示</option>
        <option value="idle">只在没通道时</option>
        <option value="off">不显示</option>
      </select>
    </label>
    <label><input type="checkbox" id="osdqr"> 网址旁边带二维码</label>
    <label>推理尺寸
      <input type="text" class="sm" id="aiw" inputmode="numeric"> ×
      <input type="text" class="sm" id="aih" inputmode="numeric">
    </label>
    <label><input type="checkbox" id="loop"> 文件放完重播</label>
    <label>文件速率 <input type="text" class="sm" id="rate" inputmode="decimal"></label>
  </div>
  <p class="note">
    填充是允许为了填满格子而裁掉的比例，0 表示宁可留黑边也不裁。
    推理尺寸的宽必须是 16 的倍数。
    网址显示在屏幕左下角，二维码扫一下就能打开本页，不想让它出现在画面里就选「不显示」。
    后两项只对本地文件有效，速率 1 是按时间戳正常播，0 是不限速（压硬件上限用）。
    改动保存后整条管线会重建，屏幕黑 1~2 秒，网页不断。
  </p>
</main>

<script>
/* ---- the only part that knows where the box is ---- */
var Api = {
  config: function () {
    return fetch('/api/config').then(function (r) { return r.json(); });
  },
  save: function (cfg) {
    return fetch('/api/config', {
      method: 'PUT',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(cfg)
    }).then(function (r) { return r.json(); });
  },
  state: function () {
    return fetch('/api/state').then(function (r) { return r.json(); });
  },
  models: function () {
    return fetch('/api/models').then(function (r) { return r.json(); });
  }
};

/*
 * The presets. Nobody should have to type a kmodel path to turn face
 * detection on, but the paths stay editable under 高级 - a box with models
 * somewhere else is still a box that works.
 *
 * YOLOv8n comes in two input sizes and the small one is the preset: 640 costs
 * 137 ms an inference against 38 ms for 320, and one channel of it takes more
 * of the engine than the other three together.
 *
 * Every preset carries both thresholds, including the ones that only repeat
 * the defaults. A number that is left out is a number that stays where the
 * task before it put it, and a detector picking up its predecessor's
 * thresholds looks like a broken model rather than a stale field.
 */
var TASKS = [
  { id: '',        name: '不启用' },
  { id: 'face',    name: '人脸检测',
    model: '/root/app/face_detect/face_detection_320.kmodel',
    thresh: 0.6, nms: 0.2 },
  { id: 'plate',   name: '车牌识别',
    model: '/root/app/aibox/LPD_640.kmodel',
    reco:  '/root/app/aibox/licence_reco.kmodel',
    thresh: 0.6, nms: 0.2 },
  /* The smaller net scores lower on the same picture, so 0.6 would throw away
   * most of what it found. */
  { id: 'vehicle', name: '车辆检测',
    model: '/root/app/object_detect_yolov8n/yolov8n_320.kmodel',
    thresh: 0.35, nms: 0.2 },
  { id: 'object',  name: '通用目标',
    model: '/root/app/object_detect_yolov8n/yolov8n_320.kmodel',
    thresh: 0.35, nms: 0.2 },
  /* A one-class net, so its scores are not the 80-class model's. Both numbers
   * are the ones the SDK's own person demo runs it at. */
  { id: 'person',  name: '行人检测',
    model: '/root/app/aibox/person_detect_yolov5n.kmodel',
    thresh: 0.5, nms: 0.45 }
];

var MAX_CHANNELS = 6;

/*
 * The box reports its states and its reasons in English, because they are the
 * same strings it writes to the serial console and that console is where a
 * failure is diagnosed. The page is what an installer reads, so it says the
 * same thing in Chinese here, keeping the original as the tooltip. A reason
 * with no entry - a new one, or a driver string pasted onto the end of one -
 * falls through to the English, which is still better than nothing.
 */
var STATE_ZH = {
  connecting: '连接中',
  probing:    '识别码流中',
  running:    '运行中',
  stopped:    '已停止'
};

var WHY_ZH = [
  ['the URL could not be opened',            '连不上这个地址'],
  ['the file could not be opened',           '打不开这个文件'],
  ['the file ended',                         '文件已播完（勾上循环可以重播）'],
  ['the client gave up reopening the stream', '重连多次仍失败，摄像机可能没开机'],
  ['the server never said what it was sending',
   '连不上摄像机，或它一直没报出编码格式'],
  ['the stream ended before its size was known', '还没认出分辨率，码流就断了'],
  ['the stream ended',                       '码流断了'],
  ['the decoder would not say what size the stream is', '解码器读不出分辨率'],
  ['the decoder could not be rebuilt',       '换分辨率后解码器重建失败'],
  ['the probe decoder could not be built',   '探测用的解码器建不起来'],
  ['the decoder could not be built',         '解码器建不起来'],
  ['the decoder refused the stream',         '解码器不接受这路码流'],
  ['decoding failed',                        '解码失败'],
  ['the scale engine failed',                '缩放引擎出错'],
  ['its frames could not be replaced',       '重新分配帧缓冲失败'],
  ['the stream changed resolution part way through',
   '摄像机中途换了分辨率，这个程序不跟随'],
  ['there is no 2D engine node',             '找不到 2D 引擎节点，这一路上不了 RGB 图层'],
  ['there is no layer left of any kind',     '显示图层不够了']
];

function whyZh(text) {
  for (var i = 0; i < WHY_ZH.length; i++)
    if (text.indexOf(WHY_ZH[i][0]) === 0) return WHY_ZH[i][1];
  return text;
}

var cfg = null;        /* the document, as it came from the box and is edited */
var models = [];       /* kmodels the box says it has */
var last = null;       /* the last /api/state */
var open_ = {};        /* which rows have 高级 showing */
var busy = false;

var elMsg = document.getElementById('msg');
var elWrap = document.getElementById('chwrap');
var elNote = document.getElementById('chnote');
var elSave = document.getElementById('save');
var elSys = document.getElementById('sys');
var elRo = document.getElementById('ro');

function say(kind, text, list) {
  elMsg.className = 'msg ' + kind;
  elMsg.textContent = text;
  if (list && list.length) {
    var ul = document.createElement('ul');
    list.forEach(function (e) {
      var li = document.createElement('li');
      li.textContent = e;
      ul.appendChild(li);
    });
    elMsg.appendChild(ul);
  }
}

function quiet() { elMsg.className = 'msg'; elMsg.textContent = ''; }

function el(tag, attrs) {
  var e = document.createElement(tag);
  for (var k in attrs || {}) e[k] = attrs[k];
  return e;
}

/* A table cell carrying the name of its column. On a wide screen the name is
   in the heading above and this is unused; on a phone the headings are gone
   and the stylesheet draws it in front of the field instead. */
function cell(label, child) {
  var td = el('td');
  td.dataset.label = label;
  if (child) td.appendChild(child);
  return td;
}

/* ---- the channel table ---- */

function taskOf(id) {
  for (var i = 0; i < TASKS.length; i++)
    if (TASKS[i].id === (id || '')) return TASKS[i];
  return null;
}

function statusOf(i) {
  if (!last || !last.channels || !last.channels[i]) return null;
  return last.channels[i];
}

function badgeFor(c, i) {
  var b = el('span', { className: 'badge' });
  var s = statusOf(i);

  if (!c.enabled) { b.textContent = '已停用'; return b; }
  if (!s) { b.textContent = '—'; return b; }

  if (s.state === 'running') {
    b.className = 'badge live';
    b.textContent = '运行中';
    if (s.width) b.textContent += ' · ' + s.width + 'x' + s.height;
    if (s.fps) b.textContent += ' · ' + s.fps.toFixed(0) + 'fps';
  } else if (s.state === 'stopped') {
    b.className = 'badge bad';
    b.textContent = s.text ? whyZh(s.text) : '已停止';
    if (s.text) b.title = s.text;
  } else if (s.state === 'disabled') {
    b.textContent = s.text || '已停用';
  } else {
    b.className = 'badge wait';
    b.textContent = STATE_ZH[s.state] || s.state || '—';
  }
  return b;
}

function advRow(c, i) {
  var tr = el('tr', { className: 'adv' });
  var td = el('td');
  var g = el('div', { className: 'advgrid' });

  function line(label, input) {
    g.appendChild(el('label', { textContent: label }));
    g.appendChild(input);
  }

  var model = el('input', { type: 'text', value: c.model || '',
                            placeholder: '检测模型 kmodel 路径' });
  model.oninput = function () { c.model = model.value.trim(); };
  line('检测模型', model);

  if ((c.task || '') === 'plate') {
    var reco = el('input', { type: 'text', value: c.reco || '',
                             placeholder: '留空则只框出车牌，不认字' });
    reco.oninput = function () { c.reco = reco.value.trim(); };
    line('认字模型', reco);
  }

  var nms = el('input', { type: 'text', className: 'sm',
                          value: String(c.nms === undefined ? 0.2 : c.nms) });
  nms.oninput = function () { c.nms = parseFloat(nms.value); };
  line('NMS', nms);

  if ((c.task || '') === 'vehicle' || (c.task || '') === 'object') {
    var cls = el('input', { type: 'text',
                            value: (c.classes || []).join(','),
                            placeholder: '留空 = 该算法的默认类别，例如 2,5,7' });
    cls.oninput = function () {
      c.classes = cls.value.split(',').map(function (s) {
        return parseInt(s.trim(), 10);
      }).filter(function (n) { return !isNaN(n); });
    };
    line('COCO 类别', cls);
  }

  if (models.length) {
    var pick = el('select');
    pick.appendChild(el('option', { value: '', textContent: '板上已装的模型…' }));
    models.forEach(function (m) {
      pick.appendChild(el('option', { value: m, textContent: m }));
    });
    pick.onchange = function () {
      if (!pick.value) return;
      c.model = pick.value;
      model.value = pick.value;
      pick.value = '';
    };
    line('', pick);
  }

  td.colSpan = 8;
  td.appendChild(g);
  tr.appendChild(td);
  return tr;
}

function channelRow(c, i) {
  var tr = el('tr');

  var num = el('td', { className: 'num', textContent: String(i) });
  /* Reads as "0" under the # heading on a wide screen and as "通道 0" at the
     head of the card on a phone. */
  num.dataset.label = '通道';
  tr.appendChild(num);

  var name = el('input', { type: 'text', value: c.name || '',
                           placeholder: '通道 ' + i });
  name.oninput = function () { c.name = name.value; };
  tr.appendChild(cell('名称', name));

  var url = el('input', { type: 'text', value: c.url || '',
                          placeholder: 'rtsp://… 或板上的 mp4 / ts 文件路径' });
  url.oninput = function () { c.url = url.value.trim(); };
  tr.appendChild(cell('地址', url));

  var task = el('select');
  TASKS.forEach(function (t) {
    var o = el('option', { value: t.id, textContent: t.name });

    /* A preset whose model is not on this board would only fail
       validation on save, so it is shown greyed out instead - unless it
       is the one already chosen, which has to stay selectable or the
       dropdown would silently show something else. The list is only
       trusted once it has arrived. */
    if (t.model && models.length && models.indexOf(t.model) < 0 &&
        t.id !== (c.task || '')) {
      o.disabled = true;
      o.textContent = t.name + '（模型未安装）';
    }
    task.appendChild(o);
  });
  task.value = c.task || '';
  task.onchange = function () {
    var t = taskOf(task.value);
    c.task = task.value;
    /* The preset fills the paths in; whoever wants other ones changes them
       under 高级 afterwards. */
    c.model = t && t.model ? t.model : '';
    c.reco = t && t.reco ? t.reco : '';
    if (t && t.thresh !== undefined) c.thresh = t.thresh;
    if (t && t.nms !== undefined) c.nms = t.nms;
    if (task.value !== 'vehicle' && task.value !== 'object') c.classes = [];
    render();
  };
  tr.appendChild(cell('算法', task));

  var th = el('input', { type: 'text', className: 'sm',
                         value: String(c.thresh === undefined ? 0.6 : c.thresh) });
  th.oninput = function () { c.thresh = parseFloat(th.value); };
  tr.appendChild(cell('门限', th));

  var en = el('input', { type: 'checkbox', checked: c.enabled !== false });
  en.onchange = function () { c.enabled = en.checked; render(); };
  tr.appendChild(cell('启用', en));

  tr.appendChild(cell('状态', badgeFor(c, i)));

  var ops = cell('');
  ops.className = 'ops';
  var adv = el('button', { className: 'icon', textContent: '高级' });
  adv.onclick = function () { open_[i] = !open_[i]; render(); };
  ops.appendChild(adv);

  var up = el('button', { className: 'icon', textContent: '↑', disabled: i === 0 });
  up.onclick = function () { swap(i, i - 1); };
  ops.appendChild(up);

  var down = el('button', { className: 'icon', textContent: '↓',
                            disabled: i === cfg.channels.length - 1 });
  down.onclick = function () { swap(i, i + 1); };
  ops.appendChild(down);

  var del = el('button', { className: 'icon', textContent: '删除' });
  del.onclick = function () {
    cfg.channels.splice(i, 1);
    open_ = {};
    render();
  };
  ops.appendChild(del);
  tr.appendChild(ops);

  return tr;
}

function swap(a, b) {
  var t = cfg.channels[a];
  cfg.channels[a] = cfg.channels[b];
  cfg.channels[b] = t;
  open_ = {};
  render();
}

function render() {
  if (!cfg) return;

  elWrap.innerHTML = '';

  if (!cfg.channels.length) {
    var e = el('div', { className: 'empty' });
    e.textContent = '还没有通道。点下面的「添加通道」填一个 RTSP 地址，' +
                    '或者板上的 mp4 / ts 文件路径，' +
                    '保存后画面就会出现在 HDMI 屏幕上。';
    elWrap.appendChild(e);
  } else {
    var t = el('table');
    var head = el('tr');
    ['#', '名称', '地址', '算法', '门限', '启用', '状态', ''].forEach(function (h) {
      head.appendChild(el('th', { textContent: h }));
    });
    t.appendChild(el('thead')).appendChild(head);

    var body = el('tbody');
    cfg.channels.forEach(function (c, i) {
      body.appendChild(channelRow(c, i));
      if (open_[i]) body.appendChild(advRow(c, i));
    });
    t.appendChild(body);
    elWrap.appendChild(t);
  }

  var live = cfg.channels.filter(function (c) { return c.enabled !== false; }).length;
  elNote.textContent = '启用 ' + live + ' 路，最多 ' + MAX_CHANNELS +
                       ' 路（一路占一个显示图层）。停用的通道留在配置里，' +
                       '不占格子也不建管线。';
  document.getElementById('add').disabled = cfg.channels.length >= MAX_CHANNELS;

  var fixed = document.getElementById('layout').value === 'fixed';
  document.getElementById('rcwrap').style.display = fixed ? '' : 'none';
}

/* ---- global settings <-> cfg ---- */

function fillGlobals() {
  var L = cfg.layout || { mode: 'auto', rows: 0, cols: 0 };

  document.getElementById('layout').value =
    (L.mode === 'fixed' && L.rows && L.cols) ? 'fixed' : 'auto';
  document.getElementById('rows_').value = String(L.rows || 0);
  document.getElementById('cols_').value = String(L.cols || 0);
  document.getElementById('fill').value = String(cfg.fill === undefined ? 0.35 : cfg.fill);
  document.getElementById('boxes').checked = cfg.boxes !== false;
  document.getElementById('osdurl').value = cfg.osd_url || 'always';
  document.getElementById('osdqr').checked = cfg.osd_qr !== false;
  document.getElementById('aiw').value = String((cfg.ai && cfg.ai.width) || 640);
  document.getElementById('aih').value = String((cfg.ai && cfg.ai.height) || 360);
  document.getElementById('loop').checked = !!(cfg.file && cfg.file.loop);
  document.getElementById('rate').value =
    String((cfg.file && cfg.file.rate !== undefined) ? cfg.file.rate : 1);
}

function readGlobals() {
  var fixed = document.getElementById('layout').value === 'fixed';

  cfg.layout = {
    mode: fixed ? 'fixed' : 'auto',
    rows: fixed ? (parseInt(document.getElementById('rows_').value, 10) || 0) : 0,
    cols: fixed ? (parseInt(document.getElementById('cols_').value, 10) || 0) : 0
  };
  cfg.fill = parseFloat(document.getElementById('fill').value);
  cfg.boxes = document.getElementById('boxes').checked;
  cfg.osd_url = document.getElementById('osdurl').value;
  cfg.osd_qr = document.getElementById('osdqr').checked;
  cfg.ai = cfg.ai || {};
  cfg.ai.width = parseInt(document.getElementById('aiw').value, 10);
  cfg.ai.height = parseInt(document.getElementById('aih').value, 10);
  cfg.file = cfg.file || {};
  cfg.file.loop = document.getElementById('loop').checked;
  cfg.file.rate = parseFloat(document.getElementById('rate').value);
}

/* ---- loading, saving, polling ---- */

function load() {
  return Api.config().then(function (c) {
    cfg = c;
    cfg.channels = cfg.channels || [];
    open_ = {};
    fillGlobals();
    render();
  }).catch(function () {
    say('err', '取不到配置，盒子可能正在重启');
  });
}

function save() {
  if (busy) return;
  readGlobals();
  busy = true;
  elSave.disabled = true;
  say('ok', '正在生效，屏幕会黑一下…');

  Api.save(cfg).then(function (r) {
    if (r && r.ok) {
      say('ok', '已生效，并写进了配置文件；重启后自动加载。');
      return load();
    }
    say('err', '没有保存，配置里有这些问题：', (r && r.errors) || ['未知错误']);
  }).catch(function () {
    say('err', '保存失败，盒子没有回应');
  }).then(function () {
    busy = false;
    elSave.disabled = false;
  });
}

function poll() {
  Api.state().then(function (s) {
    last = s;

    /* Saving is still allowed: it takes effect on the running box, it just
       will not survive a reboot. Saying so beats refusing. */
    elRo.style.display = s.writable === false ? 'block' : 'none';

    var bits = [];
    if (s.cpu !== undefined) bits.push('CPU ' + s.cpu.toFixed(0) + '%');
    if (s.mem_avail_mb) bits.push('可用 ' + s.mem_avail_mb.toFixed(0) + 'M');
    if (s.cma_total_mb) bits.push('CMA ' + s.cma_free_mb.toFixed(0) + '/' +
                                  s.cma_total_mb.toFixed(0) + 'M');
    if (s.viewers !== undefined) bits.push('观众 ' + s.viewers);
    elSys.textContent = bits.join(' · ') || '—';

    /* Only the badges move; re-rendering the table under someone who is
       typing in it would take the cursor with it. */
    if (!busy && cfg) {
      var rows = elWrap.querySelectorAll('tbody > tr:not(.adv)');
      for (var i = 0; i < rows.length && i < cfg.channels.length; i++) {
        var cell = rows[i].children[6];
        cell.innerHTML = '';
        cell.appendChild(badgeFor(cfg.channels[i], i));
      }
    }
  }).catch(function () { elSys.textContent = '—'; });
}

document.getElementById('add').onclick = function () {
  if (cfg.channels.length >= MAX_CHANNELS) return;
  cfg.channels.push({ name: '', url: '', enabled: true, task: '', model: '',
                      reco: '', thresh: 0.6, nms: 0.2, classes: [] });
  render();
  quiet();
};
document.getElementById('layout').onchange = render;
document.getElementById('reload').onclick = function () { quiet(); load(); };
elSave.onclick = save;

/* The list arrives after the first render, so the rows are drawn again once
   it does - that is what greys out the presets nobody can use. */
Api.models().then(function (m) { models = m || []; render(); });
load().then(poll);
setInterval(poll, 2000);
</script>
</body>
</html>
)HTML";

#endif /* AIBOX_WEB_PAGE_CONFIG_H */
