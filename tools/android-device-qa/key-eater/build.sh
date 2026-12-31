#!/usr/bin/env bash
# Builds the keyboard app of the test without Gradle, signed with a key made here: build.sh <apk>
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); out=$(realpath -m "$1"); sdk=${ANDROID_HOME:-/usr/local/lib/android/sdk}; work=$(mktemp -d)
tools=$(ls -d "$sdk"/build-tools/3* | sort -V | tail -1); jar=$(ls -d "$sdk"/platforms/android-3[0-9]/android.jar | sort -V | tail -1)
"$tools/aapt2" compile --dir "$here/res" -o "$work/res.zip"
"$tools/aapt2" link -o "$work/a.apk" -I "$jar" --manifest "$here/AndroidManifest.xml" "$work/res.zip"
javac -source 11 -target 11 -classpath "$jar" -d "$work/classes" "$here/KeyEater.java" 2>&1 | grep -v warning || true
"$tools/d8" --min-api 26 --lib "$jar" --output "$work" $(find "$work/classes" -name '*.class'); (cd "$work" && zip -q a.apk classes.dex)
"$tools/zipalign" -f 4 "$work/a.apk" "$work/b.apk"
keytool -genkeypair -keystore "$work/key.jks" -storepass throwaway -alias p -keyalg RSA -keysize 2048 -validity 2 -dname CN=probe 2>/dev/null
"$tools/apksigner" sign --ks "$work/key.jks" --ks-pass pass:throwaway --out "$out" "$work/b.apk"
