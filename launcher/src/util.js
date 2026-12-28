import { invoke } from '@tauri-apps/api/core';
import {
  createIcons,
  Play, Settings, FolderOpen, Info, CircleCheck, CircleX, TriangleAlert, CircleAlert, FileText,
  Save, Undo2, Folder, Monitor, Volume2, Mouse, Gamepad2, LoaderCircle, FolderSearch, Wrench,
  ShieldCheck, Keyboard, HardDrive, FileArchive, Terminal, ListChecks, Hammer, Circle, Sparkles, Gauge,
  Download, RefreshCw, RotateCw, CircleArrowUp, Languages, Package,
  Plus, ChevronUp, ChevronDown, ChevronRight, GripVertical,
  Trash2, ShieldOff, Upload, ScrollText, X, Layers,
  Eye, EyeOff, FileUp, Heart, Palette, Zap, Nfc, Archive, ArchiveRestore,
} from 'lucide';
import { t } from './i18n.js';

const ICONS = {
  Play, Settings, FolderOpen, Info, CircleCheck, CircleX, TriangleAlert, CircleAlert, FileText,
  Save, Undo2, Folder, Monitor, Volume2, Mouse, Gamepad2, LoaderCircle, FolderSearch, Wrench,
  ShieldCheck, Keyboard, HardDrive, FileArchive, Terminal, ListChecks, Hammer, Circle, Sparkles, Gauge,
  Download, RefreshCw, RotateCw, CircleArrowUp, Languages, Package,
  Plus, ChevronUp, ChevronDown, ChevronRight, GripVertical,
  Trash2, ShieldOff, Upload, ScrollText, X, Layers,
  Eye, EyeOff, FileUp, Heart, Palette, Zap, Nfc, Archive, ArchiveRestore,
};

/** Calls a Rust command. */
export const api = (cmd, args) => invoke(cmd, args);

export function esc(s) {
  return String(s ?? '').replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
}

/** Markup for a Lucide icon; call refreshIcons() after inserting it. */
export const icon = (name, cls = '') => `<i data-lucide="${name}" class="${cls}"></i>`;

export function refreshIcons() {
  createIcons({ icons: ICONS });
}

export function toast(message, kind = '', ms = 0) {
  const host = document.getElementById('toast');
  const el = document.createElement('div');
  el.className = `toast ${kind}`;
  el.textContent = message;
  host.appendChild(el);
  setTimeout(() => el.remove(), ms || (kind === 'error' ? 7000 : 3500));
}

/** The backend answers with a key ("wrongVersion") where the text depends on the language; anything else is shown as it is. */
export const errText = (e) => {
  const text = typeof e === 'string' ? e : e?.message ?? String(e);
  const known = t(`error.${text}`);
  return known === `error.${text}` ? text : known;
};
