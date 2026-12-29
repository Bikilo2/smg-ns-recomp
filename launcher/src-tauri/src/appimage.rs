// SPDX-License-Identifier: GPL-3.0-or-later
//! Running from an AppImage: the sources the game is built from travel inside it, read-only, and are copied to
//! ~/.local/share/SMGRecomp/app, where the launcher then works as it does in a checkout. The programs it starts get the
//! system's environment back, not the AppImage's.

use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

/// Replaced as a whole with every new version. Everything else in the copy (the build, work/, an unpacked dump) stays.
const OWNED: [&str; 9] = [
    "smg/src",
    "smg/sites",
    "smg/recomp",
    "smg/tools",
    "third_party/fefw-recomp",
    "third_party/miniz",
    "third_party/zlib",
    "third_party/nxrecomp",
    "licenses",
];
const STAMP: &str = "PAYLOAD-VERSION";
/// A hash of what the game is built from; a version with the same one needs no new Set up.
const KEY: &str = "BUILD-KEY";
/// What work/setup.unfinished holds when an update asks for Set up, rather than a Set up that was not finished.
pub const UPDATED: &str = "update";

fn payload() -> Option<PathBuf> {
    std::env::var_os("APPIMAGE")?;
    let p = PathBuf::from(std::env::var_os("APPDIR")?).join("usr/share/smg-recomp/repo");
    p.join(STAMP).is_file().then_some(p)
}

/// The compiler, Python and the prebuilt runtime inside the AppImage, used where they are. With them Set up needs
/// nothing from the system; an AppImage or checkout without them builds with the system's clang and CMake.
pub fn toolchain() -> Option<PathBuf> {
    let t = payload()?.parent()?.join("toolchain");
    ["zig/zig", "python/bin/python3", "runtime/libsmg_rt.so"].iter().all(|f| t.join(f).is_file()).then_some(t)
}

/// The AppImage file itself, which an update replaces.
pub fn file() -> Option<PathBuf> {
    payload()?;
    std::env::var_os("APPIMAGE").map(PathBuf::from).filter(|p| p.is_file())
}

fn data_dir() -> PathBuf {
    let base = std::env::var_os("XDG_DATA_HOME")
        .map(PathBuf::from)
        .filter(|p| p.is_absolute())
        .unwrap_or_else(|| PathBuf::from(std::env::var_os("HOME").unwrap_or_default()).join(".local/share"));
    base.join("SMGRecomp/app")
}

/// The folder the launcher works in when it runs from an AppImage.
pub fn repo() -> Option<PathBuf> {
    payload().map(|_| data_dir())
}

fn copy(from: &Path, to: &Path) -> std::io::Result<()> {
    if from.is_dir() {
        fs::create_dir_all(to)?;
        for e in fs::read_dir(from)? {
            let e = e?;
            copy(&e.path(), &to.join(e.file_name()))?;
        }
    } else {
        // the AppImage's files are read-only, and copy() would carry that over
        let _ = fs::remove_file(to);
        std::io::copy(&mut fs::File::open(from)?, &mut fs::File::create(to)?)?;
    }
    Ok(())
}

/// Brings `dest` up to the version of `source`. Returns true when something was copied.
fn sync(source: &Path, dest: &Path) -> std::io::Result<bool> {
    let stamp = fs::read_to_string(source.join(STAMP))?;
    if fs::read_to_string(dest.join(STAMP)).is_ok_and(|s| s == stamp) {
        return Ok(false);
    }
    let key = fs::read_to_string(source.join(KEY)).ok();
    let same_game = key.is_some() && fs::read_to_string(dest.join(KEY)).ok() == key;
    let _ = fs::remove_file(dest.join(STAMP));
    // gone until the copy is complete: one that was interrupted asks for Set up
    let _ = fs::remove_file(dest.join(KEY));
    for dir in OWNED {
        match fs::remove_dir_all(dest.join(dir)) {
            Err(e) if e.kind() != std::io::ErrorKind::NotFound => return Err(e),
            _ => {}
        }
    }
    // the stamp last: a copy that was interrupted is made again
    fs::create_dir_all(dest)?;
    for e in fs::read_dir(source)? {
        let e = e?;
        if e.file_name() != STAMP && e.file_name() != KEY {
            copy(&e.path(), &dest.join(e.file_name()))?;
        }
    }
    // the game has to be set up again with the new sources
    if !same_game {
        fs::create_dir_all(dest.join("work"))?;
        fs::write(dest.join("work/setup.unfinished"), UPDATED)?;
    }
    if let Some(key) = key {
        fs::write(dest.join(KEY), key)?;
    }
    fs::write(dest.join(STAMP), stamp)?;
    Ok(true)
}

/// Called once at start.
pub fn prepare() -> Result<(), String> {
    let Some(source) = payload() else { return Ok(()) };
    sync(&source, &data_dir()).map(|_| ()).map_err(|e| format!("cannot unpack into {}: {e}", data_dir().display()))
}

/// What to change in `vars`, the environment of an AppImage, for a program of the system: (name, value), None removes it.
fn fixes(vars: &[(String, String)]) -> Vec<(String, Option<String>)> {
    let has = |n: &str| vars.iter().find(|(k, v)| k == n && !v.is_empty());
    let Some(appdir) = has("APPDIR").filter(|_| has("APPIMAGE").is_some()).map(|(_, d)| d.trim_end_matches('/').to_string()) else {
        return vec![];
    };
    let mut out = vec![];
    for (k, v) in vars {
        if matches!(k.as_str(), "APPDIR" | "APPIMAGE" | "ARGV0" | "OWD" | "PYTHONHOME" | "PYTHONPATH" | "PERLLIB" | "GTK_THEME") {
            out.push((k.clone(), None));
        } else if v.contains(&appdir) {
            let kept: Vec<&str> = v.split(':').filter(|p| !p.is_empty() && !p.contains(&appdir)).collect();
            out.push((k.clone(), (!kept.is_empty()).then(|| kept.join(":"))));
        }
    }
    out
}

/// A command for a program outside the launcher.
pub fn command(program: impl AsRef<std::ffi::OsStr>) -> Command {
    let mut c = Command::new(program);
    c.env_remove("WEBKIT_DISABLE_DMABUF_RENDERER");
    let vars: Vec<(String, String)> = std::env::vars_os().filter_map(|(k, v)| Some((k.into_string().ok()?, v.into_string().ok()?))).collect();
    for (k, v) in fixes(&vars) {
        match v {
            Some(v) => c.env(k, v),
            None => c.env_remove(k),
        };
    }
    c
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_new_version_replaces_the_sources_and_keeps_the_players_files() {
        let tmp = std::env::temp_dir().join(format!("smg-launcher-appimage-{}", std::process::id()));
        let _ = fs::remove_dir_all(&tmp);
        let (source, dest) = (tmp.join("source"), tmp.join("dest"));
        fs::create_dir_all(source.join("smg/src")).unwrap();
        fs::write(source.join("smg/src/old.cpp"), "1").unwrap();
        fs::write(source.join(STAMP), "1").unwrap();
        assert!(sync(&source, &dest).unwrap());
        assert!(!sync(&source, &dest).unwrap());
        fs::create_dir_all(dest.join("smg/game")).unwrap();
        fs::write(dest.join("smg/game/mine"), "x").unwrap();
        fs::remove_file(source.join("smg/src/old.cpp")).unwrap();
        fs::write(source.join("smg/src/new.cpp"), "2").unwrap();
        fs::write(source.join(STAMP), "2").unwrap();
        assert!(sync(&source, &dest).unwrap());
        assert!(dest.join("smg/src/new.cpp").is_file() && !dest.join("smg/src/old.cpp").exists());
        assert!(dest.join("smg/game/mine").is_file() && dest.join("work/setup.unfinished").is_file());
        fs::remove_dir_all(tmp).unwrap();
    }

    #[test]
    fn set_up_is_asked_for_only_when_the_game_changes() {
        let tmp = std::env::temp_dir().join(format!("smg-launcher-key-{}", std::process::id()));
        let _ = fs::remove_dir_all(&tmp);
        let (source, dest) = (tmp.join("source"), tmp.join("dest"));
        let marker = dest.join("work/setup.unfinished");
        let version = |stamp: &str, key: &str| {
            fs::create_dir_all(&source).unwrap();
            fs::write(source.join(STAMP), stamp).unwrap();
            fs::write(source.join(KEY), key).unwrap();
            assert!(sync(&source, &dest).unwrap());
        };
        version("1", "a");
        assert_eq!(fs::read_to_string(&marker).unwrap(), UPDATED);
        fs::remove_file(&marker).unwrap(); // Set up ran
        version("2", "a"); // only the launcher changed
        assert!(!marker.exists());
        version("3", "b");
        assert_eq!(fs::read_to_string(&marker).unwrap(), UPDATED);
        fs::remove_dir_all(tmp).unwrap();
    }

    #[test]
    fn the_appimage_environment_is_taken_out() {
        let v = |k: &str, x: &str| (k.to_string(), x.to_string());
        let env = [v("APPDIR", "/tmp/.mount_x"), v("APPIMAGE", "/a.AppImage"), v("LD_LIBRARY_PATH", "/tmp/.mount_x/usr/lib:/opt"), v("HOME", "/h")];
        let f = fixes(&env);
        assert!(f.contains(&v2("LD_LIBRARY_PATH", Some("/opt"))) && f.contains(&v2("APPDIR", None)));
        assert!(!f.iter().any(|(k, _)| k == "HOME"));
        assert!(fixes(&env[2..]).is_empty());
    }

    fn v2(k: &str, x: Option<&str>) -> (String, Option<String>) {
        (k.to_string(), x.map(String::from))
    }
}
