import { api, esc, icon, refreshIcons, toast, errText } from '../util.js';
import { t, listLangs, setLang } from '../i18n.js';

const SECTIONS = [
  { title: 'settings.sec.launcher', icon: 'wrench', fields: [
    { id: 'lang', type: 'language', label: 'settings.lang.label', hint: 'settings.lang.hint' },
    { id: 'minimize_on_play', type: 'toggle', label: 'settings.minimizeOnPlay.label' },
    { id: 'discord_app_id', type: 'text', label: 'settings.discordAppId.label', hint: 'settings.discordAppId.hint', placeholder: 'settings.discordAppId.placeholder' },
  ] },
  { title: 'settings.sec.graphics', icon: 'monitor', fields: [
    { id: 'resolution', type: 'select', label: 'settings.resolution.label', hint: 'settings.resolution.hint',
      options: [['', '1920x1080'], ['auto', 'settings.resolution.auto'], ['1440p', '2560x1440'], ['2160p', '3840x2160 (4K)'],
        ['1080p-21:9', '2560x1080 (21:9)'], ['1440p-21:9', '3440x1440 (21:9)'], ['1600p-24:10', '3840x1600 (24:10)'],
        ['1080p-32:9', 'settings.resolution.superwide']] },
  ] },
  { title: 'settings.sec.saves', icon: 'archive', fields: [
    { id: 'autosave_minutes', type: 'select', label: 'settings.autosave.label', hint: 'settings.autosave.hint',
      options: [['', '-'], ['1', '1 min'], ['5', '5 min'], ['10', '10 min'], ['15', '15 min'], ['30', '30 min']] },
    { id: 'autosave_keep', type: 'select', label: 'settings.autosaveKeep.label', hint: 'settings.autosaveKeep.hint',
      options: [['5', '5'], ['', '10'], ['20', '20'], ['50', '50']] },
  ] },
  { title: 'settings.sec.diagnostics', icon: 'terminal', fields: [
    { id: 'show_fps', type: 'toggle', label: 'settings.fps.label', hint: 'settings.fps.hint' },
    { id: 'trace_vulkan', type: 'toggle', label: 'settings.trace.label', hint: 'settings.trace.hint' },
    { id: 'validation', type: 'toggle', label: 'settings.validation.label', hint: 'settings.validation.hint' },
  ] },
];

export async function render(el, ctx) {
  let saved = await api('get_config');
  if (!saved.lang) saved.lang = document.documentElement.lang.slice(0, 2);
  let model = { ...saved };
  const dirty = () => Object.keys(model).filter((k) => model[k] !== saved[k]).length;
  const barText = (n) => (n ? (n > 1 ? t('common.unsavedMany', { count: n }) : t('common.unsavedOne')) : t('common.noChanges'));

  const control = (f) => {
    if (f.type === 'toggle') return `<label class="switch"><input type="checkbox" data-f="${f.id}" ${model[f.id] ? 'checked' : ''}></label>`;
    if (f.type === 'select') return `<select data-f="${f.id}">${f.options.map(([v, name]) => `<option value="${esc(v)}" ${v === (model[f.id] ?? '') ? 'selected' : ''}>${esc(name.startsWith('settings.') ? t(name) : name)}</option>`).join('')}</select>`;
    if (f.type === 'language') return `<select data-f="${f.id}">${listLangs().map((l) => `<option value="${esc(l.code)}" ${l.code === model[f.id] ? 'selected' : ''}>${esc(l.name)}</option>`).join('')}</select>`;
    return `<input type="text" data-f="${f.id}" spellcheck="false" placeholder="${esc(t(f.placeholder))}" value="${esc(model[f.id])}">`;
  };

  let figure = await api('amiibo_status');

  async function amiibo(action) {
    try {
      if (action === 'open') await api('open_path', { which: 'amiiboDir' });
      else if (await api('amiibo_choose', { title: t('settings.amiibo.pick') })) {
        figure = await api('amiibo_status');
        draw();
      }
    } catch (e) {
      toast(errText(e), 'error');
    }
  }

  function draw() {
    const n = dirty();
    el.innerHTML = `
      <div class="page">
        <div class="hero"><h1>${esc(t('settings.title'))}</h1></div>
        <div class="card"><h2>${icon('nfc')}amiibo</h2>
          <div class="field">
            <label class="name">${esc(t('settings.amiibo.label'))}<span class="hint">${esc(t('settings.amiibo.hint'))}</span></label>
            <div class="control" style="flex-direction:column;align-items:flex-end;gap:10px">
              <div class="dim">${esc(figure ?? t('settings.amiibo.none'))}</div>
              <div class="row">
                <button class="btn" data-amiibo="choose">${icon('file-up')}${esc(t('settings.amiibo.choose'))}</button>
                <button class="btn quiet" data-amiibo="open">${icon('folder-open')}${esc(t('settings.amiibo.open'))}</button>
              </div>
            </div>
          </div>
        </div>
        ${SECTIONS.map((s) => `<div class="card"><h2>${icon(s.icon)}${esc(t(s.title))}</h2>${s.fields.map((f) => `
          <div class="field">
            <label class="name">${esc(t(f.label))}${f.hint ? `<span class="hint">${esc(t(f.hint))}</span>` : ''}</label>
            <div class="control">${control(f)}</div>
          </div>`).join('')}</div>`).join('')}
        <div class="savebar">
          <span class="dim" id="count">${esc(barText(n))}</span>
          <div class="row">
            <button class="btn quiet" id="revert" ${n ? '' : 'disabled'}>${icon('undo-2')}${esc(t('common.revert'))}</button>
            <button class="btn primary" id="save" ${n ? '' : 'disabled'}>${icon('save')}${esc(t('common.save'))}</button>
          </div>
        </div>
      </div>`;
    refreshIcons();
    el.querySelectorAll('[data-amiibo]').forEach((b) => b.addEventListener('click', () => amiibo(b.dataset.amiibo)));
    el.querySelectorAll('[data-f]').forEach((input) => input.addEventListener('input', () => {
      model[input.dataset.f] = input.type === 'checkbox' ? input.checked : input.value;
      // no full redraw while typing: it would take the cursor away
      const changed = dirty();
      el.querySelector('#count').textContent = barText(changed);
      el.querySelector('#revert').disabled = el.querySelector('#save').disabled = !changed;
    }));
    el.querySelector('#revert').addEventListener('click', () => {
      model = { ...saved };
      draw();
    });
    el.querySelector('#save').addEventListener('click', async () => {
      try {
        await api('save_config', { config: model });
        const language = model.lang !== saved.lang;
        saved = { ...model };
        toast(t('common.settingsSaved'), 'ok');
        if (language) await setLang(model.lang, () => ctx.redraw());
        else draw();
      } catch (e) {
        toast(errText(e), 'error');
      }
    });
  }
  draw();
}
