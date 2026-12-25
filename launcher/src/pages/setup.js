import { listen } from '@tauri-apps/api/event';
import { api, esc, icon, refreshIcons, toast, errText } from '../util.js';
import { t } from '../i18n.js';

// one listener for the session; the page being shown sets the handler
let nupHandler = null;
listen('nup-progress', (ev) => nupHandler && nupHandler(ev.payload));
const nupPct = (p) => (p && p.total ? Math.min(100, Math.floor((100 * p.done) / p.total)) : 0);
const nupMsg = (p) => (p && p.total ? t('setup.unpackingNup', { pct: nupPct(p) }) : t('setup.readingNup'));

const MAX_LOG = 600;

function dumpHtml(d) {
  return `
    <div class="candidate ${d.ok ? 'chosen' : ''}">
      <div class="row between"><h3>${esc(t('common.folder'))}</h3>${d.ok
        ? `<span class="chip ok">${icon('circle-check')}${esc(t('setup.willBeUsed'))}</span>`
        : `<span class="chip danger">${icon('circle-x')}${esc(t('setup.notUsable'))}</span>`}</div>
      <div class="path">${esc(d.path)}</div>
      ${d.version ? `<p><strong>${esc(t('setup.foundVersion', { version: d.version }))}</strong></p>` : ''}
      <ul class="checks">${d.checks.map((k) => `<li class="${k.ok ? 'ok' : 'bad'}">${icon(k.ok ? 'circle-check' : 'circle-x')}${esc(t(`setup.check.${k.id}`))}</li>`).join('')}</ul>
    </div>`;
}

function toolsHtml(tools) {
  if (!tools.length) return '';   // the AppImage brings its own
  const missing = tools.filter((tool) => !tool.ok);
  const tail = !missing.length
    ? t('setup.toolsAllFound')
    : missing.length === 1
      ? t('setup.toolsMissingOne')
      : t('setup.toolsMissingMany', { count: missing.length });
  return `
    <div class="card">
      <h2>${icon('list-checks')}${esc(t('setup.toolsTitle'))}</h2>
      <p class="dim">${esc(t('setup.toolsIntro') + tail)}</p>
      <div class="tools">
        ${tools.map((tool) => `<span class="${tool.ok ? 'ok' : 'bad'}">${icon(tool.ok ? 'circle-check' : 'circle-x')} ${esc(tool.name)}</span><span class="${tool.ok ? 'faint' : 'dim'}">${esc(tool.ok ? tool.found : tool.hint)}</span>`).join('')}
      </div>
    </div>`;
}

function stepsHtml(s) {
  const p = s.progress;
  const running = p.state === 'running';
  const pct = p.total ? Math.floor((100 * p.done) / p.total) : 0;
  const message = p.message ? errText(p.message) : '';
  const label = s.complete ? t('setup.checkAgain') : s.steps.some((x) => x.state === 'done') ? t('setup.continueSetup') : t('setup.setUp');
  const stepIcon = (x) => (x.state === 'done' ? 'circle-check' : x.state === 'running' ? 'loader-circle' : 'circle');
  return `
    <div class="card" id="steps-card">
      <h2>${icon('hammer')}${esc(t('setup.setUp'))}</h2>
      ${s.built_version ? `<p class="dim">${esc(t('setup.builtVersion', { version: s.built_version }))}</p>` : ''}
      <div class="stack">
        <ul class="steps">${s.steps.map((x) => `<li class="${x.state}">${icon(stepIcon(x), x.state === 'running' ? 'spin' : '')}${esc(t(`setup.step.${x.id}`))}</li>`).join('')}</ul>
        ${running ? `<progress max="100" value="${pct}"></progress>
          <p class="faint">${esc(t('setup.progressDone', { done: p.done, total: p.total }) + t('setup.pauseHint'))}</p>` : ''}
        ${p.state === 'error' ? `<div class="banner danger">${icon('circle-x')}<div style="white-space: pre-wrap">${esc(message)}</div></div>` : ''}
        ${p.state === 'cancelled' || p.state === 'done' ? `<p class="dim">${esc(message)}</p>` : ''}
        ${!running && !s.complete && p.state !== 'error' ? `<p class="faint">${esc(t('setup.firstRunHint', { jobs: s.jobs }))}</p>` : ''}
        <div class="row">
          ${running
            ? `<button class="btn" id="setup-cancel">${icon('circle-x')}${esc(t('setup.pause'))}</button>`
            : `<button class="btn ${s.complete ? '' : 'primary'}" id="setup-run">${icon('hammer')}${esc(label)}</button>`}
          ${s.complete && !running ? `<button class="btn primary" id="to-play">${icon('play')}${esc(t('setup.goToPlay'))}</button>` : ''}
          <button class="btn quiet" id="open-log">${icon('file-text')}${esc(t('setup.openFullLog'))}</button>
        </div>
      </div>
    </div>`;
}

export async function render(el, ctx) {
  const [cfg, ov] = await Promise.all([api('get_config'), api('get_overview')]);
  let path = cfg.dump_dir || '';
  let saved = path;
  let report = null;
  let status = null;
  let log = [];
  let nupBusy = false;
  let nupProgress = null;
  const refresh = async () => {
    report = path ? await api('validate_dump', { path }) : null;
    status = await api('setup_status');
    log = status.log.slice();
  };
  await refresh();

  function drawLog() {
    const box = el.querySelector('#log');
    if (!box) return;
    const atEnd = box.scrollTop + box.clientHeight >= box.scrollHeight - 8;
    box.textContent = log.join('\n');
    if (atEnd) box.scrollTop = box.scrollHeight;
  }

  function bindSteps() {
    el.querySelector('#setup-run')?.addEventListener('click', async () => {
      try {
        log = [];
        drawLog();
        await api('start_setup');
      } catch (e) {
        toast(errText(e), 'error');
      }
    });
    el.querySelector('#setup-cancel')?.addEventListener('click', () => api('cancel_setup'));
    el.querySelector('#to-play')?.addEventListener('click', () => ctx.go('play'));
    el.querySelector('#open-log')?.addEventListener('click', () => api('open_path', { which: 'setupLog' }).catch((e) => toast(errText(e), 'error')));
  }

  function draw() {
    const ok = report && report.ok;
    if (!ov.repo_ok) {
      el.innerHTML = `<div class="page"><div class="hero"><h1>${esc(t('setup.title'))}</h1></div>
        <div class="banner danger">${icon('circle-x')}<div>${esc(t('play.problemRepo'))}</div></div></div>`;
      refreshIcons();
      return;
    }
    el.innerHTML = `
      <div class="page">
        <div class="hero">
          <h1>${esc(ctx.firstRun ? t('setup.titleFirstRun') : t('setup.title'))}</h1>
          <p class="dim">${esc(t('setup.intro'))}</p>
        </div>

        <div class="card">
          <h2>${icon('folder-search')}${esc(t('setup.yourDump'))}</h2>
          <div class="stack">
            <div class="row">
              <input type="text" id="path" spellcheck="false" placeholder="${esc(t('setup.pathPlaceholder'))}" value="${esc(path)}" />
              <button class="btn" id="browse" ${nupBusy ? 'disabled' : ''}>${icon('folder-open')}${esc(t('common.browse'))}</button>
              <button class="btn" id="browse-nup" ${nupBusy ? 'disabled' : ''}>${icon('file-archive')}${esc(t('setup.nup'))}</button>
            </div>
            ${nupBusy ? `<p class="dim" id="nup-msg">${esc(nupMsg(nupProgress))}</p><progress max="100" value="${nupPct(nupProgress)}"></progress>
              <div class="row"><button class="btn quiet" id="nup-cancel">${esc(t('common.cancel'))}</button></div>` : ''}
            <p class="faint">${esc(t('setup.nupHint'))}</p>
            <p class="faint">${esc(t('setup.dumpHint'))}</p>
          </div>
        </div>

        ${report ? dumpHtml(report) : ''}

        <div class="row">
          <button class="btn ${ok && saved !== path ? 'primary' : ''}" id="use" ${ok && status.progress.state !== 'running' ? '' : 'disabled'}>${icon('circle-check')}${esc(t('setup.useFiles'))}</button>
        </div>

        ${toolsHtml(status.tools)}
        ${ok && saved === path ? stepsHtml(status) : ''}

        <div class="card">
          <h2>${icon('terminal')}${esc(t('setup.log'))}</h2>
          <div class="logbox" id="log"></div>
        </div>
      </div>`;
    refreshIcons();
    drawLog();
    const input = el.querySelector('#path');
    const check = async () => {
      path = input.value.trim();
      report = path ? await api('validate_dump', { path }) : null;
      draw();
    };
    input.addEventListener('change', check);
    input.addEventListener('keydown', (e) => e.key === 'Enter' && check());
    el.querySelector('#browse').addEventListener('click', async () => {
      const picked = await api('pick_folder', { title: t('setup.chooseDumpTitle'), start: input.value || null });
      if (picked) {
        input.value = picked;
        check();
      }
    });
    el.querySelector('#browse-nup').addEventListener('click', async () => {
      const picked = await api('pick_nup');
      if (!picked) return;
      nupBusy = true;
      nupProgress = null;
      draw();
      try {
        path = await api('import_nup', { path: picked });
        report = await api('validate_dump', { path });
      } catch (e) {
        toast(errText(e), 'error');
      }
      nupBusy = false;
      draw();
    });
    el.querySelector('#nup-cancel')?.addEventListener('click', () => api('cancel_setup'));
    el.querySelector('#use').addEventListener('click', async () => {
      try {
        const config = await api('get_config');
        await api('save_config', { config: { ...config, dump_dir: path } });
        saved = path;
        status = await api('setup_status');
        toast(t('setup.filesSaved'), 'ok');
        draw();
      } catch (e) {
        toast(errText(e), 'error');
      }
    });
    bindSteps();
  }

  nupHandler = (p) => {
    nupProgress = p;
    const msg = el.querySelector('#nup-msg');
    if (msg) {
      msg.textContent = nupMsg(p);
      const bar = msg.nextElementSibling;
      if (bar) bar.value = nupPct(p);
    }
  };
  ctx.onLog((lines) => {
    log.push(...lines);
    if (log.length > MAX_LOG) log = log.slice(log.length - MAX_LOG);
    drawLog();
  });
  ctx.onSetup(async (p) => {
    status = { ...(await api('setup_status')), progress: p };
    const card = el.querySelector('#steps-card');
    if (card) {
      card.outerHTML = stepsHtml(status);
      refreshIcons();
      bindSteps();
    } else {
      draw();
    }
  });
  draw();
}
