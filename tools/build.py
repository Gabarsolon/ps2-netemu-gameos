"""Make PORT.SELF from your own decrypted ps2_netemu.

Usage: python build.py <ps2_netemu.elf> [output folder] [--port port.elf] [--make-self make_self.exe]

Runs all patch steps, joins the result with the port and signs it. The port comes compiled with a release (port.elf and
port.trap next to the folder of this script). Without make_self the result stays unsigned (PORT.ELF).
"""
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
WANTED = "63f12b7e00959c758f8aedfd23d1b8bc78e8ae7d922048e4765aaaef1dbbc6d3"
STEPS = ("rebase", "ps2window", "tables", "vu0mem", "ram", "spuaddr", "spudma")


def option(args, name, default):
    if name not in args:
        return default
    i = args.index(name)
    value = args[i + 1]
    del args[i:i + 2]
    return value


def run(script, *args):
    print("  " + script, flush=True)
    r = subprocess.run([sys.executable, os.path.join(HERE, script + ".py"), *args], capture_output=True, text=True)
    if r.returncode:
        sys.exit("%s failed:\n%s%s" % (script, r.stdout[-2000:], r.stderr[-2000:]))


def main():
    args = sys.argv[1:]
    port = option(args, "--port", os.path.join(HERE, "..", "port.elf"))
    signer = option(args, "--make-self", shutil.which("make_self"))
    if not 1 <= len(args) <= 2:
        sys.exit(__doc__)
    if signer and os.path.isfile(signer):
        signer = os.path.abspath(signer)        # so that a plain "make_self" in this folder also works on Linux
    source, out = args[0], args[1] if len(args) > 1 else "."
    data = open(source, "rb").read()
    if data[:4] == b"SCE\0":
        sys.exit("This file is still encrypted. Decrypt it to an ELF first, for example with scetool.")
    if hashlib.sha256(data).hexdigest() != WANTED:
        sys.exit("This is not the ps2_netemu of firmware 4.93 that the patches are made for.")
    trap = open(os.path.splitext(port)[0] + ".trap").read().strip()
    os.makedirs(out, exist_ok=True)
    with tempfile.TemporaryDirectory() as folder:
        now = os.path.abspath(source)
        for step in STEPS:
            new = os.path.join(folder, step + ".elf")
            run(step, now, new)
            now = new
        calls, whole = os.path.join(folder, "calls.elf"), os.path.join(folder, "whole.elf")
        run("kcalls", now, calls, trap)
        run("merge", calls, os.path.abspath(port), whole)
        if signer:
            to = os.path.join(out, "PORT.SELF")
            r = subprocess.run([signer, whole, to], capture_output=True, text=True)
            if r.returncode or not os.path.exists(to):
                sys.exit("make_self failed:\n" + r.stdout + r.stderr)
        else:
            to = os.path.join(out, "PORT.ELF")
            shutil.copyfile(whole, to)
            print("make_self was not found, so this file is not signed.")
    print("done: " + to)


if __name__ == "__main__":
    main()
