// SPDX-License-Identifier: GPL-3.0-or-later
//! Where the checkout is, and whether a folder holds the game this build is for.

use std::fs::{self, File};
use std::io::{Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};

pub const TITLE_ID: u64 = 0x0100_99C0_22B9_6000;
/// Build ids of `main` in the supported versions, v1.0.0, v1.2.0 and v1.3.1 (smg/tools/lift.py has the sites of each).
const MAIN_BUILD_IDS: [[u8; 20]; 3] = [
    [0x74, 0xf8, 0x2f, 0x46, 0xd6, 0x15, 0x63, 0xd4, 0x3d, 0x41, 0xd8, 0x89, 0xcb, 0xb7, 0xe3, 0x61, 0xba, 0x5e, 0x6b, 0xa4],
    [0x0b, 0x47, 0x24, 0xe2, 0x2d, 0x51, 0xa0, 0x0b, 0x3e, 0x60, 0x8f, 0xb0, 0xa1, 0x35, 0x7d, 0x3a, 0xf8, 0x22, 0x82, 0x78],
    [0x9d, 0x08, 0xca, 0xdc, 0xbc, 0xc1, 0xce, 0xa4, 0x28, 0x38, 0x17, 0x45, 0x29, 0x1f, 0x8b, 0xc2, 0xb0, 0xb1, 0x3f, 0x4e],
];

/// The version numbers of `MAIN_BUILD_IDS`, in the same order.
const VERSION_NAMES: [&str; 3] = ["1.0.0", "1.2.0", "1.3.1"];

/// A build id of `main` as the player reads it: the version, or for one this launcher does not know the start of the id.
fn version_name(id: &[u8; 20]) -> String {
    match MAIN_BUILD_IDS.iter().position(|known| known == id) {
        Some(i) => VERSION_NAMES[i].into(),
        None => format!("? ({})", id[..4].iter().map(|b| format!("{b:02X}")).collect::<String>()),
    }
}

/// The version of the game in a dump, if it has a `main` to tell it by.
pub fn dump_version(dump: &Path) -> Option<String> {
    main_id(&dump.join("exefs")).map(|id| version_name(&id))
}

/// The version the finished build was made from (lift.py leaves its build id beside the sources).
pub fn built_version(repo: &Path) -> Option<String> {
    let text = fs::read_to_string(repo.join("smg/build/lift/main/build.id")).ok()?;
    let text = text.trim();
    let mut id = [0u8; 20];
    if text.len() != 40 || !text.is_ascii() {
        return None;
    }
    for (i, byte) in id.iter_mut().enumerate() {
        *byte = u8::from_str_radix(&text[2 * i..2 * i + 2], 16).ok()?;
    }
    Some(version_name(&id))
}

fn main_id(exefs: &Path) -> Option<[u8; 20]> {
    let mut id = [0u8; 20];
    let mut main = File::open(exefs.join("main")).ok()?;
    main.seek(SeekFrom::Start(0x40)).and_then(|_| main.read_exact(&mut id)).ok()?;
    Some(id)
}

/// Were the lifted sources made from the version in this dump? A setup of the other version has to be made again.
pub fn lifted_from(repo: &Path, dump: &Path) -> bool {
    let Some(id) = main_id(&dump.join("exefs")) else { return false };
    match fs::read_to_string(repo.join("smg/build/lift/main/build.id")) {
        Ok(built) => built.trim() == id.iter().map(|b| format!("{b:02X}")).collect::<String>(),
        // set up before there was a second version
        Err(_) => id == MAIN_BUILD_IDS[0],
    }
}

/// The checkout: `SMG_REPO`, else a parent of the executable, else where the launcher was compiled from.
pub fn repo() -> PathBuf {
    if let Some(p) = std::env::var_os("SMG_REPO") {
        return PathBuf::from(p);
    }
    if let Some(p) = crate::appimage::repo() {
        return p;
    }
    let is_repo = |p: &Path| p.join("smg/tools/lift.py").is_file();
    if let Ok(exe) = std::env::current_exe() {
        if let Some(p) = exe.ancestors().find(|p| is_repo(p)) {
            return p.to_path_buf();
        }
    }
    let built = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
    built.canonicalize().unwrap_or(built)
}

/// Returns a message key; the page translates it.
pub fn check_exefs(exefs: &Path) -> Result<(), &'static str> {
    let npdm = fs::read(exefs.join("main.npdm")).map_err(|_| "noExefs")?;
    let word = |o: usize| npdm.get(o..o + 4).map(|s| u32::from_le_bytes(s.try_into().unwrap()));
    let aci = word(0x70).ok_or("badNpdm")? as usize;
    let title = npdm.get(aci + 0x10..aci + 0x18).map(|s| u64::from_le_bytes(s.try_into().unwrap()));
    if npdm.get(..4) != Some(b"META") || title.is_none() {
        return Err("badNpdm");
    }
    if title != Some(TITLE_ID) {
        return Err("wrongTitle");
    }
    if !MAIN_BUILD_IDS.contains(&main_id(exefs).ok_or("noExefs")?) {
        return Err("wrongVersion");
    }
    Ok(())
}

pub fn check_romfs(romfs: &Path) -> Result<(), &'static str> {
    if romfs.join("hagi.config").is_file() {
        Ok(())
    } else {
        Err("noRomfs")
    }
}

/// One line of the dump check the Setup page shows.
pub fn checks(dir: &Path) -> Vec<(&'static str, bool)> {
    let exefs = check_exefs(&dir.join("exefs"));
    let mut list = match exefs {
        Ok(()) => vec![("exefs", true), ("title", true), ("version", true)],
        Err("wrongVersion") => vec![("exefs", true), ("title", true), ("version", false)],
        Err("wrongTitle") => vec![("exefs", true), ("title", false)],
        Err(_) => vec![("exefs", false)],
    };
    list.push(("romfs", check_romfs(&dir.join("romfs")).is_ok()));
    list
}

pub fn check(dir: &Path) -> Result<(), &'static str> {
    check_exefs(&dir.join("exefs")).and_then(|()| check_romfs(&dir.join("romfs")))
}

/// Is any smg_boot running, started by this launcher or not?
pub fn running() -> bool {
    let Ok(procs) = fs::read_dir("/proc") else { return false };
    procs.flatten().any(|e| {
        fs::read_to_string(e.path().join("comm")).map_or(false, |c| c.trim() == "smg_boot")
            // a finished process nobody has collected yet still has its name
            && fs::read_to_string(e.path().join("stat")).map_or(false, |s| !s.contains(") Z "))
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn exefs(dir: &Path, title: u64, id: [u8; 20]) {
        fs::create_dir_all(dir).unwrap();
        let mut npdm = vec![0u8; 0x200];
        npdm[..4].copy_from_slice(b"META");
        npdm[0x70..0x74].copy_from_slice(&0x100u32.to_le_bytes());
        npdm[0x110..0x118].copy_from_slice(&title.to_le_bytes());
        fs::write(dir.join("main.npdm"), npdm).unwrap();
        let mut main = vec![0u8; 0x100];
        main[0x40..0x54].copy_from_slice(&id);
        fs::write(dir.join("main"), main).unwrap();
    }

    #[test]
    fn accepts_only_this_title_and_version() {
        let tmp = std::env::temp_dir().join(format!("smg-launcher-test-{}", std::process::id()));
        exefs(&tmp.join("good"), TITLE_ID, MAIN_BUILD_IDS[0]);
        exefs(&tmp.join("newer"), TITLE_ID, MAIN_BUILD_IDS[1]);
        exefs(&tmp.join("title"), 1, MAIN_BUILD_IDS[0]);
        exefs(&tmp.join("version"), TITLE_ID, [0; 20]);
        fs::create_dir_all(tmp.join("short")).unwrap();
        fs::write(tmp.join("short/main.npdm"), b"META").unwrap();
        assert_eq!(check_exefs(&tmp.join("good")), Ok(()));
        assert_eq!(check_exefs(&tmp.join("newer")), Ok(()));
        assert_eq!(version_name(&MAIN_BUILD_IDS[0]), "1.0.0");
        assert_eq!(version_name(&MAIN_BUILD_IDS[2]), "1.3.1");
        assert_eq!(version_name(&[0xAB; 20]), "? (ABABABAB)");
        // a setup is good for the version it was made from
        assert!(lifted_from(&tmp, &tmp) == false);
        fs::create_dir_all(tmp.join("smg/build/lift/main")).unwrap();
        fs::create_dir_all(tmp.join("dump")).unwrap();
        exefs(&tmp.join("dump/exefs"), TITLE_ID, MAIN_BUILD_IDS[1]);
        assert!(!lifted_from(&tmp, &tmp.join("dump")));
        let id: String = MAIN_BUILD_IDS[1].iter().map(|b| format!("{b:02X}")).collect();
        fs::write(tmp.join("smg/build/lift/main/build.id"), id).unwrap();
        assert!(lifted_from(&tmp, &tmp.join("dump")));
        assert_eq!(check_exefs(&tmp.join("title")), Err("wrongTitle"));
        assert_eq!(check_exefs(&tmp.join("version")), Err("wrongVersion"));
        assert_eq!(check_exefs(&tmp.join("short")), Err("badNpdm"));
        assert_eq!(check_exefs(&tmp.join("missing")), Err("noExefs"));
        assert_eq!(check_romfs(&tmp.join("good")), Err("noRomfs"));
        fs::remove_dir_all(tmp).unwrap();
    }

    #[test]
    fn reads_the_version_of_the_finished_build() {
        let tmp = std::env::temp_dir().join(format!("smg-built-{}", std::process::id()));
        let mark = tmp.join("smg/build/lift/main/build.id");
        assert_eq!(built_version(&tmp), None);
        fs::create_dir_all(mark.parent().unwrap()).unwrap();
        fs::write(&mark, "9D08CADCBCC1CEA428381745291F8BC2B0B13F4E\n").unwrap();
        assert_eq!(built_version(&tmp).as_deref(), Some("1.3.1"));
        for bad in ["", "9D08", "not a build id, but forty characters ok!"] {
            fs::write(&mark, bad).unwrap();
            assert_eq!(built_version(&tmp), None, "{bad:?}");
        }
        fs::remove_dir_all(tmp).unwrap();
    }

    /// A version is named in four places by hand: here, lift.py, its table of sites and the pointer hook.
    #[test]
    fn every_version_is_known_to_the_lifter_and_the_pointer_hook() {
        let repo = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
        let read = |p: &str| fs::read_to_string(repo.join(p)).unwrap_or_else(|e| panic!("{p}: {e}"));
        let lift = read("smg/tools/lift.py");
        let pointer = read("smg/src/pointer.cpp");
        for (id, name) in MAIN_BUILD_IDS.iter().zip(VERSION_NAMES) {
            let short: String = id[..4].iter().map(|b| format!("{b:02X}")).collect();
            assert!(lift.contains(&format!("'{short}': '{name}'")), "lift.py lacks {name}");
            let sites = read(&format!("smg/sites/sites-main-{short}.txt"));
            let site = sites.lines().find_map(|l| l.strip_prefix("inline ")).expect("no hook site").trim().to_string();
            assert!(pointer.contains(&format!("0x{site};")), "pointer.cpp has no hook at {site} ({name})");
        }
    }

    /// The hook tables and the site lists name the same addresses; a hook without its site would never run.
    #[test]
    fn the_hook_tables_and_their_sites_agree() {
        let repo = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
        let read = |p: &str| fs::read_to_string(repo.join(p)).unwrap_or_else(|e| panic!("{p}: {e}"));
        for (source, kind) in [("smg/src/resolution.cpp", "inline"), ("smg/src/png.cpp", "entryhook")] {
            let source = read(source);
            // the tables' rows: {v1.0.0, v1.2.0, v1.3.1, hook}
            let rows: Vec<Vec<&str>> = source.lines().filter_map(|l| l.trim().strip_prefix("{0x")).map(|l| l.split(", ").collect()).collect();
            assert!(!rows.is_empty());
            for (column, short) in ["74F82F46", "0B4724E2", "9D08CADC"].iter().enumerate() {
                let sites = read(&format!("smg/sites/sites-main-{short}.txt"));
                for row in &rows {
                    let site = row[column].trim_start_matches("0x");
                    assert!(sites.lines().any(|l| l == format!("{kind} {site}")), "sites-main-{short}.txt lacks {site}");
                }
            }
        }
    }
}
