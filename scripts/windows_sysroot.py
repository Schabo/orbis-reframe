#!/usr/bin/env python3
"""The Windows build's libraries: MSYS2's UCRT64 packages, unpacked into a
sysroot for the MinGW-w64 cross compiler (cmake/mingw-w64-ucrt64.cmake).

    scripts/windows_sysroot.py               fetch the pinned set, unpack it
    scripts/windows_sysroot.py --print-dir   print the sysroot's folder
    scripts/windows_sysroot.py --update      re-resolve the pinned set
    scripts/windows_sysroot.py --update-keyring   renew MSYS2's signing keys
    scripts/windows_sysroot.py --source NAME VERSION
                                             fetch a locked package's source
    scripts/windows_sysroot.py --built-into NAME VERSION
                                             the locked packages built with it

packaging/windows/msys2-packages.txt names what the build needs, and as
name=version any older package file needed beside the current one (when a
package hasn't been rebuilt yet against a library's new version, whose DLL
names carry the version); packaging/windows/msys2-packages.lock pins every
package file that brings,
dependencies included, with its SHA-256. A fetch takes exactly the locked
files, checks each against its checksum, and unpacks them into
third_party/windows/sysroot/ (gitignored); the downloads stay in
third_party/windows/msys2/, so a package MSYS2 has since dropped from its
mirror is still there for a rebuild. --update reads the repository's
database for the current versions and rewrites the lock: review the diff
like any dependency update.

The checksums --update writes come from MSYS2's signed database: the
database (and an older package file it doesn't list) is checked with gpgv
against packaging/windows/msys2-keyring.asc first. That keyring holds
MSYS2's master keys (msys2-keyring's msys2-trusted, checked against
https://www.msys2.org/dev/keyring/) and the keys they certify, without the
revoked ones: the keys pacman accepts, as gpgv doesn't follow
certifications. --update-keyring makes it anew from the newest
msys2-keyring package, whose signature the pinned keyring checks first.

--source fetches the MSYS2 source package (PKGBUILD, patches and the
upstream tarballs) a locked package was built from, checks its signature
against the same keyring, keeps it in third_party/windows/msys2-sources/
and prints its path: the copyleft ones go on the release
(scripts/package_windows.sh). NAME may also be a header-only library a
locked package was built with (Eigen, built into ONNX Runtime and OpenCV),
which its .BUILDINFO names with the exact version; --built-into lists those
packages.

MSYS2's compiler, C runtime and winpthreads aren't taken: Debian's
g++-mingw-w64-ucrt64 brings its own, of the same GCC version (checked by
--update against the lock's gcc-libs).
"""
import hashlib, io, os, re, shutil, subprocess, sys, tarfile, tempfile, urllib.request

REPO = "https://repo.msys2.org/mingw/ucrt64/"
PFX = "mingw-w64-ucrt-x86_64-"
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WANTED = os.path.join(ROOT, "packaging/windows/msys2-packages.txt")
LOCK = os.path.join(ROOT, "packaging/windows/msys2-packages.lock")
CACHE = os.path.join(ROOT, "third_party/windows/msys2")
SOURCES = os.path.join(ROOT, "third_party/windows/msys2-sources")
SOURCE_REPO = "https://repo.msys2.org/mingw/sources/"
SYSROOT = os.path.join(ROOT, "third_party/windows/sysroot")
STAMP = os.path.join(SYSROOT, "msys2-packages.lock")
KEYRING = os.path.join(ROOT, "packaging/windows/msys2-keyring.asc")
MSYS_REPO = "https://repo.msys2.org/msys/x86_64/"
# Supplied by the cross toolchain, or only needed to build in MSYS2 itself.
SKIP = {PFX + n for n in ("gcc", "gcc-libs", "libgcc", "libstdc++", "libgfortran",
                           "libgomp", "libatomic", "libwinpthread", "winpthreads",
                           "crt", "headers", "binutils", "libgccjit",
                           "windows-default-manifest", "pkgconf", "python",
                           "tcl", "tk", "llvm", "clang", "cmake", "ninja")}


def get(url):
    with urllib.request.urlopen(url, timeout=300) as r:
        return r.read()


def verify(data, sig, what):
    """Exits unless `sig` is a good signature of `data` (bytes) by a key of
    the pinned keyring."""
    with tempfile.TemporaryDirectory() as tmp:
        keyring = os.path.join(tmp, "keyring.gpg")
        subprocess.run(["gpg", "--batch", "--dearmor", "-o", keyring, KEYRING], check=True)
        for name, content in (("file", data), ("file.sig", sig)):
            with open(os.path.join(tmp, name), "wb") as f:
                f.write(content)
        r = subprocess.run(["gpgv", "--keyring", keyring, os.path.join(tmp, "file.sig"),
                            os.path.join(tmp, "file")], capture_output=True, text=True)
        if r.returncode != 0:
            sys.exit(f"{what}: MSYS2's signature doesn't check out with "
                     f"{os.path.relpath(KEYRING, ROOT)}:\n{r.stderr}")


def update_keyring():
    listing = get(MSYS_REPO).decode()
    files = sorted(set(re.findall(r'msys2-keyring-[^"<>]*?-any\.pkg\.tar\.zst(?=")', listing)),
                   key=lambda f: [int(x) if x.isdigit() else x for x in re.split(r"(\d+)", f)])
    if not files:
        sys.exit("no msys2-keyring package in the MSYS2 repository")
    fn = files[-1]
    pkg = get(MSYS_REPO + fn)
    verify(pkg, get(MSYS_REPO + fn + ".sig"), fn)
    with tempfile.TemporaryDirectory() as tmp:
        subprocess.run(["tar", "--zstd", "-xf", "-", "-C", tmp], input=pkg, check=True)
        rings = os.path.join(tmp, "usr/share/pacman/keyrings")
        masters = [l.split(":")[0] for l in open(os.path.join(rings, "msys2-trusted")) if l.strip()]
        revoked = {l.strip() for l in open(os.path.join(rings, "msys2-revoked")) if l.strip()}
        home = os.path.join(tmp, "gnupg")
        os.mkdir(home, 0o700)
        gpg = ["gpg", "--batch", "--quiet", "--homedir", home]
        subprocess.run(gpg + ["--import", os.path.join(rings, "msys2.gpg")], check=True,
                       capture_output=True)
        keys = subprocess.run(gpg + ["--list-keys", "--with-colons"], check=True,
                              capture_output=True, text=True).stdout.splitlines()
        primaries = [keys[i + 1].split(":")[9] for i, l in enumerate(keys) if l.startswith("pub:")]
        master_ids = {m[-16:] for m in masters}
        keep = []
        for fpr in primaries:
            if fpr in revoked:
                continue
            sigs = subprocess.run(gpg + ["--check-sigs", "--with-colons", fpr],
                                  capture_output=True, text=True).stdout.splitlines()
            certified = {l.split(":")[4] for l in sigs if l.startswith("sig:!:")} - {fpr[-16:]}
            if fpr in masters or certified & master_ids:
                keep.append(fpr)
        armored = subprocess.run(gpg + ["--armor", "--export-options", "export-minimal",
                                        "--export"] + keep, check=True, capture_output=True).stdout
    with open(KEYRING, "wb") as f:
        f.write(armored)
    print(f"{len(keep)} keys from {fn} in {os.path.relpath(KEYRING, ROOT)}: " + " ".join(keep))
    print("Check msys2-trusted's fingerprints against https://www.msys2.org/dev/keyring/ "
          "and review the diff.")


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def read_lock():
    rows = []
    for line in open(LOCK):
        line = line.strip()
        if line and not line.startswith("#"):
            name, version, fn, digest = line.split()
            rows.append((name, version, fn, digest))
    return rows


def update():
    db = get(REPO + "ucrt64.db")
    verify(db, get(REPO + "ucrt64.db.sig"), "ucrt64.db")
    pkgs, provides = {}, {}
    with tarfile.open(fileobj=io.BytesIO(subprocess.run(
            ["zstd", "-dc"], input=db, capture_output=True, check=True).stdout)) as t:
        for m in t:
            if not m.name.endswith("/desc"):
                continue
            fields, key = {}, None
            for line in t.extractfile(m).read().decode().splitlines():
                if line.startswith("%") and line.endswith("%"):
                    key = line.strip("%")
                    fields[key] = []
                elif line and key:
                    fields[key].append(line)
            name = fields["NAME"][0]
            pkgs[name] = fields
            for p in fields.get("PROVIDES", []):
                provides.setdefault(re.split(r"[<>=]", p)[0], name)
    lines = [w.split("#", 1)[0].strip() for w in open(WANTED)]
    todo = [PFX + w for w in lines if w and "=" not in w]
    extras = [w.split("=", 1) for w in lines if "=" in w]
    seen = set()
    while todo:
        n = re.split(r"[<>=]", todo.pop())[0]
        n = n if n in pkgs else provides.get(n, n)
        if n in seen or n in SKIP:
            continue
        if n not in pkgs:
            sys.exit(f"{n}: not in the MSYS2 repository")
        seen.add(n)
        todo += pkgs[n].get("DEPENDS", [])
    gcc = pkgs[PFX + "gcc-libs"]["VERSION"][0] if PFX + "gcc-libs" in pkgs else "?"
    # An older file isn't in the database: its checksum is taken from the
    # download itself, once its own signature checks out.
    rows = []
    for name, version in extras:
        fn = f"{PFX}{name}-{version}-any.pkg.tar.zst"
        path = os.path.join(CACHE, fn)
        if not os.path.exists(path):
            os.makedirs(CACHE, exist_ok=True)
            print(f"Downloading {fn}", flush=True)
            with open(path, "wb") as f:
                f.write(get(REPO + fn))
        with open(path, "rb") as f:
            verify(f.read(), get(REPO + fn + ".sig"), fn)
        rows.append((name, version, fn, sha256(path)))
    # Unpacked in this order: an extra older version first, so where both
    # have a file (headers) the current one's is what stays.
    for n in sorted(seen):
        p = pkgs[n]
        rows.append((n[len(PFX):], p["VERSION"][0], p["FILENAME"][0], p["SHA256SUM"][0]))
    with open(LOCK, "w") as f:
        f.write("# Generated by scripts/windows_sysroot.py --update from "
                "packaging/windows/msys2-packages.txt.\n"
                f"# MSYS2's GCC at the time: {gcc} (the cross compiler should match "
                "its major version).\n"
                "# name version file sha256\n")
        for row in rows:
            f.write(" ".join(row) + "\n")
    print(f"{len(rows)} packages locked in {os.path.relpath(LOCK, ROOT)} (MSYS2 GCC {gcc})")


def fetch():
    rows = read_lock()
    lock_text = open(LOCK).read()
    if os.path.exists(STAMP) and open(STAMP).read() == lock_text:
        print(f"Windows sysroot up to date in {SYSROOT}")
        return
    os.makedirs(CACHE, exist_ok=True)
    for name, version, fn, digest in rows:
        path = os.path.join(CACHE, fn)
        if not os.path.exists(path):
            print(f"Downloading {fn}", flush=True)
            data = get(REPO + fn)
            with open(path + ".part", "wb") as f:
                f.write(data)
            os.replace(path + ".part", path)
        if sha256(path) != digest:
            sys.exit(f"{fn}: SHA-256 doesn't match the lock")
    shutil.rmtree(SYSROOT, ignore_errors=True)
    os.makedirs(SYSROOT)
    for name, version, fn, digest in rows:
        subprocess.run(["tar", "--zstd", "-xf", os.path.join(CACHE, fn), "-C", SYSROOT,
                        "--exclude=.BUILDINFO", "--exclude=.MTREE", "--exclude=.PKGINFO",
                        "--exclude=.INSTALL"], check=True)
    with open(STAMP, "w") as f:
        f.write(lock_text)
    print(f"Windows sysroot ready in {SYSROOT} ({len(rows)} packages)")


def built_into(name, version):
    """The locked packages whose .BUILDINFO names `name` `version` as installed
    when they were built: a header-only library they have built in."""
    want = f"installed = {PFX}{name}-{version}-any"
    hosts = []
    for r in read_lock():
        pkg = os.path.join(CACHE, r[2])
        if not os.path.exists(pkg):
            continue
        info = subprocess.run(["tar", "--zstd", "-xOf", pkg, ".BUILDINFO"],
                              capture_output=True, text=True).stdout
        if want in info.splitlines():
            hosts.append(r[0])
    return hosts


def source(name, version):
    rows = [r for r in read_lock() if r[0] == name and r[1] == version]
    if rows:
        pkg = os.path.join(CACHE, rows[0][2])
        if not os.path.exists(pkg):
            sys.exit(f"{rows[0][2]} isn't fetched: run scripts/windows_sysroot.py first")
        # The package's base name (gettext-runtime is built from gettext's).
        info = subprocess.run(["tar", "--zstd", "-xOf", pkg, ".PKGINFO"], check=True,
                              capture_output=True, text=True).stdout
        base = re.search(r"^pkgbase = (.*)$", info, re.M).group(1)
    elif built_into(name, version):
        # A header-only library a locked package was built with: its base
        # name is its own.
        base = "mingw-w64-" + name
    else:
        sys.exit(f"{name} {version} isn't in {os.path.relpath(LOCK, ROOT)}, "
                 "nor built into a package there")
    fn = f"{base}-{version}.src.tar.zst"
    path = os.path.join(SOURCES, fn)
    if not os.path.exists(path):
        os.makedirs(SOURCES, exist_ok=True)
        print(f"Downloading {fn}", file=sys.stderr, flush=True)
        data = get(SOURCE_REPO + fn)
        verify(data, get(SOURCE_REPO + fn + ".sig"), fn)
        with open(path + ".part", "wb") as f:
            f.write(data)
        os.replace(path + ".part", path)
    print(path)


def main():
    arg = sys.argv[1] if len(sys.argv) > 1 else ""
    if arg == "--print-dir":
        print(SYSROOT)
    elif arg == "--update":
        update()
    elif arg == "--update-keyring":
        update_keyring()
    elif arg == "--source" and len(sys.argv) == 4:
        source(sys.argv[2], sys.argv[3])
    elif arg == "--built-into" and len(sys.argv) == 4:
        print("\n".join(built_into(sys.argv[2], sys.argv[3])))
    elif arg == "":
        fetch()
    else:
        print(__doc__)
        sys.exit(0 if arg in ("-h", "--help") else 1)


main()
