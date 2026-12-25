//! The player's amiibo dumps. The game's runtime presents the newest `*.bin` of one folder as the figure it scans
//! (`NXRT_AMIIBO_DIR`, read at every scan), so choosing a figure is putting its file there with the current time.

use std::fs;
use std::io;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::time::SystemTime;

const VARIABLE: &str = "NXRT_AMIIBO_DIR";

/// `~/.local/share/SMGRecomp/amiibo`, beside the saves.
pub fn dir() -> PathBuf {
    let base = std::env::var_os("XDG_DATA_HOME")
        .map(PathBuf::from)
        .filter(|p| p.is_absolute())
        .unwrap_or_else(|| PathBuf::from(std::env::var_os("HOME").unwrap_or_default()).join(".local/share"));
    base.join("SMGRecomp/amiibo")
}

/// The folder for the game to use: the player's own setting wins.
pub fn game_dir() -> PathBuf {
    std::env::var_os(VARIABLE).filter(|v| !v.is_empty()).map(PathBuf::from).unwrap_or_else(dir)
}

pub fn set_env(command: &mut Command) {
    command.env(VARIABLE, game_dir());
}

fn is_bin(path: &Path) -> bool {
    path.extension().is_some_and(|e| e.eq_ignore_ascii_case("bin"))
}

/// The file the game will present: the newest one, sub-folders included.
pub fn newest(dir: &Path) -> Option<PathBuf> {
    fn walk(dir: &Path, depth: u32, best: &mut Option<(SystemTime, PathBuf)>) {
        let Ok(entries) = fs::read_dir(dir) else { return };
        for entry in entries.flatten() {
            let path = entry.path();
            if entry.file_type().is_ok_and(|t| t.is_dir()) {
                if depth < 8 {
                    walk(&path, depth + 1, best);
                }
            } else if is_bin(&path) {
                let Ok(time) = fs::metadata(&path).and_then(|m| m.modified()) else { continue };
                if best.as_ref().is_none_or(|(t, _)| time > *t) {
                    *best = Some((time, path));
                }
            }
        }
    }
    let mut best = None;
    walk(dir, 0, &mut best);
    best.map(|(_, path)| path)
}

/// Copies a dump into the folder, where it becomes the newest. The sizes are the ones the runtime reads.
pub fn choose(source: &Path, dir: &Path) -> Result<PathBuf, String> {
    let fail = |e: io::Error| e.to_string();
    let size = fs::metadata(source).map_err(fail)?.len();
    if !is_bin(source) || !matches!(size, 532 | 540 | 572) {
        return Err("notAmiibo".into());
    }
    // read first: the chosen file may be the one in the folder, which writing would empty
    let bytes = fs::read(source).map_err(fail)?;
    fs::create_dir_all(dir).map_err(fail)?;
    let dest = dir.join(source.file_name().ok_or("notAmiibo")?);
    fs::write(&dest, bytes).map_err(fail)?;
    Ok(dest)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::Duration;

    #[test]
    fn the_chosen_figure_becomes_the_one_the_game_takes() {
        let tmp = std::env::temp_dir().join(format!("smg-launcher-amiibo-{}", std::process::id()));
        let _ = fs::remove_dir_all(&tmp);
        let (source, folder) = (tmp.join("source"), tmp.join("folder"));
        fs::create_dir_all(&source).unwrap();
        fs::write(source.join("a.bin"), [1u8; 540]).unwrap();
        fs::write(source.join("b.BIN"), [2u8; 532]).unwrap();
        fs::write(source.join("short.bin"), [3u8; 100]).unwrap();
        assert_eq!(newest(&folder), None);
        assert_eq!(choose(&source.join("short.bin"), &folder).unwrap_err(), "notAmiibo");
        let a = choose(&source.join("a.bin"), &folder).unwrap();
        let b = choose(&source.join("b.BIN"), &folder).unwrap();
        // the clock of some filesystems is too coarse for two writes in a row
        fs::File::options().write(true).open(&a).unwrap().set_modified(SystemTime::now() - Duration::from_secs(60)).unwrap();
        assert_eq!(newest(&folder), Some(b));
        // choosing a file that is already in the folder keeps its content
        let again = choose(&a, &folder).unwrap();
        assert_eq!(fs::read(&again).unwrap(), [1u8; 540]);
        assert_eq!(newest(&folder), Some(again));
        fs::remove_dir_all(&tmp).unwrap();
    }
}
