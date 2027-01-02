"""Make one package with the whole app for your own console: the list of games, the port and your own ps2_netemu.

Usage: python package.py [--elf <ps2_netemu.elf>] [--sdk <folder of the PS3 SDK>] [--title <name>] [--version <01.00>]
                         [--icon <ICON0.PNG>] [--out <file.pkg>] [--ninja <path>] [--yes]

It asks for everything that is not given. Enter keeps the answer in brackets, which is the one of the last time. --yes takes
all of these without asking. Then it compiles the port, makes PORT.SELF with build.py, signs everything and packs it.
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


def main():
    args = sys.argv[1:]
    if "-h" in args or "--help" in args:
        sys.exit(__doc__)
    given = {n: option(args, "--" + n, None) for n in ("elf", "sdk", "title", "version", "icon", "out", "ninja")}
    ask = "--yes" not in args
    if [a for a in args if a != "--yes"]:
        sys.exit(__doc__)
    try:
        with open(LAST, encoding="utf-8") as f:
            last = json.load(f)
    except (OSError, ValueError):
        last = {}
    source = answer("Your decrypted ps2_netemu (ELF)", given["elf"], last.get("elf"), check_elf, ask)
    sdk = answer("Folder of the PS3 SDK", given["sdk"], last.get("sdk") or os.environ.get("PS3DK"), check_sdk, ask)
    title = answer("Name on the XMB", given["title"], last.get("title", "PS2 in GameOS (test)"), check_title, ask)
    version = answer("Version", given["version"], last.get("version", "01.00"), check_version, ask)
    icon = answer("Icon, PNG of 320x176", given["icon"], last.get("icon", os.path.join(ROOT, "port", "launcher", "ICON0.PNG")),
                  check_icon, ask)
    package = answer("Package", given["out"], os.path.join(ROOT, "out", "PS2GAMEOS-full-%s.pkg" % version), check_out, ask)
    ninja = shutil.which("ninja")
    ninja = answer("Ninja", given["ninja"], ninja or last.get("ninja"), check_ninja, ask and not ninja)
    print("Title ID: %s (fixed)" % ID)
    os.makedirs(os.path.dirname(LAST), exist_ok=True)
    with open(LAST, "w", encoding="utf-8") as f:
        json.dump({"elf": source, "sdk": sdk, "title": title, "version": version, "icon": icon, "ninja": ninja}, f, indent=1)

    env = dict(os.environ, PS3DK=sdk, PS3DEV=sdk, PSL1GHT=sdk)
    env["PATH"] = os.pathsep.join([os.path.join(sdk, "bin"), os.path.join(sdk, "ppu", "bin"), env["PATH"]])

    def tool(name):
        path = shutil.which(name, path=env["PATH"])
        return path or sys.exit("The SDK has no " + name)

    print("compiles the port", flush=True)
    build = os.path.join(ROOT, "port", "build_package")
    run(tool("cmake"), "-S", os.path.join(ROOT, "port"), "-B", build, "-G", "Ninja", "-DCONSOLE=1",
        "-DCMAKE_MAKE_PROGRAM=" + ninja, "-DCMAKE_TOOLCHAIN_FILE=" + os.path.join(sdk, "cmake", "ps3-ppu-toolchain.cmake"), env=env)
    run(tool("cmake"), "--build", build, "--parallel", "6", "--target", "port", "launcher", env=env)

    with tempfile.TemporaryDirectory() as folder:
        app = os.path.join(folder, "app")
        data = os.path.join(app, "USRDIR")
        os.makedirs(data)
        print("makes PORT.SELF", flush=True)
        port = os.path.join(folder, "port.elf")
        shutil.copyfile(os.path.join(build, "port"), port)
        trap = [line.split()[0] for line in run(tool("powerpc64-ps3-elf-nm"), port, env=env).splitlines() if line.endswith(" port_trap")]
        if len(trap) != 1:
            sys.exit("The port has no port_trap")
        with open(os.path.join(folder, "port.trap"), "w") as f:
            f.write(trap[0])
        run(sys.executable, os.path.join(HERE, "build.py"), source, data, "--port", port, "--make-self", tool("make_self"), env=env)

        print("signs the list of games", flush=True)
        menu = os.path.join(folder, "launcher.elf")
        run(tool("powerpc64-ps3-elf-strip"), os.path.join(build, "launcher"), "-o", menu, env=env)
        run(tool("sprxlinker"), menu, env=env)
        run(tool("make_self"), menu, os.path.join(data, "MENU.SELF"), env=env)
        run(tool("make_self_npdrm"), menu, os.path.join(data, "EBOOT.BIN"), CONTENT, env=env)
        for name, text in SETTINGS.items():
            with open(os.path.join(data, name), "w", newline="") as f:
                f.write(text)
        shutil.copyfile(icon, os.path.join(app, "ICON0.PNG"))
        with open(os.path.join(app, "PARAM.SFO"), "wb") as f:
            f.write(param_sfo(title, version))

        wanted = ["ICON0.PNG", "PARAM.SFO"] + ["USRDIR/" + n for n in ["EBOOT.BIN", "MENU.SELF", "PORT.SELF", *SETTINGS]]
        for name in wanted:
            if not os.path.isfile(os.path.join(app, name)) or not os.path.getsize(os.path.join(app, name)):
                sys.exit(name + " was not made")
        print("packs", flush=True)
        os.makedirs(os.path.dirname(package), exist_ok=True)
        new = os.path.join(folder, "new.pkg")
        run(tool("pkg"), "--contentid=" + CONTENT, app, new, env=env)
        listed = run(tool("pkg"), "--list", new, env=env)
        missing = [n for n in wanted if os.path.basename(n) not in listed]
        if missing:
            sys.exit("The package has no %s:\n%s" % (", ".join(missing), listed))
        shutil.copyfile(new, package)
    print("done: %s, %.1f MB, version %s" % (package, os.path.getsize(package) / 1e6, version))
    print("It contains Sony's emulator: for your own console only.")


if __name__ == "__main__":
    main()
