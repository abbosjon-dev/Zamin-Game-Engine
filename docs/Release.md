# Zamin Engine: release packages, updates and crash reports

How the engine itself (the editor, the player, the release tool) is packaged, signed, installed, updated and rolled
back on Linux, what a computer needs to run it, the third-party licences that ship with it, and the local crash
report folder with its opt-in upload hook. Exporting a *game* is a different thing - [BuildAndExport.md](BuildAndExport.md);
the player's own log and crash files - [Runtime.md](Runtime.md#7-crash-reports).

Linux x86_64 only. Windows and macOS packages are not started (on request: this work is Linux only).

## Contents

1. [The package](#1-the-package)
2. [Building the package](#2-building-the-package)
3. [The manifest](#3-the-manifest)
4. [Signing keys and verifying](#4-signing-keys-and-verifying)
5. [Installing, updating and rolling back](#5-installing-updating-and-rolling-back)
6. [Update feeds](#update-feeds)
7. [Key rotation and revocation](#key-rotation-and-revocation)
8. [Distribution formats](#distribution-formats) (.deb, AppImage)
9. [The editor's engine versions](#the-editors-engine-versions)
10. [System requirements](#system-requirements)
11. [Third-party licences](#third-party-licences)
12. [Crash reports and telemetry](#crash-reports-and-telemetry)
13. [Tests](#9-tests)
14. [Limits](#limits)

---

## 1. The package

`Zamin-<version>-linux-x86_64.tar.gz` has one folder with a flat layout, like an exported game's:

| Path | What |
|---|---|
| `ZaminEditor`, `ZaminPlayer`, `libZamin.so` | The editor, the player and the engine library (RUNPATH `$ORIGIN` only: the folder works from anywhere) |
| `zamin-release` | The release tool (statically linked to libsodium and its own code; it does not load `libZamin.so`) |
| `Resources/` | Shaders, fonts, icons, the editor's built-in assets |
| `Projects/` | The compiler-free samples `ZAMIN_PACKAGE_SAMPLES` names (default Brookside2D, Brookside3D, LanternKeeper, BeaconPass); the editor's launcher lists them |
| `LICENSE`, `THIRD_PARTY_LICENSES` | The engine's MIT licence and every bundled component's licence text |
| `release-manifest.json` | Every other file's size and SHA-256, the version, commit and build type (section 3) |
| `release-manifest.sig` | The Ed25519 signature of the manifest (section 4); absent in an unsigned build |

The binaries are stripped. A Release build's package is about 30 MB compressed (about 98 MB unpacked, 574 files).

## 2. Building the package

```bash
cmake --build build-release
# a folder:
cmake --install build-release --component Engine --prefix /tmp/zamin-stage --strip
# or the .tar.gz (+ .sha256) in build-release/:
cmake --build build-release --target package
# signed (the key file never enters the build; section 4):
ZAMIN_RELEASE_SIGNING_KEY=$HOME/keys/zamin-release.key cpack --config build-release/CPackConfig.cmake -B dist
```

- `--component Engine` matters for `cmake --install`: without it the vendor libraries' own install rules add their
  headers and static libraries. CPack packs the `Engine` component only (`CPACK_INSTALL_CMAKE_PROJECTS`).
- The last install step runs `zamin-release manifest` on the installed folder, after the strip, so the hashes are
  those of the files that ship.
- CPack signs the staged folder before archiving it (`cmake/CPackSign.cmake`) when `ZAMIN_RELEASE_SIGNING_KEY` names a
  secret key file. Without it the package is unsigned (an installer refuses it, section 5);
  `ZAMIN_RELEASE_REQUIRE_SIGNATURE=1` turns a missing key into an error (release CI).
- The rules are in `cmake/Install.cmake`; the samples list is the CMake option `ZAMIN_PACKAGE_SAMPLES`
  ([BuildAndExport.md, section 3](BuildAndExport.md#3-cmake-options)).

## 3. The manifest

`release-manifest.json` (format 1):

```json
{
  "Format": 1,
  "Product": "Zamin Engine",
  "Version": "0.1.0",
  "Platform": "linux-x86_64",
  "Commit": "24fa28e34b",
  "BuildType": "Release",
  "BuildDate": "2026-12-03",
  "HealthCheck": "ZaminPlayer --version",
  "Files": [
    { "Path": "LICENSE", "Size": 1068, "Sha256": "...", "Executable": false },
    { "Path": "ZaminPlayer", "Size": 1302528, "Sha256": "...", "Executable": true }
  ]
}
```

`zamin-release manifest <folder> [--version V] [--commit C] [--build-type T] [--build-date D] [--health-check "..." |
--no-health-check]` writes it (the defaults come from the build the tool belongs to). It lists every regular file
except the manifest and the signature; a symbolic link in the folder is an error. Writing a new manifest deletes an
old signature. `HealthCheck` is the command an installer runs from the new version before it keeps it (section 5).

## 4. Signing keys and verifying

```bash
zamin-release keygen ~/keys/zamin-release        # zamin-release.key (secret, mode 0600, never overwritten) + .pub
zamin-release sign --key ~/keys/zamin-release.key /tmp/zamin-stage
zamin-release verify --key ~/keys/zamin-release.pub dist/Zamin-0.1.0-linux-x86_64.tar.gz
```

- Ed25519 (libsodium `crypto_sign_detached`) over the manifest's bytes; the files are bound to it through their
  SHA-256. `release-manifest.sig` is three text lines: `zamin-release-signature 1`, `key <id>`, `ed25519 <hex>`. A key's
  id is the first 16 hex digits of the SHA-256 of its public key.
- `verify` checks the signature against the given public keys (`--key`, repeatable, or every `*.pub` of `--keys-dir`),
  then every file: its size and hash, nothing missing, nothing extra, no symbolic link, the executable bit.
  `--signature-only` skips the file hashes; `--allow-unsigned` accepts a package with no signature (never used by the
  installer). A `.tar.gz` is unpacked into a temporary folder first (only regular files and folders, safe paths).
- Problems are reported one per line: `not signed`, `signed by key <id>, which is not trusted`, `the signature does
  not match the manifest`, `changed: <path>`, `missing: <path>`, `not part of the release: <path>`, `symbolic link:
  <path>`, `not executable: <path>`.
- The secret key belongs on the release machine only. The repository has none: the tests make throw-away keys in a
  temporary folder.

## 5. Installing, updating and rolling back

```bash
# the first install brings its trusted key along:
./Zamin-0.1.0-linux-x86_64/zamin-release install --root ~/.local/opt/zamin --trust zamin-release.pub Zamin-0.1.0-linux-x86_64.tar.gz
~/.local/opt/zamin/bin/zamin-editor
# later:
~/.local/opt/zamin/bin/zamin-release update Zamin-0.1.1-linux-x86_64.tar.gz --root ~/.local/opt/zamin
~/.local/opt/zamin/bin/zamin-release rollback --root ~/.local/opt/zamin
~/.local/opt/zamin/bin/zamin-release status --root ~/.local/opt/zamin [--json]
~/.local/opt/zamin/bin/zamin-release verify-installed --root ~/.local/opt/zamin
```

The install root:

```
<root>/
  versions/0.1.0/         every installed version, as packaged (read-only by convention)
  versions/0.1.1/
  versions/0.1.2.failed-20261203T101500Z/   a version whose health check failed, kept aside for inspection
  current  -> versions/0.1.1    the version the launchers start
  previous -> versions/0.1.0    the one rollback returns to
  trusted-keys/<id>.pub   the public keys updates must be signed with
  bin/zamin-editor, bin/zamin-player, bin/zamin-release   launchers: exec <root>/current/<program>
  install.log             every install, update, health check and rollback
  .lock                   an flock(2) lock: one installer at a time
```

An install or update:

1. takes the lock; reads the trusted keys (`--trust` adds one to `trusted-keys/`);
2. verifies the package fully (signature and every file, section 4); **an unsigned, tampered or untrusted package is
   refused** and nothing changes;
3. unpacks it into `versions/.staging-<pid>`, verifies the unpacked copy again and renames it to `versions/<version>`;
4. switches `previous` and then `current` atomically (a new symbolic link renamed over the old one: `rename(2)`);
5. runs the manifest's `HealthCheck` from `current` with a minimal environment and a timeout (120 s,
   `--no-health-check` to skip). If it fails, it **rolls back by itself**: `current` points to the old version again,
   `previous` to the one before it, the new version is renamed `<version>.failed-<time>`; exit code 1, `ROLLED BACK:`;
6. keeps the newest `--keep` versions (3) plus `current`, `previous` and the newest failed one; the rest are removed.

`rollback` verifies `previous` first (a damaged previous version is not switched to), then swaps `current` and
`previous` - a second rollback returns to where you were. Installing a version that is already there is refused
unless `--replace`. `status` lists the versions, which is current / previous / failed, the trusted keys and stale
staging folders. Exit codes: 0 done, 1 refused or failed, 2 wrong usage.

## Update feeds

An update feed is one JSON file per channel that lists the released versions, signed with the release key. The
updater reads it, picks a version, downloads the package and installs it the same way as `update <package>`. The
package's own signature, the health check and the automatic rollback (section 5) all still apply.

```bash
# release machine: the feed for the packages of this release (URLs relative to the feed, or --url-prefix)
zamin-release feed create --key ~/keys/zamin-release.key --out site/stable/feed.json --channel stable --serial 7 \
    [--minimum-updater 0.1.0] [--notes "..."] [--rotation r.json]... [--revocations list.json]... Zamin-0.2.0-linux-x86_64.tar.gz
# user: once per install root (or ZAMIN_UPDATE_FEED=<url> for one run)
zamin-release set-feed --root ~/.local/opt/zamin https://example.org/zamin/stable/feed.json
zamin-release check-update --root ~/.local/opt/zamin [--json]
zamin-release update --root ~/.local/opt/zamin [--feed <file-or-url>] [--version 0.2.0] [--allow-downgrade]
```

```
feed.json      {"Format": 1, "Product": "Zamin Engine", "Channel": "stable", "Serial": 7, "Published": "...",
                "MinimumUpdaterVersion": "0.1.0",
                "Releases": [{"Version": "0.2.0", "Platform": "linux-x86_64", "Url": "Zamin-0.2.0-linux-x86_64.tar.gz",
                              "Size": 31457280, "Sha256": "...", "Published": "...", "Notes": "..."}],
                "KeyRotations": [...], "Revocations": [...]}
feed.json.sig  Ed25519 over "zamin-release:feed:1\n" + feed.json (the manifest signature's three-line format)
```

When reading a feed, the updater checks these in order:

1. **The signature.** It must verify with a key in the root's trust store that is not revoked. A feed signed by any
   other key is refused, and nothing is downloaded.
2. **The serial (replay).** A feed with a lower `Serial` than the last one accepted (`<root>/update-state.json`) is
   refused. Without this, someone could serve an old, correctly signed feed again.
3. **The updater version.** If `MinimumUpdaterVersion` (for the feed or for one release) is newer than the running
   `zamin-release`, the feed is refused ("... older than the feed needs").
4. **No downgrade.** A version older than `current` is refused unless `--allow-downgrade` is given. Rolling back to an
   installed version is `rollback` / `switch`.
5. **The download.** It goes to `<root>/downloads/<file>.part`. A cut-off transfer is resumed with an HTTP `Range`
   request. There are 4 attempts, a 30 s timeout per read, and redirects are followed. The result must match the
   feed's `Size` and `Sha256`; if it does not, it is downloaded once more from the start and then refused.
6. **The install.** `Install()` verifies the package's own signature again, then switches, health-checks and, if the
   check fails, rolls back.

A version that is already installed is switched to rather than downloaded again. The feed's key rotations and
revocation lists are applied to the trust store before the signature check (next section). This is why a feed can be
signed by a key it introduces itself.

Transport: http:// uses a small built-in HTTP/1.1 client, plain paths and file:// read local files, and https://
goes through the system's `curl` program when it is installed. The engine has no other network code. The tests run
everything against a local `python3 -m http.server`-style server on 127.0.0.1.

## Key rotation and revocation

The trust store is `<root>/trusted-keys/`, or `/usr/share/zamin/trusted-keys/` for the .deb and the AppImage:

```
trusted-keys/<id>.pub                every trusted public key (the first one comes with `install --trust`)
trusted-keys/rotations/<new id>.json the rotation statement that introduced a key (its evidence)
trusted-keys/revocations/<n>.json    every accepted revocation list
```

```bash
zamin-release keygen ~/keys/zamin-release-2027
zamin-release rotate-key --old ~/keys/zamin-release.key --new ~/keys/zamin-release-2027.pub --out rotate-2027.json --reason "yearly"
zamin-release revoke-keys --key ~/keys/zamin-release-2027.key --serial 1 --out revocations-1.json 8f32fa0d282644fd="retired"
zamin-release feed create --key ~/keys/zamin-release-2027.key --rotation rotate-2027.json --revocations revocations-1.json ...
zamin-release trust --root R [list | add-rotation rotate-2027.json | revoke revocations-1.json]   # by hand, offline
```

- **Rotation statement.** The old, trusted key signs a statement that introduces the new key. Any installer that trusts
  the old key accepts the new one from a file passed along with an update. A statement whose signature does not verify
  with its stated old key is refused. So is a statement whose old key is not trusted, or is revoked.
- **Revocation list.** It names keys that are no longer trusted. It is signed by a trusted key; a key may revoke
  itself. Lists are numbered. A list with the same or a lower serial is not accepted again. A revoked key stays
  revoked, because later lists can only add to the set. Nothing signed by a revoked key is accepted any more:
  packages (install, update, rollback, `switch`, `verify-installed`), feeds, and rotation statements. `install --trust`
  of a revoked key is refused.
- **Domain separation.** Signatures are domain-separated: `zamin-release:<feed|key-rotation|key-revocation-list>:1\n` +
  the canonical JSON. A signature made for one kind of file never verifies as another kind.
- **Order of rotation and revocation.** Rotate first. Ship the new key's packages and a feed that carries the
  rotation. Revoke the old key only once installs have picked up the rotation. An install that never saw the rotation
  needs `zamin-release trust add-rotation` or a new `--trust` by hand.

## Distribution formats

Besides the `.tar.gz` and the per-user install root (sections 1 and 5), there are two more formats. Both are built
from the same signed package folder.

**The .deb** (`cmake --build build-release --target package_deb`, i.e. `cpack -G DEB`): `zamin_<version>_amd64.deb`
plus `.sha256`, about 30 MB (about 96 MB installed).

| Path | What |
|---|---|
| `/opt/zamin/` | the package folder, unchanged (its signed manifest still verifies: `zamin-release verify --keys-dir /usr/share/zamin/trusted-keys /opt/zamin`) |
| `/usr/bin/zamin-editor`, `zamin-player`, `zamin-release` | symbolic links into `/opt/zamin` |
| `/usr/share/applications/zamin-editor.desktop` | the menu entry (`Exec=zamin-editor %f`, `MimeType=application/x-zamin-project;`) |
| `/usr/share/mime/packages/zamin-project.xml` | the `.zproject` MIME type (`*.zproject`, a sub-class of JSON); double-clicking a project opens the editor |
| `/usr/share/icons/hicolor/{16..256,scalable}/{apps,mimetypes}/` | the editor and project icons |
| `/usr/share/metainfo/zamin-editor.metainfo.xml` | the AppStream entry |
| `/usr/share/man/man1/zamin-{editor,player,release}.1.gz`, `/usr/share/doc/zamin/{copyright,changelog.gz}` | Debian policy files |
| `/usr/share/zamin/trusted-keys/<id>.pub` | the release public key the package was signed with |

- `Depends` / `Recommends` / `Suggests` are **measured**, not written by hand. `Tools/release/system_requirements.py
  --debian` reads the packaged binaries (the newest `GLIBC_` / `GLIBCXX_` symbol versions, `DT_NEEDED`, the libraries
  GLFW opens with `dlopen`) and maps them to Debian packages, so `libc6 (>= 2.38)`, `libstdc++6 (>= 13.2)`,
  `libgl1`, the X11 libraries and so on follow the build.
- lintian is clean apart from two documented overrides in `/usr/share/lintian/overrides/zamin`: files in `/opt`, and
  the bundled DejaVu font.
- The maintainer is `ZAMIN_PACKAGE_MAINTAINER`.
- apt / dpkg own `/opt/zamin`, so update a .deb install with a newer .deb. `zamin-release update` and the engine
  versions view (below) manage per-user install roots.

**The AppImage** (`cmake --build build-release --target package_appimage`, i.e. `Tools/release/make_appimage.py`):
`Zamin-<version>-x86_64.AppImage`, one file of about 28 MB that runs the editor on any distribution with glibc 2.38+.

- `./Zamin-*.AppImage` starts the editor and passes through the editor's arguments.
- `--player ...` and `--release ...` run the player and the release tool.
- `--verify` checks the bundled engine against the bundled key.
- Without FUSE, add `--appimage-extract-and-run`.
- Inside: `AppRun`, the desktop entry and icon at the top, `usr/lib/zamin/` = the signed package folder,
  `usr/share/` = the desktop entry, icons, MIME type, AppStream file and the release key.

The image is built by the first of these that is available:

1. `appimagetool`: `ZAMIN_APPIMAGETOOL`, or on `PATH`. With `ZAMIN_APPIMAGE_RUNTIME` it downloads nothing.
2. A type 2 runtime file plus `mksquashfs`: the runtime, then a squashfs image of the AppDir.
3. Neither: **only the AppDir**, `Zamin-<version>-x86_64.AppDir/`. It is complete and runs the same way through
   `Zamin-*.AppDir/AppRun`, and you can pack it on a machine that has the tool. The build says so and still succeeds.
   The `ReleaseAppImage` test then checks and runs the AppDir only.

Neither tool is in the repository, and the build never downloads them. To get them, fetch
[appimagetool](https://github.com/AppImage/appimagetool/releases) and its
[runtime](https://github.com/AppImage/type2-runtime/releases) once and set the two cache variables.

## The editor's engine versions

When the editor runs from an install root (it was started through `<root>/bin/zamin-editor`, or `ZAMIN_INSTALL_ROOT`
names the root), the launcher's sidebar and **Help > Engine versions** show:

- the installed versions, marked current, previous, health check failed, and *running* (this editor);
- **Use** on a version, and **Roll back to <previous>**. Both open a confirmation dialog. The version's signature and
  files are verified first, then `current` is switched atomically (`zamin-release switch` / `rollback`). The editor
  that is running keeps running, and the next start uses the new version;
- with a feed configured (`set-feed`, or `ZAMIN_UPDATE_FEED`), a background check of the feed: **Update available:
  <version>** with **Install** (also confirmed first; the same steps as `zamin-release update`), "Up to date", or the
  reason the feed was refused. **Check** checks again.

![Engine versions in the launcher](images/release-engine-versions.jpg)

The `EngineVersionsEditor` test drives it with real clicks: Cancel, switch, roll back, and install from a local feed.

## System requirements

Measured from the binaries of a Release package by `Tools/release/system_requirements.py <folder>` (objdump -T, readelf -d,
the library names in libZamin.so's data); `--check docs/Release.md` fails when a measured minimum is newer than what
this section states, or a needed library is not listed here (the clean-machine test runs it).

| Requirement | Minimum | Measured from |
|---|---|---|
| CPU | x86-64 (SSE2; AVX2 only with `ZAMIN_ENABLE_AVX2`) | the build flags |
| glibc | **2.38** <!-- sysreq:GLIBC=2.38 --> | `GLIBC_2.38` symbols (C23 `strtol` family, GCC 13 + glibc 2.39 build host) |
| libstdc++ | **GCC 13** (`GLIBCXX_3.4.32`, `CXXABI_1.3.13`) <!-- sysreq:GLIBCXX=3.4.32 --> <!-- sysreq:CXXABI=1.3.13 --> | the editor and zamin-release; the player and libZamin need 3.4.31 |
| libgcc_s | `GCC_4.3.0` <!-- sysreq:GCC=4.3.0 --> | |
| OpenGL | **4.1 core**; 4.3 for the compute passes (light cluster build, GPU occlusion test, foliage culling - on 4.1 the CPU does them) | the context request |
| Display | X11 or Wayland (GLFW); Mesa llvmpipe works (the tests use it) | |
| Memory / disk | 4 GB RAM; about 100 MB per installed version | |

That is: Ubuntu 24.04, Debian 13, Fedora 39 or newer (or any distribution with glibc 2.38 and GCC 13's libstdc++).

Linked libraries (always needed): `libc.so.6`, `libm.so.6`, `libstdc++.so.6`, `libgcc_s.so.1`, `ld-linux-x86-64.so.2`.
Everything else is opened at run time when it is there:

| Library | Package (Ubuntu / Debian) | Needed for |
|---|---|---|
| `libGL.so`, `libGLX.so`, `libOpenGL.so`, `libEGL.so` (also tried: `libGLESv2.so`, `libGLES_CM.so`, `libGLESv1_CM.so`, `libOSMesa.so`, `libvulkan.so`) | `libgl1`, `libegl1`, `libopengl0` + a driver (`libgl1-mesa-dri`) | rendering (required) |
| `libX11.so`, `libX11-xcb.so`, `libXcursor.so`, `libXext.so`, `libXi.so`, `libXinerama.so`, `libXrandr.so`, `libXrender.so`, `libXxf86vm.so` | `libx11-6`, `libx11-xcb1`, `libxcursor1`, `libxext6`, `libxi6`, `libxinerama1`, `libxrandr2`, `libxrender1`, `libxxf86vm1` | an X11 window |
| `libwayland-client.so`, `libwayland-cursor.so`, `libwayland-egl.so`, `libxkbcommon.so`, `libdecor-0.so` | `libwayland-client0`, `libwayland-cursor0`, `libwayland-egl1`, `libxkbcommon0`, `libdecor-0-0` | a Wayland window |
| `libasound.so`, `libpulse.so`, `libjack.so` | `libasound2t64`, `libpulse0`, `libjack-jackd2-0` | sound (any one; without them the game is silent) |

The editor also uses `xdg-open` (Open folder) when it is installed. The package carries no C++ toolchain: projects
with C++ scripts need GCC 13+ / CMake from the distribution ([limits](#limits)).

## Third-party licences

Every component compiled into the package has an entry in `cmake/ThirdPartyLicenses.cmake` - name, version, SPDX
licence, source, what it is used for and its licence file:

GLFW (Zlib), GLM (MIT), EnTT (MIT), nlohmann/json (MIT), Box2D (MIT), Jolt Physics (MIT), Dear ImGui (MIT), ImGuizmo
(MIT), stb (MIT / public domain), miniaudio (MIT-0 / public domain), cgltf (MIT), tinyobjloader (MIT), glad (MIT; the
generated loader with Khronos' khrplatform.h licence), ImGuiColorTextEdit (MIT), libsodium (ISC), the Inter font (OFL
1.1), DejaVu Sans Mono (Bitstream Vera / public domain), Font Awesome Free (OFL 1.1 for the font).

- Configure writes `<build>/THIRD_PARTY_LICENSES` (one section per entry with the full licence text); it is installed
  next to `LICENSE`.
- Configure **fails** when a `FetchContent_Declare` of `cmake/Dependencies.cmake`, a `vendor/` folder or libsodium has
  no entry, or an entry's licence file is missing (`zamin_check_third_party_licenses`). Adding a dependency means adding
  its entry. A dependency that a configuration does not fetch (ImGui without the editor) is skipped.
- `Tests/third_party_licenses_test.py` (ctest `ThirdPartyLicenses`) checks the same independently, plus that every font
  file of `Resources/fonts` is named by an entry and that every licence text is in the bundle.

## Crash reports and telemetry

When the editor, the player or an exported game crashes, the crash handler
([Runtime.md, section 7](Runtime.md#7-crash-reports)) writes its report next to the log as before and also a copy into
the **crash folder**:

- `$ZAMIN_CRASH_DIR`, else `$XDG_DATA_HOME/zamin/crashes`, else `~/.local/share/zamin/crashes`;
- the file name is `crash-<date_time>-<program>.txt` (a hard link to the report when possible).

Report format 2 adds to the header and the backtrace:

```
Report format: 2
Build ID: 3cb2e5a13aab43090b46a888a2f0e4b81ab8e51a        <- libZamin.so's GNU build ID (readelf -n)
Program build ID: ddd9989d863cdd5683caaea7346a64ca223ed765
System: Ubuntu 24.04.5 LTS, Linux 6.18.44 x86_64, glibc 2.39, 4 CPU threads (...), 15.7 GiB RAM
...
--- Registers (x86-64) ---          the signal context: rip, rsp, rbp, flags, rax ... r15
--- Stack memory (256 bytes at rsp) ---
--- Code at rip (32 bytes) ---      (read with process_vm_readv: an unreadable address is reported, not a second crash)
--- Last log lines ---
--- Loaded modules ---
```

The build ID identifies the exact binary, so a stripped package's report can be symbolized against the unstripped
build that has the same ID (`addr2line -e <build>/bin/libZamin.so <offset>`).

Reading them:

```bash
zamin-release crashes                 # the list, newest first: time, program, version, reason, where it crashed
zamin-release crashes show 1          # the whole report
zamin-release crashes --json          # File, Time, Program, Product, Version, Engine, BuildId, Reason, Location, Submitted
```

In the editor: **Help > Crash reports** - the list, the selected report's details (reason, where, engine, build ID,
system), its backtrace and last log lines, Copy path, Delete, Open folder, and the upload setting.

![The Crash Reports window](images/editor-crash-reports.jpg)

**Upload is opt-in and there is no upload service.** Nothing in the engine, the editor or the tools sends anything
over the network. What exists:

- a consent setting, off by default: `$XDG_CONFIG_HOME/zamin/crash-telemetry.json` (`~/.config/...`;
  `ZAMIN_TELEMETRY_CONFIG` overrides) - `{"UploadEnabled": true, "ChangedAt": "..."}`; only a JSON `true` counts.
  `zamin-release crashes upload-status | enable-upload | disable-upload`, or the checkbox in the editor window;
- an interface, `Zamin::Release::CrashUploadSink` (`Zamin/Release/CrashStore.h`), that a studio implements in its own
  code and registers with `Release::SetCrashUploadSink` - none is registered by default;
- `Release::SubmitPendingCrashReports(folder, settings, sink)`: only with consent **and** a sink, offers each report the
  sink has not had (a `<report>.submitted` marker next to it afterwards), its text scrubbed - the home folder becomes
  `~`, the user name `<user>`;
- `LocalFolderSink`, the only sink that ships: it copies the reports into a folder (tests:
  `zamin-release crashes submit --sink-dir <folder>`).

```cpp
class StudioSink final : public Zamin::Release::CrashUploadSink
{
public:
    std::string GetName() const override { return "studio crash collector"; }
    bool Submit(const Zamin::Release::CrashUpload& upload, std::string& error) override
    {
        // upload.FileName, upload.Text (scrubbed), upload.Summary (reason, build id ...)
        return QueueForStudioCollector(upload, error);
    }
};
Zamin::Release::SetCrashUploadSink(std::make_shared<StudioSink>());
```

## 9. Tests

| ctest | Labels | What |
|---|---|---|
| `ZaminTests` (`ReleaseSha256AndEd25519`, `ReleaseManifestVerification`, `ReleaseInstallUpdateRollback`, `CrashFolderReportsWithBuildIdAndRegisters`, `CrashUploadIsOptInWithLocalSink`) | `unit` | hashing and signatures against known vectors; tampered, unsigned, untrusted, extra / missing / symlinked files; install, update, refused updates, health-check failure and automatic rollback, explicit rollback, pruning; a real crash in a child process landing in the crash folder with its build ID and registers; consent, the local sink, scrubbing |
| `ThirdPartyLicenses` | `release` | section [Third-party licences](#third-party-licences) |
| `ReleasePackage` | `release;slow` | `Tests/release_package_test.py`: CPack with a throw-away key, the `.sha256`, the package's own `zamin-release` verifying it, refusing an attacker key, install v1, update to v2, refusing a tampered / unsigned / attacker-signed / symlinked v3, a broken v4 rolling back by itself, explicit rollback, `verify-installed` finding a changed file, the `bin/` launchers |
| `ReleaseInstall` | `release;gui;slow` | `Tests/release_install_test.py`, the **clean-machine test**: install into a fresh prefix, then - in a mount namespace with the repository hidden under an empty tmpfs, `env -i` and its own X server - ldd, the editor smoke test on the packaged Brookside2D, an export of it, the exported game's `--version` and benchmark, a deliberate crash listed by `zamin-release crashes` with the right build ID, upload off by default and the local sink after opting in, the Crash Reports window; then the system requirements check of this page |
| `CrashReportsEditor` | `release;gui` | `Tests/crash_reports_editor_test.py`: the Crash Reports window driven with real clicks (xdotool) on real crash reports |
| `ZaminTests` (`ReleaseKeyRotationAndRevocation`, `ReleaseUpdateFeedFromFile`) | `unit` | rotation statements (accepted, forged, untrusted old key), revocation lists (serials, a revoked key refusing packages and rotations); a feed file: signature, replay, minimum updater, downgrade, install and switch |
| `ReleaseUpdate` | `release` | `Tests/release_update_test.py`, against a local HTTP server on 127.0.0.1 (no other network): `check-update`, `update --feed`, relative URLs after a redirect, a downgrade refused unless `--allow-downgrade`, a feed signed by the wrong key refused, a replayed older feed refused, a too-new `MinimumUpdaterVersion`, a cut-off download resumed (`Range`), one cut off every time refused, a corrupted one refused, the health check and automatic rollback of section 5 |
| `ReleaseKeys` | `release` | `Tests/release_keys_test.py`: a package signed by a rotated-in key accepted, one signed by a revoked key refused, a forged rotation statement refused, revocation serials, a feed signed by a new key that carries its own rotation |
| `ReleaseDeb` | `release;gui;slow` | `Tests/release_deb_test.py`: `cpack -G DEB`, `dpkg-deb --info` (Depends = the measured requirements) / `--contents`, lintian, desktop-file-validate, `dpkg --root` install and `--verify`, the MIME type and default application (update-mime-database, update-desktop-database, gio); then in a mount namespace with the installed `/opt/zamin` read-only and its own X server: the `/usr/bin` links, `verify`, the desktop entry's Exec line on a `.zproject` running the editor smoke test, a sample opened from the launcher as a writable copy |
| `ReleaseAppImage` | `release;gui;slow` | `Tests/release_appimage_test.py`: the AppDir's contents, the AppImage magic, `--verify` / `--player --version` / `--release version` and the editor drawing its launcher under xvfb, through the AppImage (`--appimage-extract-and-run`) and through `AppRun`; the AppDir alone when no tool is configured |
| `EngineVersionsEditor` | `release;gui` | `Tests/engine_versions_editor_test.py`: the launcher's engine versions with real clicks - the list, "Update available" from a local feed, a switch cancelled then confirmed, a rollback, installing the update |

## Limits

- Linux x86_64 only: Windows and macOS packages, installers and signing are not started (on request).
- Formats: `.tar.gz`, a per-user install root, `.deb` and AppImage. There is no `.rpm`, Flatpak, Snap or apt
  repository. The `.deb` is not in an archive, so updates are by hand, and dpkg owns it.
- The AppImage needs appimagetool or the runtime provided from outside the repository. Without them the result is the
  AppDir. The AppImage is not signed with AppImage's own (gpg) signature; its engine folder carries the release
  signature (`--verify`).
- Update feeds have no hosting, CDN, delta updates or background service. The editor checks when the launcher opens
  and on **Check**. https:// needs the system's `curl`.
- Keys are files on the release machine: there is no HSM, threshold signing or transparency log. An install that
  missed a rotation and then has the old key revoked needs a new `--trust` by hand.
- The package has no C++ SDK (headers, CMake config): projects with C++ scripts need an engine built from source; the
  packaged samples are the compiler-free ones.
- Crash upload is an interface only: no service, no network sink, no symbol server. Symbolizing a stripped report
  needs the matching unstripped build by hand.
- The register / stack dump is x86-64 only; the report is text ("minidump-like"), not a Breakpad/Crashpad minidump.
