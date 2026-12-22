#!/bin/bash

#./t.sh "https://163.com" "https://baidusdfdsf.com" | cut -d',' -f1

# https://ai.b-bug.org/k230/downloads/dl
# https://download.kendryte.com/k230/downloads/dl

URL1="${1:-https://ai.b-bug.org/k230/downloads/dl}"
URL2="${2:-https://download.kendryte.com/k230/downloads/dl}"

# 每次 make（哪怕只是 make help）都会把这个脚本的结果 export 给子进程，之前是每次都
# 真的各下载一次 3 MiB 探测两个镜像站，几秒到十几秒。这里加个短 TTL 缓存：结果有效期
# 内直接复用，不重新探测。可用 FAST_URL_CACHE_TTL_MIN 覆盖（分钟，0 表示不缓存）。
ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
CACHE_FILE="$ROOT_DIR/output/.cache/fast_url_site"
# URL1 本身是否可访问单独缓存一份，供 tools/fetch_docs_test.sh 复用，判断要不要
# 干脆跳过内网 git 探测（避免跟 "最终选哪个镜像" 的逻辑掺在一起导致误判）。
URL1_REACHABLE_CACHE="$ROOT_DIR/output/.cache/url1_reachable"
CACHE_TTL_MIN="${FAST_URL_CACHE_TTL_MIN:-1440}"

if [ "$CACHE_TTL_MIN" != "0" ] && [ -n "$(find "$CACHE_FILE" -mmin "-$CACHE_TTL_MIN" 2>/dev/null)" ]; then
    cat "$CACHE_FILE"
    exit 0
fi

emit() {
    echo "$1"
    if [ "$CACHE_TTL_MIN" != "0" ]; then
        mkdir -p "$(dirname "$CACHE_FILE")"
        echo "$1" >"$CACHE_FILE"
    fi
}

# 用首字节延迟选镜像不靠谱：延迟低不代表吞吐高。改成实测下载 3 MiB 的吞吐（字节/秒）。
# 探测对象固定用 gcc 工具链压缩包（两个镜像站都有，且远大于 3 MiB），用 Range 只取前 3 MiB。
PROBE_PATH="gcc/Xuantie-900-gcc-linux-6.6.0-glibc-x86_64-V3.0.2-20250410.tar.gz"
PROBE_BYTES=$((3 * 1024 * 1024))

test_url() {
    url="$1/$PROBE_PATH"

    response=$(curl -L -o /dev/null -s -w "%{http_code}|%{speed_download}" \
                   -A "Mozilla/5.0" --connect-timeout 5 --max-time 15 \
                   --range "0-$((PROBE_BYTES - 1))" "$url" 2>/dev/null)
    http_code="${response%|*}"
    speed_val="${response#*|}"

    # Range 请求成功是 206；完整 200 也认（服务器不支持 Range 时退化成整档下载）
    if { [ "$http_code" = "206" ] || [ "$http_code" = "200" ]; } 2>/dev/null; then
        echo "$speed_val|1"
    else
        echo "failed|0"
    fi
}







result1=$(test_url "$URL1")
SPD1=$(echo "$result1" | cut -d'|' -f1)
count1=$(echo "$result1" | cut -d'|' -f2)

if [ "$CACHE_TTL_MIN" != "0" ]; then
    mkdir -p "$(dirname "$URL1_REACHABLE_CACHE")"
    { [ "$SPD1" != "failed" ] && echo 1 || echo 0; } >"$URL1_REACHABLE_CACHE"
fi

if [ "$SPD1" = "failed" ]; then
    emit "${URL2},${URL1} failed"
    exit 0
fi


result2=$(test_url "$URL2")
SPD2=$(echo "$result2" | cut -d'|' -f1)
count2=$(echo "$result2" | cut -d'|' -f2)

if [ "$SPD2" = "failed" ]; then
    emit "${URL1}, ${URL2} failed"
    exit 0
fi



# 吞吐（字节/秒）越大越好，跟原来比延迟的方向相反
RESULT=$(echo "$SPD1 > $SPD2" | bc -l)
if [ "$RESULT" -eq 1 ]; then
    emit "${URL1},${count1},${SPD1},${count2},${SPD2}"
else
    emit "${URL2},${count1},${SPD1},${count2},${SPD2}"
fi
