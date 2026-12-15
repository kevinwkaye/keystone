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
  var view = 'grid', sel = null, pickSec = 1, pickAfter = '', pickCat = 'Mod', valSel = null, sheet = null;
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
    if (K) { K.edited = true; K.undo = Math.max(1, K.undo || 0); K.redo = 0; K.hear = false; }   // the Pi counts them properly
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
    if (!hasLanes() && !twoLanes) return straight(pre, post);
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
  // one straight path, unless the preset uses its lanes (0.7.13, Kevin): no split, no blend
  var twoLanes = false;
  function straight(pre, post) {
    var all = pre.concat(post), last = all.length ? all[all.length - 1] : null;
    return '<div class="k-gridwrap" id="kGridWrap"><div class="k-grid one" style="grid-template-columns:repeat(' + Math.max(1, all.length) + ',minmax(92px,1fr)) 52px;width:100%;min-width:' + (all.length * 98 + 52) + 'px">' +
      all.map(function (x) { return tile(x); }).join('') + addTile(last ? last.sec : 0, last ? last.uid : '') + '</div></div>';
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
      '<footer class="k-foot">' + (hasLanes() || twoLanes ? '<button type="button" class="k-blend" data-kgo="split"><span class="label">Blend</span><span class="flip a">A ' + bl + '</span><span class="flip b">B ' + (100 - bl) + '</span></button>' : '') +
      '<span class="small k-hint">Tap a block to open it, or + to add one.' + (hasLanes() ? ' The split and blend dots open Split and blend.' : '') + '</span>' +
      (hasLanes() ? '' : '<button type="button" class="k-mini' + (twoLanes ? ' on' : '') + '" data-kact="lanes">' + (twoLanes ? 'One path' : 'Use two lanes') + '</button>') +
      stepArrows() +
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

  // ---- the block editor (0.7.13) ----
  // Your whole chain stays along the top. Tap a block and every control it has is a big dial
  // underneath, with no More button. The arrows try the next pedal of its kind, its name lists
  // them all, and holding a dial opens its movement.
  var kn = null, holdTimer = null;       // the dial under your finger
  var ARC = 160.2, RING = 213.7;
  function hasLanes() { return sec(1).length > 0 || sec(2).length > 0; }
  function shortName(b) {
    var d = defOf(b); if (!d) return b.type.toUpperCase();
    if (d.nam && b.cap) return capName(b.cap).toUpperCase();
    return d.name.toUpperCase();
  }
  function capName(f) { return String(f).replace(/\.nam$/i, ''); }
  function chip(b) {
    var d = defOf(b);
    return '<button type="button" class="k-ch' + (b.on ? '' : ' off') + (b.uid === sel ? ' sel' : '') + '" data-kblock="' + esc(b.uid) + '" aria-label="' + esc((d ? d.name : b.type) + (b.on ? ', on' : ', off')) + '">' +
      '<span class="label">' + esc(d ? d.cat : '') + '</span><span class="flip"><span>' + esc(shortName(b)) + '</span></span></button>';
  }
  function strip() {
    var row = function (s) { return sec(s).map(chip).join(''); };
    if (!hasLanes()) return '<div class="k-strip" id="kStrip">' + row(0) + row(3) + '</div>';
    return '<div class="k-strip lanes" id="kStrip">' + row(0) +
      '<div class="k-lanes"><div class="k-lanerow"><b class="a">A</b>' + row(1) + '</div><div class="k-lanerow"><b class="b">B</b>' + row(2) + '</div></div>' + row(3) + '</div>';
  }
  // everything the arrows step through: the pedals of this kind, and for amps your captures too
  function choices(b) {
    var d = defOf(b), out = [];
    CATS.filter(function (x) { return x.cat === d.cat; }).forEach(function (x) {
      if (x.nam) {
        (K.captures || []).forEach(function (f) { out.push({ type: x.type, cap: f, name: capName(f), from: 'Capture', mine: b.type === x.type && b.cap === f, off: b.type !== x.type && K.limits.nam >= K.limits.maxNam }); });
        if (b.type === x.type && !b.cap) out.push({ type: x.type, name: b.status || x.name, from: '', mine: true });
        return;
      }
      var inUse = x.type.indexOf('kal.') === 0 && x.type !== b.type && K.blocks.some(function (q) { return q.type === x.type; });
      out.push({ type: x.type, name: x.name, from: x.from, mine: x.type === b.type, off: inUse || (x.type !== b.type && K.limits.planned - d.cost + x.cost > K.limits.budget) });
    });
    return out;
  }
  function swapTo(b, c) {
    if (!c || c.mine) return;
    if (c.off) { A.toast('NO ROOM FOR THAT ONE'); return; }
    var m = { op: 'swap', uid: b.uid, type: c.type };
    if (c.cap) { m.cap = c.cap; m.hasCab = gearHasCab(credit(c.cap)); A.toast('LOADING'); }
    valSel = null; sheet = null;
    send(m);
  }
  function stepChoice(dir) {
    var b = blockBy(sel), list = choices(b), at = 0;
    list.forEach(function (c, i) { if (c.mine) at = i; });
    for (var n = 1; n < list.length; n++) {
      var c = list[((at + dir * n) % list.length + list.length) % list.length];
      if (!c.off) { swapTo(b, c); return; }
    }
    A.toast('THAT\'S THE ONLY ONE');
  }
  function moving(b, i) { return b.mv && b.mv[i]; }
  function works(b, i) { return K.expr && K.expr.to === 'block' && K.expr.uid === b.uid && K.expr.i === i; }
  function knob(b, d, i) {
    var p = d.params[i], v = b.v[i], x = Math.max(0, Math.min(1, toPos(p, v)));
    var t = fmt(p, v);
    return '<button type="button" class="k-knob" data-kknob="' + i + '" aria-label="' + esc(p.label + ', ' + t) + '">' +
      '<span class="k-dialbox"><svg viewBox="0 0 82 82" aria-hidden="true"><circle cx="41" cy="41" r="34" fill="var(--btn)"/>' +
      '<circle cx="41" cy="41" r="34" fill="none" stroke="#3A4352" stroke-width="7" stroke-linecap="round" stroke-dasharray="' + ARC + ' ' + RING + '" transform="rotate(135 41 41)"/>' +
      '<circle class="k-arc" cx="41" cy="41" r="34" fill="none" stroke="' + (b.on ? 'var(--amber)' : '#7D8698') + '" stroke-width="7" stroke-linecap="round" stroke-dasharray="' + (x * ARC).toFixed(1) + ' ' + RING + '" transform="rotate(135 41 41)"' + (x < 0.004 ? ' opacity="0"' : '') + '/></svg>' +
      '<b class="k-kv' + (t.length > 6 ? ' long' : '') + '">' + esc(t) + '</b></span><span class="k-kn">' + esc(p.label) + '</span>' +
      (moving(b, i) ? '<svg class="k-mvmark" width="18" height="11" viewBox="0 0 16 10" role="img" aria-label="Moves by itself"><path d="M1 5 Q4 0 8 5 T15 5" fill="none" stroke="#6FA8FF" stroke-width="2" stroke-linecap="round"/></svg>' : '') +
      (works(b, i) ? '<span class="k-tagp">PEDAL</span>' : b.sceneOwn && b.sceneOwn[i] ? '<span class="k-tagp">SCENE</span>' : '') + '</button>';
  }
  function scenePills() {
    return '<div class="k-pills">' + K.scenes.map(function (n, i) { return '<button type="button" class="pill k-pill ' + (i === K.scene ? 'on' : '') + '" data-kscene="' + i + '">' + esc(n) + '</button>'; }).join('') + '</div>';
  }
  function blockScreen() {
    var b = blockBy(sel), d = defOf(b);
    if (!b || !d) { view = 'grid'; return gridScreen(); }
    var list = choices(b), at = 0;
    list.forEach(function (c, i) { if (c.mine) at = i; });
    var from = d.nam ? (b.cap ? (b.withCab ? 'Has its own speaker, so the Cab block steps aside.' : 'No speaker in this one, so it wants a Cab block after it.') : 'Tap the name to add one.') : d.from;
    var right;
    if (sheet && sheet.kind === 'names') right = namesPanel(b, d, list);
    else if (sheet && sheet.kind === 'options') right = optionsPanel(b, d);
    else if (sheet) right = movePanel(b, d);
    else right = '<div class="k-knobs" style="grid-template-columns:repeat(' + (d.params.length > 10 ? 6 : 5) + ',minmax(0,1fr))">' + d.params.map(function (p, i) { return knob(b, d, i); }).join('') + '</div>';
    return '<section class="k-screen k-ed">' +
      '<header class="k-top"><button type="button" class="back" data-kgo="grid">‹ Done</button>' +
      '<button type="button" class="flip k-preset" data-kgo="presets"><span>' + esc((K.name || 'Preset').toUpperCase()) + (K.edited ? ' •' : '') + '</span></button>' +
      stepButtons() + '<span class="k-spacer"></span>' + scenePills() + '</header>' +
      strip() +
      '<div class="k-edbody"><div class="k-side"><div class="k-siderow"><span class="label">' + esc(d.cat) + '</span><span class="label">' + (at + 1) + ' of ' + Math.max(1, list.length) + '</span></div>' +
      '<div class="k-swap"><button type="button" class="k-arr" data-kstep="-1" aria-label="Previous of this kind"><svg width="14" height="20" viewBox="0 0 14 20" aria-hidden="true"><path d="M11 2 L3 10 L11 18" fill="none" stroke="currentColor" stroke-width="3" stroke-linecap="round" stroke-linejoin="round"/></svg></button>' +
      '<button type="button" class="flip k-edname' + (shortName(b).length > 10 ? ' long' : '') + '" data-ksheet="names" aria-label="' + esc(shortName(b) + '. See them all') + '"><span>' + esc(d.nam && !b.cap ? (b.status || 'No capture').toUpperCase() : shortName(b)) + '</span></button>' +
      '<button type="button" class="k-arr" data-kstep="1" aria-label="Next of this kind"><svg width="14" height="20" viewBox="0 0 14 20" aria-hidden="true"><path d="M3 2 L11 10 L3 18" fill="none" stroke="currentColor" stroke-width="3" stroke-linecap="round" stroke-linejoin="round"/></svg></button></div>' +
      (d.nam && credit(b.cap) ? creditRow(credit(b.cap)) : '<span class="k-edfrom">' + esc(from) + '</span>') +
      '<button type="button" class="k-wide ' + (b.on ? 'on' : '') + '" data-kact="onoff">' + (b.on ? 'ON' : 'OFF') + '</button>' +
      '<div class="k-siderow">' + (d.presets && d.presets.length ? '<button type="button" class="k-wide" data-kact="nextStart" aria-label="Next starting point">' + esc(b.bp || 'Starting points') + ' ›</button>' : '') +
      '<button type="button" class="k-wide k-opt' + (sheet && sheet.kind === 'options' ? ' on' : '') + '" data-ksheet="options" aria-label="Options for this block">···</button></div></div>' + right + '</div></section>';
  }
  // the name tile: everything of this kind (an amp's opens Amps and captures instead)
  function namesPanel(b, d, list) {
    return '<div class="k-panel"><div class="k-siderow"><b>' + esc(d.cat) + '</b><button type="button" class="k-mini" data-kact="sheetDone">Close</button></div>' +
      '<div class="k-names">' + list.map(function (c, i) {
        return '<button type="button" class="k-nm' + (c.mine ? ' on' : '') + (c.off ? ' off' : '') + '" data-kname="' + i + '"><b>' + esc(c.name) + '</b><span>' + esc(c.from) + '</span></button>'; }).join('') + '</div></div>';
  }
  function capProgress() {
    var f = A.S.files, live = f && f.files ? f.files.filter(function (x) { return /\.(nam|zip)$/i.test(x.name) && x.state !== 'sent'; }) : [];
    return live.map(function (x) { return '<span class="small">' + esc(capName(x.name)) + ': ' + (x.state === 'failed' ? esc(x.why) : x.state === 'sending' ? x.pct + '%' : esc(x.state === 'next' ? 'waiting' : x.state)) + '</span>'; }).join('');
  }
  function optionsPanel(b, d) {
    var armed = removeArm === b.uid, kal = d.cat === 'Kaleidoscope';
    return '<div class="k-panel"><div class="k-siderow"><b>' + esc(d.name) + '</b><button type="button" class="k-mini" data-kact="sheetDone">Close</button></div>' +
      '<div class="k-optrow"><span class="label">Footswitch in Stomp</span><div class="seg k-seg" style="grid-template-columns:repeat(5,minmax(0,1fr))">' +
      ['None', 'A', 'B', 'C', 'D'].map(function (l, k) {
        var mine = k === 0 ? K.stomp.indexOf(b.uid) < 0 : K.stomp[k - 1] === b.uid;
        return '<button type="button" class="' + (mine ? 'on' : '') + '" data-kstomp="' + (k - 1) + '">' + l + '</button>';
      }).join('') + '</div></div>' +
      '<div class="k-optrow"><span class="label">Where it sits</span><div class="k-siderow"><button type="button" class="k-mini" data-kact="left">◀ Earlier</button><button type="button" class="k-mini" data-kact="right">Later ▶</button>' +
      (hasLanes() ? [0, 1, 2, 3].map(function (s) { return '<button type="button" class="k-mini' + (b.sec === s ? ' on' : '') + '" data-kmovesec="' + s + '">' + ['Before', 'Lane A', 'Lane B', 'After'][s] + '</button>'; }).join('') : '') + '</div></div>' +
      '<div class="k-siderow" style="justify-content:flex-start">' + (kal ? '<button type="button" class="k-mini" data-kact="pedalAll">All controls</button>' : '') +
      '<button type="button" class="k-mini danger' + (armed ? ' armed' : '') + '" data-kact="remove">' + (armed ? 'Tap again to ' + (kal ? 'unload' : 'remove') : kal ? 'Unload pedal' : 'Remove') + '</button></div></div>';
  }
  // hold a dial: how it moves, and what else works it
  function movePanel(b, d) {
    var i = sheet.i, p = d.params[i], m = sheet.m, own = b.sceneOwn && b.sceneOwn[i], ped = works(b, i);
    var hints = ['It stays where you set it.', 'Goes from one value to the other in time with the song.', 'Sways between the two in time with the song.', 'Follows how hard you pick.'];
    var seg = function (names, key, cur) { return '<div class="seg k-seg" style="grid-template-columns:repeat(' + names.length + ',minmax(0,1fr))">' + names.map(function (s, n) { return '<button type="button" class="' + (cur === n ? 'on' : '') + '" data-' + key + '="' + n + '">' + s + '</button>'; }).join('') + '</div>'; };
    var h = '<div class="k-panel move"><div class="k-siderow"><b>How ' + esc(p.label) + ' moves</b><span class="small k-mvhint">' + hints[m.k] + '</span><button type="button" class="k-mini on" data-kact="motionDone">Done</button></div>' +
      seg(['Still', 'Ramp', 'Wave', 'Your playing'], 'kmk', m.k);
    if (m.k > 0) {
      var ends = m.k === 3 ? ['Soft', 'Hard'] : m.k === 2 ? ['Low', 'High'] : ['From', 'To'];
      h += ['a', 'b'].map(function (e, n) { return '<div class="k-edrow nowrap"><span class="k-endl">' + ends[n] + ' <b id="kEnd' + e + '">' + esc(fmt(p, m[e])) + '</b></span><input type="range" min="0" max="1000" value="' + Math.round(toPos(p, m[e]) * 1000) + '" data-kmr="' + e + '" aria-label="' + ends[n] + '"></div>'; }).join('');
      if (m.k !== 3) h += '<div class="seg k-seg" style="grid-template-columns:repeat(5,minmax(0,1fr))">' + [1, 2, 4, 8, 16].map(function (bars) { return '<button type="button" class="' + (m.bars === bars ? 'on' : '') + '" data-kmbars="' + bars + '">' + bars + (bars === 1 ? ' bar' : ' bars') + '</button>'; }).join('') + '</div>';
      if (m.k === 1) h += seg(['Straight', 'Swell', 'Late rush'], 'kmshape', m.shape) + seg(['Once a scene', 'Loop', 'There and back'], 'kmmode', m.mode);
      if (m.k === 2) h += seg(['Sine', 'Triangle', 'Square', 'Lamp', 'Saw'], 'kmshape', m.shape);
      if (m.k === 3) h += seg(['Every note', 'Smoothly', 'Slowly'], 'kmmode', m.mode);
    }
    return h + '<div class="k-siderow k-also"><label class="k-sw small">This scene only<input type="checkbox" data-kown="' + i + '"' + (own ? ' checked' : '') + '></label>' +
      '<button type="button" class="k-mini' + (ped ? ' on' : '') + '" data-kpedal="' + i + '">' + (ped ? 'Expression pedal works this' : 'Give it to the pedal') + '</button></div></div>';
  }
  function openMove(i) {
    var b = blockBy(sel), p = defOf(b).params[i], cur = moving(b, i);
    sheet = { kind: 'move', i: i, m: cur ? { k: cur.k, a: cur.a, b: cur.b, bars: cur.bars || 4, shape: cur.shape || 0, mode: cur.mode || 0 } : { k: 0, a: fromPos(p, 0.2), b: fromPos(p, 0.7), bars: 4, shape: 0, mode: 0 } };
  }
  // turning a dial: up and down, the whole range in about a third of the screen's height
  function drawKnob(el, p, v) {
    var x = Math.max(0, Math.min(1, toPos(p, v))), arc = el.querySelector('.k-arc'), val = el.querySelector('.k-kv'), t = fmt(p, v);
    if (arc) { arc.setAttribute('stroke-dasharray', (x * ARC).toFixed(1) + ' ' + RING); arc.setAttribute('opacity', x < 0.004 ? '0' : '1'); }
    if (val) { val.textContent = t; val.className = 'k-kv' + (t.length > 6 ? ' long' : ''); }
    el.setAttribute('aria-label', p.label + ', ' + t);
  }
  function settle(p, v) { return p.kind === 'choice' || p.kind === 'toggle' ? Math.round(v) : v; }
  function knobDown(e) {
    if (kn || !A || !K || !A.S.konOn || view !== 'block') return;
    var el = e.target.closest && e.target.closest('[data-kknob]'); if (!el) return;
    var b = blockBy(sel), d = defOf(b); if (!d) return;
    var i = +el.dataset.kknob, p = d.params[i];
    kn = { el: el, id: e.pointerId, i: i, p: p, y: e.clientY, x0: e.clientX, at: toPos(p, b.v[i]), v: b.v[i], live: false };
    A.S.dragging = true;   // state from the Pi mustn't redraw the dial from under your finger
    if (el.setPointerCapture) try { el.setPointerCapture(e.pointerId); } catch (x) { }
    clearTimeout(holdTimer);
    holdTimer = setTimeout(function () {
      if (!kn || kn.live) return;
      var at = kn.i; kn = null; A.S.dragging = false;
      if (navigator.vibrate) navigator.vibrate(15);
      swallow = Date.now() + 600;
      openMove(at); A.refresh();
    }, 500);
  }
  var swallow = 0;   // the click that follows a hold, landing on the panel it opened
  function knobMove(e) {
    if (!kn || e.pointerId !== kn.id) return;
    var dy = kn.y - e.clientY;
    if (!kn.live && Math.abs(dy) < 6) { if (Math.abs(e.clientX - kn.x0) > 14) clearTimeout(holdTimer); return; }
    if (!kn.live) { kn.live = true; kn.y = e.clientY; dy = 0; clearTimeout(holdTimer); }
    var steps = kn.p.kind === 'choice' || kn.p.kind === 'toggle';
    var v = settle(kn.p, fromPos(kn.p, kn.at + dy / (steps ? 110 : 170)));
    if (v === kn.v) return;
    kn.v = v;
    setValue(sel, kn.i, v, false);
    drawKnob(kn.el, kn.p, v);
  }
  function knobUp(e) {
    if (!kn || (e.pointerId != null && e.pointerId !== kn.id)) return;
    clearTimeout(holdTimer);
    var k = kn; kn = null; A.S.dragging = false;
    if (!k.live && e.type === 'pointerup' && (k.p.kind === 'choice' || k.p.kind === 'toggle')) {   // a tap steps a switch on
      var v = Math.round(k.v) + 1; if (v > k.p.max) v = k.p.min;
      setValue(sel, k.i, v, false); drawKnob(k.el, k.p, v);
    }
    var b = blockBy(sel); if (b && k.live) b.bp = '';
    A.refresh();
  }
  document.addEventListener('pointerdown', knobDown);
  document.addEventListener('pointermove', knobMove);
  document.addEventListener('pointerup', knobUp);
  document.addEventListener('pointercancel', knobUp);
  document.addEventListener('contextmenu', function (e) { if (e.target.closest && e.target.closest('[data-kknob]')) e.preventDefault(); });

  // captures added from the amp: once one lands, it goes on the amp you were looking at
  var wantCap = null;
  function onFiles(m) {
    if (!A) return;
    onTrying(m);
    if (wantCap) {
      var sent = (m.files || []).filter(function (x) { return x.state === 'sent' && /\.nam$/i.test(x.name); });
      if (!m.busy && sent.length) {
        var uid = wantCap, file = sent[sent.length - 1].name; wantCap = null;
        if (blockBy(uid)) { send({ op: 'swap', uid: uid, type: 'nam', cap: file }); sheet = null; }
      } else if (!m.busy && (m.files || []).some(function (x) { return x.state === 'failed'; })) wantCap = null;
    }
    if (view === 'block' || view === 'caps' || view === 'pick') A.refresh();
  }

  // ---- undo, redo, Saved or Mine (0.7.14) ----
  function stepArrows() {
    var arrow = function (flip) { return '<svg width="22" height="20" viewBox="0 0 22 20" aria-hidden="true"' + (flip ? ' style="transform:scaleX(-1)"' : '') + '><path d="M7 2 L2 7 L7 12 M2 7 H14 A5 5 0 0 1 14 17 H9" fill="none" stroke="currentColor" stroke-width="2.4" stroke-linecap="round" stroke-linejoin="round"/></svg>'; };
    return '<button type="button" class="k-step' + (K.undo ? '' : ' dim') + '" data-kact="undo" aria-label="Undo">' + arrow(false) + '</button>' +
      '<button type="button" class="k-step' + (K.redo ? '' : ' dim') + '" data-kact="redo" aria-label="Redo">' + arrow(true) + '</button>';
  }
  function stepButtons() {
    var ch = K.edited;
    return stepArrows() +
      '<div class="k-ab' + (ch ? '' : ' dim') + '"><button type="button" class="' + (K.hear ? 'on' : '') + '" data-kact="hearSaved" aria-label="Play the saved version">Saved</button>' +
      '<button type="button" class="' + (K.hear ? '' : 'on') + '" data-kact="hearMine" aria-label="Play your changes">Mine</button></div>' +
      (ch && !K.hear ? '<button type="button" class="k-mini k-save" data-kact="save">Save</button>' : '');
  }

  // ---- TONE3000 (0.7.14) ----
  // You choose on TONE3000's own page and come back with a tone. Tapping one of its models sends it
  // to the Pi and puts it on your amp, so you pick by ear.
  var T3 = { signedIn: false, user: {}, credits: {}, lists: {}, tone: null, why: '', opening: false, tried: [], base: 0, n: 0, want: null, read: false };
  var capTab = 'here';
  var GEAR = { 'amp': 'Amp head', 'amp-cab': 'Amp and cab', 'full-rig': 'Amp and cab', 'pedal': 'Pedal', 'cab': 'Cab' };
  function native(fn) { return window.KeystoneNative && KeystoneNative[fn]; }
  function readTone() {
    if (T3.read || !native('toneStatus')) return;
    T3.read = true;
    try { takeStatus(JSON.parse(KeystoneNative.toneStatus())); } catch (e) { }
  }
  function takeStatus(m) { T3.signedIn = !!m.signedIn; T3.user = m.user || {}; T3.credits = m.credits || {}; }
  function credit(f) { readTone(); return f && T3.credits[f] || null; }
  function gearHasCab(c) { return !!c && (c.gear === 'amp-cab' || c.gear === 'full-rig'); }
  function gearText(c) { return (GEAR[c.gear] || 'Amp') + ' · ' + String(c.format || 'nam').toUpperCase(); }
  // a picture that won't load leaves the plain tile behind it
  function pic(src, cls) { return '<span class="k-pic ' + (cls || '') + '">' + (src ? '<img src="' + esc(src) + '" alt="" onerror="this.remove()">' : '') + '</span>'; }
  var T3K = '<img class="k-t3k" src="t3k.svg" alt="TONE3000">';
  var LOGO = '<button type="button" class="k-logo" data-kact="toneSite" aria-label="Powered by TONE3000. Open their website"><span>Powered by</span><img src="tone3000.svg" alt="TONE3000"></button>';
  function creditRow(c) {
    return '<button type="button" class="k-credit" data-ksheet="names">' + pic(c.picture || c.image, 'small') + '<span class="two"><span>' + esc(gearText(c)) + '</span><span>by ' + esc(c.by) + '</span></span>' + T3K + '</button>';
  }
  function toneCard(attr, on, off, p, title, l1, l2, mark) {
    return '<button type="button" class="k-tone' + (on ? ' on' : '') + (off ? ' off' : '') + '" ' + attr + '>' + p + '<span class="two"><b>' + esc(title) + '</b><span>' + esc(l1) + '</span><span>' + esc(l2) + '</span></span>' + (mark ? T3K : '') + '</button>';
  }
  function capsScreen() {
    var b = blockBy(sel), d = defOf(b);
    if (!b || !d) { view = 'grid'; return gridScreen(); }
    readTone();
    var t3 = native('toneBrowse'), body;
    if (capTab === 'here') {
      body = choices(b).map(function (c, i) {
        var k = c.cap && credit(c.cap);
        return k ? toneCard('data-kname="' + i + '"', c.mine, c.off, pic(k.picture || k.image), c.name, gearText(k), 'by ' + k.by, true)
          : toneCard('data-kname="' + i + '"', c.mine, c.off, '<span class="k-pic word">' + (c.cap ? 'NAM' : 'AMP') + '</span>', c.name, c.cap ? 'Capture' : c.from || 'Built in', c.cap ? 'From your phone' : 'Built in', false);
      }).join('');
    } else {
      var list = T3.lists[capTab];
      body = !list ? '<p class="small k-note">' + esc(T3.why || 'Asking TONE3000') + '</p>'
        : (list.length ? list.map(function (t) { return toneCard('data-ktone="' + esc(t.id) + '"', false, false, pic(t.image), t.title, gearText(t) + (t.count ? ' · ' + t.count : ''), 'by ' + t.by, false); }).join('')
          : '<p class="small k-note">' + ({ favorited: 'No favourite amps yet. Tap the heart on one at TONE3000 and it shows here.', downloaded: 'No amps downloaded yet.', created: 'You haven\'t shared any amps.' }[capTab] || 'Nothing here just now.') + '</p>') +
          '<button type="button" class="k-tone more" data-kact="toneBrowse"><span class="two"><b>Find more</b><span>Browse every amp on TONE3000</span></span>' + T3K + '</button>';
    }
    var tabs = [['here', 'On Keystone'], ['favorited', 'Favourites'], ['downloaded', 'Downloaded'], ['created', 'Created'], ['trending', 'Trending']];
    return '<section class="k-screen k-caps"><header class="k-top"><button type="button" class="back" data-kgo="block">‹ Amp</button><span class="k-title">Amps and captures</span><span class="k-spacer"></span>' +
      (native('filesPick') ? '<button type="button" class="k-mini" data-kact="capAdd">Add from this phone</button>' : '') +
      (t3 ? '<button type="button" class="k-mini k-browse" data-kact="toneBrowse">Browse TONE3000' + T3K + '</button>' : '') + '</header>' +
      (t3 ? '<div class="k-tabs">' + tabs.map(function (t) { return '<button type="button" class="' + (capTab === t[0] ? 'on' : '') + '" data-ktab="' + t[0] + '">' + t[1] + '</button>'; }).join('') +
        '<span class="k-spacer"></span>' + (capTab !== 'here' && T3.user.username ? '<button type="button" class="k-me" data-kact="toneOut" aria-label="Sign out of TONE3000">' + pic(T3.user.avatar, 'round') + '<span>' + esc(T3.user.username) + ' · Sign out</span></button>' : '') + LOGO + '</div>' : '') +
      capProgress() + '<div class="k-tones">' + body + '</div></section>';
  }
  function splashScreen() {
    return '<section class="k-screen k-splash"><header class="k-top"><button type="button" class="back" data-kgo="caps">‹ Not now</button></header><div class="k-splashbody">' +
      '<div class="k-with"><b>KEYSTONE</b><span aria-hidden="true">+</span><img src="tone3000.svg" alt="TONE3000"></div>' +
      '<div class="k-why"><h1>Thousands of real amps, straight onto your board</h1><p>Sign in once with your email and the 6-digit code TONE3000 sends you. Pick an amp and Keystone puts it on the block you were editing.</p>' +
      (T3.why ? '<p class="k-bad">' + esc(T3.why) + '</p>' : '') + '<button type="button" class="k-mini on k-go" data-kact="toneGo">Continue</button></div></div></section>';
  }
  function pickScreen() {
    var b = blockBy(sel), t = T3.tone;
    if (!b) { view = 'grid'; return gridScreen(); }
    var top = '<section class="k-screen k-pickt"><header class="k-top"><button type="button" class="back" data-kgo="caps">‹ Amps and captures</button><span class="k-spacer"></span>' + LOGO + '</header>';
    if (!t) return top + '<p class="small k-note">' + esc(T3.why || 'Getting it from TONE3000') + '</p></section>';
    var now = t.models.filter(function (m) { return b.cap === m.file && T3.tried.indexOf(m.file) >= 0; })[0];
    var f = T3.want && A.S.files ? (A.S.files.files || []).filter(function (x) { return x.name === T3.want.file; })[0] : null;
    var say = T3.want ? T3.want.name + (f && f.state === 'sending' ? ': sending to Keystone, ' + f.pct + '%' : ': getting it from TONE3000')
      : T3.why ? T3.why : now ? now.name + ' is on your amp. Have a play.' : t.models.length ? 'Tap one and it goes on your amp.' : 'There are no captures in this one that Konsole can play.';
    return top + '<div class="k-pickbody"><div class="k-about">' + pic(t.image, 'big') + '<h1>' + esc(t.title) + '</h1><span class="small">' + esc(gearText(t)) + ' · ' + t.models.length + (t.models.length === 1 ? ' model' : ' models') + '<br>' +
      (gearHasCab(t) ? 'Has its own speaker, so your Cab block steps aside' : 'No speaker in it, so your Cab block stays on') + '</span><span class="k-by">' + pic(t.avatar, 'round') + 'by ' + esc(t.by) + '</span>' +
      (t.about ? '<p class="small">' + esc(t.about) + '</p>' : '') + '</div>' +
      '<div class="k-models"><span class="label">Choose a model by ear</span><div class="k-modelgrid" id="kModels">' + t.models.map(function (m, i) { return '<button type="button" class="' + (now === m ? 'on' : T3.want && T3.want.id === m.id ? 'wait' : '') + '" data-kmodel="' + i + '">' + esc(m.name) + '</button>'; }).join('') + '</div>' +
      '<span class="small" role="status">' + esc(say) + '</span><div class="k-keep"><button type="button" class="k-mini on' + (now ? '' : ' dim') + '" data-kact="toneKeep">' + (now ? 'Keep ' + esc(now.name) : 'Done') + '</button>' +
      (T3.tried.length ? '<button type="button" class="k-mini" data-kact="toneBack">Put my old amp back</button>' : '') + '</div></div></div></section>';
  }
  function tryModel(m) {
    if (!m || !K) return;
    T3.why = '';
    var c = T3.credits[m.file];
    if ((K.captures || []).indexOf(m.file) >= 0 && (!c || c.model === m.id)) { T3.want = null; putOn(m.file); }   // already on the Pi
    else { T3.want = { id: m.id, name: m.name, file: m.file, uid: sel }; if (A.S.files) A.S.files.files = (A.S.files.files || []).filter(function (x) { return x.name !== m.file; }); KeystoneNative.toneSend(m.id); }
    A.refresh();
  }
  function putOn(file) {
    if (!T3.tried.length) { T3.base = K.undoAt || 0; T3.n = Date.now() % 1000000; }
    if (T3.tried.indexOf(file) < 0) T3.tried.push(file);
    send({ op: 'swap', uid: sel, type: 'nam', cap: file, hasCab: gearHasCab(T3.tone), try: T3.n });
  }
  // a model that was on its way has landed, or hasn't
  function onTrying(m) {
    if (!T3.want) return;
    var f = (m.files || []).filter(function (x) { return x.name === T3.want.file; })[0];
    if (!f) return;
    if (f.state === 'sent') { var w = T3.want; T3.want = null; if (view === 'pick' && sel === w.uid) { if (!T3.tried.length) T3.fresh = []; putOn(w.file); (T3.fresh = T3.fresh || []).push(w.file); } }
    else if (f.state === 'failed' || f.state === 'stopped') { T3.want = null; T3.why = f.why || 'That didn\'t arrive. Tap it again'; }
  }
  // the ones sent only to try are cleared off the Pi. It keeps any that a preset plays
  function endTry() {
    if (T3.fresh && T3.fresh.length) send({ op: 'dropCaptures', files: T3.fresh });
    T3.tried = []; T3.fresh = []; T3.want = null; T3.why = '';
  }
  function onTone(m) {
    if (m.t === 'status') { T3.read = true; takeStatus(m); if (T3.signedIn && view === 'splash') view = 'caps'; return; }
    if (m.t === 'list') { T3.lists[m.which] = m.tones || []; return; }
    if (m.t === 'problem') { T3.why = m.why; T3.signedIn = !!m.signedIn; T3.want = null; T3.opening = false; if (A && view !== 'pick' && view !== 'splash' && capTab === 'here') A.toast(String(m.why).toUpperCase()); return; }
    if (m.t !== 'opening' && m.t !== 'tone') return;
    T3.opening = false;
    if (m.t === 'opening') T3.tone = null; else T3.tone = m.tone;
    T3.why = '';
    // back from the browser, perhaps to a Keystone that was closed meanwhile: the amp you were on, or the first
    if (K && !blockBy(sel)) { var amp = K.blocks.filter(function (b) { var d = defOf(b); return d && d.cat === 'Amp'; })[0]; sel = amp ? amp.uid : null; }
    if (sel) { if (view !== 'pick') { T3.tried = []; T3.fresh = []; } view = 'pick'; sheet = null; }
    else late = true;
  }
  var late = false;   // a tone that arrived before Konsole's state did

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
      case 'caps': h = capsScreen(); break;
      case 'splash': h = splashScreen(); break;
      case 'pick': h = pickScreen(); break;
      case 'split': h = splitScreen(); break;
      case 'play': h = playScreen(); break;
      case 'loop': h = loopScreen(); break;
      case 'pedal': h = pedalScreen(); break;
      case 'presets': h = presetsScreen(); break;
      default: h = gridScreen();
    }
    return h;
  }

  function onState(m) {
    var first = !K;
    if (K && K.preset !== m.preset) twoLanes = false;
    K = m;
    if (first && late && CAT && T3.tone) { late = false; onTone({ t: 'tone', tone: T3.tone }); }
    if (sel && !blockBy(sel)) { sel = null; sheet = null; if (view === 'block' || view === 'caps' || view === 'pick' || view === 'splash') view = 'grid'; }
  }
  function onPedal(m) { if (PEDAL && m.uid === PEDAL.uid) { PEDAL.params = m.params || []; if (view === 'pedal') A.refresh(); } }
  function onCatalogue(m) {
    CAT = {}; CATS = m.blocks || [];
    CATS.forEach(function (d) { CAT[d.type] = d; });
    if (late && K && T3.tone) { late = false; onTone({ t: 'tone', tone: T3.tone }); }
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
    if (view === 'pick') endTry();
    if (view === 'pick' || view === 'splash') { view = 'caps'; A.refresh(); return true; }
    if (view === 'caps') { view = 'block'; A.refresh(); return true; }
    if (view !== 'grid') { view = 'grid'; A.refresh(); return true; }
    return false;
  }
  function goView(v) {
    if (v === 'leave') { A.send({ t: 'rig', r: 0 }); return; }   // round to Keystone, never the rig under Konsole (0.7.7)
    if (view === 'pick' && v !== 'pick') endTry();
    view = v; valSel = null; sheet = null;
    A.refresh();
  }

  function click(t) {
    var d = t.dataset;
    if (Date.now() < swallow && (d.kmk != null || d.kact || d.kblock || d.kmbars != null)) { swallow = 0; return true; }
    if (d.kknob != null) return true;   // turned, tapped and held by the pointer, above
    if (d.kgo) { goView(d.kgo); return true; }
    if (d.kstep) { stepChoice(+d.kstep); return true; }
    if (d.ksheet === 'names' && defOf(blockBy(sel)).cat === 'Amp') { capTab = 'here'; goView('caps'); return true; }
    if (d.ksheet) { sheet = sheet && sheet.kind === d.ksheet ? null : { kind: d.ksheet }; A.refresh(); return true; }
    if (d.ktab) {
      if (d.ktab !== 'here' && !T3.signedIn) { goView('splash'); return true; }
      capTab = d.ktab;
      if (capTab !== 'here') { T3.lists[capTab] = null; T3.why = ''; KeystoneNative.toneList(capTab); }
      A.refresh(); return true;
    }
    if (d.ktone) { T3.tone = null; T3.why = ''; T3.opening = true; KeystoneNative.toneOpen(d.ktone); goView('pick'); return true; }
    if (d.kmodel != null) { tryModel(T3.tone.models[+d.kmodel]); return true; }
    if (d.kname != null) { var nb = blockBy(sel), nc = choices(nb)[+d.kname]; if (nc && nc.mine) sheet = null; else swapTo(nb, nc); if (view === 'caps' && !(nc && nc.off)) view = 'block'; A.refresh(); return true; }
    if (d.kblock) { sel = d.kblock; view = 'block'; valSel = null; sheet = null; A.refresh(); return true; }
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
    if (d.kstomp != null) {
      var sw = +d.kstomp;
      if (sw < 0) { var at = K.stomp.indexOf(sel); if (at >= 0) send({ op: 'stomp', sw: at, uid: '' }); }
      else send({ op: 'stomp', sw: sw, uid: sel });
      return true;
    }
    if (d.kmovesec != null) { send({ op: 'move', uid: sel, sec: +d.kmovesec, at: 999 }); return true; }
    if (d.kpedal != null) {
      var bb = blockBy(sel), dd = defOf(bb), pi = +d.kpedal, pp = dd.params[pi];
      var mine = K.expr && K.expr.to === 'block' && K.expr.uid === sel && K.expr.i === pi;
      if (mine) send({ op: 'expr', to: 'blend' });
      else send({ op: 'expr', to: 'block', uid: sel, i: pi, lo: 0, hi: 1 });
      return true;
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
        case 'lanes': twoLanes = !twoLanes; A.refresh(); break;
        case 'sheetDone': sheet = null; A.refresh(); break;
        case 'nextStart':
          var sb = blockBy(sel), sd = defOf(sb), si = sd.presets.indexOf(sb.bp);
          send({ op: 'blockPreset', uid: sel, i: (si + 1) % sd.presets.length }); break;
        case 'capAdd': wantCap = sel; KeystoneNative.filesPick(); break;
        case 'undo': send({ op: 'undo' }); break;
        case 'redo': send({ op: 'redo' }); break;
        case 'hearSaved': send({ op: 'hear', saved: true }); break;
        case 'hearMine': send({ op: 'hear', saved: false }); break;
        case 'toneSite': KeystoneNative.openWeb('https://www.tone3000.com'); break;
        case 'toneBrowse': if (T3.signedIn) { T3.opening = true; KeystoneNative.toneBrowse(); } else goView('splash'); break;
        case 'toneGo': T3.opening = true; KeystoneNative.toneBrowse(); break;
        case 'toneOut': KeystoneNative.toneSignOut(); capTab = 'here'; A.refresh(); break;
        case 'toneKeep': endTry(); goView('block'); break;
        case 'toneBack':
          if (T3.tried.length) send({ op: 'undo', to: T3.base });
          endTry(); goView('block'); break;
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
    if (d.khz) {
      var hz = 80 * Math.pow(2000 / 80, +t.value / 1000);
      K.split.hz = hz;
      send({ op: 'split', mode: K.split.mode || 0, hz: hz, flip: !!K.split.flip });
    } else if (d.kblend) {
      var bl = +t.value / 100;
      if (K.sceneBlend != null) K.sceneBlend = bl; else K.blend = bl;
      send({ op: 'blend', v: bl });
    } else if (d.kmr && sheet) {
      var mp = defOf(blockBy(sel)).params[sheet.i];
      sheet.m[d.kmr] = settle(mp, fromPos(mp, +t.value / 1000));
      var lab = document.getElementById('kEnd' + d.kmr); if (lab) lab.textContent = fmt(mp, sheet.m[d.kmr]);
    }
  });
  document.addEventListener('change', function (e) {
    var t = e.target; if (!t || !t.dataset || !K) return;
    if (t.dataset.kscenename != null) send({ op: 'sceneName', i: +t.dataset.kscenename, name: t.value.trim() || 'Scene' });
    if (t.dataset.kmr || t.dataset.kblend || t.dataset.khz) A.refresh();
  });
  window.addEventListener('resize', function () { if (A && A.S.konOn) A.refresh(); });

  return { render: render, click: click, back: back, onState: onState, onCatalogue: onCatalogue, onPedal: onPedal, onFiles: onFiles, onTone: onTone, meters: meters, viewKey: function () { return view + ':' + (view === 'block' || view === 'pedal' ? sel || '' : ''); }, reset: function () { view = 'grid'; sel = null; valSel = null; sheet = null; twoLanes = false; wantCap = null; } };
})();
