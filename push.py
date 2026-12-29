import hashlib
import os
import shutil
import subprocess
import sys
from datetime import datetime, timezone

PKG_NAME = "dogefs"
NAME     = "NoTheIdiot"
EMAIL    = "gohjunhee82666@outlook.com"
ARCH     = "amd64"

def run(cmd):
    print(f">>> {cmd}")
    subprocess.run(cmd, shell=True, check=True)

def learn():
    run("gpg --full-generate-key")
    os.makedirs("apt-repo", exist_ok=True)
    run(f'gpg --armor --export "{EMAIL}" > apt-repo/public.gpg')
    print("\nSaved apt-repo/public.gpg. Now enable GitHub Pages on the 'gh-pages' branch in your repo settings.")

def write_release(repo_dir):
    dists = os.path.join(repo_dir, "dists", "stable")
    main_bin = os.path.join(dists, "main", f"binary-{ARCH}")
    pool = os.path.join(repo_dir, "pool", "main")
    os.makedirs(main_bin, exist_ok=True)
    os.makedirs(pool, exist_ok=True)

    run(f"cd {repo_dir} && dpkg-scanpackages --multiversion pool/ > dists/stable/main/binary-{ARCH}/Packages")
    run(f"gzip -9 -k -f {main_bin}/Packages")

    now = datetime.now(timezone.utc).strftime("%a, %d %b %Y %H:%M:%S +0000")
    rel_files = [
        f"main/binary-{ARCH}/Packages",
        f"main/binary-{ARCH}/Packages.gz",
    ]

    lines = [
        "Origin: DogeFS",
        "Label: DogeFS",
        "Suite: stable",
        "Codename: stable",
        f"Architectures: {ARCH}",
        "Components: main",
        f"Date: {now}",
    ]

    for algo, hfunc in [("MD5Sum", hashlib.md5), ("SHA256", hashlib.sha256)]:
        lines.append(f"{algo}:")
        for rel in rel_files:
            full = os.path.join(dists, rel)
            data = open(full, "rb").read()
            lines.append(f" {hfunc(data).hexdigest()} {len(data)} {rel}")

    release_path = os.path.join(dists, "Release")
    with open(release_path, "w") as f:
        f.write("\n".join(lines) + "\n")

    run(f'gpg --default-key "{EMAIL}" -abs -o {dists}/Release.gpg {release_path}')
    run(f'gpg --default-key "{EMAIL}" --clearsign -o {dists}/InRelease {release_path}')

def main():
    if len(sys.argv) > 1 and sys.argv[1] == "learn":
        learn()
        return

    ver = sys.argv[1] if len(sys.argv) > 1 else "1.0"
    repo_dir = "apt-repo"
    stage = f"/tmp/{PKG_NAME}_{ver}_{ARCH}"

    if not os.path.exists(os.path.join(repo_dir, "public.gpg")):
        os.makedirs(repo_dir, exist_ok=True)
        run(f'gpg --armor --export "{EMAIL}" > {repo_dir}/public.gpg')

    shutil.rmtree(stage, ignore_errors=True)
    os.makedirs(f"{stage}/DEBIAN", exist_ok=True)
    os.makedirs(f"{stage}/usr/bin", exist_ok=True)

    run(f"clang -O2 main.c -o {stage}/usr/bin/{PKG_NAME}")

    with open(f"{stage}/DEBIAN/control", "w") as f:
        f.write(
            f"Package: {PKG_NAME}\n"
            f"Version: {ver}\n"
            "Section: utils\n"
            "Priority: optional\n"
            f"Architecture: {ARCH}\n"
            f"Maintainer: {NAME} <{EMAIL}>\n"
            "Description: DogeFS command-line utility\n"
        )

    deb_out = os.path.join(repo_dir, "pool", "main", f"{PKG_NAME}_{ver}_{ARCH}.deb")
    os.makedirs(os.path.dirname(deb_out), exist_ok=True)
    run(f"dpkg-deb --build {stage} {deb_out}")
    shutil.rmtree(stage, ignore_errors=True)

    write_release(repo_dir)

    remote = subprocess.check_output("git remote get-url origin", shell=True, text=True).strip()
    run(f"cd {repo_dir} && git init -b gh-pages && git add . && git commit -m 'Release {ver}' && git push -f {remote} gh-pages")
    print(f"\nDone! Pushed {PKG_NAME} {ver} to gh-pages.")

if __name__ == "__main__":
    main()
