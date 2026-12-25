// SPDX-License-Identifier: GPL-3.0-or-later
//! Updates from inside the launcher: ask GitHub for the newest release of the project. An AppImage downloads the release's
//! AppImage, checks it against the SHA-256 GitHub lists and takes its place. A git checkout fetches the release's tag and
//! fast-forwards to it; changes of your own are never merged over or thrown away: with uncommitted changes, or a history
//! that went its own way, nothing is touched.

use std::path::Path;
use std::process::Command;
use std::time::Duration;

use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};

/// The project's page. A build for another fork sets SMG_UPDATE_REPO (owner/name).
pub const REPO: &str = match option_env!("SMG_UPDATE_REPO") {
    Some(r) => r,
    None => "Bikilo2/smg-ns-recomp",
};

#[derive(Serialize, Deserialize, Clone, Default)]
pub struct Release {
    pub tag: String,
    pub version: String,
    pub notes: String,
    pub page: String,
    /// the release's AppImage; empty when it has none
    pub asset_url: String,
    /// lowercase hex; empty when GitHub lists no digest, and then nothing is installed
    pub sha256: String,
}

#[derive(Serialize, Clone, Default)]
pub struct Check {
    pub current: String,
    /// None: the project has no release yet
    pub latest: Option<Release>,
    pub newer: bool,
    /// false when this is not a git checkout, which cannot be updated from here
    pub package: bool,
}

/// "v1.2.3" or "1.2.3-x" -> (1, 2, 3)
pub fn parse_version(s: &str) -> Option<(u64, u64, u64)> {
    let s = s.trim().trim_start_matches(['v', 'V']);
    let mut it = s.split('.').map(|p| p.chars().take_while(|c| c.is_ascii_digit()).collect::<String>().parse::<u64>().ok());
    Some((it.next()??, it.next().flatten().unwrap_or(0), it.next().flatten().unwrap_or(0)))
}

/// A tag that is safe to hand to git: a version, nothing that reads as an option or a path.
fn safe_tag(tag: &str) -> bool {
    parse_version(tag).is_some()
        && !tag.starts_with('-')
        && !tag.contains("..")
        && tag.chars().all(|c| c.is_ascii_alphanumeric() || ".-_+".contains(c))
}

/// Orders versions: by number, and a final release above its release candidates.
fn order(s: &str) -> Option<((u64, u64, u64), bool)> {
    Some((parse_version(s)?, !s.contains('-')))
}

/// The newest final release in GitHub's `/releases` list. Drafts and pre-releases are not offered.
pub fn newest(list: &serde_json::Value) -> Option<Release> {
    list.as_array()?
        .iter()
        .filter(|r| !r["draft"].as_bool().unwrap_or(false) && !r["prerelease"].as_bool().unwrap_or(false))
        .filter_map(|r| {
            let tag = r["tag_name"].as_str().filter(|t| safe_tag(t))?;
            let image = r["assets"].as_array().and_then(|a| a.iter().find(|a| a["name"].as_str().is_some_and(|n| n.ends_with(".AppImage"))));
            let field = |name: &str| image.and_then(|a| a[name].as_str()).unwrap_or_default();
            let release = Release {
                asset_url: field("browser_download_url").to_string(),
                sha256: field("digest").strip_prefix("sha256:").unwrap_or_default().to_ascii_lowercase(),
                tag: tag.to_string(),
                version: tag.trim_start_matches(['v', 'V']).to_string(),
                notes: r["body"].as_str().unwrap_or_default().replace("\r\n", "\n"),
                page: r["html_url"].as_str().unwrap_or_default().to_string(),
            };
            Some((order(tag)?, release))
        })
        .max_by_key(|(v, _)| *v)
        .map(|(_, r)| r)
}

fn agent(timeout: Duration) -> ureq::Agent {
    let tls = ureq::tls::TlsConfig::builder().provider(ureq::tls::TlsProvider::NativeTls).build();
    ureq::Agent::new_with_config(ureq::Agent::config_builder().tls_config(tls).timeout_global(Some(timeout)).user_agent("smg-launcher").build())
}

fn latest() -> Result<Option<Release>, String> {
    let url = format!("https://api.github.com/repos/{REPO}/releases?per_page=20");
    let mut answer = match agent(Duration::from_secs(30)).get(&url).header("Accept", "application/vnd.github+json").call() {
        Ok(a) => a,
        // not there, or not public yet
        Err(ureq::Error::StatusCode(404)) => return Ok(None),
        Err(e) => return Err(format!("GitHub: {e}")),
    };
    let body = answer.body_mut().read_to_string().map_err(|e| format!("GitHub: {e}"))?;
    let list = serde_json::from_str(&body).map_err(|e| format!("GitHub: {e}"))?;
    Ok(newest(&list))
}

/// Only an asset of this project's releases is downloaded: the release comes back from the page.
fn own_asset(url: &str) -> bool {
    let prefix = format!("https://github.com/{REPO}/releases/download/").to_ascii_lowercase();
    url.to_ascii_lowercase().strip_prefix(&prefix).is_some_and(|rest| !rest.contains("..") && !rest.contains('%'))
}

/// Writes `data` beside `file`, and puts it in its place only when its SHA-256 is `sha256`.
fn put_in_place(data: &mut dyn std::io::Read, sha256: &str, file: &Path) -> Result<(), String> {
    let part = file.with_extension("update");
    let written = (|| {
        let mut out = std::fs::File::create(&part)?;
        let mut hash = Sha256::new();
        let mut buf = vec![0u8; 1 << 16];
        loop {
            let n = data.read(&mut buf)?;
            if n == 0 {
                break;
            }
            hash.update(&buf[..n]);
            std::io::Write::write_all(&mut out, &buf[..n])?;
        }
        std::io::Result::Ok(hash.finalize().iter().map(|b| format!("{b:02x}")).collect::<String>())
    })();
    let result = match written {
        Err(e) => Err(format!("{}: {e}", part.display())),
        Ok(got) if got != sha256 => Err("updateChecksum".into()),
        Ok(_) => std::fs::set_permissions(&part, std::os::unix::fs::PermissionsExt::from_mode(0o755))
            .and_then(|()| std::fs::rename(&part, file))
            .map_err(|e| format!("{}: {e}", file.display())),
    };
    if result.is_err() {
        let _ = std::fs::remove_file(&part);
    }
    result
}

/// Downloads the release's AppImage over `file`.
pub fn replace_appimage(release: &Release, file: &Path) -> Result<(), String> {
    if release.sha256.len() != 64 || !own_asset(&release.asset_url) {
        return Err("updateNoImage".into());
    }
    let mut answer = agent(Duration::from_secs(3600)).get(&release.asset_url).call().map_err(|e| format!("GitHub: {e}"))?;
    put_in_place(&mut answer.body_mut().as_reader(), &release.sha256, file)
}

pub fn check(current: &str, repo: &Path, appimage: bool) -> Result<Check, String> {
    let latest = latest()?;
    let newer = latest.as_ref().is_some_and(|r| order(&r.version) > order(current));
    Ok(Check { current: current.to_string(), latest, newer, package: appimage || repo.join(".git").exists() })
}

fn git(repo: &Path, args: &[&str]) -> Result<String, String> {
    let out = Command::new("git")
        .arg("-C")
        .arg(repo)
        .args(args)
        .env("GIT_TERMINAL_PROMPT", "0")
        .output()
        .map_err(|e| format!("git: {e}"))?;
    if !out.status.success() {
        return Err(format!("git {}: {}", args[0], String::from_utf8_lossy(&out.stderr).trim()));
    }
    Ok(String::from_utf8_lossy(&out.stdout).trim().to_string())
}

/// Fast-forwards `repo` to `tag` of the repository at `url`. Returns the files that changed.
pub fn install(repo: &Path, url: &str, tag: &str) -> Result<Vec<String>, String> {
    if !safe_tag(tag) {
        return Err("updateBadTag".into());
    }
    if !git(repo, &["status", "--porcelain", "--untracked-files=no"])?.is_empty() {
        return Err("updateDirty".into());
    }
    let before = git(repo, &["rev-parse", "HEAD"])?;
    git(repo, &["fetch", "--no-tags", url, &format!("refs/tags/{tag}")])?;
    if git(repo, &["merge-base", "--is-ancestor", &before, "FETCH_HEAD"]).is_err() {
        return Err("updateDiverged".into());
    }
    git(repo, &["merge", "--ff-only", "FETCH_HEAD"])?;
    Ok(git(repo, &["diff", "--name-only", &before, "HEAD"])?.lines().map(String::from).collect())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn picks_the_newest_release_with_a_usable_tag() {
        let list = serde_json::json!([
            { "tag_name": "v0.2.0", "body": "a\r\nb" },
            { "tag_name": "v0.10.0" },
            { "tag_name": "v0.11.0-rc1", "prerelease": true },
            { "tag_name": "v9.0.0", "draft": true },
            { "tag_name": "--upload-pack=x" },
            { "tag_name": "nightly" },
        ]);
        assert_eq!(newest(&list).unwrap().version, "0.10.0");
        assert!(newest(&serde_json::json!([])).is_none());
        // a final release is newer than its candidate, in whatever order they are listed
        assert!(order("0.2.0") > order("0.2.0-rc1"));
        let both = serde_json::json!([{ "tag_name": "v0.2.0" }, { "tag_name": "v0.2.0-rc1" }]);
        assert_eq!(newest(&both).unwrap().tag, "v0.2.0");
    }

    #[test]
    fn a_download_takes_the_place_only_with_the_right_checksum() {
        let file = std::env::temp_dir().join(format!("smg-launcher-image-{}.AppImage", std::process::id()));
        std::fs::write(&file, "old").unwrap();
        // sha256 of "new"
        let sum = "11507a0e2f5e69d5dfa40a62a1bd7b6ee57e6bcd85c67c9b8431b36fff21c437";
        assert_eq!(put_in_place(&mut "bad".as_bytes(), sum, &file), Err("updateChecksum".into()));
        assert_eq!(std::fs::read_to_string(&file).unwrap(), "old");
        assert_eq!(put_in_place(&mut "new".as_bytes(), sum, &file), Ok(()));
        assert_eq!(std::fs::read_to_string(&file).unwrap(), "new");
        assert!(own_asset(&format!("https://github.com/{REPO}/releases/download/v1.0.0/a.AppImage")));
        assert!(!own_asset("https://example.com/a.AppImage"));
        std::fs::remove_file(file).unwrap();
    }

    #[test]
    fn only_fast_forwards_a_clean_checkout() {
        let tmp = std::env::temp_dir().join(format!("smg-launcher-update-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&tmp);
        let (origin, clone) = (tmp.join("origin"), tmp.join("clone"));
        std::fs::create_dir_all(&origin).unwrap();
        let commit = |dir: &Path, file: &str, text: &str| {
            std::fs::write(dir.join(file), text).unwrap();
            git(dir, &["add", file]).unwrap();
            git(dir, &["-c", "user.name=t", "-c", "user.email=t@t", "-c", "commit.gpgsign=false", "commit", "-qm", text]).unwrap();
        };
        git(&origin, &["init", "-q"]).unwrap();
        commit(&origin, "a", "one");
        git(&tmp, &["clone", "-q", origin.to_str().unwrap(), "clone"]).unwrap();
        commit(&origin, "b", "two");
        git(&origin, &["tag", "v1.0.0"]).unwrap();
        let url = origin.to_str().unwrap();

        std::fs::write(clone.join("a"), "mine").unwrap();
        assert_eq!(install(&clone, url, "v1.0.0"), Err("updateDirty".into()));
        git(&clone, &["checkout", "-q", "a"]).unwrap();
        assert_eq!(install(&clone, url, "v1.0.0"), Ok(vec!["b".to_string()]));

        commit(&clone, "c", "local");
        commit(&origin, "d", "three");
        git(&origin, &["tag", "v1.1.0"]).unwrap();
        assert_eq!(install(&clone, url, "v1.1.0"), Err("updateDiverged".into()));
        assert!(clone.join("c").is_file() && !clone.join("d").exists());
        std::fs::remove_dir_all(tmp).unwrap();
    }
}
