// SPDX-License-Identifier: GPL-3.0-or-later
//! Launcher for the Super Mario Galaxy recompilation: point it at your dump, set the game up, play.

mod mods;
mod amiibo;
mod desktop;
mod appimage;
mod discord;
mod game;
mod nup;
mod saves;
mod steam;
mod update;

use std::collections::VecDeque;
use std::fs;
use std::io::{BufRead, BufReader, Read, Write};
use std::os::unix::fs::PermissionsExt;
use std::os::unix::process::{CommandExt, ExitStatusExt};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use appimage::command;
use std::sync::atomic::{AtomicBool, AtomicI32, Ordering};
use std::sync::{Arc, Mutex};

use serde::{Deserialize, Serialize};
use tauri::{AppHandle, Emitter, Manager, State};
use tauri_plugin_dialog::{DialogExt, MessageDialogButtons, MessageDialogKind};

const LOG_LINES: usize = 600;
const SOURCE_STEPS: &[&str] = &["sources", "python", "lift", "configure", "build"];
/// With the AppImage's tools there is nothing to fetch or configure.
const BUNDLED_STEPS: &[&str] = &["lift", "build"];

fn steps() -> &'static [&'static str] {
    if appimage::toolchain().is_some() { BUNDLED_STEPS } else { SOURCE_STEPS }
}

#[derive(Default, Clone, Serialize, Deserialize)]
#[serde(default)]
struct Config {
    dump_dir: String,
    lang: String,
    discord_app_id: String,
    minimize_on_play: bool,
    trace_vulkan: bool,
    validation: bool,
    show_fps: bool,
    skip_update_check: bool,
    /// "auto" or a size of smg/src/sizes.h instead of the game's 1080p (not for every version of the game).
    resolution: String,
    /// Copies of the save while the game runs, every so many minutes ("" for none), and how many stay ("" for 10).
    autosave_minutes: String,
    autosave_keep: String,
}

/// The variables that turn the copies on (smg/src/autosave.cpp). Numbers only: they also go into a shell script.
fn autosave_env(config: &Config) -> Vec<(&'static str, u32)> {
    let Ok(minutes @ 1..) = config.autosave_minutes.parse::<u32>() else { return Vec::new() };
    let keep = config.autosave_keep.parse::<u32>().ok().filter(|&n| n > 0).unwrap_or(10);
    vec![("SMG_AUTOSAVE_MINUTES", minutes), ("SMG_AUTOSAVE_KEEP", keep)]
}

#[derive(Default, Clone, Serialize)]
struct Progress {
    /// idle, running, done, cancelled or error
    state: &'static str,
    step: &'static str,
    done: usize,
    total: usize,
    message: String,
}

#[derive(Default, Clone, Serialize)]
struct GameStatus {
    /// idle, running or exited
    state: &'static str,
    code: Option<i32>,
    crashed: bool,
    /// The run is being recorded for a report; after it, where the report is.
    recording: bool,
    report: Option<String>,
}

#[derive(Default, Clone, Serialize)]
struct UpdateStatus {
    /// idle, running, done or error
    state: &'static str,
    message: String,
    version: String,
    /// after an update: whether Set up has to run again, and whether the launcher has to be built again
    rebuild: bool,
    /// An AppImage: whether Set up has to run shows only once the new one has started.
    after_restart: bool,
    launcher: bool,
}

#[derive(Default)]
struct App {
    update: Mutex<UpdateStatus>,
    /// A setup or an unpack is running.
    busy: AtomicBool,
    cancel: AtomicBool,
    /// Process group of the current build step, 0 when there is none.
    build_group: AtomicI32,
    progress: Mutex<Progress>,
    log: Mutex<VecDeque<String>>,
    game: Mutex<GameStatus>,
}

type Shared<'a> = State<'a, Arc<App>>;

// ----- configuration and paths

fn config_file(app: &AppHandle) -> Result<PathBuf, String> {
    Ok(app.path().config_dir().map_err(|e| e.to_string())?.join("SMGRecomp/launcher.json"))
}

#[tauri::command]
fn get_config(app: AppHandle) -> Config {
    let mut c: Config =
        config_file(&app).ok().and_then(|p| fs::read(p).ok()).and_then(|b| serde_json::from_slice(&b).ok()).unwrap_or_default();
    // a dump in the checkout is found by itself
    let bundled = game::repo().join("smg/game");
    if c.dump_dir.is_empty() && game::check(&bundled).is_ok() {
        c.dump_dir = bundled.display().to_string();
    }
    c
}

#[tauri::command]
fn save_config(app: AppHandle, config: Config) -> Result<(), String> {
    let id = config.discord_app_id.trim();
    if !id.is_empty() && !id.eq_ignore_ascii_case("off") && discord::app_id(id).is_none() {
        return Err("badDiscordId".into());
    }
    let path = config_file(&app)?;
    fs::create_dir_all(path.parent().unwrap()).map_err(|e| e.to_string())?;
    fs::write(path, serde_json::to_vec_pretty(&config).unwrap()).map_err(|e| e.to_string())?;
    // Steam starts the script written when the game was added: it follows the settings
    let repo = game::repo();
    if start_script(&repo).is_file() {
        write_start_script(&repo, Path::new(&config.dump_dir), &config)?;
    }
    Ok(())
}

fn binary(repo: &Path) -> PathBuf {
    repo.join("smg/build/cmake/smg_boot")
}

fn run_dir(repo: &Path) -> PathBuf {
    repo.join("smg/build/run")
}

fn save_dir(app: &AppHandle) -> Result<PathBuf, String> {
    Ok(app.path().data_dir().map_err(|e| e.to_string())?.join("SMGRecomp/save"))
}

/// Exists from the start of a setup until it has finished.
fn unfinished(repo: &Path) -> PathBuf {
    repo.join("work/setup.unfinished")
}

fn complete(repo: &Path, dump: &str) -> bool {
    binary(repo).is_file() && !unfinished(repo).exists() && game::lifted_from(repo, Path::new(dump))
}

#[derive(Serialize)]
struct Overview {
    repo_ok: bool,
    exe: PathBuf,
    exe_exists: bool,
    run_dir: PathBuf,
    save_dir: PathBuf,
    backups_dir: PathBuf,
    /// The game version the build was made from.
    built_version: Option<String>,
}

#[tauri::command]
fn get_overview(app: AppHandle) -> Result<Overview, String> {
    let repo = game::repo();
    let exe = binary(&repo);
    Ok(Overview {
        repo_ok: repo.join("smg/tools/lift.py").is_file(),
        exe_exists: exe.is_file(),
        exe,
        run_dir: run_dir(&repo),
        save_dir: save_dir(&app)?,
        backups_dir: backups_dir(&app)?,
        built_version: game::built_version(&repo),
    })
}

// ----- the dump

#[derive(Serialize)]
struct Check {
    id: &'static str,
    ok: bool,
}

#[derive(Serialize)]
struct Dump {
    path: String,
    ok: bool,
    checks: Vec<Check>,
    version: Option<String>,
}

#[tauri::command]
fn validate_dump(path: String) -> Dump {
    let dir = Path::new(&path);
    Dump {
        ok: game::check(dir).is_ok(),
        checks: game::checks(dir).into_iter().map(|(id, ok)| Check { id, ok }).collect(),
        version: game::dump_version(dir),
        path,
    }
}

#[tauri::command]
async fn pick_folder(app: AppHandle, title: String, start: Option<String>) -> Option<PathBuf> {
    let mut dialog = app.dialog().file().set_title(title);
    if let Some(s) = start.filter(|s| Path::new(s).is_dir()) {
        dialog = dialog.set_directory(s);
    }
    dialog.blocking_pick_folder().and_then(|p| p.into_path().ok())
}

#[tauri::command]
async fn pick_nup(app: AppHandle) -> Option<PathBuf> {
    app.dialog().file().add_filter("nup", &["nup"]).blocking_pick_file().and_then(|p| p.into_path().ok())
}

/// Marks the launcher busy until dropped.
struct Busy(Arc<App>);

impl Busy {
    fn take(app: &Arc<App>) -> Result<Busy, String> {
        if app.busy.swap(true, Ordering::SeqCst) {
            return Err("busy".into());
        }
        app.cancel.store(false, Ordering::SeqCst);
        Ok(Busy(app.clone()))
    }
}

impl Drop for Busy {
    fn drop(&mut self) {
        self.0.busy.store(false, Ordering::SeqCst);
    }
}

#[derive(Serialize, Clone)]
struct Unpacked {
    done: u64,
    total: u64,
}

#[tauri::command]
async fn import_nup(app: AppHandle, state: Shared<'_>, path: PathBuf) -> Result<PathBuf, String> {
    let state = state.inner().clone();
    let _busy = Busy::take(&state)?;
    // a folder of its own: a successful unpack replaces what it holds
    let out = game::repo().join("smg/game/unpacked");
    tauri::async_runtime::spawn_blocking(move || {
        let mut shown = u64::MAX;
        let mut progress = |done: u64, total: u64, _: &str| {
            let percent = done * 100 / total.max(1);
            if percent != shown {
                shown = percent;
                let _ = app.emit("nup-progress", Unpacked { done, total });
            }
        };
        fs::create_dir_all(out.parent().unwrap()).map_err(|e| e.to_string())?;
        let check = |dir: &Path| game::check(dir);
        nup::import(&path, &out, game::TITLE_ID, &check, &|exefs| game::check_exefs(exefs).is_ok(), &mut progress, &|| state.cancel.load(Ordering::SeqCst))?;
        Ok(out)
    })
    .await
    .map_err(|e| e.to_string())?
}

// ----- setup

#[derive(Serialize)]
struct Step {
    id: &'static str,
    state: &'static str,
}

#[derive(Serialize)]
struct Tool {
    name: &'static str,
    ok: bool,
    found: String,
    hint: &'static str,
}

#[derive(Serialize)]
struct SetupStatus {
    complete: bool,
    steps: Vec<Step>,
    progress: Progress,
    log: Vec<String>,
    tools: Vec<Tool>,
    jobs: usize,
    built_version: Option<String>,
    /// The game was built before, and an update asks for Set up again.
    updated: bool,
}

fn tools() -> Vec<Tool> {
    if appimage::toolchain().is_some() {
        return vec![];
    }
    let python = if Path::new("/usr/bin/python3.12").is_file() { "python3.12" } else { "python3" };
    let list: [(&'static str, &str, &[&str], &'static str); 17] = [
        ("Python", python, &["--version"], "dnf: python3.12 · apt: python3 python3-venv"),
        ("clang", "clang", &["--version"], "dnf: clang · apt: clang"),
        ("CMake", "cmake", &["--version"], "dnf: cmake · apt: cmake"),
        ("Ninja", "ninja", &["--version"], "dnf: ninja-build · apt: ninja-build"),
        ("make", "make", &["--version"], "dnf: make · apt: make"),
        ("git", "git", &["--version"], "dnf: git · apt: git"),
        ("pkg-config", "pkg-config", &["--version"], "dnf: pkgconf-pkg-config · apt: pkg-config"),
        ("libvpx", "pkg-config", &["--modversion", "vpx"], "dnf: libvpx-devel · apt: libvpx-dev"),
        ("dav1d", "pkg-config", &["--modversion", "dav1d"], "dnf: libdav1d-devel · apt: libdav1d-dev"),
        ("libvorbis", "pkg-config", &["--modversion", "vorbis"], "dnf: libvorbis-devel · apt: libvorbis-dev"),
        ("ALSA", "pkg-config", &["--modversion", "alsa"], "dnf: alsa-lib-devel · apt: libasound2-dev"),
        ("PulseAudio", "pkg-config", &["--modversion", "libpulse"], "dnf: pulseaudio-libs-devel · apt: libpulse-dev"),
        ("PipeWire", "pkg-config", &["--modversion", "libpipewire-0.3"], "dnf: pipewire-devel · apt: libpipewire-0.3-dev"),
        ("X11", "pkg-config", &["--modversion", "x11"], "dnf: libX11-devel · apt: libx11-dev"),
        ("Xext", "pkg-config", &["--modversion", "xext"], "dnf: libXext-devel · apt: libxext-dev"),
        ("Wayland", "pkg-config", &["--modversion", "wayland-client"], "dnf: wayland-devel · apt: libwayland-dev"),
        ("xkbcommon", "pkg-config", &["--modversion", "xkbcommon"], "dnf: libxkbcommon-devel · apt: libxkbcommon-dev"),
    ];
    list.into_iter()
        .map(|(name, program, args, hint)| {
            let found = command(program).args(args).output().ok().filter(|o| o.status.success());
            let found = found.map(|o| String::from_utf8_lossy(&o.stdout).lines().next().unwrap_or("").to_string());
            Tool { name, ok: found.is_some(), found: found.unwrap_or_default(), hint }
        })
        .collect()
}

#[tauri::command]
fn setup_status(app: AppHandle, state: Shared) -> SetupStatus {
    let repo = game::repo();
    let progress = state.progress.lock().unwrap().clone();
    let running = progress.state == "running";
    let dump = get_config(app.clone()).dump_dir;
    // what is there already counts as done; what came out of the game only once a setup has finished
    let present = |id: &str| match id {
        "sources" => repo.join("third_party/nxrecomp/recomp/nxrecomp").is_dir(),
        "python" => repo.join("work/venv/bin/python").is_file(),
        "lift" => repo.join("smg/build/lift/main").is_dir() && complete(&repo, &dump),
        "configure" => repo.join("smg/build/cmake/CMakeCache.txt").is_file() && complete(&repo, &dump),
        _ => complete(&repo, &dump),
    };
    let steps = steps()
        .iter()
        .enumerate()
        .map(|(i, &id)| {
            let state = if running && i == progress.done {
                "running"
            } else if (matches!(progress.state, "running" | "error" | "cancelled") && i < progress.done) || (!running && present(id)) {
                "done"
            } else {
                "todo"
            };
            Step { id, state }
        })
        .collect();
    SetupStatus {
        complete: !running && complete(&repo, &dump),
        updated: !running && binary(&repo).is_file() && fs::read_to_string(unfinished(&repo)).is_ok_and(|s| s == appimage::UPDATED),
        built_version: game::built_version(&repo),
        steps,
        progress,
        log: state.log.lock().unwrap().iter().cloned().collect(),
        tools: tools(),
        jobs: std::thread::available_parallelism().map_or(1, |n| n.get()),
    }
}

struct Setup<'a> {
    app: &'a AppHandle,
    state: &'a App,
    repo: &'a Path,
    file: Mutex<fs::File>,
}

impl Setup<'_> {
    fn line(&self, line: String) {
        let _ = writeln!(self.file.lock().unwrap(), "{line}");
        let mut log = self.state.log.lock().unwrap();
        if log.len() == LOG_LINES {
            log.pop_front();
        }
        log.push_back(line.clone());
        let _ = self.app.emit("setup-log", [line]);
    }

    fn progress(&self, state: &'static str, done: usize, message: String) {
        let p = Progress { state, step: steps().get(done).copied().unwrap_or(""), done, total: steps().len(), message };
        *self.state.progress.lock().unwrap() = p.clone();
        let _ = self.app.emit("setup-status", p);
    }

    /// Runs one command in its own process group, sending its output to the page and the log.
    fn run(&self, program: &Path, args: &[&str]) -> Result<(), String> {
        if self.state.cancel.load(Ordering::SeqCst) {
            return Err("cancelled".into());
        }
        self.line(format!("$ {} {}", program.display(), args.join(" ")));
        let mut child = command(program)
            // the AppImage's Python sits on a read-only mount
            .env("PYTHONDONTWRITEBYTECODE", "1")
            .args(args)
            .current_dir(self.repo)
            .stdin(Stdio::null())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .process_group(0)
            .spawn()
            .map_err(|e| format!("{}: {e}", program.display()))?;
        self.state.build_group.store(child.id() as i32, Ordering::SeqCst);
        let pipes: [Box<dyn Read + Send>; 2] = [Box::new(child.stdout.take().unwrap()), Box::new(child.stderr.take().unwrap())];
        let exit = std::thread::scope(|scope| {
            for pipe in pipes {
                scope.spawn(move || {
                    for bytes in BufReader::new(pipe).split(b'\n').map_while(Result::ok) {
                        self.line(String::from_utf8_lossy(&bytes).into_owned());
                    }
                });
            }
            child.wait()
        });
        self.state.build_group.store(0, Ordering::SeqCst);
        if self.state.cancel.load(Ordering::SeqCst) {
            return Err("cancelled".into());
        }
        match exit.map_err(|e| e.to_string())? {
            e if e.success() => Ok(()),
            e => Err(format!("{}: {e}", program.display())),
        }
    }

    fn all(&self, exefs: &str) -> Result<(), (usize, String)> {
        let repo = self.repo;
        let system_python = Path::new(if Path::new("/usr/bin/python3.12").is_file() { "python3.12" } else { "python3" });
        let toolchain = appimage::toolchain();
        let python = toolchain.as_ref().map_or_else(|| repo.join("work/venv/bin/python"), |t| t.join("python/bin/python3"));
        let cmake = Path::new("cmake");
        for (i, &step) in steps().iter().enumerate() {
            self.progress("running", i, String::new());
            let result = match step {
                "sources" => self.run(system_python, &["smg/tools/fetch_nxrecomp.py"]),
                "python" => (|| {
                    if !python.is_file() {
                        self.run(system_python, &["-m", "venv", "work/venv"])?;
                    }
                    if self.run(&python, &["-c", "import lz4, capstone, elftools, zstandard"]).is_err() {
                        self.run(&python, &["-m", "pip", "install", "lz4", "capstone", "pyelftools", "zstandard"])?;
                    }
                    Ok(())
                })(),
                "lift" => self.run(&python, &["smg/tools/lift.py", exefs]),
                "configure" => {
                    let mut args = vec!["-S", "smg", "-B", "smg/build/cmake"];
                    // a build directory that exists keeps its generator and compiler
                    if !repo.join("smg/build/cmake/CMakeCache.txt").is_file() {
                        args.extend(["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_C_COMPILER=clang", "-DCMAKE_CXX_COMPILER=clang++"]);
                    }
                    self.run(cmake, &args)
                }
                _ => match toolchain.as_ref().map(|t| t.to_str()) {
                    Some(Some(t)) => self.run(&python, &["smg/tools/build_bundled.py", "--toolchain", t]),
                    Some(None) => Err("the AppImage is mounted at a path that is not UTF-8".into()),
                    None => self.run(cmake, &["--build", "smg/build/cmake", "--target", "smg_boot"]),
                },
            };
            result.map_err(|e| (i, e))?;
        }
        Ok(())
    }
}

#[tauri::command]
fn start_setup(app: AppHandle, state: Shared) -> Result<(), String> {
    let state = state.inner().clone();
    let busy = Busy::take(&state)?;
    if game::running() {
        return Err("gameRunning".into());
    }
    let repo = game::repo();
    let dump = PathBuf::from(get_config(app.clone()).dump_dir);
    game::check(&dump)?;
    let exefs = dump.join("exefs").to_str().ok_or("the dump path is not UTF-8")?.to_string();
    fs::create_dir_all(repo.join("work")).map_err(|e| e.to_string())?;
    let file = fs::File::create(repo.join("work/launcher-setup.log")).map_err(|e| e.to_string())?;
    fs::write(unfinished(&repo), "").map_err(|e| e.to_string())?;
    state.log.lock().unwrap().clear();
    std::thread::spawn(move || {
        let _busy = busy;
        let setup = Setup { app: &app, state: &state, repo: &repo, file: Mutex::new(file) };
        match setup.all(&exefs) {
            Ok(()) => {
                let _ = fs::remove_file(unfinished(&repo));
                setup.progress("done", steps().len(), "setupDone".into());
            }
            Err((i, e)) if e == "cancelled" => setup.progress("cancelled", i, "cancelled".into()),
            Err((i, e)) => setup.progress("error", i, e),
        }
    });
    Ok(())
}

fn stop_build(app: &App) {
    app.cancel.store(true, Ordering::SeqCst);
    let group = app.build_group.load(Ordering::SeqCst);
    if group > 0 {
        // SAFETY: signals the process group this launcher created for the build step
        unsafe { libc::kill(-group, libc::SIGTERM) };
    }
}

/// Stops a setup or an unpack.
#[tauri::command]
fn cancel_setup(state: Shared) {
    stop_build(&state);
}

// ----- play

#[tauri::command]
fn game_status(state: Shared) -> GameStatus {
    let mut s = state.game.lock().unwrap().clone();
    if game::running() {
        s.state = "running"; // also when it was started outside this launcher
    } else if s.state != "exited" {
        s.state = "idle";
    }
    s
}

/// The command that runs the game: in the run folder, in its own process group so that closing the launcher leaves it.
/// The game's language for the launcher's. None, as with no language chosen, leaves it to the system's locale.
fn game_language(lang: &str) -> Option<&'static str> {
    match lang {
        "de" => Some("German"),
        "en" => Some("AmericanEnglish"),
        _ => None,
    }
}

/// What SMG_RESOLUTION is set to. None, as with anything unknown, leaves the game at 1080p.
fn game_resolution(chosen: &str) -> Option<&'static str> {
    match chosen {
        "auto" => Some("auto"),
        "1440p" => Some("1440p"),
        "2160p" => Some("2160p"),
        "1080p-21:9" => Some("1080p-21:9"),
        "1440p-21:9" => Some("1440p-21:9"),
        "1600p-24:10" => Some("1600p-24:10"),
        "1080p-32:9" => Some("1080p-32:9"),
        _ => None,
    }
}

/// What the runtime writes about its own crash, beside the game.
fn crash_report(repo: &Path) -> PathBuf {
    binary(repo).with_file_name("smg_boot_crash.txt")
}

/// An end that calls for a report: not a clean exit, and not the player stopping the game from a terminal (SIGINT) or the
/// system ending it (SIGTERM).
fn crashed_badly(code: Option<i32>) -> bool {
    !matches!(code, Some(0 | 130 | 143))
}

fn exit_code(exit: &std::io::Result<std::process::ExitStatus>) -> Option<i32> {
    exit.as_ref().ok().and_then(|e| e.code().or_else(|| e.signal().map(|s| 128 + s)))
}

fn game_command(repo: &Path, config: &Config) -> Result<Command, String> {
    let dump = Path::new(&config.dump_dir);
    game::check(dump)?;
    let run = run_dir(repo);
    fs::create_dir_all(&run).map_err(|e| e.to_string())?;
    let out = fs::File::create(run.join("output.txt")).map_err(|e| e.to_string())?;
    let _ = fs::remove_file(run.join("vk_trace.txt"));   // an earlier game's, which a report must not pick up
    let crash = crash_report(repo);   // the same for its crash report, which is kept beside it
    let _ = fs::rename(&crash, crash.with_extension("prev.txt"));
    let mut c = command(binary(repo));
    c.arg("--exefs")
        .arg(dump.join("exefs"))
        .arg("--romfs")
        .arg(dump.join("romfs"))
        .current_dir(run)
        .stdin(Stdio::null())
        .stdout(out.try_clone().map_err(|e| e.to_string())?)
        .stderr(out)
        .process_group(0);
    amiibo::set_env(&mut c);
    if let Some(language) = game_language(&config.lang) {
        c.env("NXRT_SYSTEM_LANGUAGE", language);
    }
    if let Some(resolution) = game_resolution(&config.resolution) {
        c.env("SMG_RESOLUTION", resolution);
    }
    for (name, value) in autosave_env(config) {
        c.env(name, value.to_string());
    }
    if config.show_fps {
        c.env("SMG_FPS", "1");
    }
    if config.trace_vulkan {
        c.env("SMG_VK_TRACE", "1");
    }
    if config.validation {
        c.env("VK_LOADER_LAYERS_ENABLE", "*validation");
    }
    Ok(c)
}

#[tauri::command]
fn play(app: AppHandle, state: Shared) -> Result<(), String> {
    run_game(app, state, false)
}

/// Plays with the validation layer on and packs the logs into a zip once the game has ended.
#[tauri::command]
fn start_report(app: AppHandle, state: Shared) -> Result<(), String> {
    run_game(app, state, true)
}

fn run_game(app: AppHandle, state: Shared, report: bool) -> Result<(), String> {
    // held until the new status is stored: two clicks cannot start two games
    let mut status = state.game.lock().unwrap();
    if state.busy.load(Ordering::SeqCst) {
        return Err("busy".into());
    }
    if game::running() {
        return Err("gameRunning".into());
    }
    let repo = game::repo();
    if !complete(&repo, &get_config(app.clone()).dump_dir) {
        return Err("notSetUp".into());
    }
    let mut config = get_config(app.clone());
    config.validation |= report;
    let mut child = game_command(&repo, &config)?.spawn().map_err(|e| e.to_string())?;
    *status = GameStatus { state: "running", recording: report, ..Default::default() };
    let _ = app.emit("game-status", status.clone());
    let window = app.get_webview_window("main");
    if config.minimize_on_play {
        if let Some(w) = &window {
            let _ = w.minimize();
        }
    }
    let presence = discord::app_id(&config.discord_app_id).map(|id| discord::start(&id));
    let state = state.inner().clone();
    std::thread::spawn(move || {
        let exit = child.wait();
        drop(presence);
        let code = exit_code(&exit);
        // a crash is packed up at once: the next start overwrites the logs
        let report = (report || crashed_badly(code)).then(|| pack_report(&repo, save_dir(&app).ok().as_deref(), code)).and_then(Result::ok);
        let done = GameStatus { state: "exited", code, crashed: !exit.is_ok_and(|e| e.success()), recording: false, report };
        *state.game.lock().unwrap() = done.clone();
        if config.minimize_on_play {
            if let Some(w) = &window {
                let _ = w.unminimize();
            }
        }
        let _ = app.emit("game-status", done);
    });
    Ok(())
}

// ----- reports and saves

fn pack_report(repo: &Path, save: Option<&Path>, code: Option<i32>) -> Result<String, String> {
    let mut c = command(appimage::toolchain().map_or_else(|| "python3".into(), |t| t.join("python/bin/python3")));
    c.env("PYTHONDONTWRITEBYTECODE", "1").arg("smg/tools/report.py").current_dir(repo);
    if let Some(save) = save {
        c.arg("--save").arg(save);
    }
    if let Some(code) = code {
        c.arg("--exit-code").arg(code.to_string());
    }
    let out = c.output().map_err(|e| e.to_string())?;
    if !out.status.success() {
        return Err(String::from_utf8_lossy(&out.stderr).into_owned());
    }
    Ok(String::from_utf8_lossy(&out.stdout).trim().to_string())
}

#[tauri::command]
fn import_saves(app: AppHandle, state: Shared, path: PathBuf) -> Result<PathBuf, String> {
    // the same lock as Play, so the game cannot start in between
    let _status = state.game.lock().unwrap();
    if game::running() {
        return Err("gameRunning".into());
    }
    let save = save_dir(&app)?;
    let stamp = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_secs());
    // beside the runtime's own backups, under a name it does not prune
    let backup = save.with_file_name("save_backups").join(format!("before-import-{stamp}"));
    saves::import(&path, &save, &backup)?;
    Ok(backup)
}

fn backups_dir(app: &AppHandle) -> Result<PathBuf, String> {
    Ok(save_dir(app)?.with_file_name("save_backups"))
}

#[tauri::command]
fn backup_save(app: AppHandle) -> Result<PathBuf, String> {
    let seconds = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_secs());
    saves::backup(&save_dir(&app)?, &backups_dir(&app)?, seconds)
}

// ----- mods

/// The folder the game reads and the one mods are moved to when switched off, both beside the saves.
fn mod_dirs(app: &AppHandle) -> Result<(PathBuf, PathBuf), String> {
    let save = save_dir(app)?;
    Ok((save.with_file_name("mods"), save.with_file_name("mods_disabled")))
}

#[tauri::command]
fn list_mods(app: AppHandle) -> Result<Vec<mods::Mod>, String> {
    let (on, off) = mod_dirs(&app)?;
    Ok(mods::list(&on, &off))
}

#[tauri::command]
fn set_mod(app: AppHandle, state: Shared, name: String, enabled: bool) -> Result<(), String> {
    // the same lock as Play: the game reads the folder while it starts
    let _status = state.game.lock().unwrap();
    if game::running() {
        return Err("gameRunning".into());
    }
    let (on, off) = mod_dirs(&app)?;
    mods::set(&on, &off, &name, enabled)
}

/// Asks for a zipped Riivolution mod and converts it (smg/tools/import_mod.py) into the mods folder. None: cancelled.
#[tauri::command]
async fn import_mod(app: AppHandle, state: Shared<'_>, title: String) -> Result<Option<mods::Imported>, String> {
    let picked = app.dialog().file().set_title(title).add_filter("Riivolution (zip)", &["zip", "ZIP"]).blocking_pick_file();
    let Some(zip) = picked.and_then(|p| p.into_path().ok()) else { return Ok(None) };
    let dump = PathBuf::from(get_config(app.clone()).dump_dir);
    game::check_romfs(&dump.join("romfs"))?;
    let (on, off) = mod_dirs(&app)?;
    // converted beside the mods folder, so the game never sees half a mod
    let stage = on.with_file_name("mods_import");
    let shared = Arc::clone(&state);
    tauri::async_runtime::spawn_blocking(move || {
        let repo = game::repo();
        let mut c = command(appimage::toolchain().map_or_else(|| "python3".into(), |t| t.join("python/bin/python3")));
        c.env("PYTHONDONTWRITEBYTECODE", "1").arg("-I").arg(repo.join("smg/tools/import_mod.py")).arg(&zip);
        c.arg("--romfs").arg(dump.join("romfs")).arg("--out").arg(&stage);
        let out = c.output().map_err(|e| e.to_string())?;
        // the same lock as Play, only for the move: the game reads the folder while it starts
        let _status = shared.game.lock().unwrap();
        let result = mods::finish_import(&String::from_utf8_lossy(&out.stdout), &stage, &on, &off)
            .map_err(|e| if e.is_empty() { String::from_utf8_lossy(&out.stderr).into_owned() } else { e });
        let _ = fs::remove_dir_all(&stage);
        result.map(Some)
    })
    .await
    .map_err(|e| e.to_string())?
}

// ----- updates

#[tauri::command]
async fn check_update(app: AppHandle) -> Result<update::Check, String> {
    let current = app.package_info().version.to_string();
    tauri::async_runtime::spawn_blocking(move || update::check(&current, &game::repo(), appimage::file().is_some())).await.map_err(|e| e.to_string())?
}

#[tauri::command]
fn update_status(state: Shared) -> UpdateStatus {
    let mut s = state.update.lock().unwrap().clone();
    if s.state.is_empty() {
        s.state = "idle";
    }
    s
}

/// Where the launcher's build tools are: on the PATH, or a Rust inside the checkout's work/ folder.
fn build_command(repo: &Path, program: &str) -> Command {
    let mut c = command(program);
    let cargo = repo.join("work/cargo/bin");
    if cargo.join("cargo").is_file() {
        let path = std::env::var_os("PATH").unwrap_or_default();
        let paths = std::iter::once(cargo).chain(std::env::split_paths(&path));
        if let Ok(path) = std::env::join_paths(paths) {
            c.env("PATH", path);
        }
        c.env("RUSTUP_HOME", repo.join("work/rustup")).env("CARGO_HOME", repo.join("work/cargo"));
    }
    c
}

/// Builds this launcher again where it was built before, so that a restart runs the new one.
fn rebuild_launcher(repo: &Path) -> bool {
    let target = std::env::current_exe().ok().and_then(|e| Some(e.parent()?.parent()?.to_path_buf()));
    let run = |args: &[&str]| {
        let mut c = build_command(repo, "npm");
        c.args(args).current_dir(repo.join("launcher"));
        if let Some(t) = &target {
            c.env("CARGO_TARGET_DIR", t);
        }
        c.output().is_ok_and(|o| o.status.success())
    };
    run(&["ci", "--ignore-scripts"]) && run(&["run", "tauri", "build", "--", "--no-bundle"])
}

#[tauri::command]
fn start_update(app: AppHandle, state: Shared, release: update::Release) -> Result<(), String> {
    let state = state.inner().clone();
    let busy = Busy::take(&state)?;
    if game::running() {
        return Err("gameRunning".into());
    }
    let set = |app: &AppHandle, state: &App, s: UpdateStatus| {
        *state.update.lock().unwrap() = s.clone();
        let _ = app.emit("update-status", s);
    };
    let version = release.version.clone();
    set(&app, &state, UpdateStatus { state: "running", version: version.clone(), ..Default::default() });
    std::thread::spawn(move || {
        let _busy = busy;
        let repo = game::repo();
        let end = if let Some(file) = appimage::file() {
            // the next start unpacks its sources and asks for Set up again if the game changed
            match update::replace_appimage(&release, &file) {
                Ok(()) => UpdateStatus { state: "done", version, after_restart: true, ..Default::default() },
                Err(message) => UpdateStatus { state: "error", version, message, ..Default::default() },
            }
        } else {
            let url = format!("https://github.com/{}.git", update::REPO);
            match update::install(&repo, &url, &release.tag) {
                Ok(changed) => {
                    let rebuild = changed.iter().any(|f| f.starts_with("smg/") || f.starts_with("third_party/"));
                    if rebuild {
                        let _ = fs::create_dir_all(repo.join("work")).and_then(|()| fs::write(unfinished(&repo), appimage::UPDATED));
                    }
                    let launcher = changed.iter().any(|f| f.starts_with("launcher/")) && !rebuild_launcher(&repo);
                    UpdateStatus { state: "done", version, rebuild, launcher, ..Default::default() }
                }
                Err(message) => UpdateStatus { state: "error", version, message, ..Default::default() },
            }
        };
        set(&app, &state, end);
    });
    Ok(())
}

#[tauri::command]
fn restart_launcher(app: AppHandle) -> Result<(), String> {
    // not current_exe(): after a rebuild that names the replaced file
    let exe = appimage::file().map(PathBuf::into_os_string).or_else(|| std::env::args_os().next()).ok_or("unknown")?;
    command(exe).spawn().map_err(|e| e.to_string())?;
    app.exit(0);
    Ok(())
}

#[tauri::command]
fn open_project_page() -> Result<(), String> {
    xdg_open(Path::new(&format!("https://github.com/{}", update::REPO)))
}

// ----- opening files and folders

fn xdg_open(path: &Path) -> Result<(), String> {
    let mut child = command("xdg-open").arg(path).spawn().map_err(|e| e.to_string())?;
    std::thread::spawn(move || child.wait());
    Ok(())
}

#[tauri::command]
fn open_path(app: AppHandle, which: String) -> Result<(), String> {
    let repo = game::repo();
    let path = match which.as_str() {
        "setupLog" => repo.join("work/launcher-setup.log"),
        "gameLog" => run_dir(&repo).join("smg_boot.log"),
        "output" => run_dir(&repo).join("output.txt"),
        "runDir" => run_dir(&repo),
        "saveDir" => save_dir(&app)?,
        "reports" => repo.join("work/reports"),
        // where the game looks (smg_boot.cpp): beside the saves
        "modsDir" => {
            let dir = save_dir(&app)?.with_file_name("mods");
            fs::create_dir_all(&dir).map_err(|e| e.to_string())?;
            dir
        }
        "amiiboDir" => {
            let dir = amiibo::game_dir();
            fs::create_dir_all(&dir).map_err(|e| e.to_string())?;
            dir
        }
        _ => return Err("unknown".into()),
    };
    if !path.exists() {
        return Err("notThere".into());
    }
    xdg_open(&path)
}

// ----- amiibo

/// The name of the figure the game will scan, or none.
#[tauri::command]
fn amiibo_status() -> Option<String> {
    amiibo::newest(&amiibo::game_dir()).and_then(|p| p.file_stem().map(|n| n.to_string_lossy().into_owned()))
}

/// Asks for a dump and makes it the figure. False: cancelled.
#[tauri::command]
async fn amiibo_choose(app: AppHandle, title: String) -> Result<bool, String> {
    let picked = app.dialog().file().set_title(title).add_filter("amiibo", &["bin", "BIN"]).blocking_pick_file();
    let Some(path) = picked.and_then(|p| p.into_path().ok()) else { return Ok(false) };
    amiibo::choose(&path, &amiibo::game_dir()).map(|_| true)
}

// ----- Steam

/// The script the Steam shortcut starts: the game with the dump chosen now.
fn start_script(repo: &Path) -> PathBuf {
    run_dir(repo).join("play.sh")
}

fn write_start_script(repo: &Path, dump: &Path, config: &Config) -> Result<PathBuf, String> {
    let quote = |p: PathBuf| format!("'{}'", p.display().to_string().replace('\'', r"'\''"));
    let script = start_script(repo);
    fs::create_dir_all(run_dir(repo)).map_err(|e| e.to_string())?;
    let text = format!(
        "#!/bin/sh\ncd {} && {}{}{}{}NXRT_AMIIBO_DIR={} exec {} --exefs {} --romfs {}\n",
        quote(run_dir(repo)),
        if config.show_fps { "SMG_FPS=1 " } else { "" },
        autosave_env(config).iter().map(|(k, v)| format!("{k}={v} ")).collect::<String>(),
        game_resolution(&config.resolution).map(|r| format!("SMG_RESOLUTION={r} ")).unwrap_or_default(),
        game_language(&config.lang).map(|l| format!("NXRT_SYSTEM_LANGUAGE={l} ")).unwrap_or_default(),
        quote(amiibo::game_dir()),
        quote(binary(repo)),
        quote(dump.join("exefs")),
        quote(dump.join("romfs"))
    );
    fs::write(&script, text).map_err(|e| e.to_string())?;
    fs::set_permissions(&script, fs::Permissions::from_mode(0o755)).map_err(|e| e.to_string())?;
    Ok(script)
}

#[tauri::command]
fn steam_status() -> steam::State {
    steam::state(&start_script(&game::repo()))
}

#[derive(Serialize)]
struct Added {
    updated: bool,
    flatpak: Option<String>,
}

/// Adds the game to Steam. A running Steam has to close for that, so the player is asked first, in their language.
#[tauri::command]
async fn add_to_steam(app: AppHandle, title: String, question: String, ok: String, cancel: String) -> Result<Option<Added>, String> {
    let repo = game::repo();
    let config = get_config(app.clone());
    let dump = PathBuf::from(&config.dump_dir);
    game::check(&dump)?;
    let script = write_start_script(&repo, &dump, &config)?;
    let mut close = false;
    if steam::state(&script).running {
        close = app
            .dialog()
            .message(question)
            .title(title)
            .kind(MessageDialogKind::Info)
            .buttons(MessageDialogButtons::OkCancelCustom(ok, cancel))
            .blocking_show();
        if !close {
            return Ok(None);
        }
    }
    tauri::async_runtime::spawn_blocking(move || steam::add(&script, &run_dir(&repo), &repo, close))
        .await
        .map_err(|e| e.to_string())?
        .map(|(updated, flatpak)| Some(Added { updated, flatpak }))
}

fn main() {
    if let Err(e) = appimage::prepare() {
        eprintln!("{e}");
        std::process::exit(1);
    }
    desktop::install();
    // SMG_PLAY=1 starts the game without the window
    let play_now = std::env::var_os("SMG_PLAY").is_some_and(|v| v == "1");
    // WebKitGTK's DMA-BUF renderer gives a blank window or a protocol error on NVIDIA under Wayland
    if std::env::var_os("WEBKIT_DISABLE_DMABUF_RENDERER").is_none() {
        std::env::set_var("WEBKIT_DISABLE_DMABUF_RENDERER", "1");
    }
    let state = Arc::new(App::default());
    let on_exit = state.clone();
    let app = tauri::Builder::default()
        .plugin(tauri_plugin_dialog::init())
        .manage(state)
        .invoke_handler(tauri::generate_handler![
            get_config, save_config, get_overview, validate_dump, pick_folder, pick_nup, import_nup, setup_status,
            start_setup, cancel_setup, game_status, play, open_path, steam_status, add_to_steam, start_report, import_saves,
            list_mods, set_mod, import_mod, backup_save, check_update, update_status, start_update, restart_launcher, open_project_page, amiibo_status, amiibo_choose
        ])
        .setup(move |app| {
            if play_now {
                let repo = game::repo();
                // the same guards as Play; when one fails the window opens instead, which says why
                if complete(&repo, &get_config(app.handle().clone()).dump_dir) && !game::running() {
                    if let Ok(Ok(mut child)) = game_command(&repo, &get_config(app.handle().clone())).map(|mut c| c.spawn()) {
                        // stays, unseen, until the game has ended: a crash still gets its report
                        if let Some(window) = app.get_webview_window("main") {
                            let _ = window.hide();
                        }
                        let app = app.handle().clone();
                        std::thread::spawn(move || {
                            let code = exit_code(&child.wait());
                            if crashed_badly(code) {
                                match pack_report(&repo, save_dir(&app).ok().as_deref(), code) {
                                    Ok(path) => eprintln!("the game crashed; report: {path}"),
                                    Err(e) => eprintln!("the game crashed; no report: {e}"),
                                }
                            }
                            app.exit(0);
                        });
                    }
                }
            }
            Ok(())
        })
        .build(tauri::generate_context!())
        .expect("cannot start the launcher");
    app.run(move |_, event| {
        if let tauri::RunEvent::Exit = event {
            stop_build(&on_exit);
        }
    });
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_crash_gets_a_report() {
        assert!(!crashed_badly(Some(0)) && !crashed_badly(Some(130)) && !crashed_badly(Some(143)));
        // the runtime's own handler, a segfault, an abort, a kill, and an end nobody saw
        assert!([Some(4), Some(139), Some(134), Some(137), None].into_iter().all(crashed_badly));
    }

    #[test]
    fn the_game_follows_a_chosen_language_and_else_the_system() {
        assert_eq!(game_language("de"), Some("German"));
        assert_eq!(game_language("en"), Some("AmericanEnglish"));
        assert_eq!(game_language(""), None);
    }

    #[test]
    fn the_start_script_carries_the_language() {
        let tmp = std::env::temp_dir().join(format!("smg-script-{}", std::process::id()));
        let written = |config: Config| fs::read_to_string(write_start_script(&tmp, Path::new("/dump"), &config).unwrap()).unwrap();
        let script = |lang: &str| written(Config { lang: lang.into(), ..Default::default() });
        assert!(!script("de").contains("SMG_RESOLUTION"));
        for chosen in ["auto", "1440p", "2160p", "1080p-21:9", "1440p-21:9", "1600p-24:10", "1080p-32:9"] {
            let text = written(Config { resolution: chosen.into(), ..Default::default() });
            assert!(text.contains(&format!(" && SMG_RESOLUTION={chosen} ")), "{text}");
        }
        assert!(!written(Config { resolution: "8k; rm".into(), ..Default::default() }).contains("SMG_RESOLUTION"));
        assert!(script("de").contains("NXRT_SYSTEM_LANGUAGE=German "));
        assert!(!script("").contains("NXRT_SYSTEM_LANGUAGE"));
        fs::remove_dir_all(tmp).unwrap();
    }
}
