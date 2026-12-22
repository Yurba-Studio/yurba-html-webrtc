# tools/webrtc/trim.sh (Git Bash), run by sync.cmd after every sync, so the checkout stays small without anyone
# remembering it. Safe to run again at any time; it never touches working trees our build reads, the patched files or
# out\.
# - git: every repository in the checkout (WebRTC and its dependencies) is cut to its checked-out commit: refs
#   dropped, history cut, gc.
# - Rust toolchain: the compiler's and std's debug symbols (*.pdb), the downloaded archive and the IDE/lint tools go;
#   rustc and the std libraries stay. clang: downloaded archives go.
# - the CIPD download cache and depot_tools' temporary files.
# - test data and trees for other systems that a Windows build of yurba-html-webrtc never reads: resources/ (test media),
#   third_party/android_*, androidx and the iOS/Android SDK code (sdk/android, sdk/objc), examples/.
work="${YURBA_RTCBUILD:-$(cd "$(dirname "$0")/../../../webrtcbuild" && pwd)}"
cd "$work/src" || exit 1
find . -mindepth 1 -maxdepth 4 -name .git -type d -not -path "./out/*" | while read g; do
  r=$(dirname "$g")
  before=$(du -sm "$g" 2>/dev/null | cut -f1)
  [ "${before:-0}" -lt 30 ] && continue
  (
    cd "$r" || exit
    head=$(git rev-parse HEAD) || exit
    git symbolic-ref -d refs/remotes/origin/HEAD 2>/dev/null
    git for-each-ref --format='delete %(refname)' refs/remotes refs/heads refs/tags | git update-ref --stdin
    echo "$head" > .git/shallow
    git reflog expire --expire=now --all
    git -c gc.auto=0 gc --prune=now -q
    [ "$(git rev-parse HEAD)" = "$head" ] || echo "HEAD CHANGED in $r"
  )
  after=$(du -sm "$g" 2>/dev/null | cut -f1)
  echo "git $r: ${before} MB -> ${after} MB"
done
rust=third_party/rust-toolchain
if [ -d "$rust/bin" ]; then
  find "$rust" -name "*.pdb" -delete
  rm -f "$rust"/.*rust-toolchain-*.tar.xz "$rust"/bin/rust-analyzer.exe "$rust"/bin/clippy-driver.exe "$rust"/bin/cargo-clippy.exe
  echo "rust toolchain trimmed"
fi
rm -f third_party/llvm-build/*.tar.xz third_party/llvm-build/*.tgz
for d in resources examples sdk/android sdk/objc third_party/android_* third_party/androidx*; do
  [ -e "$d" ] || continue
  rm -rf "$d" && echo "removed $d"
done
rm -rf "$work/cipd-cache" "$work/tmp"/*
echo TRIM_DONE
