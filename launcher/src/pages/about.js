import { getVersion } from '@tauri-apps/api/app';
import { api, esc, icon, refreshIcons, toast, errText } from '../util.js';
import { t } from '../i18n.js';
import { upd, checkNow, available } from '../update.js';

/** Release notes as light HTML: headings, lists, bold and code. Everything is escaped first. */
function notesHtml(md) {
  const inline = (s) => esc(s)
    .replace(/\*\*(.+?)\*\*/g, '<strong>$1</strong>')
    .replace(/`([^`]+)`/g, '<code>$1</code>')
    .replace(/\[([^\]]+)\]\([^)]+\)/g, '$1');
  let html = '';
  let list = false;
  for (const raw of md.split('\n')) {
    const l = raw.trim();
    const item = l.match(/^[-*]\s+(.*)$/);
    if (item && !list) (html += '<ul>'), (list = true);
    if (!item && list) (html += '</ul>'), (list = false);
    if (item) html += `<li>${inline(item[1])}</li>`;
    else if (/^#+\s/.test(l)) html += `<p><strong>${inline(l.replace(/^#+\s*/, ''))}</strong></p>`;
    else if (l) html += `<p>${inline(l)}</p>`;
  }
  return html + (list ? '</ul>' : '');
}

function updateCard(cfg) {
  const c = upd.check;
  const s = upd.status;
  const running = s.state === 'running';
  const banner = (kind, name, text) => `<div class="banner ${kind}">${icon(name)}<div>${esc(text)}</div></div>`;
  let body;
  if (s.state === 'done') {
    body = banner('ok', 'circle-check', t('about.installed', { version: s.version }))
      + (s.rebuild ? banner('warn', 'hammer', t('about.rebuildNeeded')) : '')
      + (s.after_restart ? banner('ok', 'hammer', t('about.rebuildAfterRestart')) : '')
      + (s.launcher ? banner('warn', 'terminal', t('about.launcherRebuild')) : '')
      + `<div class="row"><button class="btn primary" id="restart">${icon('rotate-cw')}${esc(t('about.restartLauncher'))}</button></div>`;
  } else if (running) {
    body = `<p class="dim">${esc(t('about.updating'))}</p><progress></progress>`;
  } else {
    const error = s.state === 'error' ? banner('danger', 'circle-x', errText(s.message)) : '';
    if (available()) {
      const r = c.latest;
      body = `<p><strong>${esc(t('about.available', { version: r.version }))}</strong></p>
        ${r.notes ? `<div class="notes">${notesHtml(r.notes)}</div>` : ''}
        ${error}
        <div class="row"><button class="btn primary" id="update">${icon('download')}${esc(t('about.updateTo', { version: r.version }))}</button></div>`;
    } else {
      const line = upd.checking ? t('about.checking')
        : upd.error ? upd.error
          : !c ? t('about.notChecked')
            : !c.package ? t('about.checkout')
              : !c.latest ? t('about.noRelease')
                : t('about.latest', { version: c.current });
      body = `<p class="dim">${esc(line)}</p>${error}`;
    }
  }
  return `
    <div class="card" id="updates">
      <h2>${icon('circle-arrow-up')}${esc(t('about.updates'))}</h2>
      <div class="stack">${body}</div>
      <div class="row wrap update-foot">
        <button class="btn" id="check" ${upd.checking || running ? 'disabled' : ''}>${icon('refresh-cw')}${esc(t('about.checkNow'))}</button>
        <label class="switch"><input type="checkbox" id="auto" ${cfg.skip_update_check ? '' : 'checked'}> ${esc(t('about.checkOnStart'))}</label>
      </div>
    </div>`;
}

export async function render(el) {
  let version = '';
  try {
    version = await getVersion();
  } catch {
    version = 'dev';
  }
  let cfg = await api('get_config');
  upd.status = await api('update_status');

  function draw() {
  el.innerHTML = `
    <div class="page">
      <div class="hero">
        <h1>${esc(t('about.title'))}</h1>
        <p class="dim">${esc(t('about.intro'))}</p>
      </div>
      ${updateCard(cfg)}
      <div class="card">
        <h2>${icon('info')}${esc(t('about.reportTitle'))}</h2>
        <p class="dim">${esc(t('about.reportHint'))}</p>
        <div class="row wrap">
          <button class="btn" id="report">${icon('file-text')}${esc(t('about.reportStart'))}</button>
          <button class="btn quiet" data-open="reports">${icon('folder-open')}${esc(t('about.reportOpen'))}</button>
        </div>
      </div>
      <div class="card">
        <h2>${icon('info')}${esc(t('brand.name'))} ${esc(t('about.launcherWord'))}</h2>
        <dl class="kv">
          <dt>${esc(t('about.version'))}</dt><dd>${esc(version)}</dd>
          <dt>${esc(t('about.licence'))}</dt><dd>GPL-3.0-or-later</dd>
          <dt>${esc(t('about.builtWith'))}</dt><dd>Tauri 2, Lucide icons (ISC)</dd>
          <dt>${esc(t('about.credits'))}</dt><dd>${esc(t('about.creditsText'))}</dd>
        </dl>
        <div class="row" style="margin-top: var(--space-4)">
          <button class="btn" id="project">${icon('folder-open')}${esc(t('about.project'))}</button>
          <span class="faint">github.com/Bikilo2/smg-ns-recomp</span>
        </div>
      </div>
      <div class="banner warn">
        ${icon('triangle-alert')}
        <div>${esc(t('about.legal'))}</div>
      </div>
    </div>`;
    refreshIcons();
    const fail = (e) => toast(errText(e), 'error');
    el.querySelectorAll('[data-open]').forEach((b) =>
      b.addEventListener('click', () => api('open_path', { which: b.dataset.open }).catch(fail)),
    );
    el.querySelector('#check').addEventListener('click', () => checkNow());
    el.querySelector('#auto').addEventListener('change', async (ev) => {
      cfg = { ...(await api('get_config')), skip_update_check: !ev.target.checked };
      await api('save_config', { config: cfg }).catch(fail);
    });
    el.querySelector('#update')?.addEventListener('click', () => api('start_update', { release: upd.check.latest }).catch(fail));
    el.querySelector('#restart')?.addEventListener('click', () => api('restart_launcher').catch(fail));
    el.querySelector('#project').addEventListener('click', () => api('open_project_page').catch(fail));
    el.querySelector('#report').addEventListener('click', () =>
      api('start_report').then(() => toast(t('about.reportStarted'), '', 8000)).catch(fail),
    );
  }

  // redraw on update events while this page is shown
  const listener = () => {
    if (!el.querySelector('#updates')) upd.listeners.delete(listener);
    else draw();
  };
  upd.listeners.add(listener);
  draw();
}
