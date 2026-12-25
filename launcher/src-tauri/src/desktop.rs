// SPDX-License-Identifier: GPL-3.0-or-later
//! The AppImage puts itself into the desktop's application menu: a .desktop file and its icon under ~/.local/share,
//! pointing at the AppImage file, kept current when that is moved. SMG_NO_DESKTOP_ENTRY=1 turns it off.

use std::fs;
use std::path::{Path, PathBuf};

use crate::appimage;

const NAME: &str = "smg-ns-recomp";
const ICON: &[u8] = include_bytes!("../icons/128x128.png");

/// A value of a .desktop file: one line, backslashes doubled. A line break in a path cannot add lines.
fn value(s: &str) -> String {
    s.replace('\\', "\\\\").replace('\n', "\\n").replace('\r', "\\r")
}

/// A program path as one quoted argument of an Exec line (quoting first, then the escaping every value has; "%" is "%%").
fn argument(path: &str) -> String {
    let mut quoted = String::from("\"");
    for c in path.chars() {
        if matches!(c, '"' | '`' | '$' | '\\') {
            quoted.push('\\');
        }
        quoted.push(c);
        if c == '%' {
            quoted.push('%');
        }
    }
    quoted.push('"');
    value(&quoted)
}

fn entry(appimage: &str, icon: &str) -> String {
    let exec = argument(appimage);
    // GLib looks the program up before it turns "%%" back into "%", so a path with one has to be an argument of `env`
    let open = if appimage.contains('%') && !appimage.contains('=') { format!("env {exec}") } else { exec.clone() };
    // `env` takes an argument with a '=' for a variable, the program's path included: no direct start for such a path
    let play = if appimage.contains('=') {
        String::new()
    } else {
        format!("Actions=Play;\n\n[Desktop Action Play]\nName=Play directly\nName[de]=Direkt spielen\nExec=env SMG_PLAY=1 {exec}\n")
    };
    format!(
        "[Desktop Entry]\nType=Application\nName=Super Mario Galaxy (recomp)\nComment=Launcher for the Super Mario Galaxy recompilation\n\
         Comment[de]=Launcher für die Super-Mario-Galaxy-Recompilation\nExec={open}\nIcon={}\nTerminal=false\nCategories=Game;\n\
         StartupWMClass=smg-launcher\n{play}",
        value(icon)
    )
}

/// Writes the icon and the entry under `share`. Returns true when the entry changed.
fn write(appimage: &str, share: &Path) -> std::io::Result<bool> {
    let icon = share.join("icons/hicolor/128x128/apps").join(format!("{NAME}.png"));
    if fs::read(&icon).ok().as_deref() != Some(ICON) {
        fs::create_dir_all(icon.parent().unwrap())?;
        fs::write(&icon, ICON)?;
    }
    // the icon by its path: a theme name is looked up in a cache that may be older than the icon
    let text = entry(appimage, &icon.to_string_lossy());
    let file = share.join("applications").join(format!("{NAME}.desktop"));
    if fs::read_to_string(&file).ok().as_deref() == Some(text.as_str()) {
        return Ok(false);
    }
    fs::create_dir_all(file.parent().unwrap())?;
    fs::write(&file, text)?;
    Ok(true)
}

/// Called once at start; does nothing outside an AppImage. A failure only logs.
pub fn install() {
    if std::env::var_os("SMG_NO_DESKTOP_ENTRY").is_some_and(|v| v == "1") {
        return;
    }
    let Some(file) = appimage::file() else { return };
    // a desktop entry is UTF-8 text: a path that is not cannot be written into one
    let Some(file) = file.to_str() else { return };
    let share = std::env::var_os("XDG_DATA_HOME")
        .map(PathBuf::from)
        .filter(|p| p.is_absolute())
        .unwrap_or_else(|| PathBuf::from(std::env::var_os("HOME").unwrap_or_default()).join(".local/share"));
    match write(file, &share) {
        // menus pick the file up on their own; refreshing the cache is a courtesy where the tool exists
        Ok(true) => {
            let _ = appimage::command("update-desktop-database").arg(share.join("applications")).status();
        }
        Ok(false) => {}
        Err(e) => eprintln!("cannot add the menu entry: {e}"),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn writes_the_entry_and_icon_and_follows_a_moved_appimage() {
        let share = std::env::temp_dir().join(format!("smg-desktop-{}", std::process::id()));
        let _ = fs::remove_dir_all(&share);
        assert!(write("/a b/SMG.AppImage", &share).unwrap());
        assert!(!write("/a b/SMG.AppImage", &share).unwrap());
        assert!(write("/c/SMG.AppImage", &share).unwrap());
        let text = fs::read_to_string(share.join("applications/smg-ns-recomp.desktop")).unwrap();
        assert!(text.contains("\nExec=\"/c/SMG.AppImage\"\n") && text.contains("\nExec=env SMG_PLAY=1 \"/c/SMG.AppImage\"\n"), "{text}");
        assert!(share.join("icons/hicolor/128x128/apps/smg-ns-recomp.png").is_file());
        fs::remove_dir_all(share).unwrap();
    }

    #[test]
    fn an_awkward_path_stays_one_argument_and_adds_no_lines() {
        let text = entry("/home/a b/$X 100%/back\\slash.AppImage", "i");
        assert!(text.contains(r#"Exec=env "/home/a b/\\$X 100%%/back\\\\slash.AppImage""#), "{text}");
        assert_eq!(entry("/x\nExec=false\r", "i\nHidden=true").lines().count(), entry("/x=y", "i").lines().count());
        assert!(!entry("/a=b/SMG.AppImage", "i").contains("SMG_PLAY"));
    }
}
