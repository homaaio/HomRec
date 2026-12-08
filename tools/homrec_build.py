#!/usr/bin/env python3
# btw im from windows
import argparse
import contextlib
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tarfile
import threading
import time
import zipfile

# ---------------------------------------------------------------------------
# Pretty-printing helpers: colors, unicode, bouncing loading bar
# ---------------------------------------------------------------------------

def _enable_ansi():
    """Enable ANSI escape codes on Windows 10+ consoles."""
    if os.name != "nt":
        return True
    try:
        import ctypes
        kernel32 = ctypes.windll.kernel32
        handle = kernel32.GetStdHandle(-11)  # STD_OUTPUT_HANDLE
        mode = ctypes.c_uint32()
        if not kernel32.GetConsoleMode(handle, ctypes.byref(mode)):
            return False
        ENABLE_VIRTUAL_TERMINAL_PROCESSING = 0x0004
        kernel32.SetConsoleMode(handle, mode.value | ENABLE_VIRTUAL_TERMINAL_PROCESSING)
        return True
    except Exception:
        return False

_ANSI_ENABLED = _enable_ansi()

def _stdout_is_tty():
    return hasattr(sys.stdout, "isatty") and sys.stdout.isatty()

def _color_enabled():
    if not _stdout_is_tty():
        return False
    if os.environ.get("NO_COLOR"):
        return False
    if os.name == "nt" and not _ANSI_ENABLED:
        return False
    return True

def _unicode_ok():
    enc = getattr(sys.stdout, "encoding", None) or "utf-8"
    try:
        for ch in "─│▸●✓✗█░":
            ch.encode(enc)
        return True
    except (UnicodeEncodeError, LookupError):
        return False

_COLOR = _color_enabled()
_UNI = _unicode_ok()
_ANIMATE = _COLOR  # animation needs ANSI (cursor hide + erase-line)

class C:
    RESET   = "\033[0m"  if _COLOR else ""
    BOLD    = "\033[1m"  if _COLOR else ""
    DIM     = "\033[2m"  if _COLOR else ""
    RED     = "\033[31m" if _COLOR else ""
    GREEN   = "\033[32m" if _COLOR else ""
    YELLOW  = "\033[33m" if _COLOR else ""
    BLUE    = "\033[34m" if _COLOR else ""
    MAGENTA = "\033[35m" if _COLOR else ""
    CYAN    = "\033[36m" if _COLOR else ""
    WHITE   = "\033[37m" if _COLOR else ""

H      = "─" if _UNI else "-"
ARROW  = "▸" if _UNI else ">"
OK     = "✓" if _UNI else "[OK]"
BAD    = "✗" if _UNI else "[X]"
DOT    = "●" if _UNI else "*"
BLOCK  = "█" if _UNI else "#"
SHADE  = "░" if _UNI else "."


def section(title):
    print()
    print(f"{C.BOLD}{C.CYAN}{ARROW} {title}{C.RESET}")
    print(f"{C.DIM}{H * 58}{C.RESET}")

def warn(msg):
    print(f"  {C.YELLOW}WARNING:{C.RESET} {msg}")

def error(msg):
    # Always stderr so errors still surface in quiet/unattended mode.
    print(f"  {C.RED}ERROR:{C.RESET} {msg}", file=sys.stderr)

def success(msg):
    print(f"  {C.GREEN}{OK}{C.RESET} {msg}")


@contextlib.contextmanager
def quiet_output(enabled):
    """Swallow everything printed by the build steps when enabled."""
    if not enabled:
        yield
        return
    with open(os.devnull, "w", encoding="utf-8") as devnull, \
            contextlib.redirect_stdout(devnull):
        yield


class _NoopState:
    def __setitem__(self, k, v):
        pass


@contextlib.contextmanager
def bouncing_bar(initial_label, width=26, chunk=7):
    """Bouncing marquee shown while a blocking operation runs.

    The caller can update the label from the main thread via
    ``state['label'] = '...'``; the animation thread picks it up on the
    next frame. In non-interactive shells it degrades to a single printed line.
    """
    if not _ANIMATE:
        print(f"  {initial_label} ...", flush=True)
        yield _NoopState()
        return

    state = {"label": initial_label}
    stop = threading.Event()
    period = max(1, 2 * (width - chunk))

    def animate():
        sys.stdout.write("\033[?25l")  # hide cursor
        sys.stdout.flush()
        frame = 0
        try:
            while not stop.is_set():
                t = frame % period
                pos = t if t <= width - chunk else period - t
                cells = [SHADE] * width
                for i in range(chunk):
                    idx = pos + i
                    if 0 <= idx < width:
                        cells[idx] = BLOCK
                bar = "".join(cells)
                label = state["label"]
                sys.stdout.write(f"\r  {label} {C.CYAN}[{bar}]{C.RESET}\033[K")
                sys.stdout.flush()
                frame += 1
                time.sleep(0.045)
        finally:
            sys.stdout.write("\r\033[K")
            sys.stdout.write("\033[?25h")  # restore cursor
            sys.stdout.flush()

    t = threading.Thread(target=animate, daemon=True)
    t.start()
    try:
        yield state
    finally:
        stop.set()
        t.join(timeout=1.0)


# ---------------------------------------------------------------------------
# Project paths
# ---------------------------------------------------------------------------

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VERSION_H = os.path.join(REPO_ROOT, "src", "ui", "version.h")
CHANGELOG = os.path.join(REPO_ROOT, "CHANGELOG.txt")
DIST_DIR = os.path.join(REPO_ROOT, "dist")

ALWAYS_SKIP_DIRS = {".git", "__pycache__", "dist", "build", "Build", ".github", "logs"}
ALWAYS_SKIP_SUFFIXES = (".o", ".obj", ".pdb", ".log")
ALWAYS_SKIP_FILES = {
    "homrec.hrc", "homrec_settings.json", "homrec_overlays.hrc",
    # Per-machine files the app writes into cfg/ - the installer ships only
    # README.md and the *.example templates, and so should the archives.
    "homrec_cli.cfg", "console_history.txt", "hom_repos.cfg",
    "autoexec.cfg", "startrec.cfg",
}

# Source archives are built from git-tracked files. These are used only when
# git is unavailable (for example in an exported tree without .git).
SOURCE_FALLBACK_DIRS = (
    "src", "ffmpeg", "tools", "cmake", "scripts", "installer",
    "docs", "icons", "lua54", "cfg", ".github",
)
SOURCE_FALLBACK_FILES = (
    ".gitattributes", ".gitignore", "CMakeLists.txt", "resource.rc",
    "README.md", "README.ru.md", "LICENSE", "FREE.txt", "SUPPORT.md",
    "CONTRIBUTORS.md", "CHANGELOG.txt",
)
SOURCE_BINARY_SUFFIXES = (".exe", ".dll", ".lib", ".a", ".so", ".dylib", ".zip", ".7z")
SOURCE_EXTRA_FILES = ("build.cmd",)

# ---------------------------------------------------------------------------
# Prompts
# ---------------------------------------------------------------------------

def ask(prompt, default=None):
    suffix = f" [{default}]" if default not in (None, "") else ""
    prompt_str = f"{C.CYAN}{prompt}{C.RESET}{C.DIM}{suffix}{C.RESET}: "
    while True:
        val = input(prompt_str).strip()
        if val:
            return val
        if default is not None:
            return default
        print(f"  {C.YELLOW}(a non-empty answer is required){C.RESET}")

def ask_yes_no(prompt, default_yes=True):
    hint = "Y/n" if default_yes else "y/N"
    val = input(f"{C.CYAN}{prompt}{C.RESET} {C.DIM}[{hint}]{C.RESET}: ").strip().lower()
    if not val:
        return default_yes
    return val in ("y", "yes")

def ask_int(prompt, default, lo, hi):
    while True:
        raw = input(f"{C.CYAN}{prompt}{C.RESET} {C.DIM}[{default}]{C.RESET}: ").strip()
        if not raw:
            raw = str(default)
        try:
            n = int(raw)
        except ValueError:
            print(f"  {C.YELLOW}enter a number between {lo} and {hi}{C.RESET}")
            continue
        if lo <= n <= hi:
            return n
        print(f"  {C.YELLOW}enter a number between {lo} and {hi}{C.RESET}")

def ask_choice(prompt, options):
    """options: list of (key, label). Returns the chosen key."""
    for i, (_key, label) in enumerate(options, 1):
        print(f"  {C.BOLD}{i}){C.RESET} {label}")
    while True:
        raw = input(f"{C.CYAN}{prompt}{C.RESET} {C.DIM}[1-{len(options)}]{C.RESET}: ").strip()
        if not raw:
            raw = "1"
        if raw.isdigit() and 1 <= int(raw) <= len(options):
            return options[int(raw) - 1][0]
        print(f"  {C.YELLOW}enter a number between 1 and {len(options)}{C.RESET}")

def sanitize_label(label):
    label = re.sub(r"[^A-Za-z0-9._-]+", "-", label.strip())
    return label.strip("-") or "build"

# ---------------------------------------------------------------------------
# CLI argument helpers
# ---------------------------------------------------------------------------

def parse_yes_no(value, default=True):
    if value is None:
        return default
    if isinstance(value, bool):
        return value
    v = str(value).strip().lower()
    if v in ("", "y", "yes", "true", "1", "on"):
        return True
    if v in ("n", "no", "false", "0", "off"):
        return False
    warn(f"unrecognised yes/no value {value!r} - using {default}")
    return default

PRESET_ALIASES = {
    "1": "full",
    "full": "full",
    "2": "portable",
    "portable": "portable",
    "3": "source",
    "source": "source",
    "src": "source",
}

FORMAT_ALIASES = {
    "1": "zip",
    "zip": "zip",
    "2": "tar.gz",
    "tar.gz": "tar.gz",
    "targz": "tar.gz",
    "tgz": "tar.gz",
    "3": "7z",
    "7z": "7z",
}

def normalize_preset(value):
    if value is None:
        return None
    key = str(value).strip().lower()
    if key not in PRESET_ALIASES:
        raise ValueError(f"unknown --type {value!r} (use 1/full, 2/portable or 3/source)")
    return PRESET_ALIASES[key]

def normalize_format(value):
    if value is None:
        return None
    key = str(value).strip().lower()
    if key not in FORMAT_ALIASES:
        raise ValueError(f"unknown --form {value!r} (use zip, tar.gz or 7z)")
    return FORMAT_ALIASES[key]

def parse_args(argv):
    parser = argparse.ArgumentParser(
        prog="homrec_build.py",
        description="Build HomRec release archives. Run with no arguments for "
                    "the interactive wizard, or pass flags for unattended use.",
        epilog=(
            "examples:\n"
            "  python3 tools/homrec_build.py\n"
            "  python3 tools/homrec_build.py --ver 3.1.6 --build n "
            "--count 1 --label source --type 3 --form zip\n"
            "  python3 tools/homrec_build.py --type full --form tar.gz\n"
        ),
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument("--ver", default=None,
                        help="release version; omit to use src/ui/version.h")
    parser.add_argument("--build", nargs="?", const="yes", default=None,
                        help="build hr.exe/homrec.exe first: y/yes or n/no "
                             "(default: yes when using flags)")
    parser.add_argument("--ffmpeg", nargs="?", const="", default=None,
                        metavar="PATH",
                        help="ffmpeg.exe (or folder containing it) to bundle; "
                             "omit to auto-find")
    parser.add_argument("--count", type=int, default=None,
                        help="number of archives to make (1-6, default: 1)")
    parser.add_argument("--label", default=None,
                        help="archive label, e.g. source or win64-full")
    parser.add_argument("--type", dest="preset", default=None,
                        help="archive contents: 1/full, 2/portable or 3/source")
    parser.add_argument("--form", "--format", dest="fmt", default=None,
                        help="archive format: zip, tar.gz or 7z")
    parser.add_argument("--installer", nargs="?", const="yes", default=None,
                        help="build the Windows installer too: y/yes or n/no "
                             "(default: no when using flags)")
    return parser.parse_args(argv)

# ---------------------------------------------------------------------------
# Step 2: version
# ---------------------------------------------------------------------------

def read_current_version():
    if not os.path.isfile(VERSION_H):
        return None
    with open(VERSION_H, "r", encoding="utf-8") as f:
        content = f.read()
    m = re.search(r'#define\s+HR_APP_VERSION\s+"([^"]+)"', content)
    return m.group(1) if m else None

def write_version(new_version):
    with open(VERSION_H, "r", encoding="utf-8") as f:
        content = f.read()
    content, n1 = re.subn(
        r'(#define\s+HR_APP_VERSION\s+)"[^"]*"',
        r'\1"' + new_version + '"',
        content,
    )
    content, n2 = re.subn(
        r'(#define\s+HR_APP_VERSION_W\s+)L"[^"]*"',
        r'\1L"' + new_version + '"',
        content,
    )
    if n1 == 0 or n2 == 0:
        warn("could not find HR_APP_VERSION/HR_APP_VERSION_W in version.h - "
             "file left untouched, update the version by hand.")
        return False
    with open(VERSION_H, "w", encoding="utf-8") as f:
        f.write(content)
    return True

def step_version(cli_version=None, interactive=True):
    section("Version")
    current = read_current_version()
    if current:
        print(f"  Current version: {C.BOLD}{current}{C.RESET}  {C.DIM}(src/ui/version.h){C.RESET}")
    else:
        warn("could not read the current version from src/ui/version.h")

    if cli_version is not None:
        version = cli_version.strip().lstrip("vV")
        if not version:
            error("--ver was given an empty version")
            sys.exit(1)
        if current != version:
            if write_version(version):
                success(f"version.h updated -> {version}")
        return version

    if not interactive:
        if current:
            print(f"  {C.DIM}using version.h version{C.RESET} {C.BOLD}{current}{C.RESET}")
            return current
        error("could not read a version from src/ui/version.h - pass --ver")
        sys.exit(1)

    version = ask("Release version (e.g. 2.1.0)", default=current)
    version = version.lstrip("vV")

    if current and version != current:
        if ask_yes_no(f"Update src/ui/version.h from {current} to {version}?"):
            if write_version(version):
                success(f"version.h updated -> {version}")
    elif not current:
        if ask_yes_no(f"Write {version} to src/ui/version.h?"):
            write_version(version)
    return version

# ---------------------------------------------------------------------------
# Step 3: build + ffmpeg
# ---------------------------------------------------------------------------

# MSYS2 MINGW64 discovery
MSYS2_ROOT_CANDIDATES = (
    r"C:\msys64",
    r"C:\tools\msys64",
)

def find_msys2_bash():
    env_root = os.environ.get("MSYS2_ROOT")
    candidates = ([env_root] if env_root else []) + list(MSYS2_ROOT_CANDIDATES)
    for root in candidates:
        bash = os.path.join(root, "usr", "bin", "bash.exe")
        if os.path.isfile(bash):
            return bash
    return None

def to_msys_path(win_path):
    """C:\\foo\\bar -> /c/foo/bar, the way MSYS2's bash expects a path."""
    drive, rest = os.path.splitdrive(win_path)
    rest = rest.replace("\\", "/")
    if drive:
        return f"/{drive[0].lower()}{rest}"
    return rest

def run_in_mingw64(shell_cmd, cwd, quiet=False):
    bash = find_msys2_bash()
    if not bash:
        error("MSYS2 not found (looked in MSYS2_ROOT and "
              f"{', '.join(MSYS2_ROOT_CANDIDATES)}). Install MSYS2 "
              "(https://www.msys2.org/) and its mingw-w64-x86_64-toolchain "
              "package, or set MSYS2_ROOT to point at an existing install.")
        return False

    env = os.environ.copy()
    env["MSYSTEM"] = "MINGW64"
    # CHERE_INVOKING=1 is the documented MSYS2 flag that makes a login shell
    # keep the directory it was launched from instead of cd'ing to $HOME -
    # same mechanism the "MSYS2 MINGW64" shortcut's own -l flag relies on.
    env["CHERE_INVOKING"] = "1"

    msys_cwd = to_msys_path(cwd)
    full_cmd = f"cd '{msys_cwd}' && {shell_cmd}"
    if not quiet:
        print(f"  {C.DIM}$ [MSYS2 MINGW64]{C.RESET} {shell_cmd}")
    try:
        if quiet:
            # Keep unattended runs silent, but still show the compiler output
            # if the build actually fails.
            result = subprocess.run(
                [bash, "-lc", full_cmd], cwd=cwd, env=env,
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                text=True, encoding="utf-8", errors="replace",
            )
            if result.returncode != 0:
                sys.stderr.write(result.stdout[-4000:])
        else:
            result = subprocess.run([bash, "-lc", full_cmd], cwd=cwd, env=env)
        return result.returncode == 0
    except FileNotFoundError:
        error(f"'{bash}' could not be run.")
        return False

def step_build(do_build=None, interactive=True, quiet=False):
    section("Build")
    hr_exe = os.path.join(REPO_ROOT, "hr.exe")
    hom_exe = os.path.join(REPO_ROOT, "hom.exe")

    if do_build is None:
        if interactive:
            do_build = ask_yes_no("Rebuild hr.exe and homrec.exe now "
                                  "(clean cmake build of hr and homrec, in MSYS2 MINGW64)?")
        else:
            do_build = True

    if do_build:
        # Same Lua paths CMakeLists.txt defaults to - overridable via env vars
        # for anyone whose lua54 is not installed at C:/lua54.
        lua_inc = os.environ.get("LUA_INCLUDE_DIR", os.path.join(REPO_ROOT, "lua54", "include").replace("\\", "/"))
        lua_lib = os.environ.get("LUA_LIB_DIR", "C:/lua54/lib")
        make_cmd = (
            f"rm -rf build && "
            f"cmake -S . -B build -G \"MinGW Makefiles\" "
            f"-DLUA_INCLUDE_DIR=\"{lua_inc}\" -DLUA_LIB_DIR=\"{lua_lib}\" && "
            f"cmake --build build -j"
        )
        ok = run_in_mingw64(make_cmd, REPO_ROOT, quiet=quiet)
        if not ok:
            error("build finished with an error")
            if not interactive or not ask_yes_no("Continue with the old hr.exe (if any)?",
                                                 default_yes=False):
                sys.exit(1)

    if not os.path.isfile(hr_exe):
        warn("hr.exe not found in the repo root - the 'full' and "
             "'portable' presets will be built without it if you continue.")
    if not os.path.isfile(hom_exe):
        warn("hom.exe not found in the repo root - get it from github.com/homaaio/hom/releases "
             "(it is not built here any more); it will be skipped in the archives if you continue.")

    return (hr_exe if os.path.isfile(hr_exe) else None,
            hom_exe if os.path.isfile(hom_exe) else None)

def find_ffmpeg(cli_path=None, interactive=True):
    section("ffmpeg")
    # No "use this ffmpeg.exe for the full build?" prompt here: the
    # 'full' vs 'portable' choice in step_archives() *is* the
    # "add ffmpeg or not" decision.
    if cli_path:
        path = os.path.abspath(os.path.expanduser(cli_path))
        if os.path.isdir(path):
            path = os.path.join(path, "ffmpeg.exe")
        if os.path.isfile(path):
            success(f"using {path} (bundled in 'full' archives)")
            return path
        error(f"ffmpeg not found at {cli_path} - skipping ffmpeg")
        return None

    candidates = [
        os.path.join(REPO_ROOT, "ffmpeg", "ffmpeg.exe"),
        os.path.join(REPO_ROOT, "ffmpeg.exe"),  # legacy location
    ]
    found = next((c for c in candidates if os.path.isfile(c)), None)
    if not found:
        which = shutil.which("ffmpeg")
        if which:
            found = which

    if found:
        success(f"using {found} (bundled in 'full' archives)")
        return found

    if not interactive:
        print(f"  {C.DIM}no ffmpeg - 'full' archives will be built without it "
              f"(like 'portable').{C.RESET}")
        return None

    manual = ask("Path to the ffmpeg.exe to bundle in 'full' archives "
                 "(Enter to skip)", default="")
    if manual and os.path.isfile(manual):
        return manual
    if manual:
        warn("file not found at that path - skipping ffmpeg")
    else:
        print(f"  {C.DIM}no ffmpeg - 'full' archives will be built without it "
              f"(like 'portable').{C.RESET}")
    return None

# ---------------------------------------------------------------------------
# Step 4: archives
# ---------------------------------------------------------------------------

BASE_DOCS = ["README.md", "LICENSE", "FREE.txt", "CHANGELOG.txt"]
BASE_DIRS = ["cfg"]

FORMAT_OPTIONS = [
    ("zip", "zip"),
    ("tar.gz", "tar.gz"),
    ("7z", "7z (needs 7-Zip's 7z/7za on PATH)"),
]

def discover_root_dlls():
    return sorted(
        f for f in os.listdir(REPO_ROOT)
        if f.lower().endswith(".dll") and os.path.isfile(os.path.join(REPO_ROOT, f))
    )

def iter_tree(root_dir, arc_prefix=""):
    """Yield (abs_path, arcname) for every file under root_dir, skipping
    build artifacts and VCS metadata."""
    for dirpath, dirnames, filenames in os.walk(root_dir):
        dirnames[:] = [d for d in dirnames if d not in ALWAYS_SKIP_DIRS]
        for fname in filenames:
            if fname.endswith(ALWAYS_SKIP_SUFFIXES) or fname in ALWAYS_SKIP_FILES:
                continue
            abs_path = os.path.join(dirpath, fname)
            rel = os.path.relpath(abs_path, root_dir)
            yield abs_path, os.path.join(arc_prefix, rel) if arc_prefix else rel

def git_source_files():
    """Tracked files only: this keeps runtime data (recordings/, crashes/,
    plugins/, personal cfg/ files) and build outputs (*.exe, *.dll) out of the
    source archive. Returns None when git or the repository is unavailable."""
    try:
        result = subprocess.run(["git", "ls-files", "-z"], cwd=REPO_ROOT,
                                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    except OSError:
        return None
    if result.returncode != 0:
        return None

    files = []
    for name in result.stdout.decode("utf-8", "replace").split("\0"):
        if not name:
            continue
        abs_path = os.path.join(REPO_ROOT, name.replace("/", os.sep))
        if os.path.isfile(abs_path):
            files.append((abs_path, name))
    return files

def fallback_source_files():
    """Approximation of the tracked source tree for a checkout without .git."""
    files = []
    for entry in SOURCE_FALLBACK_DIRS:
        path = os.path.join(REPO_ROOT, entry)
        if not os.path.isdir(path):
            continue
        for abs_path, arcname in iter_tree(path, arc_prefix=entry):
            if not abs_path.lower().endswith(SOURCE_BINARY_SUFFIXES):
                files.append((abs_path, arcname))
    for entry in SOURCE_FALLBACK_FILES:
        path = os.path.join(REPO_ROOT, entry)
        if os.path.isfile(path):
            files.append((path, entry))
    return files

def collect_files(preset, hr_exe, hom_exe, ffmpeg_path):
    """Returns list of (abs_path, arcname)."""
    files = []

    if preset in ("full", "portable"):
        if hr_exe:
            files.append((hr_exe, "hr.exe"))
            # hr.exe needs its runtime DLLs next to it to launch at all -
            # see discover_root_dlls(). hom.exe doesn't need these.
            dlls = discover_root_dlls()
            if not dlls:
                warn("hr.exe is included, but no .dll was found next to it "
                     "in the repo root - if this is a dynamic build (the "
                     "default for this build), the archive won't run on "
                     "another machine without them.")
            for dll in dlls:
                files.append((os.path.join(REPO_ROOT, dll), dll))
        homrec_exe = os.path.join(REPO_ROOT, "homrec.exe")
        if os.path.isfile(homrec_exe):
            files.append((homrec_exe, "homrec.exe"))
        else:
            warn("homrec.exe not found in the repo root - it will be skipped "
                 "in the archives.")
        if hom_exe:
            files.append((hom_exe, "hom.exe"))
        if preset == "full" and ffmpeg_path:
            files.append((ffmpeg_path, os.path.join("ffmpeg", "ffmpeg.exe")))
        for doc in BASE_DOCS:
            p = os.path.join(REPO_ROOT, doc)
            if os.path.isfile(p):
                files.append((p, doc))
        for d in BASE_DIRS:
            p = os.path.join(REPO_ROOT, d)
            if os.path.isdir(p):
                files.extend(iter_tree(p, arc_prefix=d))

    elif preset == "source":
        source = git_source_files()
        if source is None:
            warn("git is unavailable - using the fallback source file list")
            source = fallback_source_files()
        files.extend(source)
        included = {arcname for _abs, arcname in files}
        for entry in SOURCE_EXTRA_FILES:
            path = os.path.join(REPO_ROOT, entry)
            if os.path.isfile(path) and entry not in included:
                files.append((path, entry))

    return files

def find_7z():
    """First 7z/7za that actually runs. A 7z.exe next to the repo can exist
    without a matching 7z.dll, so being on PATH is not enough."""
    candidates = [
        os.environ.get("SEVEN_ZIP"),
        r"C:\Program Files\7-Zip\7z.exe",
        r"C:\Program Files (x86)\7-Zip\7z.exe",
        shutil.which("7z"),
        shutil.which("7za"),
    ]
    for path in candidates:
        if not path or not os.path.isfile(path):
            continue
        try:
            result = subprocess.run([path, "i"], stdout=subprocess.DEVNULL,
                                    stderr=subprocess.DEVNULL, timeout=10)
        except (OSError, subprocess.TimeoutExpired):
            continue
        if result.returncode == 0:
            return path
    return None

def make_archive(files, out_path, fmt):
    n = len(files)
    label = f"Packing {os.path.basename(out_path)}"

    if fmt == "zip":
        with zipfile.ZipFile(out_path, "w", zipfile.ZIP_DEFLATED) as zf:
            with bouncing_bar(label) as state:
                for i, (abs_path, arcname) in enumerate(files, 1):
                    zf.write(abs_path, arcname)
                    state["label"] = f"{label}  {i}/{n}"
    elif fmt == "tar.gz":
        with tarfile.open(out_path, "w:gz") as tf:
            with bouncing_bar(label) as state:
                for i, (abs_path, arcname) in enumerate(files, 1):
                    tf.add(abs_path, arcname)
                    state["label"] = f"{label}  {i}/{n}"
    elif fmt == "7z":
        sevenzip = find_7z()
        if not sevenzip:
            raise RuntimeError(
                "no working 7z/7za found - install 7-Zip (or the 7za "
                "command-line build) and make sure it's on PATH, then try again."
            )
        # 7z can't take arbitrary (src, arcname) pairs directly, so stage
        # into a temp folder mirroring the arcnames, then compress that.
        stage = out_path + ".stage"
        if os.path.isdir(stage):
            shutil.rmtree(stage)
        os.makedirs(stage)
        try:
            for abs_path, arcname in files:
                dest = os.path.join(stage, arcname)
                os.makedirs(os.path.dirname(dest), exist_ok=True)
                shutil.copy2(abs_path, dest)
            # Suppress 7z's own progress so it doesn't fight with our bar.
            with bouncing_bar(f"{label} (7z)"):
                result = subprocess.run(
                    [sevenzip, "a", "-mx=9", out_path, "."],
                    cwd=stage,
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.PIPE,
                    text=True,
                    encoding="utf-8",
                    errors="replace",
                )
            if result.returncode != 0:
                raise RuntimeError(f"7z failed: {result.stderr.strip() or result.returncode}")
        finally:
            shutil.rmtree(stage, ignore_errors=True)
    else:
        raise ValueError(f"unknown format {fmt}")

def _size_str(num_bytes):
    mb = num_bytes / (1024 * 1024)
    if mb >= 1024:
        return f"{mb / 1024:.2f} GB"
    return f"{mb:.1f} MB"

def step_archives(version, hr_exe, hom_exe, ffmpeg_path,
                  count=None, label=None, preset=None, fmt=None,
                  interactive=True):
    section("Release archives")
    os.makedirs(DIST_DIR, exist_ok=True)

    if count is None:
        count = ask_int("How many archives to prepare", default=1, lo=1, hi=6) \
            if interactive else 1
    if count < 1 or count > 6:
        error(f"--count must be between 1 and 6 (got {count})")
        sys.exit(1)

    preset_options = [
        ("full", "Full (hr.exe + hom.exe + ffmpeg.exe + docs + cfg)"),
        ("portable", "Portable (same, but without ffmpeg.exe)"),
        ("source", "Source-only (source code, no binaries)"),
    ]

    if preset is None:
        preset = ask_choice("What should go in the archive?", preset_options) \
            if interactive else "full"
    if fmt is None:
        fmt = ask_choice("Archive format?", FORMAT_OPTIONS) \
            if interactive else "zip"

    produced = []
    for i in range(1, count + 1):
        print(f"\n{C.BOLD}--- Archive {i}/{count} ---{C.RESET}")
        if label is not None:
            # One --label is convenient for a single archive; with --count > 1
            # add the index so the outputs don't overwrite each other.
            archive_label = sanitize_label(f"{label}-{i}" if count > 1 else label)
        elif interactive:
            archive_label = sanitize_label(ask(f"Label for archive #{i} (e.g. win64-full)",
                                               default=f"build{i}"))
        else:
            archive_label = f"build{i}"

        files = collect_files(preset, hr_exe, hom_exe, ffmpeg_path)
        if not files:
            warn("nothing to archive (no files for this preset) - skipping")
            continue

        out_name = f"homrec-{version}-{archive_label}.{fmt}"
        out_path = os.path.join(DIST_DIR, out_name)
        try:
            make_archive(files, out_path, fmt)
        except RuntimeError as e:
            error(str(e))
            print(f"  {C.DIM}skipping {out_name}{C.RESET}")
            continue
        success(f"{out_name}  {C.DIM}({len(files)} files, "
                f"{_size_str(os.path.getsize(out_path))}){C.RESET}")
        produced.append(out_path)

    return produced

def find_iscc():
    candidates = [
        shutil.which("iscc"),
        os.path.join(os.environ.get("LOCALAPPDATA", ""), "Programs", "Inno Setup 6", "ISCC.exe"),
        r"C:\Program Files (x86)\Inno Setup 6\ISCC.exe",
        r"C:\Program Files\Inno Setup 6\ISCC.exe",
    ]
    return next((p for p in candidates if p and os.path.isfile(p)), None)

def step_installer(version, do_installer=None, interactive=True):
    section("Windows installer")
    iscc = find_iscc()
    if not iscc:
        warn("Inno Setup (ISCC.exe) not found - skipping the installer. "
             "Install Inno Setup, or build installer\\HomRec.iss by hand.")
        return None
    if do_installer is None:
        do_installer = ask_yes_no("Build the Windows installer now?") \
            if interactive else False
    if not do_installer:
        return None

    out_path = os.path.join(DIST_DIR, f"homrec-setup-win64-{version}.exe")
    if os.path.isfile(out_path):
        os.remove(out_path)
    installer_dir = os.path.join(REPO_ROOT, "installer")
    cmd = [iscc, f"/DMyAppVersion={version}", os.path.join(installer_dir, "HomRec.iss")]
    print(f"  {C.DIM}$ {subprocess.list2cmdline(cmd)}{C.RESET}")
    with bouncing_bar("Building installer"):
        # HomRec.iss sets SourceDir=.. and OutputDir=dist (relative to
        # SourceDir), so it always writes to the repo-root dist\.
        result = subprocess.run(cmd, cwd=installer_dir, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True,
                                encoding="utf-8", errors="replace")
    if result.returncode != 0 or not os.path.isfile(out_path):
        error("Inno Setup failed")
        print(result.stdout[-4000:])
        return None
    success(f"{os.path.basename(out_path)}  {C.DIM}({_size_str(os.path.getsize(out_path))}){C.RESET}")
    return out_path

# ---------------------------------------------------------------------------
# Step 5: other goodies
# ---------------------------------------------------------------------------

def write_checksums(produced):
    if not produced:
        return None
    section("Checksums")
    sums_path = os.path.join(DIST_DIR, "SHA256SUMS.txt")
    lines = []
    total = len(produced)
    with bouncing_bar(f"Hashing {total} file(s)") as state:
        for i, path in enumerate(produced, 1):
            name = os.path.basename(path)
            state["label"] = f"Hashing {name}  {i}/{total}"
            h = hashlib.sha256()
            with open(path, "rb") as f:
                for chunk in iter(lambda: f.read(1024 * 1024), b""):
                    h.update(chunk)
            lines.append(f"{h.hexdigest()}  {name}")
    with open(sums_path, "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    for line in lines:
        print(f"  {C.DIM}{line}{C.RESET}")
    success(f"written to {sums_path}")
    return sums_path

def extract_release_notes(version):
    if not os.path.isfile(CHANGELOG):
        return None
    with open(CHANGELOG, "r", encoding="utf-8") as f:
        lines = f.readlines()

    start = None
    for i, line in enumerate(lines):
        s = line.strip()
        if s.startswith(f"[Version {version}]") or s.startswith(f"[Version {version} "):
            start = i
            break
    if start is None:
        return None

    end = len(lines)
    for i in range(start + 1, len(lines)):
        if lines[i].strip().startswith("[Version") or lines[i].strip().startswith("[Unreleased"):
            end = i
            break

    section_text = "".join(lines[start:end]).rstrip() + "\n"
    notes_path = os.path.join(DIST_DIR, f"RELEASE_NOTES-{version}.txt")
    with open(notes_path, "w", encoding="utf-8") as f:
        f.write(section_text)
    return notes_path

def suggest_git_commands(version):
    section("Git (nothing is run automatically)")
    tag = f"v{version}"
    print(f"  Once everything checks out, tag and push - by hand:")
    print(f"    {C.BOLD}git tag -a {tag} -m \"homrec {version}\"{C.RESET}")
    print(f"    {C.BOLD}git push origin {tag}{C.RESET}")
    print()
    print("  Then create the GitHub Release for that tag and attach the archives")
    print(f"  from {C.BOLD}{DIST_DIR}{C.RESET} as release assets.")
    print()
    print("  The archives, the Windows installer and SHA256SUMS.txt are all in")
    print(f"  {C.BOLD}{DIST_DIR}{C.RESET} - attach them to the release.")
    print()
    print(f"  {C.YELLOW}IMPORTANT for auto-update:{C.RESET} it has to be the installer .exe")
    print("  itself (not just the zip/tar.gz) - existing installs' Help > Check for")
    print("  Updates (src/hr_update.cpp) looks at the latest release for an asset")
    print("  whose name ends in .exe and offers to silently install it; skip this")
    print("  and auto-update simply won't find anything to offer.")

def banner():
    line = H * 58
    print(f"{C.BOLD}{C.MAGENTA}{line}{C.RESET}")
    print(f"{C.BOLD}{C.MAGENTA}  {DOT} HomRec release builder{C.RESET}")
    print(f"{C.BOLD}{C.MAGENTA}{line}{C.RESET}")

def main(argv=None):
    if argv is None:
        argv = sys.argv[1:]
    args = parse_args(argv)
    interactive = len(argv) == 0

    try:
        preset = normalize_preset(args.preset)
        fmt = normalize_format(args.fmt)
    except ValueError as e:
        error(str(e))
        sys.exit(2)
    if args.count is not None and not (1 <= args.count <= 6):
        error(f"--count must be between 1 and 6 (got {args.count})")
        sys.exit(2)

    quiet = not interactive
    if interactive:
        banner()
        print("Welcome! Let's put together the release archives for GitHub/mirrors.")
        print(f"{C.DIM}Directory: {REPO_ROOT}{C.RESET}")

    start_time = time.time()

    # Unattended runs stay silent: all step banners, subprocess output and
    # progress bars are swallowed, and only the final "Done" summary is shown.
    with quiet_output(quiet):
        version = step_version(args.ver, interactive=interactive)
        do_build = None if args.build is None else parse_yes_no(args.build)
        hr_exe, hom_exe = step_build(do_build, interactive=interactive,
                                     quiet=quiet)
        ffmpeg_path = find_ffmpeg(args.ffmpeg, interactive=interactive)
        produced = step_archives(version, hr_exe, hom_exe, ffmpeg_path,
                                 count=args.count, label=args.label,
                                 preset=preset, fmt=fmt,
                                 interactive=interactive)
        do_installer = None if args.installer is None else parse_yes_no(args.installer)
        installer = step_installer(version, do_installer=do_installer,
                                   interactive=interactive)
        if installer:
            produced.append(installer)

        section("Other bits")
        write_checksums(produced)
        notes_path = extract_release_notes(version)
        if notes_path:
            success(f"release notes (from CHANGELOG.txt) saved to {notes_path}")
        else:
            warn("could not pull a section out of CHANGELOG.txt - no release notes created")
        suggest_git_commands(version)

    elapsed = time.time() - start_time
    section("Done")
    if produced:
        print(f"  {C.GREEN}{OK}{C.RESET} Built {C.BOLD}{len(produced)}{C.RESET} "
              f"archive(s) in {elapsed:.1f}s")
        for p in produced:
            print(f"    {C.DIM}{DOT}{C.RESET} {os.path.basename(p)}  "
                  f"{C.DIM}({_size_str(os.path.getsize(p))}){C.RESET}")
        if interactive:
            print()
            print(f"  {C.DIM}Everything is in {DIST_DIR} - ready to upload to "
                  f"GitHub Releases/mirrors.{C.RESET}")
    else:
        warn("no archive was built")

if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        print(f"\n{C.YELLOW}Interrupted by user.{C.RESET}")
        sys.exit(1)