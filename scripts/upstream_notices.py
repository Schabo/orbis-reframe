#!/usr/bin/env python3
"""The upstream licence and notice files the AppImage and the Windows zip ship
beside each bundled component's packaged licence texts.

    scripts/upstream_notices.py --update KIND [PACKAGE...]
                                    fetch the sources, copy the files
    scripts/upstream_notices.py --check KIND
                                    the kept files match the review (offline)

KIND is appimage or windows: the licence review packaging/KIND/licenses.tsv
names, in its `notices` column, the files of each component's own source to
ship. The policy (that file's header): each bundled component's licence and
notice files as its upstream publishes them, including the files it says
must go with it; per-file headers inside the sources aren't mined.

--update fetches the source each row names, at the row's version, and
copies the listed files into packaging/KIND/notices/PACKAGE/, under their
path in the source (an inner archive's top folder left out), recording in
packaging/KIND/notices/SOURCES.tsv where each came from and its SHA-256.
The AppImage's rows are Debian 13 source packages: the .dsc from
deb.debian.org (the security archive, then snapshot.debian.org, for
versions the mirror no longer has), every file checked against the .dsc's
checksums, unpacked with dpkg-source. The Windows rows are MSYS2 packages:
their source package through scripts/windows_sysroot.py --source, which
checks its signature. Review the diff like any licence change.

A `notices` entry is a path in the unpacked source, `ARCHIVE!PATH` for a
file inside an archive in it (MSYS2's source packages hold the upstream
tarball; Debian's gcc holds GCC's), with shell wildcards in either part;
`-` for none.

--check (the package builds run it) needs no network: every row with
notices has its folder, made from the row's version, with exactly the files
SOURCES.tsv lists, unchanged.
"""
import fnmatch, glob, hashlib, json, os, re, shutil, subprocess, sys, tarfile, tempfile
import urllib.error, urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEBIAN_MIRRORS = ("https://deb.debian.org/debian/pool/main/",
                  "https://security.debian.org/debian-security/pool/updates/main/")
SNAPSHOT = "https://snapshot.debian.org"


def review(kind):
    """(package, version, notices) for every row with notices."""
    path = os.path.join(ROOT, "packaging", kind, "licenses.tsv")
    rows, cols = [], None
    for line in open(path, encoding="utf-8"):
        line = line.rstrip("\n")
        if not line or line.startswith("#"):
            continue
        f = line.split("\t")
        if f[0] == "package":
            cols = f
            continue
        if cols is None or "notices" not in cols:
            sys.exit(f"{path}: no header line with a notices column")
        notices = f[cols.index("notices")].split()
        if notices != ["-"]:
            rows.append((f[0], f[1], notices))
    return rows


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def get(url):
    req = urllib.request.Request(url, headers={"User-Agent": "orbis-reframe-notices"})
    with urllib.request.urlopen(req, timeout=120) as r:
        return r.read()


def debian_source(pkg, version, work):
    """Unpack Debian's source package `pkg` `version` into work/src."""
    v = version.split(":", 1)[-1]
    prefix = pkg[:4] if pkg.startswith("lib") else pkg[0]
    dsc_name = f"{pkg}_{v}.dsc"
    bases = [m + f"{prefix}/{pkg}/" for m in DEBIAN_MIRRORS]
    dsc = None
    for base in bases:
        try:
            dsc = get(base + dsc_name)
            break
        except urllib.error.HTTPError:
            continue
    if dsc is None:
        # snapshot.debian.org: the file's hash, then the file.
        info = json.loads(get(f"{SNAPSHOT}/mr/package/{pkg}/{version.replace(':', '%3A')}"
                              "/srcfiles?fileinfo=1"))
        names = {fi["name"]: h for h, fis in info["fileinfo"].items() for fi in fis}

        def fetch(name):
            return get(f"{SNAPSHOT}/file/{names[name]}")
        dsc = fetch(dsc_name)
    else:
        def fetch(name):
            for base in bases:
                try:
                    return get(base + name)
                except urllib.error.HTTPError:
                    continue
            raise SystemExit(f"{pkg} {version}: can't fetch {name}")
    with open(os.path.join(work, dsc_name), "wb") as f:
        f.write(dsc)
    text = dsc.decode("utf-8", "replace")
    block = re.search(r"^Checksums-Sha256:\n((?: .*\n)+)", text, re.M)
    if not block:
        sys.exit(f"{dsc_name}: no Checksums-Sha256")
    for line in block.group(1).splitlines():
        digest, _, name = line.split()
        data = fetch(name)
        if hashlib.sha256(data).hexdigest() != digest:
            sys.exit(f"{name}: not the file {dsc_name} names")
        with open(os.path.join(work, name), "wb") as f:
            f.write(data)
    subprocess.run(["dpkg-source", "--no-check", "-x", dsc_name, "src"], cwd=work, check=True,
                   stdout=subprocess.DEVNULL)
    return os.path.join(work, "src"), f"debian {pkg} {version}", hashlib.sha256(dsc).hexdigest()


def msys2_source(pkg, version, work):
    """Unpack MSYS2's source package of `pkg` `version` into work/src."""
    path = subprocess.run([os.path.join(ROOT, "scripts/windows_sysroot.py"), "--source", pkg, version],
                          check=True, capture_output=True, text=True).stdout.strip()
    src = os.path.join(work, "src")
    os.makedirs(src)
    subprocess.run(["tar", "--zstd", "-xf", path, "-C", src], check=True)
    # One folder per source package (mingw-w64-<base>/).
    tops = os.listdir(src)
    root = os.path.join(src, tops[0]) if len(tops) == 1 else src
    return root, f"msys2 {os.path.basename(path)}", sha256(path)


def members(archive):
    """name -> bytes of an archive's regular files, without its top folder."""
    out = {}
    with tarfile.open(archive) as t:
        for m in t:
            if m.isfile():
                name = m.name.split("/", 1)[1] if "/" in m.name else m.name
                out[name] = t.extractfile(m).read()
    return out


def collect(root, notices, what):
    """path in the source -> bytes, for every notices entry."""
    files = {}
    for entry in notices:
        if "!" in entry:
            arch_pat, inner = entry.split("!", 1)
            archives = sorted(glob.glob(os.path.join(root, arch_pat)))
            if len(archives) != 1:
                sys.exit(f"{what}: '{arch_pat}' matches {len(archives)} archives")
            inner_files = members(archives[0])
            hits = sorted(n for n in inner_files if fnmatch.fnmatchcase(n, inner))
            for n in hits:
                if n in files:
                    sys.exit(f"{what}: two notices would be kept as {n}")
                files[n] = inner_files[n]
        else:
            hits = sorted(os.path.relpath(p, root) for p in glob.glob(os.path.join(root, entry))
                          if os.path.isfile(p))
            for n in hits:
                if n in files:
                    sys.exit(f"{what}: two notices would be kept as {n}")
                with open(os.path.join(root, n), "rb") as f:
                    files[n] = f.read()
        if not hits:
            sys.exit(f"{what}: '{entry}' matches no file")
    return files


def sources_tsv(kind):
    return os.path.join(ROOT, "packaging", kind, "notices", "SOURCES.tsv")


def read_sources(kind):
    """package -> (version, origin, source sha256, {file: sha256})"""
    out = {}
    path = sources_tsv(kind)
    if not os.path.exists(path):
        return out
    for line in open(path, encoding="utf-8"):
        if line.startswith("#") or not line.strip():
            continue
        pkg, ver, origin, src_sha, name, file_sha = line.rstrip("\n").split("\t")
        e = out.setdefault(pkg, (ver, origin, src_sha, {}))
        e[3][name] = file_sha
    return out


def write_sources(kind, entries):
    with open(sources_tsv(kind), "w", encoding="utf-8") as f:
        f.write("# Written by scripts/upstream_notices.py --update: where each kept notice\n"
                "# file comes from. package, version, source, the source's SHA-256 (.dsc\n"
                "# or MSYS2 source package), file, the file's SHA-256.\n")
        for pkg in sorted(entries):
            ver, origin, src_sha, files = entries[pkg]
            for name in sorted(files):
                f.write(f"{pkg}\t{ver}\t{origin}\t{src_sha}\t{name}\t{files[name]}\n")


def update(kind, only):
    rows = review(kind)
    entries = read_sources(kind)
    names = {r[0] for r in rows}
    for pkg in list(entries):
        if pkg not in names:
            del entries[pkg]
            shutil.rmtree(os.path.join(ROOT, "packaging", kind, "notices", pkg), ignore_errors=True)
    for pkg, ver, notices in rows:
        if only and pkg not in only:
            continue
        print(f"== {pkg} {ver}", flush=True)
        with tempfile.TemporaryDirectory(dir=os.path.join(ROOT, "tmp") if os.path.isdir(
                os.path.join(ROOT, "tmp")) else None) as work:
            if kind == "appimage":
                root, origin, src_sha = debian_source(pkg, ver, work)
            else:
                root, origin, src_sha = msys2_source(pkg, ver, work)
            files = collect(root, notices, f"{pkg} {ver}")
            dest = os.path.join(ROOT, "packaging", kind, "notices", pkg)
            shutil.rmtree(dest, ignore_errors=True)
            shas = {}
            for name, data in files.items():
                p = os.path.join(dest, name)
                os.makedirs(os.path.dirname(p), exist_ok=True)
                with open(p, "wb") as f:
                    f.write(data)
                shas[name] = hashlib.sha256(data).hexdigest()
                print(f"   {name}")
            entries[pkg] = (ver, origin, src_sha, shas)
    write_sources(kind, entries)


def check(kind):
    rows = review(kind)
    entries = read_sources(kind)
    base = os.path.join(ROOT, "packaging", kind, "notices")
    fail = []
    for pkg, ver, _ in rows:
        e = entries.get(pkg)
        if e is None:
            fail.append(f"{pkg}: no kept notices (scripts/upstream_notices.py --update {kind} {pkg})")
            continue
        if e[0] != ver:
            fail.append(f"{pkg}: notices are from {e[0]}, the review is of {ver} "
                        f"(scripts/upstream_notices.py --update {kind} {pkg})")
        kept = {os.path.relpath(p, os.path.join(base, pkg))
                for p in glob.glob(os.path.join(base, pkg, "**"), recursive=True) if os.path.isfile(p)}
        if kept != set(e[3]):
            fail.append(f"{pkg}: notices/{pkg}/ doesn't hold the files SOURCES.tsv lists")
        for name, digest in e[3].items():
            p = os.path.join(base, pkg, name)
            if os.path.isfile(p) and sha256(p) != digest:
                fail.append(f"{pkg}: {name} was changed")
    for pkg in entries:
        if pkg not in {r[0] for r in rows}:
            fail.append(f"{pkg}: kept notices for a package the review has none for")
    for f in fail:
        print(f"FAIL: {f}", file=sys.stderr)
    return not fail


def main():
    args = sys.argv[1:]
    if len(args) >= 2 and args[0] == "--update" and args[1] in ("appimage", "windows"):
        update(args[1], set(args[2:]))
    elif len(args) == 2 and args[0] == "--check" and args[1] in ("appimage", "windows"):
        sys.exit(0 if check(args[1]) else 1)
    else:
        print(__doc__)
        sys.exit(0 if args[:1] in (["-h"], ["--help"]) else 1)


main()
