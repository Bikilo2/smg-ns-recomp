import { invoke } from '@tauri-apps/api/core';
import { en } from './locales/en.js';
import { de } from './locales/de.js';

/*
 * Interface language: English and German. English is the source table; a key the German table leaves out falls back to it.
 */

const BUILTIN = { en, de };

let current = 'en';
let table = en.strings;
let langs = [{ code: 'en', name: en.name }, { code: 'de', name: de.name }];

/** The active language code. */
export const getLang = () => current;

/** Every language the launcher can switch to. */
export const listLangs = () => langs;

/** The name to show for a language code. */
export const langName = (code) => (langs.find((l) => l.code === code) || {}).name || code;

/**
 * A piece of interface text. `vars` fills {placeholders}.
 * Falls back to English, then to the key itself, so a missing entry is visible but harmless.
 */
export function t(key, vars) {
  let s = table[key];
  if (s === undefined) s = en.strings[key];
  if (s === undefined) return key;
  if (vars) s = s.replace(/\{(\w+)\}/g, (m, k) => (vars[k] === undefined ? m : String(vars[k])));
  return s;
}

/**
 * Switches the interface language and redraws what is on screen. `redraw` is
 * called after the table is loaded, so the caller decides what to repaint
 * (navigation labels and the current page).
 */
export async function setLang(code, redraw) {
  const known = langs.some((l) => l.code === code);
  current = known ? code : 'en';
  table = BUILTIN[current].strings;
  document.documentElement.lang = current;
  if (typeof redraw === 'function') redraw();
}

/**
 * Applies the saved language, or the system's when none was chosen.
 * Called once at startup, before the first page is drawn. `saved` is the language
 * from the configuration when the caller already has it, which saves one round trip.
 */
export async function initLang(redraw, saved) {
  let code = saved || 'en';
  if (!saved) {
    try {
      code = (await invoke('get_config')).lang || (navigator.language || 'en').slice(0, 2);
    } catch {
      code = 'en';
    }
  }
  await setLang(code, redraw);
}
