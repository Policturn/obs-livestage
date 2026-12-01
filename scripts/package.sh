#!/usr/bin/env bash
# 打包：把编译好的插件和数据文件打成一个 zip，解压进 OBS 安装目录即可使用。
#   产物：dist/obs-livestage-<版本>-windows-x64.zip（旁边有 .sha256）
#   先编译：cmake --build build_x64 --config RelWithDebInfo
#   需要 7-Zip：默认按 "C:\Program Files\7-Zip\7z.exe" 找，可以用环境变量 SEVENZ 指定
set -euo pipefail

SRC="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$SRC/build_x64/RelWithDebInfo"
SEVENZ="${SEVENZ:-/c/Program Files/7-Zip/7z.exe}"

# buildspec.json 里依赖也带 version，插件自己的排在最后一个
VERSION="$(sed -n 's/.*"version": *"\([0-9][0-9.]*\)".*/\1/p' "$SRC/buildspec.json" | tail -1)"

[ -f "$BUILD/obs-livestage.dll" ] || { echo "还没编译：cmake --build build_x64 --config RelWithDebInfo"; exit 1; }
[ -x "$SEVENZ" ] || { echo "找不到 7z：$SEVENZ（用环境变量 SEVENZ 指定路径）"; exit 1; }
[ -n "$VERSION" ] || { echo "buildspec.json 里读不到版本号"; exit 1; }

NAME="obs-livestage-$VERSION-windows-x64"
OUT_DIR="$SRC/dist"
STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT

# 目录结构和 OBS 的安装目录一致：整个解压进去就行。
# 这是 OBS 一直在用的插件位置（obs-plugins\64bit），OBS 33.0.1 实测仍然从这里加载。
PLUGIN="$STAGE/data/obs-plugins/obs-livestage"
mkdir -p "$STAGE/obs-plugins/64bit" "$PLUGIN"
cp "$BUILD/obs-livestage.dll" "$STAGE/obs-plugins/64bit/"
cp -r "$SRC/data/." "$PLUGIN/"
cp "$SRC/LICENSE" "$PLUGIN/"

# 安装说明：带 BOM 的 UTF-8，记事本打开直接是中文；文件名用 ASCII，免得解压工具乱码
printf '\xEF\xBB\xBF' > "$PLUGIN/INSTALL.txt"
sed "s/@VERSION@/$VERSION/g" "$SRC/scripts/package-install.txt" >> "$PLUGIN/INSTALL.txt"

mkdir -p "$OUT_DIR"
rm -f "$OUT_DIR/$NAME.zip" "$OUT_DIR/$NAME.zip.sha256"
(cd "$STAGE" && "$SEVENZ" a -tzip -mx=9 -bd -bso0 -bsp0 "$OUT_DIR/$NAME.zip" obs-plugins data)
(cd "$OUT_DIR" && sha256sum "$NAME.zip" > "$NAME.zip.sha256")

echo "打包完成：$OUT_DIR/$NAME.zip"
echo "大小：$(du -h "$OUT_DIR/$NAME.zip" | cut -f1)   文件数：$("$SEVENZ" l -ba "$OUT_DIR/$NAME.zip" | grep -vc "D....")"
echo "SHA-256：$(cut -d' ' -f1 "$OUT_DIR/$NAME.zip.sha256")"
