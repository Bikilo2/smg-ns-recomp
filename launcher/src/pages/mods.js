import { api, esc, icon, refreshIcons, toast, errText } from '../util.js';
import { t } from '../i18n.js';

// kept here so they survive a change of page while an import runs
let busy = false;
let result = null;
let redraw = null; // of the latest visit: it reads the list again and draws, if the tab is still open

export async function render(el) {
  let mods = await api('list_mods');

  function draw() {
    const rows = mods.map((m, i) => `
          <div class="field">
            <label class="name">${esc(m.name)}<span class="hint">${esc(m.files ? t('mods.files', { count: m.files }) : t('mods.noFiles'))}</span></label>
            <div class="control"><label class="switch"><input type="checkbox" data-mod="${i}" ${m.enabled ? 'checked' : ''}></label></div>
          </div>`).join('');
    el.innerHTML = `
      <div class="page">
        <div class="hero"><h1>${esc(t('mods.title'))}</h1></div>
        <div class="card">
          <h2>${icon('package')}${esc(t('mods.installed'))}</h2>
          ${rows || `<p class="faint">${esc(t('mods.none'))}</p>`}
          <div class="row wrap" style="margin-top: var(--space-4)">
            <button class="btn primary" id="import-mod" ${busy ? 'disabled' : ''}>${icon(busy ? 'loader-circle' : 'file-up', busy ? 'spin' : '')}${esc(t(busy ? 'mods.importing' : 'mods.import'))}</button>
            <button class="btn" id="open-mods">${icon('folder-open')}${esc(t('mods.open'))}</button>
            <button class="btn quiet" id="reload-mods">${icon('refresh-cw')}${esc(t('mods.reload'))}</button>
          </div>
        </div>
        ${result && result.left.length ? `<div class="banner">${icon('triangle-alert')}<div>${esc(t('mods.left', { name: result.name, count: result.left.length }))}
          <details><summary>${esc(t('mods.leftList'))}</summary>${result.left.map((f) => `<div class="faint">${esc(f)}</div>`).join('')}</details></div></div>` : ''}
        ${((result && result.notes) || []).map((n) => `<div class="banner">${icon('info')}<div>${esc(t(`mods.note.${n}`))}</div></div>`).join('')}
        ${result && result.extra ? `<div class="banner">${icon('info')}<div>${esc(t('mods.extra', { count: result.extra }))}</div></div>` : ''}
        <div class="banner">${icon('info')}<div>${esc(t('mods.help'))}</div></div>
      </div>`;
    refreshIcons();
    const reload = async () => {
      mods = await api('list_mods');
      draw();
    };
    el.querySelector('#import-mod').addEventListener('click', async () => {
      busy = true;
      result = null;
      draw();
      try {
        const done = await api('import_mod', { title: t('mods.pick') });
        if (done) {
          result = done;
          toast(t('mods.imported', { name: done.name, count: done.written }));
        }
      } catch (e) {
        toast(errText(e), 'error');
      }
      busy = false;
      redraw();
    });
    el.querySelector('#open-mods').addEventListener('click', () => api('open_path', { which: 'modsDir' }).catch((e) => toast(errText(e), 'error')));
    el.querySelector('#reload-mods').addEventListener('click', reload);
    el.querySelectorAll('[data-mod]').forEach((box) =>
      box.addEventListener('change', async () => {
        try {
          await api('set_mod', { name: mods[box.dataset.mod].name, enabled: box.checked });
        } catch (e) {
          toast(errText(e), 'error');
        }
        reload();
      }),
    );
  }

  // every page is drawn into the same element, so ask whether this one is still on it
  redraw = async () => {
    mods = await api('list_mods');
    if (el.querySelector('#import-mod')) draw();
  };
  draw();
}
