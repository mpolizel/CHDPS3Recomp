"""Build the online server the launcher's Online > Host a game runs.

psnr (github.com/sp00nznet/psnr, MIT) stands in for PSN's matchmaking. The
release ships it built, as online/psnr.exe beside its licence; this script
makes build-psnr/psnr.exe, which tools/make_release.py picks up.

  python tools/build_psnr.py [--src DIR] [--go PATH]

--src  a psnr checkout (default cache/psnr-src, cloned at PSNR_COMMIT if missing)
--go   the Go compiler (default: go on PATH, else cache/toolchain/go/bin/go.exe)

patches/psnr/*.patch are applied to the checkout first (skipped when they
already are): room member data, which Castlevania HoD's "Ready" travels in,
and -public-ip, so remote players reach a host who plays on the server's PC.
"""
import argparse, glob, os, shutil, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PSNR_REPO = "https://github.com/sp00nznet/psnr"
PSNR_COMMIT = "78f4a72e67b73174dac7bc602451895598e1fa9f"


def run(args, cwd, check=True):
    return subprocess.run(args, cwd=cwd, check=check, capture_output=True, text=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", default=os.path.join(ROOT, "cache", "psnr-src"))
    ap.add_argument("--go", default=shutil.which("go") or os.path.join(ROOT, "cache", "toolchain", "go", "bin", "go.exe"))
    a = ap.parse_args()
    if not os.path.isfile(a.go):
        sys.exit(f"Go not found ({a.go}): install Go 1.22+ or pass --go")

    if not os.path.isdir(a.src):
        print(f"cloning {PSNR_REPO} into {a.src}")
        subprocess.run(["git", "clone", "--quiet", PSNR_REPO, a.src], check=True)
        subprocess.run(["git", "-C", a.src, "checkout", "--quiet", PSNR_COMMIT], check=True)
    head = run(["git", "rev-parse", "HEAD"], a.src).stdout.strip()
    if head != PSNR_COMMIT:
        print(f"warning: {a.src} is at {head[:10]}, the patches are made for {PSNR_COMMIT[:10]}")

    for p in sorted(glob.glob(os.path.join(ROOT, "patches", "psnr", "*.patch"))):
        if run(["git", "apply", "--reverse", "--check", p], a.src, check=False).returncode == 0:
            print(f"already applied: {os.path.basename(p)}")
            continue
        r = run(["git", "apply", p], a.src, check=False)
        if r.returncode:
            sys.exit(f"{os.path.basename(p)} does not apply:\n{r.stderr}")
        print(f"applied: {os.path.basename(p)}")

    out = os.path.join(ROOT, "build-psnr", "psnr.exe")
    os.makedirs(os.path.dirname(out), exist_ok=True)
    env = dict(os.environ, CGO_ENABLED="0", GOOS="windows", GOARCH="amd64")
    subprocess.run([a.go, "build", "-trimpath", "-ldflags", "-s -w -X main.version=0.1.0-chd",
                    "-o", out, "./server"], cwd=a.src, env=env, check=True)
    print(f"{out}  {os.path.getsize(out) / 1048576:.1f} MB")


if __name__ == "__main__":
    main()
