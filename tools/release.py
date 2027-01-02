"""Make a release on GitHub. It asks for everything, builds the files, shows the result and publishes only after a yes.

Usage: python release.py [--dry-run]

It asks for the version, pre-release or release, the title, the text and more files to attach. Then it builds
ps2-netemu-gameos-<version>.zip with the compiled port, the package for the XMB, the tools and the documents.
--dry-run does all of this, but neither pushes nor publishes.
Needs what package.py needs, and the GitHub CLI (gh) with a login.

A release never contains Sony's emulator. The script refuses PORT.SELF and packages that have it inside.
"""
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import zipfile

import package as app

ROOT, OUT = app.ROOT, os.path.join(app.ROOT, "out")
NAME = "ps2-netemu-gameos"
ONLY_IN_THE_REPO = {"tools/package.py", "tools/make-pkg.bat", "tools/release.py", "tools/make-release.bat"}    # need the sources
OPEN = (".zip", ".pkg")                                                 # these can be looked into
HARMLESS = (".txt", ".md", ".pdf", ".png", ".jpg", ".jpeg", ".gif", ".mp4")
OURS = {"menu.self", "eboot.bin", "port.elf"}                            # below 2 MB. With the emulator inside they are bigger
PROGRAMS = (".self", ".elf", ".sprx", ".prx", ".bin", ".iso", ".pup")
TODO = "WRITE HERE"


def call(*command, check=True):
    program = shutil.which(command[0]) or sys.exit("%s is not installed." % command[0])
    r = subprocess.run([program, *command[1:]], capture_output=True, text=True, encoding="utf-8", errors="replace", cwd=ROOT)
    if check and r.returncode:
        sys.exit("%s failed:\n%s" % (" ".join(command[:3]), (r.stdout + r.stderr).strip()[-2000:]))
    return r.stdout.rstrip() if r.returncode == 0 else None


def question(text, default=None, check=lambda t: t):
    return app.answer(text, None, default, check, True)


def choice(title, *options):
    """The number of the chosen option. Enter takes the first."""
    print(title)
    for i, text in enumerate(options, 1):
        print("  %d  %s" % (i, text))

    def check(text):
        if text not in [str(i + 1) for i in range(len(options))]:
            raise ValueError("Type a number from 1 to %d." % len(options))
        return int(text)
    return question("Number", "1", check)


def yes(text):
    def check(t):
        if t.lower() not in ("yes", "y", "no", "n"):
            raise ValueError("Type yes or no.")
        return t.lower()
    return question(text + " (yes/no)", None, check)[0] == "y"


# ---- the repository ----

def check_repo(dry):
    for program in ("git", "gh"):
        if not shutil.which(program):
            sys.exit("%s is not installed." % program)
    if call("gh", "auth", "status", "--active", check=False) is None:
        sys.exit("gh has no login. Run: gh auth login")
    repo = json.loads(call("gh", "repo", "view", "--json", "nameWithOwner,visibility,viewerPermission"))
    print("Repository: %s (%s)" % (repo["nameWithOwner"], repo["visibility"].lower()))
    if repo["viewerPermission"] not in ("ADMIN", "MAINTAIN", "WRITE"):
        sys.exit("The active gh account may not make releases there. Change it with: gh auth switch")
    if call("git", "branch", "--show-current") != "main":
        sys.exit("Releases are made from the branch main.")
    changed = call("git", "status", "--porcelain")
    if changed:
        sys.exit("These changes are not committed, so the release would not match its source:\n" + changed)
    call("git", "fetch", "-q", "--tags", "origin")
    if call("git", "rev-list", "HEAD..origin/main"):
        sys.exit("GitHub has newer commits. Get them first: git pull")
    ahead = call("git", "log", "--format=  %h %s", "origin/main..HEAD")
    if ahead:
        print("These commits are not on GitHub yet:\n" + ahead)
        if dry:
            print("(dry run: not pushed)")
        elif yes("Push them now?"):
            call("git", "push", "-q", "origin", "main")
        else:
            sys.exit("A release needs them on GitHub. Nothing was changed.")
    return repo["nameWithOwner"], call("git", "rev-parse", "HEAD")


def numbers(tag):
    m = re.fullmatch(r"v?(\d+)\.(\d+)\.(\d+)", tag)
    return tuple(map(int, m.groups())) if m else None


def ask_version():
    there = [r["tagName"] for r in json.loads(call("gh", "release", "list", "--limit", "100", "--json", "tagName"))]
    there += call("git", "tag").split()
    old = sorted({numbers(t) for t in there if numbers(t)})
    last = "v%d.%d.%d" % old[-1] if old else None
    print("Last release: %s" % (last or "none"))

    def check(text):
        n = numbers(text)
        if not n:
            raise ValueError("The version needs three numbers, for example v0.2.0.")
        if n in old:
            raise ValueError("This version exists already.")
        return "v%d.%d.%d" % n
    return question("Version", "v%d.%d.0" % (old[-1][0], old[-1][1] + 1) if old else "v0.1.0", check), last


def xmb_version(tag):
    major, minor, patch = numbers(tag)
    low = minor * 10 + patch
    return "%02d.%02d" % (major, low) if major < 100 and patch < 10 and low < 100 else None


# ---- the text ----

def whole(text):
    """Joins emoji that the Windows console gives in two halves, and removes the line ends of Windows."""
    text = text.encode("utf-16", "surrogatepass").decode("utf-16", "replace")
    return text.replace("\r\n", "\n").replace("\r", "\n").strip() + "\n"


def draft(tag, last):
    commits = call("git", "log", "--reverse", "--format=- %s", *(["%s..HEAD" % last] if last else ["-20"]), check=False)
    return """### 🚀 %s %s

%s: what this version is, in one or two sentences.

#### ✨ New
%s

#### ⚠️ Known problems
- %s

#### 📦 Download Assets
- `%s-%s.zip`: the compiled port, the XMB package and the tools. **No Sony files are included.** You make `PORT.SELF` from the emulator of your own console with one command, see the README.
""" % (NAME, tag, TODO, commits or "- " + TODO, TODO, NAME, tag)


def paste():
    print("Paste the text. Then type END on a line of its own and press Enter.")
    lines = []
    while True:
        try:
            line = input()
        except EOFError:
            break
        if line.strip() == "END":
            break
        lines.append(line)
    return "\n".join(lines)


def clipboard():
    if os.name != "nt":
        print("  This works on Windows only.")
        return ""
    return call("powershell", "-NoProfile", "-Command",
                "[Console]::OutputEncoding=[Text.Encoding]::UTF8; Get-Clipboard -Raw", check=False) or ""


def editor(path, text):
    if not os.path.exists(path):
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)
    program = os.environ.get("EDITOR") or ("notepad" if os.name == "nt" else "nano")
    subprocess.run([program, path])
    input("Save the file in the editor, then press Enter here. ")
    return from_file(path)


def from_file(path):
    with open(path, encoding="utf-8-sig") as f:
        return f.read()


def check_file(text):
    path = os.path.abspath(os.path.expanduser(text))
    if not os.path.isfile(path):
        raise ValueError("There is no such file.")
    return path


def ask_text(tag, last):
    saved = os.path.join(OUT, "release-%s.md" % tag)
    while True:
        options = ["paste it here", "take it from the clipboard", "write it in an editor (starts with a draft)", "read it from a file"]
        again = os.path.exists(saved) and TODO not in from_file(saved)
        n = choice("Text of the release:", *(["use the text of the last try"] if again else []), *options) - again
        try:
            text = [lambda: from_file(saved), paste, clipboard, lambda: editor(saved, draft(tag, last)),
                    lambda: from_file(question("File", None, check_file))][n]()
        except (OSError, UnicodeDecodeError) as e:
            print("  " + str(e))
            continue
        text = whole(text)
        if not text.strip():
            print("  The text is empty.")
            continue
        with open(saved, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
        print("-" * 70 + "\n" + text + "-" * 70)
        if TODO in text:
            print("  The text still says %s. Choose the editor to finish it." % TODO)
        elif yes("Use this text?"):
            return saved


# ---- the files ----

def sony(tools, name, data, size):
    """Why this file may not be published, or None. data is None when only the name and the size are known."""
    low = os.path.basename(name.replace("\\", "/")).lower()
    if low == "port.self" or low.startswith(("ps2_netemu", "ps2_gxemu", "ps2_emu")) or low in OURS and size >= 2000000:
        return name + " is or contains Sony's emulator"
    if low.endswith(PROGRAMS) and low not in OURS:
        return name + " is a program or a disc image that this script does not know"
    if low.endswith(".zip"):
        with zipfile.ZipFile(io.BytesIO(data)) as z:
            for i in z.infolist():
                why = None if i.is_dir() else sony(tools, i.filename, z.read(i), i.file_size)
                if why:
                    return "%s: %s" % (name, why)
    if low.endswith(".pkg"):
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, "look.pkg")
            with open(path, "wb") as f:
                f.write(data)
            listed = re.findall(r"^.*?:[+-]\s*(\d+): (.+?)\s*$", tools.run("pkg", "--list", path), re.M)
        if not listed:
            return name + " could not be looked into"
        for length, inside in listed:
            why = inside + " is packed twice" if inside.lower().endswith(OPEN) else sony(tools, inside, None, int(length))
            if why:
                return "%s: %s" % (name, why)
    return None


def ask_files(tools, tag):
    print("The zip is made by itself. More files can go next to it: %s" % " ".join(OPEN + HARMLESS))
    files, taken = [], ["%s-%s.zip" % (NAME, tag)]

    def check(text):
        path = check_file(text)
        if not path.lower().endswith(OPEN + HARMLESS):
            raise ValueError("Only %s can be attached." % " ".join(OPEN + HARMLESS))
        if os.path.basename(path).lower() in [os.path.basename(f).lower() for f in taken + files]:
            raise ValueError("A file with this name is attached already.")
        try:
            with open(path, "rb") as f:
                why = sony(tools, os.path.basename(path), f.read(), os.path.getsize(path))
        except zipfile.BadZipFile:
            raise ValueError("This zip is damaged.")
        if why:
            raise ValueError("Not allowed in a release: %s." % why)
        return path
    while True:
        try:
            text = input("One more file (drag it here, Enter = no more): ").strip().strip('"')
        except EOFError:
            return files
        if not text:
            return files
        try:
            files.append(check(text))
            print("  attached: " + os.path.basename(files[-1]))
        except ValueError as e:
            print("  " + str(e))


def make_zip(tools, ninja, tag, version, commit):
    name = "%s-%s" % (NAME, tag)
    content = {}
    source = subprocess.run(["git", "archive", commit, "README.md", "LICENSE", "tools", "docs"], capture_output=True, cwd=ROOT)
    if source.returncode:
        sys.exit("git archive failed:\n" + source.stderr.decode(errors="replace"))
    with tarfile.open(fileobj=io.BytesIO(source.stdout)) as tar:
        for m in tar:
            if m.isfile() and m.name not in ONLY_IN_THE_REPO:
                content[m.name] = tar.extractfile(m).read()
    with tempfile.TemporaryDirectory() as folder:
        app.compile_port(tools, ninja, folder)
        whole_app = os.path.join(folder, "app")
        names = app.make_app(tools, folder, whole_app, app.TITLE, version, app.ICON)
        package = os.path.join(folder, "PS2GAMEOS.pkg")
        app.pack(tools, whole_app, names, package)
        for path in (package, os.path.join(folder, "port.elf"), os.path.join(folder, "port.trap")):
            with open(path, "rb") as f:
                content[os.path.basename(path)] = f.read()
    home = os.path.expanduser("~")
    private = [p.lower().encode() for p in (home, home.replace("\\", "/"), home.replace("\\", "\\\\"))]
    for file, data in content.items():
        if any(p in data.lower() for p in private):
            sys.exit("%s contains the path of your home folder. Nothing was published." % file)
    path = os.path.join(OUT, name + ".zip")
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
        for file in sorted(content):
            z.writestr("%s/%s" % (name, file), content[file])
    with open(path, "rb") as f:
        why = sony(tools, os.path.basename(path), f.read(), os.path.getsize(path))
    if why:
        sys.exit("Nothing was published: %s." % why)
    return path


# ---- all together ----

def main():
    args = sys.argv[1:]
    if [a for a in args if a != "--dry-run"]:
        sys.exit(__doc__)
    dry = bool(args)
    for stream in (sys.stdin, sys.stdout):
        stream.reconfigure(encoding="utf-8", errors="replace")
    os.makedirs(OUT, exist_ok=True)
    repo, commit = check_repo(dry)
    last = app.last_answers()
    sdk = last.get("sdk") or os.environ.get("PS3DK")
    sdk = app.answer("Folder of the PS3 SDK", None, sdk, app.check_sdk, not sdk)
    ninja = shutil.which("ninja") or last.get("ninja")
    ninja = app.answer("Ninja", None, ninja, app.check_ninja, not ninja)
    tools = app.Tools(sdk)

    tag, before = ask_version()
    version = question("Version of the app on the XMB", xmb_version(tag), app.check_version)
    pre = choice("What is it?", "pre-release: a test version", "release: GitHub shows it as the latest one") == 1
    title = question("Title, for example: full-speed videos, list of games", tag)
    if not title.startswith(tag):
        title = "%s - %s" % (tag, title)
    text = ask_text(tag, before)
    files = ask_files(tools, tag)
    files.insert(0, make_zip(tools, ninja, tag, version, commit))

    print("\n%s on %s\n  title   %s\n  version %s, %s on the XMB\n  commit  %s\n  text    %s" % (
        "Pre-release" if pre else "Release", repo, title, tag, version, call("git", "log", "-1", "--format=%h %s", commit), text))
    for f in files:
        print("  file    %s, %.1f MB" % (os.path.basename(f), os.path.getsize(f) / 1e6))
    command = ["gh", "release", "create", tag, *files, "--repo", repo, "--target", commit, "--title", title, "--notes-file", text]
    if pre:
        command.append("--prerelease")
    if dry:
        print("Dry run: nothing was published. The zip is in " + OUT)
        return
    n = choice("And now?", "stop, publish nothing", "save a draft on GitHub that only you see", "publish it for everybody")
    if n == 1:
        print("Nothing was published. The text and the zip stay in " + OUT)
        return
    if n == 2:
        command.append("--draft")
    call(*command)
    made = json.loads(call("gh", "release", "view", tag, "--repo", repo, "--json", "url,isDraft,isPrerelease,assets"))
    there = {a["name"]: a["size"] for a in made["assets"]}
    wrong = [os.path.basename(f) for f in files if os.path.getsize(f) not in there.values()]
    print("%s: %s" % ("Draft saved" if made["isDraft"] else "Published", made["url"]))
    if wrong or made["isPrerelease"] != pre or made["isDraft"] != (n == 2):
        sys.exit("Look at it on GitHub, something is not as ordered. Files that are missing or different: " + (", ".join(wrong) or "none"))


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit("\nStopped.")
