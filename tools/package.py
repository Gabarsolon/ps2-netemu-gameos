"""Make one package with the whole app for your own console: the list of games, the port and your own ps2_netemu.

Usage: python package.py [--elf <ps2_netemu.elf>] [--sdk <folder of the PS3 SDK>] [--title <name>] [--version <01.00>]
                         [--icon <ICON0.PNG>] [--out <file.pkg>] [--ninja <path>] [--yes]

It asks for everything that is not given. Enter keeps the answer in brackets: the one of the last time, and for the version the
next one. --yes takes all of these without asking, and replaces a package with the same name. Then it compiles the port, makes
PORT.SELF with build.py, signs everything and packs it.
Needs Python 3, CMake, Ninja and the PS3 SDK.

The package contains Sony's emulator. It is for your own console only: do not publish it or pass it on.
"""
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

from build import WANTED

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
LAST = os.path.join(ROOT, "out", "package.json")    # the answers of the last time
TITLE = "PS2 in GameOS (test)"
ICON = os.path.join(ROOT, "port", "launcher", "ICON0.PNG")
ID = "TESTHIM01"                                    # fixed: the port has its folder's name compiled in
CONTENT = "UP0001-%s_00-0000000000000001" % ID      # the signature of EBOOT.BIN has the same one
# What the app reads at its start: run everything with the real graphics registers, and without a time limit.
SETTINGS = {"port.stage": "90r", "port.time": "999"}


def option(args, name, default):
    if name not in args:
        return default
    i = args.index(name)
    if i + 1 >= len(args):
        sys.exit(name + " needs a value")
    value = args[i + 1]
    del args[i:i + 2]
    return value


def run(*command, env=None):
    r = subprocess.run(command, capture_output=True, text=True, errors="replace", env=env)
    if r.returncode:
        sys.exit("%s failed:\n%s" % (os.path.basename(command[0]), (r.stdout + r.stderr)[-3000:]))
    return r.stdout


def check_elf(text):
    path = os.path.abspath(os.path.expanduser(text))
    if not os.path.isfile(path):
        raise ValueError("There is no such file.")
    with open(path, "rb") as f:
        data = f.read()
    if data[:4] == b"SCE\0":
        raise ValueError("This file is still encrypted. Decrypt it to an ELF first, for example with scetool.")
    if hashlib.sha256(data).hexdigest() != WANTED:
        raise ValueError("This is not the ps2_netemu of firmware 4.93 that the patches are made for.")
    return path


def check_sdk(text):
    path = os.path.abspath(os.path.expanduser(text))
    if not os.path.isfile(os.path.join(path, "cmake", "ps3-ppu-toolchain.cmake")):
        raise ValueError("This folder has no cmake/ps3-ppu-toolchain.cmake.")
    return path


def check_title(text):
    if not text or len(text.encode("utf-8")) > 127:
        raise ValueError("The name needs 1 to 127 bytes.")
    return text


def check_version(text):
    m = re.fullmatch(r"(\d{1,2})\.(\d{2})", text)
    if not m:
        raise ValueError("The PS3 wants two digits after the point, for example 01.00 or 1.05.")
    return "%02d.%s" % (int(m[1]), m[2])


def check_icon(text):
    path = os.path.abspath(os.path.expanduser(text))
    if not os.path.isfile(path):
        raise ValueError("There is no such file.")
    with open(path, "rb") as f:
        head = f.read(24)
    if head[:8] != b"\x89PNG\r\n\x1a\n" or struct.unpack(">II", head[16:24]) != (320, 176):
        raise ValueError("The XMB wants a PNG of 320x176 pixels.")
    return path


def check_out(text):
    path = os.path.abspath(os.path.expanduser(text))
    if os.path.isdir(path):
        raise ValueError("This is a folder. Give the name of the file.")
    return path if path.lower().endswith(".pkg") else path + ".pkg"


def check_ninja(text):
    path = shutil.which(text) or ""
    if not path:
        raise ValueError("This is not a program.")
    return os.path.abspath(path)


def answer(question, given, default, check, ask):
    """The value from the command line, or the user's answer, or the default."""
    if given is not None:
        try:
            return check(given)
        except ValueError as e:
            sys.exit("%s: %s\n%s" % (question, given, e))
    while ask:
        try:
            text = input("%s%s: " % (question, " [%s]" % default if default else "")).strip().strip('"') or default
        except EOFError:
            sys.exit("\nNo answer.")
        try:
            if text:
                return check(text)
        except ValueError as e:
            print("  " + str(e))
            if text == default:
                default = None
    if not default:
        sys.exit("%s: not given." % question)
    return answer(question, default, None, check, False)


def yes(text, default=None):
    def check(t):
        if t.lower() not in ("yes", "y", "no", "n"):
            raise ValueError("Type yes or no.")
        return t.lower()
    return answer(text + " (yes/no)", None, default, check, True)[0] == "y"


def next_version(version):
    """What to suggest after this version was made."""
    try:
        n = int(check_version(version).replace(".", "")) + 1
    except ValueError:
        return "01.00"
    return "%02d.%02d" % divmod(min(n, 9999), 100)


def param_sfo(title, version):
    """The title data for the XMB."""
    text = {"APP_VER": (version, 8), "CATEGORY": ("HG", 4), "LICENSE": ("Homebrew. Not made or supported by Sony.", 512),
            "PS3_SYSTEM_VER": ("01.8000", 8), "TITLE": (title, 128), "TITLE_ID": (ID, 16), "VERSION": (version, 8)}
    number = {"ATTRIBUTE": 0, "BOOTABLE": 1, "PARENTAL_LEVEL": 0, "RESOLUTION": 63, "SOUND_FORMAT": 279}
    index, keys, data = b"", b"", b""
    for key in sorted([*text, *number]):
        if key in text:
            value, room, kind = text[key][0].encode("utf-8") + b"\0", text[key][1], 0x0204
        else:
            value, room, kind = struct.pack("<I", number[key]), 4, 0x0404
        index += struct.pack("<HHIII", len(keys), kind, len(value), room, len(data))
        keys += key.encode() + b"\0"
        data += value.ljust(room, b"\0")
    keys += b"\0" * (-len(keys) % 4)
    start = 20 + len(index)
    return struct.pack("<4sIIII", b"\0PSF", 0x101, start, start + len(keys), len(text) + len(number)) + index + keys + data


def last_answers():
    try:
        with open(LAST, encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return {}


class Tools:
    """The programs of the PS3 SDK."""

    def __init__(self, sdk):
        self.sdk = sdk
        self.env = dict(os.environ, PS3DK=sdk, PS3DEV=sdk, PSL1GHT=sdk)
        self.env["PATH"] = os.pathsep.join([os.path.join(sdk, "bin"), os.path.join(sdk, "ppu", "bin"), self.env["PATH"]])

    def path(self, name):
        return shutil.which(name, path=self.env["PATH"]) or sys.exit("The SDK has no " + name)

    def run(self, name, *args):
        return run(self.path(name), *args, env=self.env)


def compile_port(tools, ninja, folder):
    """Puts port.elf, port.trap and launcher.elf into the folder. None of them has anything of Sony's emulator."""
    print("compiles the port", flush=True)
    build = os.path.join(ROOT, "port", "build_package")
    tools.run("cmake", "-S", os.path.join(ROOT, "port"), "-B", build, "-G", "Ninja", "-DCONSOLE=1", "-DCMAKE_MAKE_PROGRAM=" + ninja,
              "-DCMAKE_TOOLCHAIN_FILE=" + os.path.join(tools.sdk, "cmake", "ps3-ppu-toolchain.cmake"))
    tools.run("cmake", "--build", build, "--parallel", "6", "--target", "port", "launcher")
    port = os.path.join(build, "port")
    trap = [line.split()[0] for line in tools.run("powerpc64-ps3-elf-nm", port).splitlines() if line.endswith(" port_trap")]
    if len(trap) != 1:
        sys.exit("The port has no port_trap")
    with open(os.path.join(folder, "port.trap"), "w") as f:
        f.write(trap[0])
    tools.run("powerpc64-ps3-elf-strip", port, "-o", os.path.join(folder, "port.elf"))
    menu = os.path.join(folder, "launcher.elf")
    tools.run("powerpc64-ps3-elf-strip", os.path.join(build, "launcher"), "-o", menu)
    tools.run("sprxlinker", menu)


def make_app(tools, folder, app, title, version, icon):
    """The app's folder with everything except PORT.SELF. Returns the names of its files."""
    print("signs the list of games", flush=True)
    data, menu = os.path.join(app, "USRDIR"), os.path.join(folder, "launcher.elf")
    os.makedirs(data)
    tools.run("make_self", menu, os.path.join(data, "MENU.SELF"))
    tools.run("make_self_npdrm", menu, os.path.join(data, "EBOOT.BIN"), CONTENT)
    for name, text in SETTINGS.items():
        with open(os.path.join(data, name), "w", newline="") as f:
            f.write(text)
    shutil.copyfile(icon, os.path.join(app, "ICON0.PNG"))
    with open(os.path.join(app, "PARAM.SFO"), "wb") as f:
        f.write(param_sfo(title, version))
    return ["ICON0.PNG", "PARAM.SFO"] + ["USRDIR/" + n for n in ["EBOOT.BIN", "MENU.SELF", *SETTINGS]]


def pack(tools, app, names, package):
    print("packs", flush=True)
    for name in names:
        if not os.path.isfile(os.path.join(app, name)) or not os.path.getsize(os.path.join(app, name)):
            sys.exit(name + " was not made")
    os.makedirs(os.path.dirname(package), exist_ok=True)
    new = app + ".pkg"
    tools.run("pkg", "--contentid=" + CONTENT, app, new)
    listed = tools.run("pkg", "--list", new)
    missing = [n for n in names if os.path.basename(n) not in listed]
    if missing:
        sys.exit("The package has no %s:\n%s" % (", ".join(missing), listed))
    try:
        shutil.copyfile(new, package)
    except PermissionError:
        sys.exit("%s is in use by another program." % package)


def main():
    args = sys.argv[1:]
    if "-h" in args or "--help" in args:
        sys.exit(__doc__)
    given = {n: option(args, "--" + n, None) for n in ("elf", "sdk", "title", "version", "icon", "out", "ninja")}
    ask = "--yes" not in args
    if [a for a in args if a != "--yes"]:
        sys.exit(__doc__)
    for stream in (sys.stdin, sys.stdout):
        stream.reconfigure(encoding="utf-8", errors="replace")
    last = last_answers()
    source = answer("Your decrypted ps2_netemu (ELF)", given["elf"], last.get("elf"), check_elf, ask)
    sdk = answer("Folder of the PS3 SDK", given["sdk"], last.get("sdk") or os.environ.get("PS3DK"), check_sdk, ask)
    title = answer("Name on the XMB", given["title"], last.get("title", TITLE), check_title, ask)
    version = answer("Version", given["version"], next_version(last.get("version", "")), check_version, ask)
    icon = answer("Icon, PNG of 320x176", given["icon"], last.get("icon", ICON), check_icon, ask)
    package = answer("Package", given["out"], os.path.join(ROOT, "out", "PS2GAMEOS-full-%s.pkg" % version), check_out, ask)
    while ask and os.path.exists(package) and not yes("%s exists already. Replace it?" % package):
        package = answer("Package", None, None, check_out, True)
    ninja = shutil.which("ninja")
    ninja = answer("Ninja", given["ninja"], ninja or last.get("ninja"), check_ninja, ask and not ninja)
    print("\n  name     %s\n  version  %s\n  title ID %s (fixed)\n  icon     %s\n  emulator %s\n  package  %s" % (
        title, version, ID, icon, source, package))
    if ask and not yes("Make this package?", "yes"):
        print("Nothing was made.")
        return

    def remember(made):
        os.makedirs(os.path.dirname(LAST), exist_ok=True)
        with open(LAST, "w", encoding="utf-8") as f:
            json.dump({"elf": source, "sdk": sdk, "title": title, "version": made, "icon": icon, "ninja": ninja}, f, indent=1)
    remember(last.get("version", ""))       # a build that fails does not use up its version

    with tempfile.TemporaryDirectory() as folder:
        tools = Tools(sdk)
        compile_port(tools, ninja, folder)
        app = os.path.join(folder, "app")
        names = make_app(tools, folder, app, title, version, icon)
        print("makes PORT.SELF", flush=True)
        run(sys.executable, os.path.join(HERE, "build.py"), source, os.path.join(app, "USRDIR"),
            "--port", os.path.join(folder, "port.elf"), "--make-self", tools.path("make_self"), env=tools.env)
        pack(tools, app, names + ["USRDIR/PORT.SELF"], package)
    remember(version)
    print("done: %s, %.1f MB, version %s" % (package, os.path.getsize(package) / 1e6, version))
    print("It contains Sony's emulator: for your own console only.")


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit("\nStopped.")
