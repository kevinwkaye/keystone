/* Konsole (0.7.0): the guitar rig's phone pages, landscape, from the "Keystone guitar rig"
   canvas. Built from what Keystone sends (konState, konCatalogue, the meter's kon part), so a
   new block appears here without a phone update. app.js hands over the screen while Konsole is
   up: KON.render, KON.click, KON.back, KON.onState, KON.onCatalogue, KON.meters. */
'use strict';

var KON = (function () {
  var A = null;              // app.js's helpers: S, send, toast, refresh
  var K = null;              // the last konState
  var CAT = null;            // block types by type
  var CATS = [];             // the catalogue in order
  var view = 'grid', sel = null, pickSec = 1, pickAfter = '', pickCat = 'Mod', valSel = null, more = false, sheet = null;
  var SECS = ['Before the split', 'Lane A', 'Lane B', 'After the blend'];
  var CATEGORIES = ['Dynamics', 'Drive', 'Amp', 'Cab', 'Mod', 'Filter', 'Pitch', 'Delay', 'Reverb', 'Weird', 'Kaleidoscope'];
  var PEDAL = null;   // a Kaleidoscope pedal's every control (0.7.4): { uid, params }
  function pedalCount() { return K.blocks.filter(function (b) { return b.type.indexOf('kal.') === 0; }).length; }
  var pendingSet = {}, setTimer = null;
  var removeArm = null, removeTimer = null;   // the block waiting for its second Remove tap

  function esc(s) { return String(s == null ? '' : s).replace(/[&<>"']/g, function (c) { return ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' })[c]; }); }
  function send(o) { o.t = 'kon'; return A.send(o); }
  function portrait() { return window.innerHeight > window.innerWidth; }
  function blockBy(uid) { if (!K) return null; for (var i = 0; i < K.blocks.length; i++) if (K.blocks[i].uid === uid) return K.blocks[i]; return null; }
  function defOf(b) { return CAT && b ? CAT[b.type] : null; }
  function sec(s) { return (K ? K.blocks : []).filter(function (b) { return b.sec === s; }); }
  function load() { if (!A) return null; var m = A.S.meter && A.S.meter.kon; return m ? Math.round(m.total) : null; }

  // ---- values ----
  function fmt(p, v) {
    if (!p) return '';
    if (p.kind === 'choice') return (p.choices || '').split('|')[Math.round(v)] || '';
    if (p.kind === 'toggle') return v > 0.5 ? 'On' : 'Off';
    var t = function (x, d) { return (Math.round(x * Math.pow(10, d)) / Math.pow(10, d)).toFixed(d); };
    switch (p.unit) {
      case '%': return t(v * 100, 0) + '%';
      case 'dB': return (v > 0.05 ? '+' : '') + t(v, Math.abs(v) < 10 ? 1 : 0);
      case 'Hz': return v >= 1000 ? t(v / 1000, 1) + 'k' : v < 10 ? t(v, 1) : t(v, 0);
      case 'ms': return t(v, 0) + 'ms';
      case 's': return t(v, v < 10 ? 1 : 0) + 's';
      case 'x': return t(v, 2) + 'x';
      default: return t(v, Math.abs(v) < 10 && v !== Math.round(v) ? 1 : 0);
    }
  }
  function toPos(p, v) { return p.log && p.min > 0 ? Math.log(v / p.min) / Math.log(p.max / p.min) : (v - p.min) / (p.max - p.min); }
  function fromPos(p, x) { x = Math.max(0, Math.min(1, x)); return p.log && p.min > 0 ? p.min * Math.pow(p.max / p.min, x) : p.min + (p.max - p.min) * x; }
  function setValue(uid, i, v, sceneOnly) {
    var b = blockBy(uid); if (b) b.v[i] = v;
    pendingSet[uid + ':' + i] = { uid: uid, i: i, v: v, sceneOnly: !!sceneOnly };
    if (!setTimer) setTimer = setTimeout(function () {
      setTimer = null;
      for (var k in pendingSet) { var q = pendingSet[k]; send({ op: 'set', uid: q.uid, i: q.i, v: q.v, sceneOnly: q.sceneOnly }); }
      pendingSet = {};
    }, 30);
  }

  // ---- pieces ----
  function header(title, backTo, chip) {
    return '<header class="k-top"><button type="button" class="back" data-kgo="' + backTo.id + '">‹ ' + esc(backTo.label) + '</button>' +
      '<span class="k-title">' + esc(title) + '</span>' + (chip || '') + '<span class="k-spacer"></span>' + loadChip() + '</header>';
  }
  function loadChip() {
    var l = load();
    var pct = l == null ? 0 : Math.max(0, Math.min(100, l));
    var col = pct > 75 ? '#F0997B' : '#45CDB0';
    return '<button type="button" class="k-load" data-kgo="split" aria-label="Pi load"><span class="label">Pi load</span>' +
      '<span class="k-loadrow"><span class="k-bar"><span id="kLoadBar" style="width:' + pct + '%;background:' + col + '"></span></span><b id="kLoad">' + (l == null ? '--' : pct + '%') + '</b></span></button>';
  }
  function tile(b, extraCls, span) {
    var d = defOf(b);
    var lane = b.sec === 1 ? 'a' : b.sec === 2 ? 'b' : '';
    var det = b.status || (d ? summary(b, d) : '');
    return '<button type="button" class="k-tile ' + (b.on ? '' : 'off ') + (lane ? 'lane-' + lane + ' ' : '') + (extraCls || '') + '" data-kblock="' + esc(b.uid) + '"' + (span ? ' style="' + span + '"' : '') + '>' +
      (lane ? '<span class="k-dot"></span>' : '') +
      '<span class="label">' + esc(d ? d.cat + (d.nam ? ' · NAM' : '') : b.type) + '</span>' +
      '<span class="flip k-name">' + esc((d ? d.name : b.type).toUpperCase()) + '</span>' +
      '<span class="k-det">' + esc(det) + '</span></button>';
  }
  function summary(b, d) {
    // the first two main controls, as words
    var out = [];
    for (var i = 0; i < d.params.length && out.length < 2; i++) if (d.params[i].main) out.push(fmt(d.params[i], b.v[i]));
    return out.join(' · ');
  }
  function addTile(s, after, span) {
    return '<button type="button" class="k-tile k-add" data-kadd="' + s + '" data-after="' + esc(after || '') + '" aria-label="Add a block to ' + SECS[s] + '"' + (span ? ' style="' + span + '"' : '') + '>+</button>';
  }

  // ---- the grid ----
  // every block keeps a readable width and the grid scrolls sideways when it's wider than the
  // phone (0.7.7), rather than squeezing every block onto one screen
  var COL = 'minmax(136px,1fr)';
  function grid() {
    var pre = sec(0), a = sec(1), b = sec(2), post = sec(3);
    var laneCols = Math.max(a.length, b.length) + 1;
    var cols = ['22px'];
    pre.forEach(function () { cols.push(COL); });
    cols.push('32px');
    cols.push('14px');
    for (var i = 0; i < laneCols; i++) cols.push(COL);
    cols.push('14px');
    post.forEach(function () { cols.push(COL); });
    cols.push('32px');
    var h = '<div class="k-gridwrap" id="kGridWrap"><div class="k-grid" style="grid-template-columns:' + cols.join(' ') + '">';
    h += '<span class="k-lane a" style="grid-row:1;grid-column:1">A</span><span class="k-lane b" style="grid-row:2;grid-column:1">B</span>';
    var c = 2;
    pre.forEach(function (x) { h += tile(x, '', 'grid-row:1/3;grid-column:' + c); c++; });
    h += addTile(0, pre.length ? pre[pre.length - 1].uid : '', 'grid-row:1/3;grid-column:' + c + ';width:32px'); c++;
    h += '<button type="button" class="k-join" data-kgo="split" style="grid-row:1/3;grid-column:' + c + '" aria-label="Split"><span class="k-arm a"></span><span class="k-ring"></span><span class="k-arm b"></span></button>'; c++;
    var start = c;
    a.forEach(function (x, i) { h += tile(x, '', 'grid-row:1;grid-column:' + (start + i)); });
    h += addTile(1, a.length ? a[a.length - 1].uid : '', 'grid-row:1;grid-column:' + (start + a.length));
    b.forEach(function (x, i) { h += tile(x, '', 'grid-row:2;grid-column:' + (start + i)); });
    h += addTile(2, b.length ? b[b.length - 1].uid : '', 'grid-row:2;grid-column:' + (start + b.length));
    c = start + laneCols;
    h += '<button type="button" class="k-join" data-kgo="split" style="grid-row:1/3;grid-column:' + c + '" aria-label="Blend"><span class="k-arm a"></span><span class="k-ring full"></span><span class="k-arm b"></span></button>'; c++;
    post.forEach(function (x) { h += tile(x, '', 'grid-row:1/3;grid-column:' + c); c++; });
    h += addTile(3, post.length ? post[post.length - 1].uid : '', 'grid-row:1/3;grid-column:' + c + ';width:32px');
    return h + '</div></div>';
  }
  function blendNow() {
    var v = K.sceneBlend != null ? K.sceneBlend : K.blend;
    return Math.round(v * 100);
  }
  function gridScreen() {
    var scenes = K.scenes.map(function (n, i) { return '<button type="button" class="pill k-pill ' + (i === K.scene ? 'on' : '') + '" data-kscene="' + i + '">' + esc(n) + '</button>'; }).join('');
    var bl = blendNow();
    var lim = K.limits;
    return '<section class="k-screen">' + header('Konsole', { id: 'leave', label: 'Keystone' },
        '<button type="button" class="flip k-preset" data-kgo="presets">' + esc((K.name || 'Preset').toUpperCase()) + (K.edited ? ' •' : '') + '</button><div class="k-pills">' + scenes + '</div>') +
      grid() +
      '<footer class="k-foot"><button type="button" class="k-blend" data-kgo="split"><span class="label">Blend</span><span class="flip a">A ' + bl + '</span><span class="flip b">B ' + (100 - bl) + '</span></button>' +
      '<span class="small k-hint">Tap a block to open it. The + tiles add one. The split and blend dots open Split and blend.</span>' +
      '<button type="button" class="k-mini" data-kgo="play">Play</button>' +
      '<span class="k-lim"><b>' + lim.blocks + ' of ' + lim.maxBlocks + ' blocks</b><span class="small">NAM ' + lim.nam + ' of ' + lim.maxNam + '</span></span></footer></section>';
  }

  // ---- the picker ----
  function pickerScreen() {
    var cats = CATEGORIES.filter(function (c) { return c !== 'Kaleidoscope' || CATS.some(function (d) { return d.cat === c; }); }).map(function (c) {
      var full = c === 'Amp' && K.limits.nam >= K.limits.maxNam;
      return '<button type="button" class="k-cat ' + (c === pickCat ? 'on ' : '') + (full ? 'full' : '') + '" data-kcat="' + c + '">' + c + '</button>';
    }).join('');
    var room = K.limits.budget - K.limits.planned;
    var cards = CATS.filter(function (d) { return d.cat === pickCat; }).map(function (d) {
      var kal = d.type.indexOf('kal.') === 0;
      var tooMuch = d.cost > room || K.limits.blocks >= K.limits.maxBlocks || (d.nam && K.limits.nam >= K.limits.maxNam) ||
        (kal && (pedalCount() >= 2 || K.blocks.some(function (b) { return b.type === d.type; })));
      return '<button type="button" class="k-card' + (tooMuch ? ' off' : '') + '" data-kpick="' + d.type + '"' + (tooMuch ? ' aria-disabled="true"' : '') + '>' +
        '<span class="k-cardname">' + esc(d.name.toUpperCase()) + '</span><span class="small">' + esc(d.blurb) + '</span><span class="small k-from">' + esc(d.from) + '</span>' +
        '<span class="k-cost' + (tooMuch ? ' over' : '') + '">+' + Math.max(1, Math.round(d.cost)) + '%' + (d.heavy ? ' · heavy' : '') + '</span></button>';
    }).join('');
    return '<section class="k-screen">' + header('Add a block', { id: 'grid', label: 'Grid' }, '<span class="k-chip ' + (pickSec === 2 ? 'b' : 'a') + '">' + esc(SECS[pickSec].toUpperCase()) + '</span>') +
      '<div class="k-pick"><div class="k-cats">' + cats + (K.limits.nam >= K.limits.maxNam ? '<span class="small">Amp: the NAM spots are full. The Simple amp still fits.</span>' : '') + '</div>' +
      '<div class="k-cards">' + cards + '</div></div>' +
      '<span class="small">' + (pickCat === 'Kaleidoscope' ? 'Two Kaleidoscope pedals per preset (' + pedalCount() + ' in now). Each one\'s figure is a first guess until it has run on the Pi, then it\'s the real one.' :
        'The figure on each block is what it adds to the Pi\'s load. Konsole keeps a third of the Pi spare.') + '</span></section>';
  }

  // ---- a block ----
  function paramTile(b, d, i) {
    var p = d.params[i], v = b.v[i];
    var own = b.sceneOwn && b.sceneOwn[i];
    var moving = b.mv && b.mv[i];
    var pedal = K.expr && K.expr.to === 'block' && K.expr.uid === b.uid && K.expr.i === i;
    if (p.kind === 'flip')
      return '<button type="button" class="k-fb' + (valSel && valSel.uid === b.uid && valSel.i === i ? ' sel' : '') + '" data-kval="' + i + '">' +
        '<span class="flip' + (own ? ' own' : '') + '">' + esc(fmt(p, v)) + '</span><span class="k-fl">' + esc(p.label) + (moving ? ' ~' : '') + (pedal ? ' ⇅' : '') + '</span></button>';
    if (p.kind === 'toggle')
      return '<label class="k-sw">' + esc(p.label) + '<input type="checkbox" data-ktog="' + i + '"' + (v > 0.5 ? ' checked' : '') + '></label>';
    var opts = (p.choices || '').split('|');
    return '<div class="k-segrow"><span class="label">' + esc(p.label) + (own ? ' · this scene' : '') + '</span><div class="seg k-seg" style="grid-template-columns:repeat(' + opts.length + ',minmax(0,1fr))">' +
      opts.map(function (o, k) { return '<button type="button" class="' + (Math.round(v) === k ? 'on' : '') + '" data-kchoice="' + i + '" data-v="' + k + '">' + esc(o) + '</button>'; }).join('') + '</div></div>';
  }
  function blockScreen() {
    var b = blockBy(sel), d = defOf(b);
    if (!b || !d) { view = 'grid'; return gridScreen(); }
    var main = [], rest = [];
    d.params.forEach(function (p, i) { (p.main ? main : rest).push(i); });
    var flips = function (list) { return list.filter(function (i) { return d.params[i].kind === 'flip'; }); };
    var others = function (list) { return list.filter(function (i) { return d.params[i].kind !== 'flip'; }); };
    var mf = flips(main), mo = others(main);
    var h = '<section class="k-screen">' + header(d.name, { id: 'grid', label: 'Grid' },
      '<span class="k-chip ' + (b.sec === 2 ? 'b' : 'a') + '">' + esc(SECS[b.sec].toUpperCase() + ' · ' + d.cat.toUpperCase()) + '</span>' +
      '<button type="button" class="k-on ' + (b.on ? 'on' : '') + '" data-kact="onoff">' + (b.on ? 'ON' : 'OFF') + '</button>' +
      '<button type="button" class="k-mini danger' + (removeArm === b.uid ? ' armed' : '') + '" data-kact="remove">' +
        (removeArm === b.uid ? 'Tap again to ' + (d.cat === 'Kaleidoscope' ? 'unload' : 'remove') : d.cat === 'Kaleidoscope' ? 'Unload pedal' : 'Remove') + '</button>');
    h += '<div class="k-blockbody"><div class="k-col">';
    if (d.cat === 'Kaleidoscope') {
      h += '<div class="card k-card2"><span class="label">Kaleidoscope pedal · ' + esc(d.from) + '</span>' +
        '<span class="small">' + (b.status ? esc(b.status) : 'Its main controls are here, and scenes, movement and the pedal work on them. Everything else it has is under All controls, kept with the pedal.') + '</span>' +
        '<button type="button" class="k-mini" data-kact="pedalAll">All controls</button></div>';
    }
    if (d.presets && d.presets.length) {
      h += '<div class="card k-card2"><span class="label">Starting points</span><div class="k-caps">' +
        d.presets.map(function (n, k) { return '<button type="button" class="k-capbtn' + (b.bp === n ? ' on' : '') + '" data-kbp="' + k + '">' + esc(n) + '</button>'; }).join('') +
        '</div>' + (b.bp ? '' : '<span class="small">Your own settings. Pick one to start again from it.</span>') + '</div>';
    }
    if (d.nam) {
      var caps = K.captures || [];
      h += '<div class="card k-card2"><span class="label">Capture</span><span class="flip k-capname">' + esc((b.status || 'No capture').toUpperCase()) + '</span>' +
        '<span class="small">' + (b.withCab ? 'Includes its own cab, so the cab after it is off.' : 'Hit at the level it was captured at, loudness matched.') + '</span>' +
        '<div class="k-caps">' + (caps.length ? caps.map(function (f) { return '<button type="button" class="k-capbtn' + (b.cap === f ? ' on' : '') + '" data-kcap="' + esc(f) + '">' + esc(f.replace(/\.nam$/, '')) + '</button>'; }).join('') :
          '<span class="small">No captures yet. Send .nam files from Rig, Files.</span>') + '</div></div>';
    }
    mo.forEach(function (i) { h += '<div class="card k-card2">' + paramTile(b, d, i) + '</div>'; });
    h += '<div class="card k-card2"><span class="label">Footswitch in Stomp mode</span><div class="seg k-seg" style="grid-template-columns:repeat(5,minmax(0,1fr))">' +
      ['None', 'A', 'B', 'C', 'D'].map(function (l, k) {
        var mine = k === 0 ? K.stomp.indexOf(b.uid) < 0 : K.stomp[k - 1] === b.uid;
        return '<button type="button" class="' + (mine ? 'on' : '') + '" data-kstomp="' + (k - 1) + '">' + l + '</button>';
      }).join('') + '</div></div>';
    h += '</div><div class="k-col wide"><div class="card k-card2"><span class="label">' + (d.tail ? 'Sound' : 'Tone') + '</span><div class="k-fbs" style="grid-template-columns:repeat(' + Math.max(3, Math.min(6, mf.length)) + ',minmax(0,1fr))">' +
      mf.map(function (i) { return paramTile(b, d, i); }).join('') + '</div></div>';
    if (rest.length) {
      h += '<button type="button" class="k-more" data-kact="more">' + (more ? 'Less' : 'More (' + rest.length + ')') + '</button>';
      if (more) {
        var rf = flips(rest), ro = others(rest);
        if (rf.length) h += '<div class="card k-card2"><div class="k-fbs" style="grid-template-columns:repeat(' + Math.max(3, Math.min(6, rf.length)) + ',minmax(0,1fr))">' + rf.map(function (i) { return paramTile(b, d, i); }).join('') + '</div></div>';
        ro.forEach(function (i) { h += '<div class="card k-card2">' + paramTile(b, d, i) + '</div>'; });
      }
    }
    if (valSel && valSel.uid === b.uid) h += valueEditor(b, d, valSel.i);
    h += '<div class="k-actions"><span class="label">Move to</span>' + [0, 1, 2, 3].map(function (s) { return '<button type="button" class="k-mini' + (b.sec === s ? ' on' : '') + '" data-kmovesec="' + s + '">' + ['Before', 'Lane A', 'Lane B', 'After'][s] + '</button>'; }).join('') +
      '<button type="button" class="k-mini" data-kact="left">◀</button><button type="button" class="k-mini" data-kact="right">▶</button></div>';
    h += '<span class="small">' + esc(d.from) + '. Tap a number to change it.</span>';
    return h + '</div></div></section>';
  }
  function valueEditor(b, d, i) {
    var p = d.params[i], v = b.v[i];
    var own = b.sceneOwn && b.sceneOwn[i];
    var pedal = K.expr && K.expr.to === 'block' && K.expr.uid === b.uid && K.expr.i === i;
    var mv = b.mv && b.mv[i];
    return '<div class="card k-card2 k-editor"><div class="k-edrow"><span class="label">' + esc(p.label) + '</span><b class="k-edval" id="kEdVal">' + esc(fmt(p, v)) + '</b></div>' +
      '<input type="range" min="0" max="1000" value="' + Math.round(toPos(p, v) * 1000) + '" data-krange="' + i + '" aria-label="' + esc(p.label) + '">' +
      '<div class="k-edrow"><label class="k-sw small">This scene only<input type="checkbox" data-kown="' + i + '"' + (own ? ' checked' : '') + '></label>' +
      '<button type="button" class="k-mini' + (pedal ? ' on' : '') + '" data-kpedal="' + i + '">' + (pedal ? 'Pedal works this' : 'Give it to the pedal') + '</button>' +
      '<button type="button" class="k-mini' + (mv ? ' on' : '') + '" data-kmotion="' + i + '">' + (mv ? ['', 'Ramp', 'Wave', 'Your playing'][mv.k] : 'Movement') + '</button>' +
      '<button type="button" class="k-mini" data-kact="valDone">Done</button></div></div>';
  }
  function motionSheet() {
    var b = blockBy(sel), d = defOf(b);
    if (!b || !d || sheet == null) return '';
    var i = sheet.i, p = d.params[i], m = sheet.m;
    var kinds = ['Off', 'Ramp', 'Wave', 'Your playing'];
    var h = '<div class="k-sheet"><div class="card k-card2"><div class="k-edrow"><span class="label">Movement on ' + esc(d.name + ' · ' + p.label) + '</span><button type="button" class="k-mini" data-kact="motionDone">Done</button></div>' +
      '<div class="seg k-seg" style="grid-template-columns:repeat(4,minmax(0,1fr))">' + kinds.map(function (k, n) { return '<button type="button" class="' + (m.k === n ? 'on' : '') + '" data-kmk="' + n + '">' + k + '</button>'; }).join('') + '</div>';
    if (m.k > 0) {
      h += '<div class="k-edrow"><span class="small">' + (m.k === 3 ? 'Soft' : m.k === 2 ? 'Low' : 'From') + ' ' + esc(fmt(p, m.a)) + '</span><input type="range" min="0" max="1000" value="' + Math.round(toPos(p, m.a) * 1000) + '" data-kmr="a"></div>' +
        '<div class="k-edrow"><span class="small">' + (m.k === 3 ? 'Dug in' : m.k === 2 ? 'High' : 'To') + ' ' + esc(fmt(p, m.b)) + '</span><input type="range" min="0" max="1000" value="' + Math.round(toPos(p, m.b) * 1000) + '" data-kmr="b"></div>';
      if (m.k !== 3) h += '<div class="seg k-seg" style="grid-template-columns:repeat(5,minmax(0,1fr))">' + [1, 2, 4, 8, 16].map(function (bars) { return '<button type="button" class="' + (m.bars === bars ? 'on' : '') + '" data-kmbars="' + bars + '">' + bars + (bars === 1 ? ' bar' : ' bars') + '</button>'; }).join('') + '</div>';
      var shapes = m.k === 1 ? ['Straight', 'Swell', 'Late rush'] : m.k === 2 ? ['Sine', 'Triangle', 'Square', 'Lamp', 'Saw'] : null;
      if (shapes) h += '<div class="seg k-seg" style="grid-template-columns:repeat(' + shapes.length + ',minmax(0,1fr))">' + shapes.map(function (s, n) { return '<button type="button" class="' + (m.shape === n ? 'on' : '') + '" data-kmshape="' + n + '">' + s + '</button>'; }).join('') + '</div>';
      var modes = m.k === 1 ? ['Once a scene', 'Loop', 'There and back'] : m.k === 3 ? ['Every note', 'Smoothly', 'Slowly'] : null;
      if (modes) h += '<div class="seg k-seg" style="grid-template-columns:repeat(3,minmax(0,1fr))">' + modes.map(function (s, n) { return '<button type="button" class="' + (m.mode === n ? 'on' : '') + '" data-kmmode="' + n + '">' + s + '</button>'; }).join('') + '</div>';
    }
    return h + '</div></div>';
  }

  // ---- split and blend ----
  function splitScreen() {
    var sp = K.split || { mode: 0, hz: 250, flip: false };
    var bl = blendNow();
    var hz = sp.hz || 250;
    var costs = (A.S.meter && A.S.meter.kon && A.S.meter.kon.costs) || {};
    var rows = K.blocks.map(function (b) { var c = costs[b.uid]; return { b: b, pct: c ? c.pct : 0 }; }).sort(function (x, y) { return y.pct - x.pct; });
    var max = Math.max(10, rows.length ? rows[0].pct : 10);
    var exprBlend = !K.expr || K.expr.to === 'blend';
    var exprWhat = exprBlend ? 'the blend' : (function () { var eb = blockBy(K.expr.uid), ed = defOf(eb); return ed ? ed.name + ' ' + ed.params[K.expr.i].label : 'a control'; })();
    return '<section class="k-screen">' + header('Split and blend', { id: 'grid', label: 'Grid' }) +
      '<div class="k-blockbody"><div class="card k-card2" style="width:270px"><span class="label">Lane B takes</span>' +
      '<div class="seg k-seg b" style="grid-template-columns:repeat(3,minmax(0,1fr))">' + ['Everything', 'Lows', 'Highs'].map(function (n, k) { return '<button type="button" class="' + (sp.mode === k ? 'on' : '') + '" data-ksplit="' + k + '">' + n + '</button>'; }).join('') + '</div>' +
      '<div class="k-edrow' + (sp.mode ? '' : ' dim') + '"><span class="flip k-hz">' + Math.round(hz) + ' Hz</span><input type="range" min="0" max="1000" value="' + Math.round(Math.log(hz / 80) / Math.log(2000 / 80) * 1000) + '" data-khz="1" aria-label="Crossover"' + (sp.mode ? '' : ' disabled') + '></div>' +
      '<span class="small">Lows sends just the low end to Lane B and the rest to Lane A, so the bottom stays tight under a big fuzz.</span>' +
      '<label class="k-sw">Flip Lane B\'s polarity<input type="checkbox" data-kflip="1"' + (sp.flip ? ' checked' : '') + '></label></div>' +
      '<div class="card k-card2" style="width:230px"><span class="label">Blend</span><div class="k-fbs" style="grid-template-columns:repeat(2,minmax(0,1fr))">' +
      '<span class="k-fb"><span class="flip a">' + bl + '</span><span class="k-fl">Lane A</span></span><span class="k-fb"><span class="flip b">' + (100 - bl) + '</span><span class="k-fl">Lane B</span></span></div>' +
      '<input type="range" min="0" max="100" value="' + bl + '" data-kblend="1" aria-label="Blend">' +
      '<label class="k-sw">Expression pedal works the blend<input type="checkbox" data-kexprblend="1"' + (exprBlend ? ' checked' : '') + '></label>' +
      '<span class="small">The pedal works ' + esc(exprWhat) + '. Heel: all Lane B. Toe: all Lane A.</span></div>' +
      '<div class="card k-card2 k-col wide"><span class="label">What\'s using the Pi</span>' +
      rows.map(function (r) { var d = defOf(r.b); var col = r.b.sec === 1 ? '#F2A33A' : r.b.sec === 2 ? '#45CDB0' : '#A3ACBC';
        return '<div class="k-cost-row"><span>' + esc(d ? d.name : r.b.type) + '</span><span class="k-bar"><span style="width:' + Math.round(r.pct / max * 100) + '%;background:' + col + '"></span></span><span>' + (r.b.on ? Math.round(r.pct) + '%' : 'off') + '</span></div>'; }).join('') +
      '<span class="small">Konsole has the Pi to itself: Keystone\'s effects and the projector stay off while it\'s loaded. Blocks switched off cost nothing.</span></div></div></section>';
  }

  // ---- play ----
  function modeSeg() {
    return '<div class="seg k-seg" style="width:240px;grid-template-columns:repeat(3,minmax(0,1fr))">' +
      ['Scenes', 'Stomp', 'Loop'].map(function (n, i) { return '<button type="button" class="' + (K.mode === i ? 'on' : '') + '" data-kmode="' + i + '">' + n + '</button>'; }).join('') + '</div>';
  }
  // Loop mode (0.7.3): Kuddle's looper inside Konsole. The card and tiles update from the meters
  var LOOP_WORDS = ['NO LOOP', 'RECORDING', 'PLAYING', 'OVERDUB', 'STOPPED'];
  var LOOP_COLS = ['#232A36', '#7A2626', '#0E5C4E', '#6B4A12', '#232A36'];
  function loopMeter() { var m = A.S.meter && A.S.meter.kon; return (m && m.loop) || { st: 0, s: 0, p: 0, layers: 0, d: false }; }
  function loopSet() { return K.loop || {}; }
  function loopTiles(lm) {
    var ls = loopSet();
    var dWords = ['HALF', 'REVERSE', 'TAPE STOP'];
    var bars = ['1 bar', '2 bars', '4 bars'];
    var st = lm.st;
    var t = [
      { job: st === 0 ? 'REC' : 'DUB', cmd: 'rec', sub: st === 0 ? 'Record. Hold: undo.' : 'Overdub. Hold: undo the last layer.', lit: st === 1 || st === 3, col: st === 1 ? '#7A2626' : '#6B4A12' },
      { job: st === 2 || st === 3 ? 'STOP' : 'PLAY', cmd: 'play', sub: 'Play or stop the loop.', lit: st === 2 || st === 3, col: '#0E5C4E' },
      { job: 'CATCH', cmd: 'catch', sub: 'Keep the last ' + bars[ls.catch == null ? 1 : ls.catch] + ' you played.', lit: false, col: '#232A36' },
      { job: dWords[ls.d || 0], cmd: 'd', sub: 'Hold: clear the loop.', lit: !!lm.d, col: '#6B4A12' }
    ];
    return t.map(function (x, i) {
      return '<button type="button" class="k-sc' + (x.lit ? ' lit loop' : '') + '" data-kloop="' + x.cmd + '" id="kLoopT' + i + '"><span class="k-k">' + 'ABCD'[i] + '</span>' +
        '<span class="flip" style="height:50px;font-size:21px' + (x.lit ? ';background:' + x.col : '') + '">' + x.job + '</span><span class="small" style="line-height:1.3">' + esc(x.sub) + '</span></button>';
    }).join('');
  }
  function loopPlay() {
    var lm = loopMeter(), ls = loopSet();
    return '<section class="k-screen">' + header('Konsole', { id: 'grid', label: 'Grid' },
        '<button type="button" class="flip k-preset" data-kgo="presets">' + esc((K.name || 'Preset').toUpperCase()) + (K.edited ? ' •' : '') + '</button>' + modeSeg() +
        '<button type="button" class="k-mini" data-kgo="loop" aria-label="Looper settings">Looper</button>') +
      '<div class="card k-loopcard"><span class="flip k-loopst" id="kLoopSt" style="background:' + LOOP_COLS[lm.st] + '">' + LOOP_WORDS[lm.st] + '</span>' +
      '<div class="k-loopmid"><span class="k-looplen" id="kLoopLen">' + loopLenText(lm) + '</span><div class="k-loopbar"><div id="kLoopBar" style="width:' + Math.round(100 * (lm.st >= 2 ? lm.p : 0)) + '%"></div></div></div>' +
      '<span class="k-chip">Records: ' + (ls.records === 1 ? 'before the Post blocks' : 'what you hear') + '</span><span class="k-chip">Wear ' + Math.round(100 * (ls.wear == null ? 0.3 : ls.wear)) + '%</span></div>' +
      '<div class="k-scs" id="kLoopTiles">' + loopTiles(lm) + '</div>' +
      '<span class="small k-hint">Tap C+D steps Scenes › Stomp › Loop. The loop keeps playing in Scenes and Stomp, so build it here and play over it there. Hold A+B changes rig.</span></section>';
  }
  function loopLenText(lm) {
    if (!lm.st) return 'Tap A to record, or C to catch what you just played';
    return (Math.round(lm.s * 10) / 10) + ' s · ' + Math.round(lm.s * K.bpm / 240 * 10) / 10 + ' bars at ' + Math.round(K.bpm) + ' · ' + lm.layers + (lm.layers === 1 ? ' layer' : ' layers');
  }
  // the looper's settings page
  function loopScreen() {
    var ls = loopSet();
    function seg(k, names, def) {
      var cur = ls[k] == null ? def : ls[k];
      return '<div class="seg k-seg" style="grid-template-columns:repeat(' + names.length + ',minmax(0,1fr))">' + names.map(function (n, i) { return '<button type="button" class="' + (cur === i ? 'on' : '') + '" data-kloopset="' + k + '" data-v="' + i + '">' + n + '</button>'; }).join('') + '</div>';
    }
    function tile(k, label, def, mul, unit) {
      var v = ls[k] == null ? def : ls[k];
      return '<div class="k-tile"><span class="label">' + label + '</span><div class="k-edrow"><button type="button" class="k-mini" data-kloopstep="' + k + '" data-v="-1" aria-label="' + label + ' down">−</button>' +
        '<span class="flip k-bpm">' + Math.round(v * mul) + (unit || '') + '</span><button type="button" class="k-mini" data-kloopstep="' + k + '" data-v="1" aria-label="' + label + ' up">+</button></div></div>';
    }
    function tog(k, label, def) {
      var on = ls[k] == null ? def : !!ls[k];
      return '<button type="button" class="k-tog' + (on ? ' on' : '') + '" data-kloopset="' + k + '" data-v="' + (on ? 'false' : 'true') + '">' + esc(label) + '<span class="k-tsw"></span></button>';
    }
    return '<section class="k-screen">' + header('Looper', { id: 'play', label: 'Loop' },
        '<button type="button" class="k-mini" data-kloop="undo">Undo</button><button type="button" class="k-mini danger" data-kloop="clear">Clear</button>') +
      '<div class="k-blockbody"><div class="k-col wide">' +
      '<span class="label">It records</span>' + seg('records', ['What you hear', 'Before the Post blocks'], 0) +
      '<span class="small">Before the Post blocks, the loop plays back through them, so changing scene re-shapes its delays and reverbs.</span>' +
      '<span class="label">Catch keeps the last</span>' + seg('catch', ['1 bar', '2 bars', '4 bars'], 1) +
      '<span class="label">D does</span>' + seg('d', ['Half speed', 'Reverse', 'Tape stop'], 0) +
      '<span class="label">Speed</span>' + seg('speed', ['½', '1', '2', 'Free'], 1) +
      '</div><div class="k-col">' +
      '<div class="k-tiles4">' + tile('wear', 'Wear', 0.3, 100, '') + tile('dropper', 'Dropper', 0, 100, '') + tile('scramble', 'Scramble', 0, 100, '') + tile('level', 'Level', 0, 1, '') + '</div>' +
      tog('additive', 'Additive: overdubs record what you hear', false) + tog('melt', 'The expression pedal melts the loop', true) + tog('save', 'Save the loop with the preset', true) +
      '</div></div></section>';
  }

  // a Kaleidoscope pedal's every control (0.7.4)
  function pedalScreen() {
    var b = PEDAL && blockBy(PEDAL.uid), d = defOf(b);
    if (!b || !d) { view = 'grid'; return gridScreen(); }
    var rows = !PEDAL.params ? '<p class="small">Asking the pedal</p>' : PEDAL.params.map(function (p) {
      var ctl;
      if (p.kind === 'toggle') ctl = '<button type="button" class="k-tog' + (p.v > 0.5 ? ' on' : '') + '" data-kpp="' + p.i + '" data-v="' + (p.v > 0.5 ? 0 : 1) + '">' + esc(p.text || '') + '<span class="k-tsw"></span></button>';
      else if (p.kind === 'choice') {
        var n = (p.choices || []).length, k = Math.round(p.v * (n - 1));
        ctl = '<div class="k-edrow"><button type="button" class="k-mini" data-kpp="' + p.i + '" data-v="' + (n > 1 ? Math.max(0, k - 1) / (n - 1) : 0) + '" aria-label="' + esc(p.name) + ' back">‹</button><span class="flip k-ppv">' + esc(p.text || '') +
          '</span><button type="button" class="k-mini" data-kpp="' + p.i + '" data-v="' + (n > 1 ? Math.min(n - 1, k + 1) / (n - 1) : 0) + '" aria-label="' + esc(p.name) + ' on">›</button></div>';
      } else ctl = '<div class="k-edrow"><button type="button" class="k-mini" data-kpp="' + p.i + '" data-v="' + Math.max(0, p.v - 0.05) + '" aria-label="' + esc(p.name) + ' down">−</button><span class="flip k-ppv">' + esc(p.text || '') +
          '</span><button type="button" class="k-mini" data-kpp="' + p.i + '" data-v="' + Math.min(1, p.v + 0.05) + '" aria-label="' + esc(p.name) + ' up">+</button></div>';
      return '<div class="k-pprow"><span class="k-ppname">' + esc(p.name) + '</span>' + ctl + '</div>';
    }).join('');
    return '<section class="k-screen">' + header(d.name + ': all controls', { id: 'block', label: d.name }) +
      '<div class="k-pplist">' + rows + '</div>' +
      '<span class="small">These stay with the pedal in Konsole, apart from Kaleidoscope\'s own settings for it. The main controls on its block page belong to the preset and its scenes.</span></section>';
  }

  function playScreen() {
    if (K.mode === 2) return loopPlay();
    var stomp = K.mode === 1;
    var tiles = [0, 1, 2, 3].map(function (i) {
      var name, lit, sub;
      if (!stomp) { name = K.scenes[i]; lit = i === K.scene; sub = lit ? 'Now' : ''; }
      else { var b = blockBy(K.stomp[i]); var d = defOf(b); name = d ? d.name : '-'; lit = b && b.on; sub = b ? (b.on ? 'On' : 'Off') : 'Nothing set'; }
      return '<button type="button" class="k-sc' + (lit ? ' lit' : '') + (stomp ? ' stomp' : '') + '" data-ksw="' + i + '"><span class="k-k">' + 'ABCD'[i] + (sub ? ' · ' + sub.toUpperCase() : '') + '</span>' +
        '<span class="flip">' + esc((name || '-').toUpperCase()) + '</span></button>';
    }).join('');
    var glides = [0, 1, 4, 8];
    return '<section class="k-screen">' + header('Konsole', { id: 'grid', label: 'Grid' },
        '<button type="button" class="flip k-preset" data-kgo="presets">' + esc((K.name || 'Preset').toUpperCase()) + (K.edited ? ' •' : '') + '</button>' +
        modeSeg()) +
      '<div class="k-scs">' + tiles + '</div>' +
      '<div class="k-playrow"><div class="k-glide"><span class="label">' + (stomp ? 'Tempo' : 'Glide into a scene over') + '</span>' +
      (stomp ? '<div class="k-edrow"><span class="flip k-bpm">' + Math.round(K.bpm) + '</span><button type="button" class="k-mini" data-kact="tap">Tap</button><button type="button" class="k-mini" data-kact="bpmDown">−</button><button type="button" class="k-mini" data-kact="bpmUp">+</button></div>' :
        '<div class="seg k-seg" style="grid-template-columns:repeat(4,minmax(0,1fr))">' + glides.map(function (g) { return '<button type="button" class="' + (Math.round(K.glide) === g ? 'on' : '') + '" data-kglide="' + g + '">' + (g === 0 ? 'Instant' : g + (g === 1 ? ' bar' : ' bars')) + '</button>'; }).join('') + '</div>') +
      '</div><span class="small k-hint">A to D pick a scene; tap the one you\'re on to go back to the saved preset. Hold D: Hold. Hold A or B: presets. Hold A and B to change rig.</span>' +
      '<button type="button" class="k-mini' + (K.edited ? ' on' : '') + '" data-kact="save">Save</button></div>' +
      (K.holding ? '<div class="k-holdbar">HOLD</div>' : '') + '</section>';
  }

  // ---- presets ----
  function presetsScreen() {
    var list = K.presets.map(function (n, i) { return '<button type="button" class="k-prow' + (i === K.preset ? ' on' : '') + '" data-kpreset="' + i + '"><span class="flip">' + (i + 1) + '</span><span>' + esc(n) + '</span></button>'; }).join('');
    return '<section class="k-screen">' + header('Presets', { id: 'grid', label: 'Grid' }) +
      '<div class="k-blockbody"><div class="k-col wide k-plist">' + list + '</div><div class="k-col"><div class="card k-card2"><span class="label">This preset</span>' +
      '<input type="text" class="k-text" id="kName" value="' + esc(K.name) + '" maxlength="32" aria-label="Preset name"><button type="button" class="k-mini" data-kact="rename">Rename</button>' +
      '<button type="button" class="k-mini' + (K.edited ? ' on' : '') + '" data-kact="save">Save</button><button type="button" class="k-mini" data-kact="copy">Save a copy</button>' +
      '<button type="button" class="k-mini" data-kact="newPreset">New rig</button><button type="button" class="k-mini danger" data-kact="deletePreset">Delete</button></div>' +
      '<div class="card k-card2"><span class="label">Scene names</span>' + K.scenes.map(function (n, i) { return '<input type="text" class="k-text" data-kscenename="' + i + '" value="' + esc(n) + '" maxlength="24" aria-label="Scene ' + 'ABCD'[i] + ' name">'; }).join('') + '</div></div></div></section>';
  }

  function rotateScreen() {
    return '<section class="screen k-rotate"><div class="top"><button type="button" class="back" data-kgo="leave">‹ Keystone</button><span class="title">KONSOLE</span><span style="width:48px"></span></div>' +
      '<svg width="200" height="200" viewBox="0 0 200 200" role="img" aria-label="A phone turning onto its side" style="margin:80px auto 0;display:block">' +
      '<rect x="74" y="40" width="52" height="96" rx="8" fill="none" stroke="#3A4352" stroke-width="3" stroke-dasharray="6 6"/>' +
      '<rect x="52" y="96" width="96" height="52" rx="8" fill="#1A2029" stroke="#EEF0F4" stroke-width="3"/>' +
      '<rect x="62" y="108" width="34" height="12" rx="2" fill="#F2A33A"/><rect x="102" y="108" width="34" height="12" rx="2" fill="#F2A33A"/>' +
      '<rect x="62" y="124" width="34" height="12" rx="2" fill="#45CDB0"/><rect x="102" y="124" width="34" height="12" rx="2" fill="#45CDB0"/>' +
      '<path d="M146 58 A 58 58 0 0 1 168 104" fill="none" stroke="#EEF0F4" stroke-width="3" stroke-linecap="round"/>' +
      '<path d="M160 100 L168 108 L174 96" fill="none" stroke="#EEF0F4" stroke-width="3" stroke-linecap="round" stroke-linejoin="round"/></svg>' +
      '<div style="text-align:center"><span class="flip" style="height:64px;padding:0 18px;font-size:24px;letter-spacing:.06em">PLEASE ROTATE PHONE</span></div>' +
      '<p class="small" style="text-align:center;font-size:17px;line-height:1.4">Konsole works on its side, so both lanes fit across the screen. Turn your phone and it opens straight away.</p>' +
      '<p class="small" style="text-align:center;margin-top:auto">Your footswitches still work while you turn it. The rig keeps playing.</p></section>';
  }

  // ---- entry points ----
  function render(api) {
    A = api;
    if (!K) { send({ op: 'state' }); return '<section class="screen"><p class="small">Konsole is waking up</p></section>'; }
    if (!CAT) { send({ op: 'catalogue' }); return '<section class="screen"><p class="small">Getting Konsole\'s blocks</p></section>'; }
    if (portrait()) return rotateScreen();
    var h;
    switch (view) {
      case 'picker': h = pickerScreen(); break;
      case 'block': h = blockScreen(); break;
      case 'split': h = splitScreen(); break;
      case 'play': h = playScreen(); break;
      case 'loop': h = loopScreen(); break;
      case 'pedal': h = pedalScreen(); break;
      case 'presets': h = presetsScreen(); break;
      default: h = gridScreen();
    }
    if (sheet) h += motionSheet();
    return h;
  }

  function onState(m) {
    K = m;
    if (sel && !blockBy(sel)) { sel = null; if (view === 'block') view = 'grid'; }
  }
  function onPedal(m) { if (PEDAL && m.uid === PEDAL.uid) { PEDAL.params = m.params || []; if (view === 'pedal') A.refresh(); } }
  function onCatalogue(m) {
    CAT = {}; CATS = m.blocks || [];
    CATS.forEach(function (d) { CAT[d.type] = d; });
  }
  function meters() {
    if (!A) return;   // before Konsole has drawn once (0.7.6)
    var l = load();
    var el = document.getElementById('kLoad'), bar = document.getElementById('kLoadBar');
    if (el) el.textContent = l == null ? '--' : Math.max(0, Math.min(100, l)) + '%';
    if (bar) { var p = l == null ? 0 : Math.max(0, Math.min(100, l)); bar.style.width = p + '%'; bar.style.background = p > 75 ? '#F0997B' : '#45CDB0'; }
    if (view === 'play' && K && K.mode === 2) {
      var lm = loopMeter();
      var st = document.getElementById('kLoopSt'), len = document.getElementById('kLoopLen'), lb = document.getElementById('kLoopBar'), tl = document.getElementById('kLoopTiles');
      if (st) { st.textContent = LOOP_WORDS[lm.st]; st.style.background = LOOP_COLS[lm.st]; }
      if (len) len.textContent = loopLenText(lm);
      if (lb) lb.style.width = Math.round(100 * (lm.st >= 2 ? lm.p : 0)) + '%';
      var key = lm.st + '/' + (lm.d ? 1 : 0);
      if (tl && tl.getAttribute('data-k') !== key) { tl.innerHTML = loopTiles(lm); tl.setAttribute('data-k', key); }
    }
  }
  function back() {
    if (sheet) { sheet = null; A.refresh(); return true; }
    if (valSel) { valSel = null; A.refresh(); return true; }
    if (view !== 'grid') { view = 'grid'; A.refresh(); return true; }
    return false;
  }
  function goView(v) {
    if (v === 'leave') { A.send({ t: 'rig', r: 0 }); return; }   // round to Keystone, never the rig under Konsole (0.7.7)
    view = v; valSel = null; sheet = null; more = false;
    A.refresh();
  }

  function click(t) {
    var d = t.dataset;
    if (d.kgo) { goView(d.kgo); return true; }
    if (d.kblock) { sel = d.kblock; view = 'block'; valSel = null; more = false; A.refresh(); return true; }
    if (d.kadd != null) { pickSec = +d.kadd; pickAfter = d.after || ''; view = 'picker'; A.refresh(); return true; }
    if (d.kcat) { pickCat = d.kcat; A.refresh(); return true; }
    if (d.kpick) { if (t.getAttribute('aria-disabled')) { A.toast('THAT WOULD OVERLOAD THE PI'); return true; } send({ op: 'add', type: d.kpick, sec: pickSec, after: pickAfter }); view = 'grid'; A.refresh(); return true; }
    if (d.kscene != null) { send({ op: 'scene', i: +d.kscene }); if (K) K.scene = +d.kscene; A.refresh(); return true; }
    if (d.ksw != null) {
      var i = +d.ksw;
      if (K.mode === 0) send({ op: 'scene', i: i });
      else { var b = blockBy(K.stomp[i]); if (b) send({ op: 'on', uid: b.uid, on: !b.on }); }
      return true;
    }
    if (d.kmode != null) { send({ op: 'mode', m: +d.kmode }); return true; }
    if (d.kpp != null && PEDAL) { send({ op: 'pedalParam', uid: PEDAL.uid, i: +d.kpp, v: +d.v }); return true; }
    if (d.kloop) { send({ op: 'loop', cmd: d.kloop }); return true; }
    if (d.kloopset) { var lv = d.v === 'true' ? true : d.v === 'false' ? false : +d.v; send({ op: 'loopSet', k: d.kloopset, v: lv }); if (K) { K.loop = K.loop || {}; K.loop[d.kloopset] = lv; } A.refresh(); return true; }
    if (d.kloopstep) {
      var lk = d.kloopstep, ls0 = loopSet(), defs = { wear: 0.3, dropper: 0, scramble: 0, level: 0 };
      var cur = ls0[lk] == null ? defs[lk] : ls0[lk], step = lk === 'level' ? 1 : 0.05;
      var nv = Math.round((cur + (+d.v) * step) * 100) / 100;
      nv = lk === 'level' ? Math.max(-24, Math.min(6, nv)) : Math.max(0, Math.min(1, nv));
      send({ op: 'loopSet', k: lk, v: nv }); if (K) { K.loop = K.loop || {}; K.loop[lk] = nv; } A.refresh(); return true;
    }
    if (d.kglide != null) { send({ op: 'glide', bars: +d.kglide }); return true; }
    if (d.kval != null) { valSel = { uid: sel, i: +d.kval }; A.refresh(); return true; }
    if (d.kchoice != null) { setValue(sel, +d.kchoice, +d.v, false); A.refresh(); return true; }
    if (d.kstomp != null) {
      var sw = +d.kstomp;
      if (sw < 0) { var at = K.stomp.indexOf(sel); if (at >= 0) send({ op: 'stomp', sw: at, uid: '' }); }
      else send({ op: 'stomp', sw: sw, uid: sel });
      return true;
    }
    if (d.kbp !== undefined) { send({ op: 'blockPreset', uid: sel, i: +d.kbp }); return true; }
    if (d.kcap) { send({ op: 'capture', uid: sel, file: d.kcap }); A.toast('LOADING'); return true; }
    if (d.kmovesec != null) { send({ op: 'move', uid: sel, sec: +d.kmovesec, at: 999 }); return true; }
    if (d.kpedal != null) {
      var bb = blockBy(sel), dd = defOf(bb), pi = +d.kpedal, pp = dd.params[pi];
      var mine = K.expr && K.expr.to === 'block' && K.expr.uid === sel && K.expr.i === pi;
      if (mine) send({ op: 'expr', to: 'blend' });
      else send({ op: 'expr', to: 'block', uid: sel, i: pi, lo: 0, hi: 1 });
      return true;
    }
    if (d.kmotion != null) {
      var mb = blockBy(sel), mi = +d.kmotion, md = defOf(mb).params[mi];
      var cur = mb.mv && mb.mv[mi];
      sheet = { i: mi, m: cur ? { k: cur.k, a: cur.a, b: cur.b, bars: cur.bars || 4, shape: cur.shape || 0, mode: cur.mode || 0 } : { k: 1, a: md.min + (md.max - md.min) * 0.2, b: md.min + (md.max - md.min) * 0.7, bars: 8, shape: 1, mode: 0 } };
      A.refresh(); return true;
    }
    if (d.kmk != null) { sheet.m.k = +d.kmk; A.refresh(); return true; }
    if (d.kmbars != null) { sheet.m.bars = +d.kmbars; A.refresh(); return true; }
    if (d.kmshape != null) { sheet.m.shape = +d.kmshape; A.refresh(); return true; }
    if (d.kmmode != null) { sheet.m.mode = +d.kmmode; A.refresh(); return true; }
    if (d.ksplit != null) { var s0 = K.split || {}; send({ op: 'split', mode: +d.ksplit, hz: s0.hz || 250, flip: !!s0.flip }); return true; }
    if (d.kpreset != null) { send({ op: 'preset', i: +d.kpreset }); view = 'grid'; return true; }
    if (d.kact) {
      switch (d.kact) {
        case 'onoff': var ob = blockBy(sel); if (ob) { ob.on = !ob.on; send({ op: 'on', uid: sel, on: ob.on }); A.refresh(); } break;
        case 'more': more = !more; A.refresh(); break;
        case 'valDone': valSel = null; A.refresh(); break;
        case 'remove':
          // tap twice, so a stray tap mid-song can't take a block out (0.7.7)
          if (removeArm !== sel) {
            removeArm = sel; clearTimeout(removeTimer);
            removeTimer = setTimeout(function () { removeArm = null; if (view === 'block') A.refresh(); }, 3000);
            A.refresh(); break;
          }
          removeArm = null; clearTimeout(removeTimer);
          send({ op: 'remove', uid: sel }); sel = null; view = 'grid'; A.refresh(); break;
        case 'left': case 'right':
          var lb = blockBy(sel); var same = sec(lb.sec); var idx = same.indexOf(lb);
          send({ op: 'move', uid: sel, sec: lb.sec, at: Math.max(0, idx + (d.kact === 'left' ? -1 : 1)) }); break;
        case 'save': send({ op: 'save' }); break;
        case 'pedalAll': PEDAL = { uid: sel, params: null }; send({ op: 'pedalParams', uid: sel }); view = 'pedal'; A.refresh(); break;
        case 'copy': send({ op: 'copyPreset' }); break;
        case 'newPreset': send({ op: 'newPreset', name: 'New rig' }); break;
        case 'deletePreset': if (window.confirm ? true : true) send({ op: 'deletePreset' }); break;
        case 'rename': var nm = document.getElementById('kName'); if (nm) send({ op: 'rename', name: nm.value.trim() || 'Preset' }); break;
        case 'tap': send({ op: 'tap' }); break;
        case 'bpmDown': send({ op: 'tempo', bpm: Math.round(K.bpm) - 1 }); break;
        case 'bpmUp': send({ op: 'tempo', bpm: Math.round(K.bpm) + 1 }); break;
        case 'motionDone':
          var m = sheet.m;
          send({ op: 'motion', uid: sel, i: sheet.i, k: m.k, a: m.a, b: m.b, bars: m.bars, shape: m.shape, mode: m.mode });
          sheet = null; A.refresh(); break;
      }
      return true;
    }
    // checkboxes
    if (d.ktog != null) { setValue(sel, +d.ktog, t.checked ? 1 : 0, false); return true; }
    if (d.kown != null) {
      var ib = blockBy(sel), ii = +d.kown;
      if (t.checked) send({ op: 'set', uid: sel, i: ii, v: ib.v[ii], sceneOnly: true });
      else send({ op: 'allScenes', uid: sel, i: ii });
      return true;
    }
    if (d.kflip) { var s1 = K.split || {}; send({ op: 'split', mode: s1.mode || 0, hz: s1.hz || 250, flip: t.checked }); return true; }
    if (d.kexprblend) { send({ op: 'expr', to: t.checked ? 'blend' : 'none' }); return true; }
    return false;
  }

  // sliders: the value editor, the crossover, the blend, the movement sheet
  document.addEventListener('input', function (e) {
    var t = e.target; if (!t || !t.dataset || !K) return;
    var d = t.dataset;
    if (d.krange != null) {
      var b = blockBy(sel), p = defOf(b).params[+d.krange];
      var v = fromPos(p, +t.value / 1000);
      setValue(sel, +d.krange, v, false);
      var lab = document.getElementById('kEdVal'); if (lab) lab.textContent = fmt(p, v);
    } else if (d.khz) {
      var hz = 80 * Math.pow(2000 / 80, +t.value / 1000);
      K.split.hz = hz;
      send({ op: 'split', mode: K.split.mode || 0, hz: hz, flip: !!K.split.flip });
    } else if (d.kblend) {
      var bl = +t.value / 100;
      if (K.sceneBlend != null) K.sceneBlend = bl; else K.blend = bl;
      send({ op: 'blend', v: bl });
    } else if (d.kmr && sheet) {
      var mp = defOf(blockBy(sel)).params[sheet.i];
      sheet.m[d.kmr] = fromPos(mp, +t.value / 1000);
    }
  });
  document.addEventListener('change', function (e) {
    var t = e.target; if (!t || !t.dataset || !K) return;
    if (t.dataset.kscenename != null) send({ op: 'sceneName', i: +t.dataset.kscenename, name: t.value.trim() || 'Scene' });
    if (t.dataset.krange != null || t.dataset.kmr || t.dataset.kblend || t.dataset.khz) A.refresh();
  });
  window.addEventListener('resize', function () { if (A && A.S.konOn) A.refresh(); });

  return { render: render, click: click, back: back, onState: onState, onCatalogue: onCatalogue, onPedal: onPedal, meters: meters, viewKey: function () { return view + ':' + (view === 'block' || view === 'pedal' ? sel || '' : ''); }, reset: function () { view = 'grid'; sel = null; valSel = null; sheet = null; } };
})();
