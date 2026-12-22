#!/usr/bin/env zsh
set -euo pipefail

WS="/Users/jake/Library/Application Support/Claude/scratch-workspaces/1f39844f-2944-4738-b416-dc195bdd5422/ebf00529-d266-40de-8521-5769a4cee0b2/scratch-2026-12-21-b00360"
SCRATCH="/Users/jake/.gemini/antigravity/brain/671bd1e7-445a-4489-9725-3e6b3c58a50a/scratch"
REPO="$WS/mc_v831/irongingot"
BIN="$WS/mc_v831/irongingot_v831"
ACTION="${1:-all}"

if [[ "$ACTION" == "build" || "$ACTION" == "all" ]]; then
  echo "[build] Compiling irongingot_v831..."
  cd "$REPO"
  SRCS=(
    src/*.c src/noise/*.c
    src/cubiomes/biomenoise.c src/cubiomes/biomes.c src/cubiomes/finders.c
    src/cubiomes/generator.c src/cubiomes/layers.c src/cubiomes/noise.c
    src/cubiomes/quadbase.c src/cubiomes/util.c
    third_party/zlib/adler32.c third_party/zlib/compress.c third_party/zlib/crc32.c
    third_party/zlib/deflate.c third_party/zlib/gzclose.c third_party/zlib/gzlib.c
    third_party/zlib/gzread.c third_party/zlib/gzwrite.c third_party/zlib/infback.c
    third_party/zlib/inffast.c third_party/zlib/inflate.c third_party/zlib/inftrees.c
    third_party/zlib/trees.c third_party/zlib/uncompr.c third_party/zlib/zutil.c
  )
  # Compile cJSON without -ffast-math for IEEE NaN/Inf safety
  zig cc -target arm-linux-musleabihf -mcpu=cortex_a7 -O2 -c third_party/cjson/cJSON.c -o "$SCRATCH/cJSON.o"
  zig cc -target arm-linux-musleabihf -mcpu=cortex_a7 -O3 -ffast-math -static -s \
    -D_GNU_SOURCE -Iinclude -Isrc/cubiomes -Ithird_party/cjson -Ithird_party/zlib \
    "${SRCS[@]}" "$SCRATCH/cJSON.o" -lm -lpthread -o "$BIN"
  ls -lh "$BIN"
  shasum -a 256 "$BIN"
fi

if [[ "$ACTION" == "deploy" || "$ACTION" == "all" ]]; then
  echo "[deploy] Stopping running irongingot..."
  adb shell 'killall -TERM irongingot 2>/dev/null || true; sleep 1; killall -9 irongingot 2>/dev/null || true'
  LOCAL_SHA="$(shasum -a 256 "$BIN" | awk '{print $1}')"
  REMOTE_SHA="$(adb shell 'sha256sum /mnt/UDISK/mc/irongingot 2>/dev/null | awk "{print \$1}"' | tr -d '\r\n')"
  if [[ "$LOCAL_SHA" != "$REMOTE_SHA" ]]; then
    echo "[deploy] Pushing via 256 KB verified chunks..."
    CHUNK_DIR="$SCRATCH/mc_chunks"
    rm -rf "$CHUNK_DIR" && mkdir -p "$CHUNK_DIR"
    split -b 262144 "$BIN" "$CHUNK_DIR/part_"
    adb shell 'rm -rf /tmp/mc_up && mkdir -p /tmp/mc_up'
    for f in "$CHUNK_DIR"/part_*; do
      bn="$(basename "$f")"
      local_sz="$(wc -c < "$f" | tr -d ' ')"
      ok=0
      for try in 1 2 3; do
        adb push "$f" "/tmp/mc_up/$bn" >/dev/null
        remote_sz="$(adb shell "wc -c < /tmp/mc_up/$bn" | tr -d '\r\n ')"
        if [[ "$local_sz" == "$remote_sz" ]]; then ok=1; break; fi
        echo "  retry $bn ($remote_sz != $local_sz)"
      done
      [[ "$ok" == "1" ]] || { echo "FAILED pushing $bn"; exit 1; }
    done
    adb shell 'cat /tmp/mc_up/part_* > /tmp/irongingot.new && chmod +x /tmp/irongingot.new && rm -rf /tmp/mc_up'
    NEW_SHA="$(adb shell 'sha256sum /tmp/irongingot.new | awk "{print \$1}"' | tr -d '\r\n')"
    if [[ "$NEW_SHA" != "$LOCAL_SHA" ]]; then
      echo "SHA MISMATCH: $NEW_SHA != $LOCAL_SHA"
      exit 1
    fi
    adb shell 'mv /tmp/irongingot.new /mnt/UDISK/mc/irongingot && sync'
    echo "[deploy] Verified SHA-256: $NEW_SHA"
  else
    echo "[deploy] Binary unchanged ($LOCAL_SHA)"
  fi
fi

if [[ "$ACTION" == "restore-world" || "$ACTION" == "all" ]]; then
  echo "[world] Restoring clean world_backup_before_bench.json..."
  adb push "$SCRATCH/world_backup_before_bench.json" /mnt/UDISK/mc/world.json >/dev/null
fi
