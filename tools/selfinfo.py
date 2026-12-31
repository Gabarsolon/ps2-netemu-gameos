"""Show the program type of PS3 SELF files (no decryption needed). Usage: python selfinfo.py <self>..."""
import struct
import sys

TYPES = {1: "LV0", 2: "LV1", 3: "LV2: runs as its own guest instead of GameOS",
         4: "APP: runs as a process under GameOS", 5: "isolated SPU", 6: "loader", 8: "NPDRM APP"}

for path in sys.argv[1:]:
    blob = open(path, "rb").read(0x1000)
    info = struct.unpack(">Q", blob[0x28:0x30])[0]
    auth, vendor, kind = struct.unpack(">QII", blob[info:info + 16])
    print("%s\n  auth %016x vendor %08x type %d (%s)" % (path, auth, vendor, kind, TYPES.get(kind, "?")))
