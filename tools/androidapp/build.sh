#!/bin/sh
# Builds appstream.dex. Needs a JDK and an Android SDK (build-tools and a platform, 34 or newer): ANDROID_SDK=path
set -eu
cd "$(dirname "$0")"
BT=$(ls -d "${ANDROID_SDK:?set ANDROID_SDK}"/build-tools/* | tail -n1); JAR=$(ls "$ANDROID_SDK"/platforms/android-*/android.jar | tail -n1)
B=$(mktemp -d); trap 'rm -rf "$B"' EXIT
javac -nowarn --release 11 -cp "$JAR" -d "$B" src/AppStream.java
"$BT/d8" --release --min-api 31 --lib "$JAR" --output "$B" "$B"/*.class
cp "$B/classes.dex" "${1:-appstream.dex}"
