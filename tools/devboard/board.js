// Unrecorded dev board. Reads window.DEVBOARD from data.js (written by export.py), draws the
// board, and re-loads data.js every few seconds so an open page follows `refresh.ps1 -Watch`.
// Works from file:// with no server and no network: data.js is a plain <script>.
(function () {
  'use strict';

  const POLL_MS = 6000;
  const reduceMotion = window.matchMedia('(prefers-reduced-motion: reduce)').matches;
  const $ = (sel) => document.querySelector(sel);
  const el = (tag, cls, text) => {
    const node = document.createElement(tag);
    if (cls) node.className = cls;
    if (text !== undefined && text !== null) node.textContent = String(text);
    return node;
  };
  const svgEl = (tag, attrs) => {
    const node = document.createElementNS('http://www.w3.org/2000/svg', tag);
    for (const [k, v] of Object.entries(attrs || {})) node.setAttribute(k, v);
    return node;
  };
  const fmtTime = (iso) => {
    const d = new Date(iso);
    return isNaN(d) ? '—' : d.toLocaleString(undefined, { month: 'short', day: 'numeric', hour: '2-digit', minute: '2-digit' });
  };

  let current = null;       // last rendered data
  let firstPaint = true;
  const ui = { kind: 'all', ms: 'all', cell: null, phase: null };

  // --- Count-up numbers -------------------------------------------------------------
  function countTo(node, value, suffix) {
    const from = Number(node.dataset.value || 0);
    node.dataset.value = value;
    if (reduceMotion || from === value) { node.textContent = value + (suffix || ''); return; }
    const start = performance.now();
    const dur = 700;
    const step = (now) => {
      const t = Math.min(1, (now - start) / dur);
      const eased = 1 - Math.pow(1 - t, 3);
      node.textContent = Math.round(from + (value - from) * eased) + (suffix || '');
      if (t < 1) requestAnimationFrame(step);
    };
    requestAnimationFrame(step);
  }

  function segbar(node, parts, total, segments) {
    // parts: [[count, cls], ...] laid out left to right over `segments` cells.
    node.replaceChildren();
    const n = segments || 40;
    const cells = [];
    for (const [count, cls] of parts) {
      const share = total ? Math.round((count / total) * n) : 0;
      for (let i = 0; i < share && cells.length < n; i++) cells.push(cls);
    }
    while (cells.length < n) cells.push('');
    cells.forEach((cls, i) => {
      const seg = el('i');
      node.append(seg);
      if (!cls) return;
      if (reduceMotion || !firstPaint) seg.className = cls;
      else setTimeout(() => { seg.className = cls; }, 120 + i * 18);
    });
  }

  // --- Tooltip ---------------------------------------------------------------------
  const tip = $('#tip');
  function showTip(evt, title, lines) {
    tip.replaceChildren(el('b', '', title), ...lines.map((l) => el('span', '', l)));
    tip.querySelectorAll('span').forEach((s) => { s.style.display = 'block'; });
    tip.hidden = false;
    const pad = 14;
    const r = tip.getBoundingClientRect();
    let x = evt.clientX + pad, y = evt.clientY + pad;
    if (x + r.width > window.innerWidth - 8) x = evt.clientX - r.width - pad;
    if (y + r.height > window.innerHeight - 8) y = evt.clientY - r.height - pad;
    tip.style.left = Math.max(8, x) + 'px';
    tip.style.top = Math.max(8, y) + 'px';
  }
  const hideTip = () => { tip.hidden = true; };

  // --- Summary ---------------------------------------------------------------------
  function phaseStats(rows) {
    const byPhase = new Map();
    for (const r of rows) {
      if (!byPhase.has(r.phase)) byPhase.set(r.phase, { phase: r.phase, title: r.phaseTitle, milestone: r.milestone, items: [], done: 0 });
      const p = byPhase.get(r.phase);
      p.items.push(r);
      if (r.done) p.done++;
    }
    const list = [...byPhase.values()].sort((a, b) => a.phase - b.phase);
    list.forEach((p) => { p.pct = p.items.length ? Math.round((p.done / p.items.length) * 100) : 0; });
    // The phase being worked on: the first one after the furthest phase with progress, once
    // that one is essentially complete; otherwise that phase itself.
    const lastActive = list.filter((p) => p.done > 0).pop();
    let cur = lastActive;
    if (lastActive && lastActive.pct >= 90) cur = list.find((p) => p.phase > lastActive.phase && p.phase !== 12) || lastActive;
    return { list, current: cur ? cur.phase : 0 };
  }

  function renderSummary(d, prev) {
    const ci = d.ci;
    const ciNote = $('#ci-note');
    if (ciNote) {
      ciNote.textContent = ci
        ? `Local CI ${ci.status} on ${ci.sha} (${ci.branch})` + (ci.tests ? `: ${ci.tests.passed}/${ci.tests.total} tests` : '') + ` · ${ci.steps.map((s) => `${s.name} ${s.status === 'passed' ? '✓' : '✗'}`).join(' ')}`
        : 'Local CI: no run yet';
      ciNote.className = 'note' + (ci && ci.status !== 'passed' ? ' bad' : '');
    }
    const tests = d.tests || [];
    const pass = tests.filter((t) => t.status === 'passed').length;
    const fail = tests.filter((t) => t.status === 'failed').length;
    const skip = tests.filter((t) => t.status === 'skipped').length;
    countTo($('#t-pass'), pass);
    $('#t-total').textContent = tests.length;
    segbar($('#t-bar'), [[pass, 'ok'], [skip, 'warn'], [fail, 'bad']], tests.length);
    const kinds = (k) => tests.filter((t) => t.kind === k).length;
    const prevTotal = prev ? (prev.tests || []).length : null;
    const delta = prevTotal !== null && prevTotal !== tests.length ? ` · ${tests.length - prevTotal > 0 ? '+' : ''}${tests.length - prevTotal} since last refresh` : '';
    $('#t-note').textContent = (fail ? `${fail} failing` : 'All green') + ` · ${kinds('unit')} unit, ${kinds('fixture')} recorded data, ${kinds('live')} live` + delta;

    const f = d.findings || [];
    const closed = f.filter((x) => ['fixed', 'mitigated', 'accepted'].includes(x.status)).length;
    const prog = f.filter((x) => x.status === 'in-progress').length;
    const open = f.filter((x) => x.status === 'open').length;
    const planned = f.filter((x) => x.status === 'planned').length;
    countTo($('#s-fixed'), closed);
    $('#s-total').textContent = f.length;
    segbar($('#s-bar'), [[closed, 'ok'], [prog, 'warn'], [open, 'bad'], [planned, 'info']], f.length);
    const highOpen = f.filter((x) => x.severity === 'high' && !['fixed', 'mitigated', 'accepted'].includes(x.status)).length;
    $('#s-note').textContent = `${prog} in progress · ${open} open · ${planned} planned · ${highOpen} high-severity not closed`;

    const road = d.roadmap || [];
    const done = road.filter((r) => r.done).length;
    const pct = road.length ? Math.round((done / road.length) * 100) : 0;
    countTo($('#r-pct'), pct);
    segbar($('#r-bar'), [[done, 'amber']], road.length);
    const ps = phaseStats(road);
    const cur = ps.list.find((p) => p.phase === ps.current);
    $('#r-note').textContent = `${done} of ${road.length} items · now on Phase ${ps.current}${cur ? ': ' + cur.title : ''}`;

    const commits = d.commits || [];
    countTo($('#c-total'), commits.length);
    const weekAgo = Date.now() - 7 * 864e5;
    const week = commits.filter((c) => new Date(c.time) >= weekAgo).length;
    $('#c-note').textContent = `${week} in the last 7 days · last ${commits[0] ? fmtTime(commits[0].time) : '—'}`;
    drawSpark($('#c-spark'), commits);

    const failingWord = fail ? `${fail} test${fail === 1 ? '' : 's'} failing` : `all ${tests.length} tests passing`;
    $('#headline').textContent = `${failingWord}, ${closed} of ${f.length} security findings closed, roadmap ${pct}% done.`;
  }

  function drawSpark(svg, commits) {
    svg.replaceChildren();
    const days = 30;
    const counts = new Array(days).fill(0);
    const today = new Date(); today.setHours(0, 0, 0, 0);
    for (const c of commits) {
      const dd = new Date(c.time); dd.setHours(0, 0, 0, 0);
      const ago = Math.round((today - dd) / 864e5);
      if (ago >= 0 && ago < days) counts[days - 1 - ago]++;
    }
    const max = Math.max(1, ...counts);
    const w = 200 / days;
    counts.forEach((n, i) => {
      const h = n ? Math.max(3, (n / max) * 34) : 1.5;
      svg.append(svgEl('rect', { x: i * w + 0.6, y: 36 - h, width: w - 1.2, height: h, rx: 1,
        fill: n ? 'var(--amber)' : 'var(--idle)' }));
    });
  }

  // --- Roadmap channels ------------------------------------------------------------
  function renderRoadmap(d) {
    const ps = phaseStats(d.roadmap || []);
    const host = $('#channels');
    host.replaceChildren();
    const SEG = 20;
    ps.list.forEach((p, idx) => {
      const ch = el('button', 'channel');
      ch.type = 'button';
      if (p.pct === 100) ch.classList.add('is-done');
      if (p.phase === ps.current) ch.classList.add('is-current');
      if (ui.phase === p.phase) ch.classList.add('is-open');
      ch.setAttribute('aria-label', `Phase ${p.phase}, ${p.title}: ${p.done} of ${p.items.length} done`);
      ch.append(el('span', 'num', 'P' + p.phase));
      const ladder = el('span', 'ladder');
      const lit = Math.round((p.done / Math.max(1, p.items.length)) * SEG);
      for (let i = 0; i < SEG; i++) {
        const seg = el('i');
        ladder.append(seg);
        if (i >= lit) continue;
        const cls = 'on' + (i === lit - 1 && p.pct < 100 ? ' hot' : '');
        if (reduceMotion || !firstPaint) seg.className = cls;
        else setTimeout(() => { seg.className = cls; }, 200 + idx * 60 + i * 35);
      }
      ch.append(ladder, el('span', 'pct', p.pct + '%'), el('span', 'name', p.title.replace(/`/g, '').split(/\s[(;]/)[0]));
      ch.addEventListener('click', () => { ui.phase = ui.phase === p.phase ? null : p.phase; renderRoadmap(current); });
      ch.addEventListener('mousemove', (e) => showTip(e, `Phase ${p.phase}: ${p.title}`,
        [p.milestone || 'No milestone', `${p.done} of ${p.items.length} items ticked`]));
      ch.addEventListener('mouseleave', hideTip);
      host.append(ch);
    });
    const future = d.future || [];
    $('#future').hidden = future.length === 0;
    $('#future-list').replaceChildren(...future.map((f) => {
      const li = el('li', 'future-item');
      li.append(el('span', 'num', f.id), el('span', 'name', f.title.split(/\s[(;]/)[0]),
                el('span', 'state', `parked · ${f.done} of ${f.total} built`));
      if (f.note) li.title = f.note;
      return li;
    }));
    const detail = $('#phase-detail');
    const open = ps.list.find((p) => p.phase === ui.phase);
    detail.hidden = !open;
    if (!open) return;
    $('#pd-title').textContent = `Phase ${open.phase}: ${open.title}`;
    $('#pd-milestone').textContent = open.milestone || 'no milestone';
    const list = $('#pd-list');
    list.replaceChildren();
    for (const item of open.items) {
      const li = el('li', (item.done ? 'done' : '') + (item.depth > 0 ? ' sub' : ''));
      li.append(el('span', 'box'));
      if (item.item) li.append(el('span', 'id', item.item));
      li.append(el('span', 't', item.title || '(untitled)'));
      list.append(li);
    }
  }

  // --- Test wall -------------------------------------------------------------------
  function renderTests(d, prev) {
    const tests = d.tests || [];
    const before = new Map((prev ? prev.tests || [] : []).map((t) => [t.name, t.status]));
    const groups = new Map();
    for (const t of tests) {
      if (!groups.has(t.area)) groups.set(t.area, []);
      groups.get(t.area).push(t);
    }
    const order = [...groups.keys()].sort((a, b) => groups.get(b).length - groups.get(a).length);
    const wall = $('#wall');
    wall.replaceChildren();
    let n = 0;
    for (const area of order) {
      const row = el('div', 'wall-row');
      const items = groups.get(area).sort((a, b) => a.name.localeCompare(b.name));
      const failing = items.filter((t) => t.status === 'failed').length;
      const label = el('div', 'wall-label');
      label.append(el('b', '', area), el('span', '', failing ? `${failing} ✕` : items.length));
      const leds = el('div', 'leds');
      for (const t of items) {
        const cls = { passed: 'ok', failed: 'bad', skipped: 'skip' }[t.status] || '';
        const kindCls = t.kind === 'live' ? ' ring' : t.kind === 'fixture' ? ' dot' : '';
        const led = el('i', 'led' + kindCls);
        led.setAttribute('role', 'img');
        led.setAttribute('aria-label', `${t.name}: ${t.status}`);
        if (ui.kind !== 'all' && t.kind !== ui.kind) led.classList.add('dim');
        const lightUp = () => { led.classList.add(cls); };
        if (reduceMotion || !firstPaint) lightUp();
        else setTimeout(lightUp, 150 + n * 7);
        if (prev && before.get(t.name) !== t.status && !reduceMotion) led.classList.add('flash');
        led.addEventListener('mousemove', (e) => showTip(e, t.name, [
          `${t.status} · ${t.kind === 'fixture' ? 'recorded data' : t.kind === 'live' ? 'live account' : 'unit'}`,
          t.seconds !== null && t.seconds !== undefined ? `${t.seconds.toFixed(2)} s` : 'time not reported',
          prev && !before.has(t.name) ? 'new since last refresh' : '']));
        led.addEventListener('mouseleave', hideTip);
        leds.append(led);
        n++;
      }
      row.append(label, leds);
      wall.append(row);
    }
    $('#tested-at').textContent = d.testedAt ? `Results from the test run started ${d.testedAt}. Hover a light for its name.` : 'No test run recorded yet.';
    drawGrowth($('#growth'), d.growth || []);
    const slow = $('#slow');
    slow.replaceChildren();
    const top = tests.filter((t) => t.seconds).sort((a, b) => b.seconds - a.seconds).slice(0, 8);
    const max = top.length ? top[0].seconds : 1;
    for (const t of top) {
      const li = el('li');
      const bar = el('span', 'bar');
      const fill = el('i');
      fill.style.width = (t.seconds / max) * 100 + '%';
      bar.append(fill);
      li.append(el('span', 'n', t.name), el('span', 's', t.seconds.toFixed(1) + ' s'), bar);
      li.title = t.name;
      slow.append(li);
    }
  }

  function drawGrowth(host, rows) {
    host.replaceChildren();
    const pts = rows.filter((r) => r.tests > 0);
    if (pts.length < 2) { host.append(el('p', 'empty', 'Not enough history yet.')); return; }
    const W = Math.max(280, host.clientWidth || 480), H = 180, L = 36, R = 44, T = 10, B = 24;
    const t0 = new Date(pts[0].date).getTime(), t1 = new Date(pts[pts.length - 1].date).getTime();
    const maxY = Math.ceil(Math.max(...pts.map((p) => p.tests)) / 50) * 50;
    const x = (p) => L + ((new Date(p.date).getTime() - t0) / Math.max(1, t1 - t0)) * (W - L - R);
    const y = (v) => T + (1 - v / maxY) * (H - T - B);
    const svg = svgEl('svg', { viewBox: `0 0 ${W} ${H}`, role: 'img', 'aria-label': `Tests grew from ${pts[0].tests} to ${pts[pts.length - 1].tests}` });
    for (let v = 0; v <= maxY; v += maxY / 4) {
      svg.append(svgEl('line', { class: 'grid', x1: L, x2: W - R, y1: y(v), y2: y(v) }));
      const lab = svgEl('text', { x: L - 6, y: y(v) + 4, 'text-anchor': 'end' });
      lab.textContent = Math.round(v);
      svg.append(lab);
    }
    const day = (p) => new Date(p.date).toLocaleDateString(undefined, { month: 'short', day: 'numeric' });
    [pts[0], pts[pts.length - 1]].forEach((p, i) => {
      const lab = svgEl('text', { x: x(p), y: H - 6, 'text-anchor': i ? 'end' : 'start' });
      lab.textContent = day(p);
      svg.append(lab);
    });
    // Step line: the count only changes at a commit.
    let dPath = `M${x(pts[0])},${y(pts[0].tests)}`;
    for (let i = 1; i < pts.length; i++) dPath += `H${x(pts[i])}V${y(pts[i].tests)}`;
    const last = pts[pts.length - 1];
    svg.append(svgEl('path', { class: 'area', d: `${dPath}V${y(0)}H${x(pts[0])}Z` }));
    const line = svgEl('path', { class: 'line', d: dPath });
    svg.append(line);
    svg.append(svgEl('circle', { class: 'end', cx: x(last), cy: y(last.tests), r: 4.5 }));
    const endLab = svgEl('text', { x: x(last) + 8, y: y(last.tests) + 4 });
    endLab.textContent = last.tests;
    endLab.style.fill = 'var(--text)';
    svg.append(endLab);
    host.append(svg);
    if (firstPaint && !reduceMotion) {
      const len = line.getTotalLength();
      line.style.strokeDasharray = len;
      line.style.strokeDashoffset = len;
      line.getBoundingClientRect();
      line.style.transition = 'stroke-dashoffset 1.4s ease-out';
      line.style.strokeDashoffset = 0;
    }
    const hit = svgEl('rect', { x: L, y: T, width: W - L - R, height: H - T - B, fill: 'transparent' });
    hit.addEventListener('mousemove', (e) => {
      const box = svg.getBoundingClientRect();
      const px = ((e.clientX - box.left) / box.width) * W;
      let best = pts[0];
      for (const p of pts) if (Math.abs(x(p) - px) < Math.abs(x(best) - px)) best = p;
      showTip(e, `${best.tests} tests`, [`${day(best)} · commit ${best.sha}`]);
    });
    hit.addEventListener('mouseleave', hideTip);
    svg.append(hit);
  }

  // --- Security --------------------------------------------------------------------
  const SEVERITIES = ['high', 'medium', 'low', 'info'];
  const STATUSES = ['fixed', 'mitigated', 'in-progress', 'open', 'accepted', 'planned'];
  function renderSecurity(d) {
    const all = (d.findings || []).filter((f) => ui.ms === 'all' || f.milestone === ui.ms);
    const table = $('#matrix');
    table.replaceChildren();
    const head = el('tr');
    head.append(el('th', '', ''));
    STATUSES.forEach((s) => head.append(el('th', '', s.replace('-', ' '))));
    const thead = el('thead');
    thead.append(head);
    const tbody = el('tbody');
    for (const sev of SEVERITIES) {
      const tr = el('tr');
      tr.append(el('th', '', sev));
      for (const st of STATUSES) {
        const count = all.filter((f) => f.severity === sev && f.status === st).length;
        const td = el('td', `c-${st}` + (count ? '' : ' zero'), count || '·');
        const key = `${sev}|${st}`;
        if (ui.cell === key) td.classList.add('is-on');
        if (count) {
          td.tabIndex = 0;
          td.setAttribute('role', 'button');
          td.setAttribute('aria-label', `${count} ${sev} severity, ${st}`);
          const pick = () => { ui.cell = ui.cell === key ? null : key; renderSecurity(current); };
          td.addEventListener('click', pick);
          td.addEventListener('keydown', (e) => { if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); pick(); } });
        }
        tr.append(td);
      }
      tbody.append(tr);
    }
    table.append(thead, tbody);

    const list = $('#findings');
    list.replaceChildren();
    const [cs, cst] = ui.cell ? ui.cell.split('|') : [null, null];
    const rank = (f) => SEVERITIES.indexOf(f.severity) * 10 + STATUSES.indexOf(f.status);
    const shown = all.filter((f) => !ui.cell || (f.severity === cs && f.status === cst))
      .sort((a, b) => (a.status === 'in-progress' || a.status === 'open' ? -1 : 0) - (b.status === 'in-progress' || b.status === 'open' ? -1 : 0) || rank(a) - rank(b));
    for (const f of shown) {
      const li = el('li', 'finding ' + f.severity);
      const body = el('div', 'body');
      const row1 = el('div', 'row1');
      const meta = el('span', 'meta');
      meta.append(el('span', 'pill plain', f.area), el('span', 'pill ' + f.status, f.status.replace('-', ' ')));
      if (f.commit) meta.append(el('span', 'pill plain mono', f.commit));
      row1.append(el('span', 'fid', f.id), el('span', 'title', f.title), meta);
      const how = el('p');
      how.append(el('b', '', f.kind === 'research' ? 'Attack researched: ' : f.kind === 'dependency' ? 'Dependency issue: ' : 'Found in review: '), document.createTextNode(f.technique));
      const fix = el('p');
      fix.append(el('b', '', 'Fix: '), document.createTextNode(f.fix));
      body.append(row1, how, fix);
      li.append(el('span', 'sev'), body);
      list.append(li);
    }
    if (!shown.length) list.append(el('li', 'empty', 'No findings match.'));
  }

  // --- Activity --------------------------------------------------------------------
  const TYPE_COLORS = { feat: 'var(--ok)', fix: 'var(--bad)', security: 'var(--amber)', docs: 'var(--info)', test: '#b48cff', build: '#5ec8d8', chore: 'var(--muted)', refactor: '#d88fc2' };
  const typeColor = (t) => TYPE_COLORS[t] || 'var(--idle)';
  function renderActivity(d) {
    const commits = (d.commits || []).filter((c) => c.date >= '2026-01-01');
    const host = $('#cadence');
    host.replaceChildren();
    const byDay = new Map();
    for (const c of commits) {
      if (!byDay.has(c.date)) byDay.set(c.date, {});
      const day = byDay.get(c.date);
      day[c.type] = (day[c.type] || 0) + 1;
    }
    const days = [...byDay.keys()].sort();
    if (!days.length) { host.append(el('p', 'empty', 'No commits this year.')); }
    else {
      const W = Math.max(280, host.clientWidth || 480), H = 180, L = 28, B = 24, T = 8;
      const max = Math.max(...days.map((k) => Object.values(byDay.get(k)).reduce((a, b) => a + b, 0)));
      const bw = Math.min(46, (W - L) / days.length);
      const svg = svgEl('svg', { viewBox: `0 0 ${W} ${H}`, role: 'img', 'aria-label': `Commits on ${days.length} days, up to ${max} a day` });
      const y = (v) => T + (1 - v / max) * (H - T - B);
      [0, Math.ceil(max / 2), max].forEach((v) => {
        svg.append(svgEl('line', { class: 'grid', x1: L, x2: W, y1: y(v), y2: y(v) }));
        const lab = svgEl('text', { x: L - 6, y: y(v) + 4, 'text-anchor': 'end' });
        lab.textContent = v;
        svg.append(lab);
      });
      days.forEach((k, i) => {
        let acc = 0;
        const x = L + i * bw + bw * 0.15;
        for (const [type, n] of Object.entries(byDay.get(k)).sort()) {
          const r = svgEl('rect', { x, width: bw * 0.7, y: y(acc + n), height: y(acc) - y(acc + n), rx: 2, fill: typeColor(type) });
          r.addEventListener('mousemove', (e) => showTip(e, k, Object.entries(byDay.get(k)).map(([t, c]) => `${t}: ${c}`)));
          r.addEventListener('mouseleave', hideTip);
          svg.append(r);
          acc += n;
        }
        if (i === 0 || i === days.length - 1 || days.length <= 8) {
          const lab = svgEl('text', { x: x + bw * 0.35, y: H - 6, 'text-anchor': 'middle' });
          lab.textContent = new Date(k + 'T12:00:00').toLocaleDateString(undefined, { month: 'short', day: 'numeric' });
          svg.append(lab);
        }
      });
      host.append(svg);
    }
    const legend = $('#type-legend');
    legend.replaceChildren();
    const types = [...new Set(commits.map((c) => c.type))].sort();
    for (const t of types) {
      const s = el('span');
      const sw = el('i', 'swatch');
      sw.style.background = typeColor(t);
      s.append(sw, document.createTextNode(t));
      legend.append(s);
    }

    const work = $('#work');
    work.replaceChildren();
    const busy = (d.work || []).filter((w) => w.changedFiles > 0 || w.commits > 0);
    if (!busy.length) work.append(el('p', 'empty', 'Nothing running in parallel right now.'));
    for (const w of busy) {
      const card = el('div', 'worker');
      const w1 = el('div', 'w1');
      const eq = el('span', 'eq');
      for (let i = 0; i < 4; i++) eq.append(el('i'));
      w1.append(eq, el('b', '', w.worker), el('span', '', `${w.commits} commit${w.commits === 1 ? '' : 's'} · ${w.changedFiles} file${w.changedFiles === 1 ? '' : 's'} changing`));
      card.append(w1);
      if (w.lastCommit) card.append(el('span', '', 'Last: ' + w.lastCommit));
      if (w.areas) card.append(el('span', 'areas', w.areas));
      work.append(card);
    }

    const list = $('#commits');
    list.replaceChildren();
    for (const c of (d.commits || []).slice(0, 12)) {
      const li = el('li');
      const type = el('span', 'type', c.type + (c.scope ? '' : ''));
      type.style.color = typeColor(c.type);
      li.append(el('span', 'sha', c.sha), type, el('span', 'subj', (c.scope ? c.scope + ': ' : '') + c.subject));
      li.title = `${c.sha} · ${fmtTime(c.time)}`;
      list.append(li);
    }
  }

  // --- Dependencies ----------------------------------------------------------------
  function renderDeps(d) {
    const body = $('#deps-table tbody');
    body.replaceChildren();
    for (const dep of d.dependencies || []) {
      const tr = el('tr');
      const v = dep.verdict || '';
      const cls = v === 'USE' ? 'use' : v.startsWith('USE') ? 'cond' : 'skip';
      const vt = el('td');
      vt.append(el('span', 'verdict ' + cls, v.toLowerCase()));
      tr.append(el('td', '', dep.name), el('td', 'pin', dep.pin), vt, el('td', 'pin', dep.audited));
      tr.title = dep.cves;
      body.append(tr);
    }
  }

  function renderNeeds(d) {
    const rows = d.needsYou || [];
    const open = rows.filter((r) => r.status !== 'done');
    const done = rows.filter((r) => r.status === 'done');
    $('#needs-count').textContent = open.length + ' open';
    $('#needs-count').classList.toggle('needs-hot', open.length > 0);
    const item = (r) => {
      const li = el('li', 'need ' + r.status);
      const head = el('div', 'need-head');
      head.append(el('span', 'need-kind', r.kind), el('span', 'need-area', r.area), el('span', 'need-since', r.since));
      if (r.status === 'waiting') head.append(el('span', 'need-state', 'waiting'));
      li.append(head, el('p', 'need-ask', r.ask), el('p', 'need-why', 'Unblocks: ' + r.unblocks));
      return li;
    };
    $('#needs-list').replaceChildren(...open.map(item));
    if (!open.length) $('#needs-list').append(el('li', 'need empty', 'Nothing is waiting on you.'));
    $('#needs-done').replaceChildren(...done.map(item));
    $('#needs-done-sum').textContent = 'Done (' + done.length + ')';
  }

  // --- Load loop -------------------------------------------------------------------
  function render(d) {
    const prev = current;
    current = d;
    $('#branch').textContent = d.branch || 'branch';
    $('#head').textContent = d.head || '—';
    renderSummary(d, prev);
    renderNeeds(d);
    renderRoadmap(d);
    renderTests(d, prev);
    renderSecurity(d);
    renderActivity(d);
    renderDeps(d);
    firstPaint = false;
  }

  function setLive(state, text) {
    const live = $('#live');
    live.classList.toggle('is-live', state === 'live');
    live.classList.toggle('is-stale', state === 'stale');
    $('#live-text').textContent = text;
  }

  function poll() {
    const script = document.createElement('script');
    script.src = 'data.js?t=' + Date.now();
    script.onload = () => {
      script.remove();
      const d = window.DEVBOARD;
      if (!d) return;
      const age = (Date.now() - new Date(d.generated).getTime()) / 60000;
      setLive(age < 2 ? 'live' : 'stale', `data from ${fmtTime(d.generated)}${age < 2 ? ' · live' : ''}`);
      if (!current || current.generated !== d.generated) render(d);
    };
    script.onerror = () => {
      script.remove();
      setLive('stale', 'no data.js yet');
      if (!current) $('#headline').textContent = 'No data yet. Run tools\\devboard\\refresh.ps1 to create it.';
    };
    document.body.append(script);
  }

  document.querySelectorAll('[data-kind]').forEach((b) => b.addEventListener('click', () => {
    ui.kind = b.dataset.kind;
    document.querySelectorAll('[data-kind]').forEach((x) => x.classList.toggle('is-on', x === b));
    if (current) renderTests(current, null);
  }));
  document.querySelectorAll('[data-ms]').forEach((b) => b.addEventListener('click', () => {
    ui.ms = b.dataset.ms;
    ui.cell = null;
    document.querySelectorAll('[data-ms]').forEach((x) => x.classList.toggle('is-on', x === b));
    if (current) renderSecurity(current);
  }));
  let resizeTimer = 0;
  window.addEventListener('resize', () => {
    clearTimeout(resizeTimer);
    resizeTimer = setTimeout(() => { if (current) { drawGrowth($('#growth'), current.growth || []); renderActivity(current); } }, 150);
  });

  poll();
  setInterval(poll, POLL_MS);
})();
