#!/usr/bin/env python3
"""Finish a GitHub release whose "Build and Release" run got no GitHub runner for some jobs,
using the local CI's (Forgejo vrecord-ci) build of the same source.

Why: GitHub's hosted macOS runners can run out of capacity. The job then ends with
"The job was not acquired by Runner of type hosted even after multiple attempts", no step
runs, and "Create the release" is skipped, so a published release has no files. The local
CI has already built and tested the same source on its own runners.

For one release tag it:
 1. takes the newest "Build and Release" run for the tag's commit and checks it: it must be
    finished, and no job may have failed in a step. A job that never got a runner is the only
    kind of failure this script stands in for; a build or test failure stops it.
 2. downloads the run's artifacts that hold release files;
 3. takes each release file the run did not produce from the newest successful local CI run
    whose commit is an ancestor of the tag and differs from it only under Release/release-notes/
    (the same build inputs: the notes commit after a validated version commit);
 4. collects the files as build-and-release.yml's "Collect the release files" step does,
    writes SHA256SUMS.txt, pushes the screenshots to the release-assets branch (<tag>/), renders
    Release/release-notes/<tag>.md as at the tag (Release/ci/render-release-notes.sh) with one
    line naming the files the local CI built, uploads it all into the release, hands "Latest" to
    the newest Qt6 release, and checks GitHub's sha256 of every uploaded file.

  release-fallback.py v1.3.0 --dry-run      steps 1-4 without changing anything on GitHub
  release-fallback.py v1.3.0                finish the release
  release-fallback.py v1.3.0 --notes-ref main   ... with the notes as corrected on main after tagging
  release-fallback.py --watch               every published release of the last 14 days that
                                            is missing files and qualifies (systemd timer / cron)

Needs gh (logged in, with push rights to the repository), git and a Forgejo token file.
"""
import argparse
import base64
import calendar
import fcntl
import fnmatch
import glob
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.request
import zipfile

WORKFLOW = "build-and-release.yml"
NOTES_DIR = "Release/release-notes/"

# Release files per line: (label, artifact the CI uploads it in, file name glob, take every match).
QT6_FILES = [
    ("Qt6 installer", "vrecord-qt6-windows-x86_64-setup", "vrecord-qt6_*_windows_x86_64_setup.exe", False),
    ("Qt6 portable zip", "vrecord-qt6-windows-x86_64-portable", "vrecord-qt6_*_windows_x86_64_portable.zip", False),
    ("Qt6 .deb", "vrecord-gtk-linux-amd64-deb", "vrecord-qt6_*_linux_*.deb", False),
    ("Qt6 AppImage", "vrecord-gtk-linux-x86_64-appimage", "vrecord-qt6_*_linux_x86_64.AppImage", False),
    ("Qt6 macOS x86_64", "vrecord-gtk-macos-x86_64", "vrecord-qt6_*_macos_x86_64.app.zip", False),
    ("Qt6 macOS arm64", "vrecord-gtk-macos-arm64", "vrecord-qt6_*_macos_arm64.app.zip", False),
]
GTK_FILES = [
    ("GTK Windows portable", "vrecord-gtk-windows-x86_64-portable", "vrecord-gtk_*_windows_x86_64_portable.zip", False),
    ("GTK .deb", "vrecord-gtk-linux-amd64-deb", "vrecord-gtk_*_linux_amd64.deb", False),
    ("GTK AppImage", "vrecord-gtk-linux-x86_64-appimage", "vrecord-gtk_*_linux_x86_64.AppImage", False),
] + [
    # every .dmg / .app.zip in the arch's artifact, at least one (as the workflow)
    (f"GTK macOS {arch}", f"vrecord-gtk-macos-{arch}", ("vrecord-gtk_*.dmg", "vrecord-gtk_*.app.zip"), True)
    for arch in ("x86_64", "arm64", "universal")
]
SCREENSHOTS_ARTIFACT = "vrecord-screenshots"


class Stop(Exception):
    """The release does not qualify (or is already complete): nothing was changed."""


def log(msg):
    print(time.strftime("%H:%M:%S"), msg, flush=True)


def run(cmd, **kw):
    kw.setdefault("check", True)
    kw.setdefault("text", True)
    kw.setdefault("capture_output", True)
    try:
        return subprocess.run(cmd, **kw)
    except subprocess.CalledProcessError as e:
        raise RuntimeError(f"{' '.join(cmd[:4])}... failed ({e.returncode}): {(e.stderr or e.stdout or '').strip()[:400]}")


def gh_json(args):
    return json.loads(run(["gh"] + args).stdout or "null")


def gh_api(path):
    return gh_json(["api", path])


class Forgejo:
    def __init__(self, url, repo, token_file):
        self.url, self.repo = url.rstrip("/"), repo
        with open(os.path.expanduser(token_file)) as f:
            self.hdr = {"Authorization": "token " + f.read().strip()}

    def get(self, path):
        req = urllib.request.Request(f"{self.url}/api/v1/repos/{self.repo}{path}", headers=self.hdr)
        with urllib.request.urlopen(req, timeout=60) as r:
            return json.load(r)

    def successful_runs(self, limit=50):
        data = self.get(f"/actions/runs?limit={limit}")
        runs = data.get("workflow_runs", data) if isinstance(data, dict) else data
        return sorted((r for r in runs if r.get("status") == "success"), key=lambda r: r["id"], reverse=True)

    def artifacts(self, run_id):
        data = self.get(f"/actions/runs/{run_id}/artifacts")
        return data.get("artifacts", data) if isinstance(data, dict) else data

    def download(self, artifact, dest_dir):
        os.makedirs(dest_dir, exist_ok=True)
        url = f"{self.url}/api/v1/repos/{self.repo}/actions/artifacts/{artifact['id']}/zip"
        zpath = os.path.join(dest_dir, "artifact.zip")
        with urllib.request.urlopen(urllib.request.Request(url, headers=self.hdr), timeout=1800) as r, open(zpath, "wb") as f:
            shutil.copyfileobj(r, f, 1 << 20)
        with zipfile.ZipFile(zpath) as z:
            z.extractall(dest_dir)
        os.remove(zpath)


def tag_commit(repo, tag):
    ref = gh_api(f"repos/{repo}/git/ref/tags/{tag}")["object"]
    while ref["type"] == "tag":  # annotated tag
        ref = gh_api(f"repos/{repo}/git/tags/{ref['sha']}")["object"]
    return ref["sha"]


def release_run(repo, sha):
    runs = gh_json(["run", "list", "-R", repo, "--workflow", WORKFLOW, "--commit", sha, "--limit", "20",
                    "--json", "databaseId,status,conclusion,event,createdAt,attempt"])
    if not runs:
        raise Stop(f"no {WORKFLOW} run for {sha[:7]}")
    return max(runs, key=lambda r: r["createdAt"])


def check_jobs(repo, run_id):
    """Return the jobs that never got a runner. Raise Stop on a real failure."""
    jobs = gh_api(f"repos/{repo}/actions/runs/{run_id}/jobs?per_page=100")["jobs"]
    no_runner, problems = [], []
    for j in jobs:
        failed_steps = [s["name"] for s in j.get("steps") or [] if s.get("conclusion") == "failure"]
        if failed_steps:
            problems.append(f"{j['name']}: failed in step(s) {', '.join(failed_steps)}")
        elif j.get("conclusion") in ("cancelled", "failure") and not j.get("steps") and not j.get("runner_name"):
            no_runner.append(j["name"])
    if problems:
        raise Stop("the run has real failures, not only missing runners:\n  " + "\n  ".join(problems))
    return no_runner, jobs


def matches(name, pattern):
    pats = (pattern,) if isinstance(pattern, str) else pattern
    return any(fnmatch.fnmatch(name, p) for p in pats)


def find_files(root, pattern, take_all):
    hits = sorted(p for p in glob.glob(os.path.join(root, "**", "*"), recursive=True)
                  if os.path.isfile(p) and matches(os.path.basename(p), pattern))
    return hits if take_all else hits[:1]


def public_label(label):
    """'Qt6 macOS x86_64' -> 'macOS x86_64' for the notes."""
    return label[4:] if label.startswith("Qt6 ") else label


def same_build_inputs(repo, base, head):
    """True when base is an ancestor of head and they differ only under Release/release-notes/."""
    if base == head:
        return True, "same commit"
    try:
        cmp = gh_api(f"repos/{repo}/compare/{base}...{head}")
    except RuntimeError as e:
        return False, f"compare failed ({str(e)[:80]})"
    if cmp.get("status") not in ("ahead", "identical"):
        return False, f"not an ancestor of the tag ({cmp.get('status')})"
    other = [f["filename"] for f in cmp.get("files", []) if not f["filename"].startswith(NOTES_DIR)]
    if other:
        return False, f"{len(other)} build file(s) differ, e.g. {other[0]}"
    if len(cmp.get("files", [])) >= 300:
        return False, "too many changed files to check"
    return True, f"{cmp.get('ahead_by')} commit(s) behind the tag, only release notes differ"


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def tag_file(repo, tag, path):
    """A file as it is at the tag, or None."""
    try:
        data = gh_api(f"repos/{repo}/contents/{path}?ref={tag}")
    except RuntimeError:
        return None
    return base64.b64decode(data["content"]).decode("utf-8")


def finish(args, tag, fj):
    repo = args.repo
    flavour = "gtk" if tag.endswith("-gtk") else "qt6"
    files = GTK_FILES if flavour == "gtk" else QT6_FILES
    rel = gh_json(["release", "view", tag, "-R", repo, "--json", "tagName,isDraft,isPrerelease,assets,url"])
    have = {a["name"] for a in rel["assets"]}
    missing_on_release = [lbl for lbl, _, pat, _ in files if not any(matches(n, pat) for n in have)]
    if not missing_on_release and "SHA256SUMS.txt" in have:
        raise Stop(f"{tag}: the release already has every file")

    sha = tag_commit(repo, tag)
    gh_run = release_run(repo, sha)
    if gh_run["status"] != "completed":
        raise Stop(f"{tag}: run {gh_run['databaseId']} is still {gh_run['status']}")
    if gh_run["conclusion"] == "success":
        raise Stop(f"{tag}: run {gh_run['databaseId']} succeeded; its own release step uploads the files")
    no_runner, jobs = check_jobs(repo, gh_run["databaseId"])
    log(f"{tag} ({sha[:7]}): GitHub run {gh_run['databaseId']} attempt {gh_run['attempt']} {gh_run['conclusion']}; "
        f"no runner for: {', '.join(no_runner) or '-'}")
    if not no_runner:
        raise Stop(f"{tag}: no job of run {gh_run['databaseId']} lacked a runner")

    work = os.path.join(os.path.expanduser(args.workdir), tag)
    if not args.reuse:
        shutil.rmtree(work, ignore_errors=True)
    gh_dist, fj_dist, out = (os.path.join(work, d) for d in ("github", "local-ci", "release"))
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(out)

    def have_download(path):
        return args.reuse and os.path.isdir(path) and any(os.scandir(path))

    gh_artifacts = {a["name"]: a for a in gh_api(f"repos/{repo}/actions/runs/{gh_run['databaseId']}/artifacts?per_page=100")["artifacts"]
                    if not a["expired"]}
    wanted = {art for _, art, _, _ in files} | ({SCREENSHOTS_ARTIFACT} if flavour == "qt6" else set())
    for name in sorted(wanted & gh_artifacts.keys()):
        dest = os.path.join(gh_dist, name)
        if have_download(dest):
            log(f"GitHub artifact {name}: already downloaded (--reuse)")
            continue
        shutil.rmtree(dest, ignore_errors=True)
        log(f"download GitHub artifact {name} ({gh_artifacts[name]['size_in_bytes'] / 1e6:.0f} MB)")
        run(["gh", "run", "download", str(gh_run["databaseId"]), "-R", repo, "-n", name, "-D", dest])

    # each release file: from the GitHub run, else from the local CI
    version = tag[1:] if flavour == "qt6" else None
    plan, need_local = [], []
    for label, art, pat, take_all in files:
        hits = find_files(os.path.join(gh_dist, art), pat, take_all)
        if hits:
            plan.append((label, hits, "GitHub"))
        else:
            need_local.append((label, art, pat, take_all))
    local_run = None
    if need_local:
        for r in fj.successful_runs():
            ok, why = same_build_inputs(repo, r["commit_sha"], sha)
            if not ok:
                log(f"local CI run #{r.get('index_in_repo')} ({r['commit_sha'][:7]}): skipped, {why}")
                continue
            arts = {a["name"]: a for a in fj.artifacts(r["id"]) if not a.get("expired")}
            if all(art in arts for _, art, _, _ in need_local):
                local_run = (r, arts, why)
                break
            log(f"local CI run #{r.get('index_in_repo')} ({r['commit_sha'][:7]}): skipped, artifact(s) missing or expired")
        if not local_run:
            raise Stop(f"{tag}: no successful local CI run with the same build inputs has "
                       + ", ".join(lbl for lbl, *_ in need_local))
        r, arts, why = local_run
        log(f"local CI run #{r['index_in_repo']} (id {r['id']}, {r['commit_sha'][:7]}): {why}")
        for art in sorted({a for _, a, _, _ in need_local}):
            dest = os.path.join(fj_dist, art)
            if have_download(dest):
                log(f"local CI artifact {art}: already downloaded (--reuse)")
                continue
            shutil.rmtree(dest, ignore_errors=True)
            log(f"download local CI artifact {art} ({arts[art].get('size_in_bytes', 0) / 1e6:.0f} MB)")
            fj.download(arts[art], dest)
        for label, art, pat, take_all in need_local:
            hits = find_files(os.path.join(fj_dist, art), pat, take_all)
            if not hits:
                raise Stop(f"{tag}: local CI artifact {art} has no {pat}")
            plan.append((label, hits, f"local CI run #{r['index_in_repo']}"))

    for label, hits, src in plan:
        for p in hits:
            name = os.path.basename(p)
            if version and f"_{version}_" not in name:
                raise Stop(f"{tag}: {name} ({src}) is not version {version}")
            shutil.copy2(p, os.path.join(out, name))
            log(f"  {label:<22} {name}  [{src}]")
    names = sorted(os.listdir(out))
    with open(os.path.join(out, "SHA256SUMS.txt"), "w", newline="\n") as f:
        for n in names:
            f.write(f"{sha256(os.path.join(out, n))}  {n}\n")
    shots = sorted(find_files(os.path.join(gh_dist, SCREENSHOTS_ARTIFACT), "screenshot-*.png", True)) if flavour == "qt6" else []
    for p in shots:
        shutil.copy2(p, os.path.join(out, os.path.basename(p)))

    # notes, as the workflow renders them, plus the provenance line
    local_labels = [public_label(lbl) for lbl, _, src in plan if src.startswith("local CI")]
    notes_path = None
    notes_ref = args.notes_ref or tag
    notes_src = tag_file(repo, notes_ref, f"{NOTES_DIR}{tag}.md")
    renderer = tag_file(repo, notes_ref, "Release/ci/render-release-notes.sh")
    if notes_src and renderer:
        log(f"notes: {NOTES_DIR}{tag}.md and the renderer as at {notes_ref}")
        open(os.path.join(work, "notes-src.md"), "w", newline="\n").write(notes_src)
        open(os.path.join(work, "render.sh"), "w", newline="\n").write(renderer)
        env = dict(os.environ, IMAGE_BASE=f"https://raw.githubusercontent.com/{repo}/release-assets/{tag}") if shots else dict(os.environ)
        notes = run(["bash", os.path.join(work, "render.sh"), os.path.join(work, "notes-src.md"), tag, repo]
                    + [os.path.join(out, os.path.basename(p)) for p in shots], env=env).stdout
        r = local_run[0] if local_run else None
        line = (f"The {', '.join(local_labels)} {'file was' if len(local_labels) == 1 else 'files were'} built and tested "
                f"by the project's own CI (local run #{r['index_in_repo']}), because GitHub had no runner for "
                f"{'it' if len(local_labels) == 1 else 'them'} at release time; the source is the same as for the other files.")
        if re.search(r"^Checksums:.*$", notes, re.M):
            notes = re.sub(r"^(Checksums:.*)$", lambda m: m.group(1) + "\n\n" + line, notes, count=1, flags=re.M)
        else:
            notes = line + "\n\n" + notes
        notes_path = os.path.join(work, "notes.md")
        open(notes_path, "w", newline="\n").write(notes)
    else:
        log("no notes file at the tag: the release notes are left as they are")

    log(f"release files ready in {out}: {len(names)} downloads + SHA256SUMS.txt + {len(shots)} screenshots")
    if args.dry_run:
        log("dry run: nothing changed on GitHub")
        if notes_path:
            log(f"notes: {notes_path}")
        return

    if shots:
        assets = os.path.join(work, "assets")
        url = f"https://github.com/{repo}.git"
        if run(["git", "clone", "-q", "--depth", "1", "--branch", "release-assets", url, assets], check=False).returncode != 0:
            run(["git", "init", "-q", assets])
            run(["git", "-C", assets, "checkout", "-q", "-b", "release-assets"])
            run(["git", "-C", assets, "remote", "add", "origin", url])
        os.makedirs(os.path.join(assets, tag), exist_ok=True)
        for p in shots:
            shutil.copy2(p, os.path.join(assets, tag, os.path.basename(p)))
        run(["git", "-C", assets, "add", "-A"])
        if run(["git", "-C", assets, "diff", "--cached", "--quiet"], check=False).returncode != 0:
            run(["git", "-C", assets, "commit", "-q", "-m", f"Screenshots for release {tag}"])
            run(["git", "-C", assets, "push", "-q", "origin", "release-assets"])
            log(f"screenshots pushed to release-assets/{tag}/")
    if notes_path:
        run(["gh", "release", "edit", tag, "-R", repo, "--notes-file", notes_path])
        log("release notes set")
    run(["gh", "release", "upload", tag, "-R", repo, "--clobber"] + [os.path.join(out, n) for n in sorted(os.listdir(out))])
    log("files uploaded")
    if not rel["isDraft"]:
        tags = gh_json(["release", "list", "-R", repo, "--exclude-drafts", "--exclude-pre-releases", "--limit", "100", "--json", "tagName"])
        qt6 = sorted((t["tagName"] for t in tags if re.fullmatch(r"v\d{1,3}\.\d+\.\d+", t["tagName"])),
                     key=lambda t: [int(x) for x in t[1:].split(".")])
        if qt6:
            run(["gh", "release", "edit", qt6[-1], "-R", repo, "--latest"])
            log(f"Latest release: {qt6[-1]}")

    # check what GitHub now serves against the local files
    up = {a["name"]: a for a in gh_json(["release", "view", tag, "-R", repo, "--json", "assets"])["assets"]}
    bad = []
    for n in sorted(os.listdir(out)):
        a = up.get(n)
        dig = (a or {}).get("digest") or ""
        if not a or (dig and dig != "sha256:" + sha256(os.path.join(out, n))):
            bad.append(n)
    if bad:
        raise RuntimeError(f"{tag}: uploaded files do not match: {', '.join(bad)}")
    log(f"{tag}: done, {len(up)} files on the release match ({rel['url']})")
    if not args.keep:
        shutil.rmtree(work, ignore_errors=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("tag", nargs="?", help="release tag, e.g. v1.3.0")
    ap.add_argument("--repo", default="harrypm/vrecord")
    ap.add_argument("--forgejo-url", default="http://192.168.8.160:3030")
    ap.add_argument("--forgejo-repo", default="harrypm/vrecord-ci")
    ap.add_argument("--forgejo-token-file", default="~/.config/forgejo-local/claude-token")
    ap.add_argument("--workdir", default="~/.cache/vrecord-release-fallback")
    ap.add_argument("--dry-run", action="store_true", help="change nothing on GitHub")
    ap.add_argument("--keep", action="store_true", help="keep the downloaded files")
    ap.add_argument("--reuse", action="store_true", help="use artifacts already downloaded by an earlier --keep run")
    ap.add_argument("--notes-ref", help="render the notes as at this ref (e.g. main, after a correction); default: the tag")
    ap.add_argument("--watch", action="store_true", help="every published release of the last --days missing files")
    ap.add_argument("--days", type=int, default=14)
    args = ap.parse_args()
    if bool(args.tag) == args.watch:
        ap.error("give a tag or --watch")

    os.makedirs(os.path.expanduser(args.workdir), exist_ok=True)
    lock = open(os.path.join(os.path.expanduser(args.workdir), ".lock"), "w")
    try:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        log("another release-fallback is running")
        return 0
    fj = Forgejo(args.forgejo_url, args.forgejo_repo, args.forgejo_token_file)

    tags = [args.tag]
    if args.watch:
        since = time.time() - args.days * 86400
        rels = gh_json(["release", "list", "-R", args.repo, "--exclude-drafts", "--limit", "30",
                        "--json", "tagName,publishedAt"])
        tags = [r["tagName"] for r in rels if r.get("publishedAt") and
                calendar.timegm(time.strptime(r["publishedAt"][:19], "%Y-%m-%dT%H:%M:%S")) >= since]
    rc = 0
    for tag in tags:
        try:
            finish(args, tag, fj)
        except Stop as e:
            if not args.watch:
                log(str(e))
                rc = 2
            elif "already has every file" not in str(e):
                log(str(e))
        except Exception as e:  # report, keep going with the next tag
            log(f"{tag}: ERROR {e}")
            rc = 1
    return rc


if __name__ == "__main__":
    sys.exit(main())
