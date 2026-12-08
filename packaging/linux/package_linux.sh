#!/bin/sh
# pack with linuxdeploy: deps come from ldd so the app is never executed.

out=$(pwd)
APP="LibreSprite"
ARCH="$(uname -m)"

chmod +x libresprite

mkdir -p LibreSprite/usr/bin
cp libresprite LibreSprite/usr/bin/
cp -r data LibreSprite/usr/bin/data

cp ../../desktop/libresprite.desktop LibreSprite/
cp ../../desktop/icons/hicolor/256x256/apps/libresprite.png LibreSprite/libresprite.png

wget "https://github.com/linuxdeploy/linuxdeploy/releases/download/continuous/linuxdeploy-$ARCH.AppImage" -O linuxdeploy
chmod +x ./linuxdeploy
./linuxdeploy --appimage-extract-and-run \
  --appdir LibreSprite \
  -e LibreSprite/usr/bin/libresprite \
  -d LibreSprite/libresprite.desktop \
  -i LibreSprite/libresprite.png \
  --output appimage

mv "$APP"-"$ARCH".AppImage "$out"/"$APP"-anylinux-"$ARCH".AppImage
