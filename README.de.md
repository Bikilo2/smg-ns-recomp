# Super Mario Galaxy Recompilation (experimentell, Linux)

[English](README.md) · **Deutsch**

*Super Mario Galaxy* für Nintendo Switch (`010099C022B96000`, v1.0.0, v1.2.0 oder v1.3.1) als natives Linux-Programm. Die ARM64-Module des Spiels werden nach C++ übersetzt, kompiliert und mit der Laufzeit in `third_party/fefw-recomp` gelinkt. Kein Emulator. Das Spiel ruft Vulkan selbst auf; eine Brücke reicht die Aufrufe an deinen Treiber weiter.

> [!IMPORTANT]
> Dieses Repository enthält weder Spielcode noch Spieldaten oder Schlüssel, und nichts hier entschlüsselt etwas. Du brauchst deine eigene entpackte Kopie des Spiels oder eine `.nup` davon. Alles daraus Abgeleitete wird auf deinem PC gebaut und darf nicht weitergegeben werden.

## Stand

| Bereich | Stand |
|---|---|
| Getestet auf | Ein Rechner: NVIDIA RTX 4080, Fedora (KDE, Wayland) |
| Fortschritt | Startet, die Filme laufen wie erwartet, und mehrere Level wurden gespielt; durchgespielt wurde das Spiel noch nicht |
| Zwischensequenzen | VP9-Filme werden auf der GPU dekodiert (Vulkan Video, bei NVIDIA auch NVDEC), mit libvpx auf der CPU als Rückfall |
| Auflösung | 1920x1080, 2560x1440, 3840x2160, oder breiter mit weiterem Sichtfeld (2560x1080, 3440x1440, 3840x1600, 32:9), oder automatisch passend zum Bildschirm, unter **Einstellungen → Grafik → Auflösung** |
| Steuerung | Erstes Gamepad als Spieler 1. Sternenzeiger allein mit dem Gamepad (Klick auf den rechten Stick, siehe unten) oder mit der Maus (linke Taste A, rechte Taste ZR). Wo man an der Konsole zum Rochensurfen den Controller neigt, lenkt der linke Stick. Ein Controller mit Bewegungssensoren (PlayStation, Switch Pro) nutzt sie zum Zeigen, Neigen und Schütteln wie an der Konsole (noch nicht getestet). F11 schaltet den Vollbildmodus ein und aus, F3 die Bildratenanzeige. In einem Fenster, das nicht 16:9 ist, bekommt das Bild schwarze Balken |

### Nur mit dem Gamepad spielen

Das Spiel braucht den Sternenzeiger, schon zur Wahl des Spielstands. **Ein Klick auf den rechten Stick** schaltet ihn von der Kamera auf den Zeiger um, ein weiterer Klick wieder zurück. Beim Zeigen ist **RB** zugleich A, **ein Klick auf den linken Stick** zentriert den Zeiger, und **RT** verschießt wie gewohnt Sternenteile. Drehen mit X oder Y.

### Sprache

Das Spiel folgt der Oberflächensprache des Launchers (Deutsch oder Englisch). Solange keine gewählt wurde, folgt es der Systemsprache.

### Mods (experimentell)

Die Mod-Unterstützung ist experimentell: Nicht jeder Mod lässt sich umwandeln oder läuft.

Ein Mod ist ein Ordner in `~/.local/share/SMGRecomp/mods/` (**Mods-Ordner öffnen** im Reiter Mods des Launchers, wo sich jeder Mod abschalten lässt), der Spieldateien ersetzt: `<Modname>/romfs/` enthält Dateien unter denselben Pfaden wie im `romfs/` des Spiels. Mods gelten ab dem nächsten Start. Ändern zwei Mods dieselbe Datei, gewinnt der Ordner, der im Alphabet zuerst kommt. Das Projekt liefert keine Mods mit.

**Riivolution-Mod importieren (ZIP)** in diesem Reiter wandelt einen für die Wii-Fassung gemachten Mod direkt aus der ZIP um und vergleicht dabei mit deinem eigenen Dump. Umgewandelt werden Modelle, Stimmen, Geräusche und Musik. Texte, Texturen außerhalb von Modellen, Animationen und neue Dateien nicht; der Launcher listet auf, was er ausgelassen hat. Code-Patches wirken nicht, und bietet ein Mod Auswahlen an, wird jeweils die erste genommen. Ohne Launcher: `smg/tools/import_mod.py <mod.zip> --romfs <Dump>/romfs --out <Mods-Ordner>`.

### Spielstände sichern

**Spielstand sichern** auf der Seite Spielen behält eine Kopie des jetzigen Spielstands mit Datum; **Sicherung zurückspielen** holt eine zurück und behält den ersetzten Spielstand. Unter **Einstellungen → Spielstände** kann das Spiel den Spielstand außerdem alle paar Minuten kopieren, solange es läuft, und die letzten Kopien behalten.

### amiibo

Das Spiel kann ein `.bin`-Abbild einer eigenen amiibo scannen (NTAG215; 532, 540 oder 572 Bytes). Wähle es im Launcher unter **Einstellungen > amiibo** aus oder lege es in `~/.local/share/SMGRecomp/amiibo/` ab. Danach den amiibo-Knopf im Pausenmenü des Spiels benutzen. Eine einzelne Datei wird direkt gescannt. Bei mehreren Dateien (auch in Unterordnern) zeigt das Spiel eine Liste: Steuerkreuz oder linker Stick zum Auswählen (links und rechts blättern), A zum Bestätigen, B zurück, oder Pfeiltasten, Enter und Esc. Physische Figuren werden nicht gelesen, und das Projekt liefert keine Abbilder mit.

### Spielversion

Die **Einrichtung** zeigt, welche Version in den gewählten Dateien steckt (1.0.0, 1.2.0 oder 1.3.1) und aus welcher der fertige Build gebaut wurde; **Spielen** zeigt sie ebenfalls. Eine unbekannte Version erscheint als `?` mit dem Anfang ihrer Build-ID. Nach einem Versionswechsel erneut **Einrichten**.

### Ein Problem melden

Nach einem Absturz packt der Launcher so ein ZIP von selbst. **Bericht aufzeichnen** (unter **Spielen** und **Info**) startet das Spiel mit der Vulkan-Validierungsschicht. Spiele, bis das Problem auftritt, und schließe dann das Spiel. Das ZIP in `work/reports` (beim AppImage in `~/.local/share/SMGRecomp/app`) enthält die Logs, System, GPU und Treiber sowie **eine Kopie deines Spielstands**, damit sich das Problem nachstellen lässt; dein Benutzername wird aus den Texten entfernt. Sieh hinein, bevor du es an eine öffentliche Meldung anhängst. Um einen Spielstand aus so einem ZIP zu laden, entpacke es und nutze **Spielstände importieren** unter **Spielen**.

## Voraussetzungen

Ein 64-Bit-Linux-Desktop mit Vulkan-Treiber (glibc 2.36 oder neuer: Debian 12, Ubuntu 24.04, Fedora 38) und eine eigene Kopie des Spiels. Für das AppImage muss sonst nichts installiert werden. Etwa 8 GB freier Speicherplatz für das entpackte Spiel und den Build.

## Download

Veröffentlichungen erscheinen unter [github.com/Bikilo2/smg-ns-recomp](https://github.com/Bikilo2/smg-ns-recomp/releases). Lade `SMG-launcher-<version>-linux-x86_64.AppImage` herunter, mache es mit `chmod +x` ausführbar und starte es. Es ist vollständig eigenständig: Compiler, Python, Recompiler und Laufzeit sind enthalten. Wähle unter **Einrichtung** deinen Dump-Ordner oder dein `.nup` und starte die Einrichtung: Sie recompiliert das Spiel auf deinem PC (Spielcode darf nicht mitgeliefert werden), das dauert einige Minuten. Gearbeitet wird in `~/.local/share/SMGRecomp/app`, und der Updater ersetzt das AppImage durch die neueste Version. Nach einem Update bittet der Launcher nur dann um erneutes **Einrichten**, wenn die Version den Spiel-Build ändert; Spielstände und Einstellungen bleiben.

Beim Start trägt sich das AppImage als **Super Mario Galaxy (recomp)** ins Anwendungsmenü ein, mit der Aktion **Direkt spielen** (`~/.local/share/applications/smg-ns-recomp.desktop`). `SMG_NO_DESKTOP_ENTRY=1` schaltet das ab.

## Launcher aus den Quellen

Zum Bauen aus den Quellen braucht es einen Compiler und Entwicklungspakete:

    # Fedora
    sudo dnf install clang cmake ninja-build make git pkgconf-pkg-config python3.12 alsa-lib-devel pipewire-devel pulseaudio-libs-devel libX11-devel libXext-devel libXcursor-devel libXi-devel libXrandr-devel libXfixes-devel libXScrnSaver-devel libXtst-devel libxkbcommon-devel wayland-devel wayland-protocols-devel libdecor-devel libdrm-devel mesa-libgbm-devel mesa-libEGL-devel dbus-devel systemd-devel libdav1d-devel libvorbis-devel libogg-devel libvpx-devel
    # Debian, Ubuntu
    sudo apt install clang cmake ninja-build make git pkg-config python3 python3-venv libasound2-dev libpipewire-0.3-dev libpulse-dev libx11-dev libxext-dev libxcursor-dev libxi-dev libxrandr-dev libxfixes-dev libxss-dev libxtst-dev libxkbcommon-dev libwayland-dev wayland-protocols libdecor-0-dev libdrm-dev libgbm-dev libegl-dev libdbus-1-dev libudev-dev libdav1d-dev libvorbis-dev libogg-dev libvpx-dev

Für den Launcher aus den Quellen zusätzlich Node.js, Rust, `webkit2gtk4.1-devel openssl-devel` (apt: `libwebkit2gtk-4.1-dev libssl-dev`).

    cd launcher && npm ci && npm run tauri build -- --no-bundle
    ./src-tauri/target/release/smg-launcher

1. Unter **Einrichtung** einen Ordner mit `exefs/` und `romfs/` (**Durchsuchen**) oder deine **.nup** wählen, dann **Diese Spieldateien verwenden**. Ein Dump in `smg/game/` wird von selbst gefunden.
2. **Einrichten.** Dabei wird der Recompiler geholt, dein Dump übersetzt und kompiliert.
3. **Spielen.**

Den Launcher gibt es auf Englisch und Deutsch.

## Ohne Launcher

Siehe [smg/README.md](smg/README.md) (Englisch). Dort stehen auch die Funktionsweise und die bekannten Probleme.

## Aufbau

| Pfad | Inhalt |
|---|---|
| [`smg/`](smg/) | Alles Spielspezifische: Host-Code, Lifter-Konfiguration, Hook-Tabelle, Werkzeuge |
| [`launcher/`](launcher/README.md) | Der Launcher (Tauri) |
| [`third_party/fefw-recomp/`](third_party/fefw-recomp/MODIFICATIONS.md) | Die Laufzeit; Änderungen stehen in `MODIFICATIONS.md` |
| [`tools/ci/`](tools/ci/) | Prüfungen des Repositorys |

## Dank und Rechtliches

* Ausgangspunkt dieses Repositorys ist [Bikilo2/xc2-ns2-recomp-linux](https://github.com/Bikilo2/xc2-ns2-recomp-linux) v0.5.2 (Commit `e668ff6`), ein Fork von [weile10000/xc2-ns2-recomp](https://github.com/weile10000/xc2-ns2-recomp), der Recompilation eines anderen Spiels. Der spielspezifische Code wurde hier entfernt; Laufzeit und Recompiler stammen von dort.
* [nxrecomp](https://github.com/drakolordx7/nxrecomp): statischer Recompiler von ARM64 nach C++.
* Linux-Portierung der Laufzeit: [Bikilo2/xc2-ns2-recomp-linux](https://github.com/Bikilo2/xc2-ns2-recomp-linux).
* **Ryujinx** (MIT): Shader-Übersetzer und Tiling-Tabellen in den Werkzeugen der Laufzeit.
* [@capibawa](https://github.com/capibawa) ([nxnative](https://github.com/capibawa/nxnative)), [AksharDP/xc2-recomp](https://github.com/AksharDP/xc2-recomp) und [Lichii](https://github.com/zortos293/Lichii): Erkenntnisse, auf denen die Laufzeit aufbaut.
* `Goldoire/fefw-recomp` (Repository inzwischen entfernt): Grundlage der Switch-Laufzeit.
* Komponenten und Lizenzen: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

Lizenz: **GPL-3.0-or-later** ([LICENSE](LICENSE)). Keine Lizenz hier gewährt Rechte an Nintendos Code oder Spieldaten.

Unabhängiges, nicht kommerzielles Fanprojekt, weder mit Nintendo verbunden noch von Nintendo unterstützt. *Super Mario Galaxy* und *Nintendo Switch* sind Marken von Nintendo.
