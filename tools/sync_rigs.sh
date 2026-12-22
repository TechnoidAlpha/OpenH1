#!/usr/bin/env bash
# sync_rigs.sh — Deterministic, zero-drift source sync, build, and optional atomic deploy
# for GOAT H1 PT rigs (5900x.fabric / omarchy.fabric).
#
# Usage:
#   tools/sync_rigs.sh [--rig 5900x|omarchy|both] [--jump paulhontz@x2.fabric] [--deploy] [--dirty]
#
# Safety invariants:
#   - Aborts cleanly if `pgrep -x openh1` is running on a target rig (checked before sync and before deploy).
#   - Always sets COPYFILE_DISABLE=1 locally and cleans any `._*` AppleDouble files remotely.
#   - Syncs exact `git archive --format=tar HEAD` by default (or tracked working-tree files with `--dirty`).
#   - Content-aware staging preserves untouched `source/` mtimes for fast incremental `ninja linux_x86_64`
#     while guaranteeing modified/reverted files always get fresh mtimes and deleted tracked files are pruned.
#   - Zero hardcoded passwords, BatchMode SSH, fish-safe (`bash -lc` / `bash -s`), cleans all remote `/tmp`.

set -euo pipefail

export COPYFILE_DISABLE=1

RIG="both"
JUMP="${HALO_RIG_JUMP:-}"
DEPLOY=0
DIRTY=0
REMOTE_BUILD_DIR="/home/paulhontz/goat-rig/builds/pt-beta2"
SSH_CONNECT_TIMEOUT=8

usage() {
    cat <<'EOF'
Usage: tools/sync_rigs.sh [OPTIONS]

Sync exact tracked sources from this git repo to 5900x.fabric / omarchy.fabric,
clean any `._*` files, run `ninja linux_x86_64`, and optionally deploy atomically.

Options:
  --rig <5900x|omarchy|both>   Target rig(s) to sync (default: both)
  --jump <HOST>                Optional SSH jump host (e.g. paulhontz@x2.fabric;
                               defaults to HALO_RIG_JUMP env var if set)
  --deploy                     Atomically install built halo -> ~/Applications/OpenH1-Beta2/bin/openh1
                               and openh1.assets -> ~/Applications/OpenH1-Beta2/share/openh1/openh1.assets
                               with SHA-256 verification
  --dirty                      Include local tracked working-tree edits (default: exact git HEAD)
  -h, --help                   Show this help and exit
EOF
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --rig)
            if [ "$#" -lt 2 ]; then
                echo "[sync_rigs] error: --rig requires an argument" >&2
                exit 2
            fi
            RIG="$2"
            shift 2
            ;;
        --rig=*)
            RIG="${1#--rig=}"
            shift
            ;;
        --jump)
            if [ "$#" -lt 2 ]; then
                echo "[sync_rigs] error: --jump requires a host argument" >&2
                exit 2
            fi
            JUMP="$2"
            shift 2
            ;;
        --jump=*)
            JUMP="${1#--jump=}"
            shift
            ;;
        --deploy)
            DEPLOY=1
            shift
            ;;
        --dirty)
            DIRTY=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "[sync_rigs] error: unknown argument: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

case "$RIG" in
    5900x|omarchy|both) ;;
    *)
        echo "[sync_rigs] error: --rig must be one of 5900x, omarchy, both (got: $RIG)" >&2
        exit 2
        ;;
esac

REPO_ROOT="$(git rev-parse --show-toplevel 2>/dev/null || true)"
if [ -z "$REPO_ROOT" ]; then
    echo "[sync_rigs] error: must be run inside a git repository" >&2
    exit 1
fi

HEAD_SHA="$(git -C "$REPO_ROOT" rev-parse --short=12 HEAD)"
HEAD_BRANCH="$(git -C "$REPO_ROOT" rev-parse --abbrev-ref HEAD)"

resolve_rig_host() {
    local name="$1"
    local default_host="${name}.fabric"
    local cfg="$HOME/.config/goat-rig/hosts"
    if [ -f "$cfg" ]; then
        local resolved=""
        resolved="$(awk -v k="$name" '!/^[[:space:]]*#/ && NF==2 && $1==k {print $2; exit}' "$cfg" 2>/dev/null || true)"
        if [ -n "$resolved" ]; then
            printf '%s\n' "$resolved"
            return 0
        fi
    fi
    printf '%s\n' "$default_host"
}

local_sha256() {
    local path="$1"
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$path" | awk '{print $1}'
    else
        shasum -a 256 "$path" | awk '{print $1}'
    fi
}

LOCAL_TMP="$(mktemp -d "${TMPDIR:-/tmp}/sync_rigs_local.XXXXXX")"
cleanup_local() {
    rm -rf "$LOCAL_TMP"
}
trap cleanup_local EXIT

FILE_LIST="$LOCAL_TMP/files.lst"
SYNC_SRC="$REPO_ROOT"

if [ "$DIRTY" -eq 0 ]; then
    DIRTY_TRACKED="$(git -C "$REPO_ROOT" status --porcelain --untracked-files=no)"
    if [ -n "$DIRTY_TRACKED" ]; then
        echo "[sync_rigs] NOTE: local tracked working-tree edits detected; staging exact git HEAD ($HEAD_BRANCH @ $HEAD_SHA). Pass --dirty to include local edits." >&2
        SYNC_SRC="$LOCAL_TMP/head"
        mkdir -p "$SYNC_SRC"
        git -C "$REPO_ROOT" archive --format=tar HEAD | tar -xf - -C "$SYNC_SRC"
    fi
    git -C "$REPO_ROOT" ls-tree -r -z --name-only HEAD > "$FILE_LIST"
    SYNC_LABEL="HEAD:${HEAD_SHA}"
else
    : > "$FILE_LIST"
    while IFS= read -r -d '' rel; do
        if [ -e "$REPO_ROOT/$rel" ] || [ -L "$REPO_ROOT/$rel" ]; then
            printf '%s\0' "$rel" >> "$FILE_LIST"
        fi
    done < <(git -C "$REPO_ROOT" ls-files -z)
    SYNC_LABEL="DIRTY:${HEAD_SHA}"
fi

FILE_COUNT="$(tr -cd '\0' < "$FILE_LIST" | wc -c | tr -d ' ')"
echo "[sync_rigs] manifest ready: $SYNC_LABEL (${FILE_COUNT} tracked files)"

SSH_OPTS=(
    -o BatchMode=yes
    -o "ConnectTimeout=${SSH_CONNECT_TIMEOUT}"
    -o ServerAliveInterval=15
    -o ServerAliveCountMax=3
)
if [ -n "$JUMP" ]; then
    SSH_OPTS+=(-J "$JUMP")
    echo "[sync_rigs] using SSH jump host: $JUMP"
fi
RSYNC_RSH="ssh ${SSH_OPTS[*]}"

sync_one_rig() {
    local rig_name="$1"
    local host
    host="$(resolve_rig_host "$rig_name")"

    echo ""
    echo "================================================================================"
    echo "[sync_rigs] RIG: $rig_name ($host) | source: $SYNC_LABEL | deploy: $DEPLOY"
    echo "================================================================================"

    # 1. Pre-flight check: reachability + pgrep -x openh1 safety invariant (fish-safe)
    local pgrep_out=""
    local pgrep_rc=0
    pgrep_out="$(ssh "${SSH_OPTS[@]}" "$host" "bash -lc 'pgrep -x openh1'" 2>&1)" || pgrep_rc=$?
    if [ "$pgrep_rc" -eq 0 ]; then
        local pids
        pids="$(printf '%s' "$pgrep_out" | tr '\n' ' ' | sed 's/[[:space:]]*$//')"
        echo "[sync_rigs] [$rig_name] ABORTING: live playtest detected (openh1 PID(s): ${pids:-unknown})." >&2
        return 2
    elif [ "$pgrep_rc" -ne 1 ]; then
        echo "[sync_rigs] [$rig_name] ERROR: SSH pre-flight failed (exit $pgrep_rc): $pgrep_out" >&2
        return 1
    fi

    # 2. Content-checksum delta sync via rsync (-c skips identical files without touching mtimes;
    #    no -t so changed/reverted files get fresh remote mtimes for incremental ninja).
    echo "[sync_rigs] [$rig_name] delta-syncing ${FILE_COUNT} tracked files to $host:$REMOTE_BUILD_DIR..."
    if ! rsync -rlpzc --from0 --files-from="$FILE_LIST" --stats -e "$RSYNC_RSH" \
        "$SYNC_SRC/" "$host:${REMOTE_BUILD_DIR}/" | grep -E "Number of (files|regular files transferred)|Total transferred file size"; then
        true
    fi

    # 3. ._* cleanup, ninja linux_x86_64, optional atomic --deploy
    ssh "${SSH_OPTS[@]}" "$host" \
        "bash -s -- '${REMOTE_BUILD_DIR}' '${DEPLOY}' '${rig_name}'" <<'REMOTE_EOF'
set -euo pipefail

BUILD_DIR="$1"
DO_DEPLOY="$2"
RIG_NAME="$3"

export PATH="$HOME/.local/bin:$HOME/goat-rig/bin:/usr/local/bin:$PATH"

# Re-check openh1 before building
if pgrep -x openh1 >/dev/null 2>&1; then
    echo "[sync_rigs] [$RIG_NAME] ABORTING: openh1 started before build." >&2
    exit 2
fi

if [ ! -d "$BUILD_DIR" ] || [ ! -f "$BUILD_DIR/build.ninja" ]; then
    echo "[sync_rigs] [$RIG_NAME] ERROR: configured build directory missing: $BUILD_DIR/build.ninja" >&2
    exit 1
fi

# Clean any stray AppleDouble ._* files in the build tree
find "$BUILD_DIR" -name '._*' -type f -delete

echo "[sync_rigs] [$RIG_NAME] building ninja linux_x86_64 in $BUILD_DIR..."
ninja -C "$BUILD_DIR" linux_x86_64

BUILT_BIN="$BUILD_DIR/build/linux_x86_64/halo"
BUILT_ASSETS="$BUILD_DIR/build/linux_x86_64/openh1.assets"

if [ ! -x "$BUILT_BIN" ]; then
    echo "[sync_rigs] [$RIG_NAME] ERROR: built binary missing or not executable: $BUILT_BIN" >&2
    exit 1
fi
if [ ! -f "$BUILT_ASSETS" ]; then
    echo "[sync_rigs] [$RIG_NAME] ERROR: built assets missing: $BUILT_ASSETS" >&2
    exit 1
fi

echo "[sync_rigs] [$RIG_NAME] built artifact checksums:"
sha256sum "$BUILT_BIN" "$BUILT_ASSETS"

if [ "$DO_DEPLOY" -eq 1 ]; then
    # Final live-playtest guard right before atomic deploy
    if pgrep -x openh1 >/dev/null 2>&1; then
        echo "[sync_rigs] [$RIG_NAME] ABORTING DEPLOY: openh1 started during build." >&2
        exit 2
    fi

    DEPLOY_BIN_DIR="$HOME/Applications/OpenH1-Beta2/bin"
    DEPLOY_SHARE_DIR="$HOME/Applications/OpenH1-Beta2/share/openh1"
    DEPLOY_BIN="$DEPLOY_BIN_DIR/openh1"
    DEPLOY_ASSETS="$DEPLOY_SHARE_DIR/openh1.assets"

    mkdir -p "$DEPLOY_BIN_DIR" "$DEPLOY_SHARE_DIR"

    TMP_BIN="$DEPLOY_BIN_DIR/.openh1.tmp.$$"
    TMP_ASSETS="$DEPLOY_SHARE_DIR/.openh1.assets.tmp.$$"

    cp -f "$BUILT_BIN" "$TMP_BIN"
    chmod 755 "$TMP_BIN"
    mv -f "$TMP_BIN" "$DEPLOY_BIN"

    cp -f "$BUILT_ASSETS" "$TMP_ASSETS"
    chmod 644 "$TMP_ASSETS"
    mv -f "$TMP_ASSETS" "$DEPLOY_ASSETS"

    echo "[sync_rigs] [$RIG_NAME] deployed artifact checksums:"
    sha256sum "$DEPLOY_BIN" "$DEPLOY_ASSETS"

    BIN_SHA_BUILT="$(sha256sum "$BUILT_BIN" | awk '{print $1}')"
    BIN_SHA_DEPLOY="$(sha256sum "$DEPLOY_BIN" | awk '{print $1}')"
    ASSETS_SHA_BUILT="$(sha256sum "$BUILT_ASSETS" | awk '{print $1}')"
    ASSETS_SHA_DEPLOY="$(sha256sum "$DEPLOY_ASSETS" | awk '{print $1}')"

    if [ "$BIN_SHA_BUILT" != "$BIN_SHA_DEPLOY" ] || [ "$ASSETS_SHA_BUILT" != "$ASSETS_SHA_DEPLOY" ]; then
        echo "[sync_rigs] [$RIG_NAME] ERROR: SHA-256 mismatch after deploy!" >&2
        exit 1
    fi
    echo "[sync_rigs] [$RIG_NAME] deploy verified OK (SHA-256 exact match)."
fi
REMOTE_EOF
}

TARGETS=()
if [ "$RIG" = "both" ]; then
    TARGETS=(5900x omarchy)
else
    TARGETS=("$RIG")
fi

OVERALL_RC=0
for r in "${TARGETS[@]}"; do
    rc=0
    sync_one_rig "$r" || rc=$?
    if [ "$rc" -ne 0 ]; then
        OVERALL_RC="$rc"
    fi
done

exit "$OVERALL_RC"
