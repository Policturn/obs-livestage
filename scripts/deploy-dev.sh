#!/usr/bin/env bash
# livestage 开发部署：拷贝产物到 Steam OBS（旧布局生效于 32.x，新布局预铺给 33+）
set -e
SRC="$(cd "$(dirname "$0")/.." && pwd)"
OBS="G:/steam/steamapps/common/OBS Studio"
BUILD="$SRC/build_x64/RelWithDebInfo"

[ -f "$BUILD/obs-livestage.dll" ] || { echo "先编译: cmake --build --preset windows-x64"; exit 1; }

# 旧布局（OBS 28–32 生效）
cp "$BUILD/obs-livestage.dll" "$OBS/obs-plugins/64bit/"
mkdir -p "$OBS/data/obs-plugins/obs-livestage"
cp -r "$SRC/data/." "$OBS/data/obs-plugins/obs-livestage/"

# 新布局（OBS 33+ 生效，旧版会无视）
mkdir -p "$OBS/plugins/obs-livestage"
cp "$BUILD/obs-livestage.dll" "$OBS/plugins/obs-livestage/"
rm -rf "$OBS/plugins/obs-livestage/data"
cp -r "$SRC/data" "$OBS/plugins/obs-livestage/data"

echo "部署完成: $OBS"
