import { api, esc, icon, refreshIcons, toast, errText } from '../util.js';
import { t } from '../i18n.js';

const hex = (c) => '0x' + (c >>> 0).toString(16).toUpperCase().padStart(8, '0');
const codeText = (s) => (s.code === null || s.code === undefined ? t('play.noExitCode') : t('play.codeWithHex', { code: s.code, hex: hex(s.code) }));

function statusChip(s) {
  if (s.state === 'running') return `<span class="chip warn">${icon('loader-circle', 'spin')}${esc(t('play.running'))}</span>`;
  if (s.state === 'exited') {
    return s.crashed
      ? `<span class="chip danger">${icon('circle-alert')}${esc(t('play.crashed', { code: codeText(s) }))}</span>`
      : `<span class="chip ok">${icon('circle-check')}${esc(t('play.exited', { code: codeText(s) }))}</span>`;
  }
  return `<span class="chip">${esc(t('play.ready'))}</span>`;
}

function reportHtml(s) {
  if (s.state !== 'exited') return '';
  return `
    <div class="card">
      <h2>${icon(s.crashed ? 'circle-alert' : 'file-text')}${esc(t(s.crashed ? 'play.reportCrashed' : 'play.reportClean'))}</h2>
      <div class="row wrap">
        <button class="btn" data-open="gameLog">${icon('file-text')}smg_boot.log</button>
        <button class="btn" data-open="output">${icon('file-text')}output.txt</button>
        <button class="btn primary" id="record">${icon('file-text')}${esc(t('play.recordReport'))}</button>
        ${s.report ? `<button class="btn" data-open="reports">${icon('folder-open')}${esc(t('about.reportOpen'))}</button>` : ''}
      </div>
      ${s.report ? `<p class="dim" style="margin-top: var(--space-4)">${esc(t('play.reportSaved'))}</p><div class="path">${esc(s.report)}</div>` : ''}
    </div>`;
}

export async function render(el, ctx) {
  const [cfg, ov, setup] = await Promise.all([api('get_config'), api('get_overview'), api('setup_status')]);
  const dump = cfg.dump_dir ? await api('validate_dump', { path: cfg.dump_dir }) : null;
  let status = await api('game_status');
  let steam = await api('steam_status').catch(() => ({ available: false }));
  let addingSteam = false;

  function draw() {
    const running = status.state === 'running';
    const problems = [];
    if (!ov.repo_ok) problems.push(t('play.problemRepo'));
    else if (!dump) problems.push(t('play.problemNoDump'));
    else if (!dump.ok) problems.push(t('play.problemBadDump', { path: dump.path }));
    else if (setup.progress.state === 'running') problems.push(t('play.problemSetupRunning'));
    else if (!setup.complete) problems.push(t(setup.updated ? 'update.setupNeeded' : 'play.problemSetupUnfinished'));
    const ready = problems.length === 0;

    el.innerHTML = `
      <div class="page">
        <div class="hero">
          <h1>${esc(t('play.title'))}</h1>
          <p class="dim lead">${esc(t('play.intro'))}</p>
        </div>
        ${problems.map((p) => `<div class="banner danger">${icon('circle-x')}<div>${esc(p)}</div></div>`).join('')}
        ${problems.length && ov.repo_ok ? `<div><button class="btn primary" id="to-setup">${icon(dump?.ok ? 'hammer' : 'folder-open')}${esc(t(dump?.ok ? 'play.openSetup' : 'play.chooseFiles'))}</button></div>` : ''}

        <div class="row wrap">
          <button class="btn primary big" id="play" ${ready && !running ? '' : 'disabled'}>${icon('play')}${esc(t(running ? 'play.running' : 'play.title'))}</button>
          ${statusChip(status)}
        </div>
        <div class="banner love">${icon('heart')}<div>${esc(t('play.supportOfficial'))}</div></div>
        ${reportHtml(status)}

        <div class="card">
          <h2>${icon('hard-drive')}${esc(t('play.install'))}</h2>
          <dl class="kv">
            <dt>${esc(t('play.gameFiles'))}</dt>
            <dd>${dump ? `<div class="path">${esc(dump.path)}</div>` : `<span class="faint">${esc(t('common.notSet'))}</span>`}</dd>
            <dt>${esc(t('play.gameVersion'))}</dt>
            <dd>${dump?.version ? esc(dump.version) : `<span class="faint">${esc(t('common.notSet'))}</span>`}${ov.built_version && ov.built_version !== dump?.version ? `<div class="faint">${esc(t('setup.builtVersion', { version: ov.built_version }))}</div>` : ''}</dd>
            <dt>${esc(t('play.setup'))}</dt>
            <dd>${setup.complete ? esc(t('common.complete')) : `<span class="faint">${esc(t('common.notStarted'))}</span>`}</dd>
            <dt>smg_boot</dt>
            <dd>${ov.exe_exists ? esc(t('common.built')) : `<span class="faint">${esc(t('common.notBuiltYet'))}</span>`}<div class="path">${esc(ov.exe)}</div></dd>
            <dt>${esc(t('play.runFolder'))}</dt>
            <dd><div class="path">${esc(ov.run_dir)}</div></dd>
            <dt>${esc(t('play.saves'))}</dt>
            <dd><div class="path">${esc(ov.save_dir)}</div></dd>
          </dl>
          <div class="row wrap" style="margin-top: var(--space-4)">
            <button class="btn" data-open="runDir">${icon('folder-open')}${esc(t('play.openRunFolder'))}</button>
            <button class="btn" data-open="saveDir">${icon('save')}${esc(t('play.openSaveFolder'))}</button>
            <button class="btn" id="backup-save" title="${esc(t('play.backupSaveHint'))}">${icon('archive')}${esc(t('play.backupSave'))}</button>
            <button class="btn" id="restore-save" title="${esc(t('play.restoreSaveHint'))}" ${running ? 'disabled' : ''}>${icon('archive-restore')}${esc(t('play.restoreSave'))}</button>
            <button class="btn" id="import-saves" title="${esc(t('play.importSavesHint'))}" ${running ? 'disabled' : ''}>${icon('file-up')}${esc(t('play.importSaves'))}</button>
            ${steam.available ? `<button class="btn" id="add-steam" title="${esc(t('play.addToSteamHint'))}" ${setup.complete && dump?.ok && !addingSteam ? '' : 'disabled'}>${icon(addingSteam ? 'loader-circle' : 'gamepad-2', addingSteam ? 'spin' : '')}${esc(t(steam.added ? 'play.updateSteam' : 'play.addToSteam'))}</button>` : ''}
          </div>
        </div>

        <div class="card">
          <h2>${icon('gamepad-2')}${esc(t('play.controls'))}</h2>
          <dl class="kv">
            <dt>${esc(t('play.controlPad'))}</dt><dd>${esc(t('play.controlPadDesc'))}</dd>
            <dt>${esc(t('play.controlMouse'))}</dt><dd>${esc(t('play.controlMouseDesc'))}</dd>
          </dl>
        </div>
      </div>`;
    refreshIcons();
    el.querySelector('#play')?.addEventListener('click', () => api('play').catch((e) => toast(errText(e), 'error')));
    el.querySelector('#to-setup')?.addEventListener('click', () => ctx.go('setup'));
    el.querySelectorAll('[data-open]').forEach((b) =>
      b.addEventListener('click', () => api('open_path', { which: b.dataset.open }).catch((e) => toast(errText(e), 'error'))),
    );
    el.querySelector('#record')?.addEventListener('click', () =>
      api('start_report').then(() => toast(t('play.recordStarted'), '', 8000)).catch((e) => toast(errText(e), 'error')),
    );
    // a backup comes back the same way a save from elsewhere comes in
    const takeSave = async (title, start, done) => {
      const folder = await api('pick_folder', { title: t(title), start });
      if (!folder) return;
      try {
        const old = await api('import_saves', { path: folder });
        toast(`${t(done)} ${old}`, 'ok', 12000);
      } catch (e) {
        toast(errText(e), 'error');
      }
    };
    el.querySelector('#import-saves').addEventListener('click', () => takeSave('play.importSavesTitle', null, 'play.importDone'));
    el.querySelector('#restore-save').addEventListener('click', () => takeSave('play.restoreSaveTitle', ov.backups_dir, 'play.restoreDone'));
    el.querySelector('#backup-save').addEventListener('click', () =>
      api('backup_save').then((dir) => toast(`${t('play.backupDone')} ${dir}`, 'ok', 12000)).catch((e) => toast(errText(e), 'error')),
    );
    el.querySelector('#add-steam')?.addEventListener('click', async () => {
      addingSteam = true;
      draw();
      try {
        const added = await api('add_to_steam', {
          title: t('play.addToSteam'), question: t('play.steamClose'), ok: t('play.steamCloseOk'), cancel: t('common.cancel'),
        });
        if (added) {
          const note = added.flatpak ? ` ${t('play.steamFlatpak', { command: added.flatpak })}` : '';
          toast(t(added.updated ? 'play.steamUpdated' : 'play.steamAdded') + note, 'ok', added.flatpak ? 30000 : 0);
        }
      } catch (e) {
        toast(errText(e), 'error');
      }
      steam = await api('steam_status').catch(() => steam);
      addingSteam = false;
      draw();
    });
  }

  ctx.onStatus((s) => {
    status = s;
    draw();
  });
  draw();
}
