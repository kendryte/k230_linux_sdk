#!/usr/bin/env bash
# Clone the k230_linux_sdk_docs and k230_testscripts repos next to this repo,
# for internal developers only. These are independent git repos the main repo
# intentionally ignores (see /k230_linux_sdk_docs/ /k230_testscripts/ in
# .gitignore) -- commit and push changes made inside them to their own
# remotes, not here. Already-cloned directories are left alone; update them
# yourself with a plain `git pull` inside.
set -u

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

export GIT_SSH_COMMAND="${GIT_SSH_COMMAND:-ssh -o StrictHostKeyChecking=accept-new}"

# 探测"有没有内部仓库访问权限"的结果缓存：真正的外部用户（永远没有 key）如果每次
# make 都重新探测一遍，就会一直白白多等几秒。失败一次后 24 小时内不再重新探测。
PROBE_CACHE_DIR="$ROOT_DIR/output/.cache/sync-external-repos"
PROBE_CACHE_TTL_MIN=1440

# repo name | url | local dir | branch to track ("" = whatever the remote's default is)
REPOS=(
    "k230_linux_sdk_docs|git@g.a-bug.org:maix_sw/k230_linux_sdk_docs.git|k230_linux_sdk_docs|"
    "k230_testscripts|git@g.a-bug.org:maix_sw/k230_testscripts.git|k230_testscripts|dev"
)

log() { echo "[sync-external-repos] $*"; }

# 复用 tools/download/get_fast_url.sh 对 https://ai.b-bug.org/... 的探测缓存（如果有）：
# 连这个站都连不上，内网 git 服务大概率也连不上，直接跳过 SSH 探测；不强求
# get_fast_url.sh 一定先跑过，缓存不存在就什么都不做，照常走下面自己的探测。
URL1_REACHABLE_CACHE="$ROOT_DIR/output/.cache/url1_reachable"
intranet_mirror_down() { [ -f "$URL1_REACHABLE_CACHE" ] && [ "$(cat "$URL1_REACHABLE_CACHE" 2>/dev/null)" = "0" ]; }

# 按文件 mtime 做 TTL 缓存，file=$1 ttl_min=$2（0 表示不缓存）
cache_fresh() { [ "$2" != "0" ] && [ -n "$(find "$1" -mmin "-$2" 2>/dev/null)" ]; }
cache_write() { [ "$2" = "0" ] && return 0; mkdir -p "$(dirname "$1")"; printf '%s\n' "$3" >"$1"; }

has_repo_access() {
    local url="$1"
    # -k 5：SIGTERM 5 秒后进程还没退干净就补一刀 SIGKILL，双重保险不会卡死。
    GIT_SSH_COMMAND="$GIT_SSH_COMMAND -o BatchMode=yes -o ConnectTimeout=3" \
        timeout -k 5 5 git ls-remote "$url" HEAD >/dev/null 2>&1
}

clone_repo() {
    local url="$1" dir="$2" branch="$3"
    # 探测和真正 clone 之间网络状况可能变化（掉线/传输卡住），这里也加上非交互 +
    # 超时，避免 clone 卡死；中途被杀掉的话清掉半成品目录，不然下次会被误认为已经
    # clone 好了，之后再也不会重试。
    if GIT_SSH_COMMAND="$GIT_SSH_COMMAND -o BatchMode=yes -o ConnectTimeout=3" \
        timeout -k 5 120 git clone ${branch:+--branch "$branch"} "$url" "$dir"; then
        return 0
    fi
    rm -rf "$dir"
    return 1
}

download_one() {
    local name="$1" url="$2" dir="$3" branch="$4"

    [ -d "$dir/.git" ] && return 0 # 已经存在就什么都不做，更新由开发者自己在里面 git pull

    local probe_cache="$PROBE_CACHE_DIR/$name"
    if cache_fresh "$probe_cache" "$PROBE_CACHE_TTL_MIN"; then
        [ "$(cat "$probe_cache" 2>/dev/null)" = "no-access" ] && return 0
    elif ! has_repo_access "$url"; then
        cache_write "$probe_cache" "$PROBE_CACHE_TTL_MIN" "no-access"
        return 0 # 探测失败（无 key/无网络/外部用户），静默跳过
    fi

    log "$name: 检测到可访问 $url，clone 到 $dir/"
    clone_repo "$url" "$dir" "$branch"
}

if [ -n "${CI:-}" ] || [ -n "${GITLAB_CI:-}" ]; then
    exit 0 # CI 环境，不参与本地开发者的自动 clone
fi

intranet_mirror_down && exit 0 # 内网镜像都连不上，跳过本来就大概率失败的 SSH 探测

for entry in "${REPOS[@]}"; do
    IFS='|' read -r name url dir branch <<<"$entry"
    download_one "$name" "$url" "$dir" "$branch"
done

exit 0 # 任何失败都不应该拖垮构建，静默跳过即可
