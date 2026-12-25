// SPDX-License-Identifier: GPL-3.0-or-later
//! Reads a `.nup` package (https://github.com/a55uka/nup, format 1) and unpacks the exefs and romfs of one title's game, or of its update, into `<out>/{exefs,romfs}`. Add-ons and other titles in the package are left alone.

use std::fs::{self, File};
use std::io::{BufReader, BufWriter, Read, Seek, SeekFrom, Write};
use std::path::Path;

const NO_DIR: u32 = 0xFFFF_FFFF;
const KIND_BASE: u8 = 0;
/// An update, packed as the whole game: exefs and romfs.
const KIND_UPDATE: u8 = 1;

struct Package {
    title_id: u64,
    root_dir: u32,
    exefs_dir: u32,
    romfs_dir: u32,
    version: u32,
    kind: u8,
}

struct Dir {
    name: String,
    first_child: u32,
    child_count: u32,
}

struct FileNode {
    name: String,
    size: u64,
    extent_offset: u64,
    extent_size: u64,
    codec: u8,
}

struct Nup {
    file_size: u64,
    packages: Vec<Package>,
    dirs: Vec<Dir>,
    files: Vec<FileNode>,
    children: Vec<u32>,
}

fn u32_at(b: &[u8], o: usize) -> Result<u32, String> {
    b.get(o..o + 4).map(|s| u32::from_le_bytes(s.try_into().unwrap())).ok_or_else(|| "The .nup file is truncated.".to_string())
}
fn u64_at(b: &[u8], o: usize) -> Result<u64, String> {
    b.get(o..o + 8).map(|s| u64::from_le_bytes(s.try_into().unwrap())).ok_or_else(|| "The .nup file is truncated.".to_string())
}

fn parse(f: &mut File) -> Result<Nup, String> {
    let real_size = f.metadata().map_err(|e| e.to_string())?.len();
    let mut sb = [0u8; 0x80];
    f.read_exact(&mut sb).map_err(|_| "This file is too small to be a .nup package.".to_string())?;
    if &sb[0..4] != b"NUP\x01" {
        return Err("This is not a .nup package (wrong header).".into());
    }
    let toc_offset = u64_at(&sb, 0x08)?;
    let toc_size = u64_at(&sb, 0x10)?;
    let file_size = u64_at(&sb, 0x40)?;
    if u32_at(&sb, 0x4C)? != 0 {
        return Err("This .nup uses features this launcher does not know.".into());
    }
    if file_size != real_size || toc_offset.checked_add(toc_size).map_or(true, |e| e > real_size) || toc_size > (1 << 30) {
        return Err("The .nup file is damaged or incomplete (size mismatch).".into());
    }

    let mut toc = vec![0u8; toc_size as usize];
    f.seek(SeekFrom::Start(toc_offset)).map_err(|e| e.to_string())?;
    f.read_exact(&mut toc).map_err(|e| e.to_string())?;
    if toc.get(0..4) != Some(b"TOC\x01") {
        return Err("The .nup table of contents is invalid.".into());
    }
    let pkg_count = u32_at(&toc, 4)? as usize;
    let dir_count = u64_at(&toc, 8)? as usize;
    let file_count = u64_at(&toc, 0x10)? as usize;
    let pool_off = u64_at(&toc, 0x18)? as usize;
    let pool_size = u64_at(&toc, 0x20)? as usize;
    let pool = toc.get(pool_off..pool_off.saturating_add(pool_size)).ok_or("The .nup string table is out of bounds.")?;

    let name_at = |off: u32, len: u32| -> Result<String, String> {
        let (o, l) = (off as usize, len as usize);
        let raw = pool.get(o..o.saturating_add(l)).ok_or("A name in the .nup is out of bounds.")?;
        Ok(String::from_utf8_lossy(raw).into_owned())
    };

    let mut pos = 0x30usize;
    let mut packages = Vec::with_capacity(pkg_count);
    for _ in 0..pkg_count {
        packages.push(Package {
            title_id: u64_at(&toc, pos)?,
            root_dir: u32_at(&toc, pos + 0x08)?,
            exefs_dir: u32_at(&toc, pos + 0x0C)?,
            romfs_dir: u32_at(&toc, pos + 0x10)?,
            version: u32_at(&toc, pos + 0x14)?,
            kind: *toc.get(pos + 0x18).ok_or("The .nup file is truncated.")?,
        });
        pos += 0x40;
    }
    let mut dirs = Vec::with_capacity(dir_count);
    for _ in 0..dir_count {
        dirs.push(Dir { name: name_at(u32_at(&toc, pos)?, u32_at(&toc, pos + 4)?)?, first_child: u32_at(&toc, pos + 8)?, child_count: u32_at(&toc, pos + 0xC)? });
        pos += 0x18;
    }
    let mut files = Vec::with_capacity(file_count);
    for _ in 0..file_count {
        files.push(FileNode {
            name: name_at(u32_at(&toc, pos)?, u32_at(&toc, pos + 4)?)?,
            size: u64_at(&toc, pos + 8)?,
            extent_offset: u64_at(&toc, pos + 0x10)?,
            extent_size: u64_at(&toc, pos + 0x18)?,
            codec: *toc.get(pos + 0x40).ok_or("The .nup file is truncated.")?,
        });
        pos += 0x50;
    }
    if pool_off < pos || (pool_off - pos) % 4 != 0 {
        return Err("The .nup table of contents is invalid.".into());
    }
    let children = (0..(pool_off - pos) / 4).map(|i| u32_at(&toc, pos + i * 4)).collect::<Result<Vec<_>, _>>()?;
    Ok(Nup { file_size, packages, dirs, files, children })
}

/// Names in a package are labels, never paths.
fn safe_name(n: &str) -> Result<&str, String> {
    if n.is_empty() || n == "." || n == ".." || n.contains(['/', '\\', ':', '\0']) {
        return Err(format!("The .nup contains an unsafe file name: {:?}", n));
    }
    Ok(n)
}

struct Extractor<'a> {
    nup: &'a Nup,
    src: BufReader<File>,
    done: u64,
    total: u64,
    progress: &'a mut dyn FnMut(u64, u64, &str),
    cancel: &'a dyn Fn() -> bool,
}

impl Extractor<'_> {
    fn dir_total(&self, d: u32, depth: u32) -> u64 {
        if depth > 64 {
            return 0;
        }
        let dir = &self.nup.dirs[d as usize];
        let dc = self.nup.dirs.len() as u32;
        (dir.first_child..dir.first_child + dir.child_count)
            .filter_map(|s| self.nup.children.get(s as usize).copied())
            .map(|id| if id < dc { self.dir_total(id, depth + 1) } else { self.nup.files.get((id - dc) as usize).map_or(0, |f| f.size) })
            .sum()
    }

    fn dir(&mut self, d: u32, out: &Path, depth: u32) -> Result<(), String> {
        if depth > 64 {
            return Err("The .nup folder tree is too deep.".into());
        }
        let nup = self.nup;
        let dir = nup.dirs.get(d as usize).ok_or("The .nup refers to a folder that does not exist.")?;
        fs::create_dir_all(out).map_err(|e| format!("cannot create {}: {}", out.display(), e))?;
        let dc = nup.dirs.len() as u32;
        for slot in dir.first_child..dir.first_child.saturating_add(dir.child_count) {
            let id = *nup.children.get(slot as usize).ok_or("The .nup folder listing is out of bounds.")?;
            if id < dc {
                let sub = &nup.dirs[id as usize];
                self.dir(id, &out.join(safe_name(&sub.name)?), depth + 1)?;
            } else {
                let f = nup.files.get((id - dc) as usize).ok_or("The .nup refers to a file that does not exist.")?;
                self.file(f, &out.join(safe_name(&f.name)?))?;
            }
        }
        Ok(())
    }

    fn file(&mut self, f: &FileNode, dest: &Path) -> Result<(), String> {
        if (self.cancel)() {
            return Err("cancelled".into());
        }
        (self.progress)(self.done, self.total, &f.name);
        let mut out = BufWriter::with_capacity(1 << 20, File::create(dest).map_err(|e| format!("cannot write {}: {}", dest.display(), e))?);
        if f.size > 0 {
            if f.extent_offset.checked_add(f.extent_size).map_or(true, |e| e > self.nup.file_size) {
                return Err(format!("{} points outside the .nup file.", f.name));
            }
            self.src.seek(SeekFrom::Start(f.extent_offset)).map_err(|e| e.to_string())?;
            let mut part = (&mut self.src).take(f.extent_size);
            let written = match f.codec {
                0 => std::io::copy(&mut part, &mut out).map_err(|e| e.to_string())?,
                1 => {
                    let mut dec = zstd::stream::read::Decoder::new(&mut part).map_err(|e| e.to_string())?;
                    std::io::copy(&mut dec, &mut out).map_err(|e| format!("{} could not be decompressed: {}", f.name, e))?
                }
                c => return Err(format!("{} uses an unknown compression ({}).", f.name, c)),
            };
            if written != f.size {
                return Err(format!("{} has the wrong size after unpacking.", f.name));
            }
        }
        out.flush().map_err(|e| format!("cannot write {}: {}", dest.display(), e))?;
        self.done += f.size;
        Ok(())
    }
}

/// The folder `name` of a package: the child of its root with that name, else the folder its header names.
fn part(nup: &Nup, p: &Package, name: &str, header: u32) -> Option<u32> {
    let by_name = nup.dirs.get(p.root_dir as usize).and_then(|root| {
        (root.first_child..root.first_child.saturating_add(root.child_count))
            .filter_map(|slot| nup.children.get(slot as usize).copied())
            .find(|&id| nup.dirs.get(id as usize).is_some_and(|d| d.name == name))
    });
    by_name.or_else(|| (header != NO_DIR && (header as usize) < nup.dirs.len()).then_some(header))
}

/// Unpacks the newest supported version of `title` into `out`, which must not exist: an update in the package before the
/// base game, but only if `supported` accepts its exefs. `progress(done, total, current file)` is called per file;
/// `cancel` is polled between files.
fn unpack(
    nup_path: &Path,
    out: &Path,
    title: u64,
    supported: &dyn Fn(&Path) -> bool,
    progress: &mut dyn FnMut(u64, u64, &str),
    cancel: &dyn Fn() -> bool,
) -> Result<(), String> {
    let mut file = File::open(nup_path).map_err(|e| format!("cannot open {}: {}", nup_path.display(), e))?;
    let nup = parse(&mut file)?;
    let mut found: Vec<&Package> = nup.packages.iter().filter(|p| p.title_id == title && matches!(p.kind, KIND_BASE | KIND_UPDATE)).collect();
    found.sort_by_key(|p| std::cmp::Reverse((p.kind == KIND_UPDATE, p.version)));
    if found.is_empty() {
        return Err("wrongTitle".into());
    }
    let mut ex = Extractor { nup: &nup, src: BufReader::with_capacity(1 << 20, file), done: 0, total: 0, progress, cancel };
    let exefs_out = out.join("exefs");
    for (i, p) in found.iter().enumerate() {
        let last = i + 1 == found.len();
        let (Some(exefs), Some(romfs)) = (part(&nup, p, "exefs", p.exefs_dir), part(&nup, p, "romfs", p.romfs_dir)) else {
            if last {
                return Err("noRomfs".into());
            }
            continue;
        };
        (ex.done, ex.total) = (0, ex.dir_total(exefs, 0) + ex.dir_total(romfs, 0));
        ex.dir(exefs, &exefs_out, 0)?;
        if !last && !supported(&exefs_out) {
            fs::remove_dir_all(&exefs_out).map_err(|e| e.to_string())?;
            continue;
        }
        ex.dir(romfs, &out.join("romfs"), 0)?;
        break;
    }
    (ex.progress)(ex.total, ex.total, "");
    Ok(())
}

/// Unpacks into a folder next to `dest` and moves it into place only when `check` accepts it, so that a wrong,
/// damaged or cancelled package leaves an earlier unpack as it was.
pub fn import(
    nup_path: &Path,
    dest: &Path,
    title: u64,
    check: &dyn Fn(&Path) -> Result<(), &'static str>,
    supported: &dyn Fn(&Path) -> bool,
    progress: &mut dyn FnMut(u64, u64, &str),
    cancel: &dyn Fn() -> bool,
) -> Result<(), String> {
    let beside = |ext: &str| dest.with_extension(ext);
    let (partial, old) = (beside("partial"), beside("old"));
    let remove = |p: &Path| match fs::remove_dir_all(p) {
        Err(e) if e.kind() != std::io::ErrorKind::NotFound => Err(format!("cannot clear {}: {}", p.display(), e)),
        _ => Ok(()),
    };
    remove(&partial)?;
    let unpacked = unpack(nup_path, &partial, title, supported, progress, cancel).and_then(|()| check(&partial).map_err(String::from));
    if let Err(e) = unpacked {
        let _ = remove(&partial);
        return Err(e);
    }
    remove(&old)?;
    if dest.exists() {
        fs::rename(dest, &old).map_err(|e| e.to_string())?;
    }
    fs::rename(&partial, dest).map_err(|e| e.to_string())?;
    remove(&old)
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A package file with the given (title, kind, content of exefs/main); romfs holds one file.
    fn nup(path: &Path, packages: &[(u64, u8, &str)]) {
        let (mut pool, mut dirs, mut files, mut children, mut recs, mut data) = (Vec::new(), Vec::new(), Vec::new(), Vec::new(), Vec::new(), Vec::new());
        let ndirs = (packages.len() * 3) as u32;
        let le = |v: &mut Vec<u8>, x: &[u32]| x.iter().for_each(|n| v.extend(n.to_le_bytes()));
        let name = |pool: &mut Vec<u8>, n: &str| {
            let at = pool.len() as u32;
            pool.extend(n.bytes());
            [at, n.len() as u32]
        };
        for (i, &(title, kind, main)) in packages.iter().enumerate() {
            let root = (i * 3) as u32;
            let c = children.len() as u32;
            let f = (files.len() / 0x50) as u32;
            children.extend([root + 1, root + 2, ndirs + f, ndirs + f + 1]);
            for (n, first, count) in [("", c, 2), ("exefs", c + 2, 1), ("romfs", c + 3, 1)] {
                let nm = name(&mut pool, n);
                le(&mut dirs, &[nm[0], nm[1], first, count, 0, 0]);
            }
            for (n, body) in [("main", main), ("hagi.config", "x")] {
                let start = files.len();
                let nm = name(&mut pool, n);
                le(&mut files, &nm);
                for x in [body.len() as u64, 0x80 + data.len() as u64, body.len() as u64] {
                    files.extend(x.to_le_bytes());
                }
                files.resize(start + 0x50, 0);
                data.extend(body.bytes());
            }
            let start = recs.len();
            recs.extend(title.to_le_bytes());
            // header folders left empty: the names must be enough
            le(&mut recs, &[root, NO_DIR, NO_DIR, 0]);
            recs.push(kind);
            recs.resize(start + 0x40, 0);
        }
        let mut toc = b"TOC\x01".to_vec();
        le(&mut toc, &[packages.len() as u32]);
        let pool_off = 0x30 + recs.len() + dirs.len() + files.len() + children.len() * 4;
        for x in [ndirs as u64, (files.len() / 0x50) as u64, pool_off as u64, pool.len() as u64] {
            toc.extend(x.to_le_bytes());
        }
        toc.resize(0x30, 0);
        toc.extend(recs);
        toc.extend(dirs);
        toc.extend(files);
        le(&mut toc, &children);
        toc.extend(pool);
        let mut sb = vec![0u8; 0x80];
        sb[..4].copy_from_slice(b"NUP\x01");
        let toc_at = 0x80 + data.len() as u64;
        sb[8..0x10].copy_from_slice(&toc_at.to_le_bytes());
        sb[0x10..0x18].copy_from_slice(&(toc.len() as u64).to_le_bytes());
        sb[0x40..0x48].copy_from_slice(&(toc_at + toc.len() as u64).to_le_bytes());
        fs::write(path, [sb, data, toc].concat()).unwrap();
    }

    #[test]
    fn takes_the_newest_supported_version_and_keeps_the_old_dump_on_failure() {
        let tmp = std::env::temp_dir().join(format!("smg-launcher-nup-{}", std::process::id()));
        let _ = fs::remove_dir_all(&tmp);
        fs::create_dir_all(&tmp).unwrap();
        let (good, other, dest) = (tmp.join("good.nup"), tmp.join("other.nup"), tmp.join("unpacked"));
        nup(&good, &[(9, 0, "other game"), (7, 0, "base"), (7, 1, "update"), (7, 2, "add-on")]);
        nup(&other, &[(9, 0, "other game")]);
        let run = |file: &Path, ok: bool, stop: bool| {
            let check = move |_: &Path| if ok { Ok(()) } else { Err("wrongVersion") };
            import(file, &dest, 7, &check, &|_| true, &mut |_, _, _| {}, &move || stop)
        };
        assert_eq!(run(&good, true, false), Ok(()));
        let main = || fs::read_to_string(dest.join("exefs/main")).unwrap();
        assert_eq!(main(), "update");
        assert!(dest.join("romfs/hagi.config").is_file() && !dest.join("updates").exists());
        fs::write(dest.join("exefs/main"), "kept").unwrap();
        assert_eq!(run(&other, true, false), Err("wrongTitle".into()));
        assert_eq!(run(&good, false, false), Err("wrongVersion".into()));
        assert_eq!(run(&good, true, true), Err("cancelled".into()));
        assert_eq!(main(), "kept");
        assert!(!dest.with_extension("partial").exists());
        assert_eq!(run(&good, true, false), Ok(()));
        assert_eq!(main(), "update");
        // an update this build does not know: the base game
        let known = |exefs: &Path| fs::read_to_string(exefs.join("main")).unwrap() == "base";
        import(&good, &dest, 7, &|_| Ok(()), &known, &mut |_, _, _| {}, &|| false).unwrap();
        assert_eq!(main(), "base");
        fs::remove_dir_all(tmp).unwrap();
    }

    /// `NUP=<file> OUT=<empty folder> cargo test -- --ignored` unpacks a real package.
    #[test]
    #[ignore]
    fn real_package() {
        let (file, out) = (std::env::var("NUP").unwrap(), std::env::var("OUT").unwrap());
        let check = |dir: &Path| crate::game::check(dir);
        import(Path::new(&file), &Path::new(&out).join("unpacked"), crate::game::TITLE_ID, &check, &|e| crate::game::check_exefs(e).is_ok(), &mut |_, _, _| {}, &|| false).unwrap();
    }
}
