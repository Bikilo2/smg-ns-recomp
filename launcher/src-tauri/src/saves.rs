// SPDX-License-Identifier: GPL-3.0-or-later
//! Copies a save from elsewhere over the one the game uses. The game keeps one file, `MarioGalaxy/GameData.bin`, in the
//! account folder of its save directory.

use std::fs;
use std::path::{Path, PathBuf};

const FILE: &str = "GameData.bin";

/// Every `GameData.bin` in `dir`, four folders deep.
fn find(dir: &Path, depth: usize, found: &mut Vec<PathBuf>) {
    let Ok(entries) = fs::read_dir(dir) else { return };
    for e in entries.flatten() {
        let path = e.path();
        if path.is_dir() && !path.is_symlink() {
            if depth < 4 && !e.file_name().to_string_lossy().contains(".work.") {
                find(&path, depth + 1, found);
            }
        } else if e.file_name() == FILE && path.is_file() {
            found.push(path);
        }
    }
}

/// The save the game has now. It exists once the game has been started and has saved.
fn current(save: &Path) -> Option<PathBuf> {
    let mut found = Vec::new();
    find(&save.join("account"), 0, &mut found);
    found.sort();
    found.into_iter().next()
}

/// Imports the save under `source` into `save`, keeping the old one in `backup`.
pub fn import(source: &Path, save: &Path, backup: &Path) -> Result<(), String> {
    let mut found = Vec::new();
    find(source, 0, &mut found);
    let new = match found.as_slice() {
        [one] => one,
        [] => return Err("noSave".into()),
        _ => return Err("manySaves".into()),
    };
    let old = current(save).ok_or("startOnce")?;
    let data = fs::read(new).map_err(|e| e.to_string())?;
    if data.is_empty() {
        return Err("noSave".into());
    }
    fs::create_dir_all(backup).map_err(|e| e.to_string())?;
    fs::copy(&old, backup.join(FILE)).map_err(|e| e.to_string())?;
    // written beside it and renamed: the save is never half there
    let partial = old.with_extension("import");
    fs::write(&partial, data).and_then(|()| fs::rename(&partial, &old)).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn replaces_the_save_and_keeps_the_old_one() {
        let tmp = std::env::temp_dir().join(format!("smg-launcher-saves-{}", std::process::id()));
        let _ = fs::remove_dir_all(&tmp);
        let (source, save, backup) = (tmp.join("source"), tmp.join("save"), tmp.join("backup"));
        let slot = save.join("account/uid/MarioGalaxy");
        fs::create_dir_all(source.join("MarioGalaxy")).unwrap();
        assert_eq!(import(&source, &save, &backup), Err("noSave".into()));
        fs::write(source.join("MarioGalaxy").join(FILE), "new").unwrap();
        assert_eq!(import(&source, &save, &backup), Err("startOnce".into()));
        fs::create_dir_all(&slot).unwrap();
        fs::write(slot.join(FILE), "old").unwrap();
        assert_eq!(import(&source, &save, &backup), Ok(()));
        assert_eq!(fs::read_to_string(slot.join(FILE)).unwrap(), "new");
        assert_eq!(fs::read_to_string(backup.join(FILE)).unwrap(), "old");
        fs::write(source.join(FILE), "other").unwrap();
        assert_eq!(import(&source, &save, &backup), Err("manySaves".into()));
        fs::remove_dir_all(tmp).unwrap();
    }
}
