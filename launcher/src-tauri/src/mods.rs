// SPDX-License-Identifier: GPL-3.0-or-later
//! The file mods: every folder in `mods` is one, and the game lays its `romfs/` over its own files. A mod that is switched
//! off is moved to `mods_disabled` beside it, so it stays off however the game is started.

use std::fs;
use std::path::Path;

use serde::{Deserialize, Serialize};

#[derive(Serialize, Debug, PartialEq)]
pub struct Mod {
    pub name: String,
    pub enabled: bool,
    /// Files under its `romfs/`; with none the mod does nothing.
    pub files: usize,
}

/// What the converter says it did.
#[derive(Serialize, Deserialize, Debug, PartialEq)]
pub struct Imported {
    pub name: String,
    pub written: usize,
    /// Files of the mod that were not converted.
    pub left: Vec<String>,
    /// Files of the mod under names this game does not have.
    pub extra: usize,
    /// "codePatches", "firstChoice"
    pub notes: Vec<String>,
}

/// Moves a converted mod from `stage` into the mods folder. An empty error: the converter said nothing usable.
pub fn finish_import(said: &str, stage: &Path, on: &Path, off: &Path) -> Result<Imported, String> {
    let said: serde_json::Value = serde_json::from_str(said.trim()).map_err(|_| String::new())?;
    if let Some(error) = said["error"].as_str() {
        return Err(error.into());
    }
    let done: Imported = serde_json::from_value(said).map_err(|_| String::new())?;
    let name = &done.name;
    if name.is_empty() || name.starts_with('.') || name.contains('/') {
        return Err(String::new());
    }
    if on.join(name).exists() || off.join(name).exists() {
        return Err("modExists".into());
    }
    fs::create_dir_all(on).map_err(|e| e.to_string())?;
    fs::rename(stage.join(name), on.join(name)).map_err(|e| e.to_string())?;
    Ok(done)
}

fn count(dir: &Path, depth: usize) -> usize {
    let Ok(entries) = fs::read_dir(dir) else { return 0 };
    entries
        .flatten()
        .map(|e| match e.file_type() {
            Ok(t) if t.is_dir() && depth < 16 => count(&e.path(), depth + 1),
            Ok(t) if t.is_file() => 1,
            _ => 0, // the game skips links too
        })
        .sum()
}

pub fn list(on: &Path, off: &Path) -> Vec<Mod> {
    let mut mods = Vec::new();
    for (dir, enabled) in [(on, true), (off, false)] {
        for e in fs::read_dir(dir).into_iter().flatten().flatten() {
            let name = e.file_name().to_string_lossy().into_owned();
            if !name.starts_with('.') && e.file_type().is_ok_and(|t| t.is_dir()) {
                mods.push(Mod { files: count(&e.path().join("romfs"), 0), name, enabled });
            }
        }
    }
    mods.sort_by_key(|m| m.name.to_lowercase());
    mods
}

pub fn set(on: &Path, off: &Path, name: &str, enabled: bool) -> Result<(), String> {
    if name.is_empty() || name.starts_with('.') || name.contains('/') {
        return Err("unknown".into());
    }
    let (from, to) = if enabled { (off, on) } else { (on, off) };
    if to.join(name).exists() {
        return Err("modExists".into());
    }
    fs::create_dir_all(to).map_err(|e| e.to_string())?;
    fs::rename(from.join(name), to.join(name)).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn switching_a_mod_off_moves_it_out_of_the_games_folder() {
        let tmp = std::env::temp_dir().join(format!("smg-launcher-mods-{}", std::process::id()));
        let _ = fs::remove_dir_all(&tmp);
        let (on, off) = (tmp.join("mods"), tmp.join("mods_disabled"));
        assert!(list(&on, &off).is_empty());
        fs::create_dir_all(on.join("b/romfs/EuGerman")).unwrap();
        fs::write(on.join("b/romfs/EuGerman/x"), "1").unwrap();
        fs::create_dir_all(on.join("A")).unwrap();
        let mods = list(&on, &off);
        assert_eq!(mods.iter().map(|m| (m.name.as_str(), m.files, m.enabled)).collect::<Vec<_>>(), [("A", 0, true), ("b", 1, true)]);
        set(&on, &off, "b", false).unwrap();
        assert!(!on.join("b").exists() && off.join("b/romfs/EuGerman/x").is_file());
        assert!(!list(&on, &off)[1].enabled);
        fs::create_dir_all(on.join("b")).unwrap();
        assert_eq!(set(&on, &off, "b", true), Err("modExists".into()));
        assert_eq!(set(&on, &off, "../b", true), Err("unknown".into()));
        fs::remove_dir_all(tmp).unwrap();
    }

    #[test]
    fn an_imported_mod_moves_into_the_mods_folder() {
        let tmp = std::env::temp_dir().join(format!("smg-launcher-import-{}", std::process::id()));
        let _ = fs::remove_dir_all(&tmp);
        let (stage, on, off) = (tmp.join("stage"), tmp.join("mods"), tmp.join("off"));
        let said = r#"{"name":"R","written":1,"left":["a"],"extra":2,"files":["x"],"notes":[]}"#;
        fs::create_dir_all(stage.join("R/romfs")).unwrap();
        assert_eq!(finish_import(said, &stage, &on, &off).unwrap().written, 1);
        assert!(on.join("R/romfs").is_dir());
        assert_eq!(finish_import(said, &stage, &on, &off), Err("modExists".into()));
        assert_eq!(finish_import(r#"{"error":"notZip"}"#, &stage, &on, &off), Err("notZip".into()));
        assert_eq!(finish_import("Traceback", &stage, &on, &off), Err(String::new()));
        fs::remove_dir_all(tmp).unwrap();
    }
}
