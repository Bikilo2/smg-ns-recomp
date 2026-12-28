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

/// `seconds` since 1970 as a folder name, in UTC: `2026-12-28_19-05-33`.
fn stamp(seconds: u64) -> String {
    let (day, rest) = (seconds / 86400, seconds % 86400);
    // days to a calendar date (the civil-from-days method), for years that start in March
    let z = day + 719_468;
    let era = z / 146_097;
    let of_era = z - era * 146_097;
    let year_of_era = (of_era - of_era / 1460 + of_era / 36_524 - of_era / 146_096) / 365;
    let of_year = of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
    let mp = (5 * of_year + 2) / 153;
    let (d, m) = (of_year - (153 * mp + 2) / 5 + 1, if mp < 10 { mp + 3 } else { mp - 9 });
    let year = year_of_era + era * 400 + u64::from(m <= 2);
    format!("{year}-{m:02}-{d:02}_{:02}-{:02}-{:02}", rest / 3600, rest / 60 % 60, rest % 60)
}

/// Copies the save the game has now into a folder of its own in `backups` and returns that folder.
pub fn backup(save: &Path, backups: &Path, seconds: u64) -> Result<PathBuf, String> {
    let now = current(save).ok_or("noSaveYet")?;
    fs::create_dir_all(backups).map_err(|e| e.to_string())?;
    let name = format!("backup-{}", stamp(seconds));
    let mut dir = backups.join(&name);
    let mut n = 1;
    // never over an earlier one, also not two within a second
    while let Err(e) = fs::create_dir(&dir) {
        if e.kind() != std::io::ErrorKind::AlreadyExists {
            return Err(e.to_string());
        }
        n += 1;
        dir = backups.join(format!("{name}_{n}"));
    }
    fs::copy(&now, dir.join(FILE)).map_err(|e| e.to_string())?;
    Ok(dir)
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
    fn backups_are_dated_and_never_overwritten() {
        assert_eq!(stamp(0), "1970-01-01_00-00-00");
        assert_eq!(stamp(951_827_696), "2000-02-29_12-34-56");
        let tmp = std::env::temp_dir().join(format!("smg-launcher-backup-{}", std::process::id()));
        let _ = fs::remove_dir_all(&tmp);
        let (save, backups) = (tmp.join("save"), tmp.join("backups"));
        assert_eq!(backup(&save, &backups, 0), Err("noSaveYet".into()));
        let slot = save.join("account/uid/MarioGalaxy");
        fs::create_dir_all(&slot).unwrap();
        fs::write(slot.join(FILE), "one").unwrap();
        let first = backup(&save, &backups, 0).unwrap();
        fs::write(slot.join(FILE), "two").unwrap();
        let second = backup(&save, &backups, 0).unwrap();
        assert_ne!(first, second);
        assert_eq!(fs::read_to_string(first.join(FILE)).unwrap(), "one");
        // what a backup holds comes back through the import
        assert_eq!(import(&first, &save, &tmp.join("before")), Ok(()));
        assert_eq!(fs::read_to_string(slot.join(FILE)).unwrap(), "one");
        fs::remove_dir_all(tmp).unwrap();
    }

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
