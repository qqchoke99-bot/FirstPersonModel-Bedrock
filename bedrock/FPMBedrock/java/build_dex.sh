#!/usr/bin/env bash
# Java -> classes.dex -> C header embedded in the .so
set -euo pipefail
cd "$(dirname "$0")/.."
SDK="${ANDROID_HOME:?set ANDROID_HOME}"
JAR=$(ls -d "$SDK"/platforms/android-*/android.jar | sort -V | tail -1)
D8=$(ls "$SDK"/build-tools/*/d8 | sort -V | tail -1)
rm -rf build-java && mkdir -p build-java/classes src/generated
javac --release 8 -classpath "$JAR" -d build-java/classes java/fpm/SettingsScreen.java
"$D8" --min-api 26 --lib "$JAR" --output build-java $(find build-java/classes -name '*.class')
{ echo 'static const unsigned char kDex[] = {'; od -An -v -tx1 build-java/classes.dex | sed 's/\([0-9a-f][0-9a-f]\)/0x\1,/g'; echo '};'; } > src/generated/dex.h
