import { api, esc, icon, refreshIcons, toast, errText } from '../util.js';
import { t } from '../i18n.js';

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
            <button class="btn" id="open-mods">${icon('folder-open')}${esc(t('mods.open'))}</button>
            <button class="btn quiet" id="reload-mods">${icon('refresh-cw')}${esc(t('mods.reload'))}</button>
          </div>
        </div>
        <div class="banner">${icon('info')}<div>${esc(t('mods.help'))}</div></div>
      </div>`;
    refreshIcons();
    const reload = async () => {
      mods = await api('list_mods');
      draw();
    };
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

  draw();
}
