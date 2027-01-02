#!/usr/bin/env bash
# On a throwaway Linux machine with KVM (a GitHub-hosted one): downloads an Android system image from Google,
# starts it, and runs the app against this repository's server code and the stand-in Host.
#   API=34 bash tools/android-device-qa/emulator.sh <app.apk> <output folder>
set -euo pipefail
[ "${MULTITAP_THROWAWAY_MACHINE:-}" = yes ] || { echo 'Set MULTITAP_THROWAWAY_MACHINE=yes on a machine made for this.'; exit 2; }
apk=$(realpath "$1"); mkdir -p "$2"; out=$(realpath "$2"); here=$(cd "$(dirname "$0")" && pwd); api=${API:-34}; image=${IMAGE:-google_apis}
sdk=${ANDROID_HOME:-/usr/local/lib/android/sdk}; export ANDROID_HOME=$sdk PATH="$sdk/cmdline-tools/latest/bin:$sdk/platform-tools:$sdk/emulator:$PATH"
# avdmanager and the emulator look in different places unless told.
export ANDROID_USER_HOME="$HOME/.android" ANDROID_AVD_HOME="$HOME/.android/avd"; mkdir -p "$ANDROID_AVD_HOME"
# Drawn by the machine's own graphics library (Mesa, on the processor) for a screen that is only in memory. The emulator's own
# software drawing (swiftshader_indirect) ended the emulator itself by a segmentation fault as soon as the list had a desktop
# that is off (12-27, API 31, 34 and 36), and its ANGLE modes when the app opened. Without Vulkan: with it the emulator ended once (12-20).
export GPU=${GPU:-host}; args=${EMULATOR_ARGS--feature -Vulkan}
if [ "$GPU" = host ] && [ -z "${DISPLAY:-}" ]; then
  command -v Xvfb > /dev/null || { echo 'Install xvfb and the Mesa libraries first.'; exit 2; }
  Xvfb :7 -screen 0 1280x1024x24 +extension GLX > "$out/xvfb.log" 2>&1 & screen=$!
  export DISPLAY=:7; sleep 2; kill -0 $screen 2>/dev/null || { cat "$out/xvfb.log"; exit 1; }
fi
package="system-images;android-$api;$image;x86_64"
# `yes` ends with a broken pipe when sdkmanager has its answers.
(yes 2>/dev/null || true) | sdkmanager --licenses > /dev/null
sdkmanager --install emulator platform-tools "$package" > "$out/sdkmanager.log" 2>&1 || { tail -20 "$out/sdkmanager.log"; exit 1; }
echo no | avdmanager create avd --force --name probe --package "$package" --device pixel_6 > "$out/avdmanager.log" 2>&1
# The avdmanager on GitHub's machines (12.0) cannot read a number like 36.1 and writes target=android-0. The emulator then leaves out what such an
# Android needs, and every program that reads the screen ends, Android's own among them ("!rcEnc->featureInfo()->hasReadColorBufferDma", 12-31).
grep -H '^target=' "$ANDROID_AVD_HOME/probe.ini" "$ANDROID_AVD_HOME/probe.avd/config.ini" >> "$out/avdmanager.log" || true
for f in "$ANDROID_AVD_HOME/probe.ini" "$ANDROID_AVD_HOME/probe.avd/config.ini"; do sed -i '/^target=/d' "$f"; echo "target=android-$api" >> "$f"; done
# From Android 36.1 on nothing can be installed in the space an emulator gets by itself ("not enough space", 12-31).
echo 'disk.dataPartition.size=8G' >> "$ANDROID_AVD_HOME/probe.avd/config.ini"
# SOUND=keeps|ends: the desktop sounds all the time (host.mjs, PROBE_SOUND), and what the emulator plays goes into a file as it is played
# (run.mjs, `sizeSound`). Needs PROBE_OPUS, the folder in which npm put opusscript. Its output to a PulseAudio server did not start on
# GitHub's machines, whatever that server allowed (01-02, "Failed to initialize PA context").
quiet=-no-audio
if [ -n "${SOUND:-}" ]; then export PROBE_SOUND=$SOUND SOUND_FILE=$out/played.wav QEMU_AUDIO_DRV=wav QEMU_WAV_PATH=$out/played.wav QEMU_WAV_FREQUENCY=48000; quiet=; fi
ulimit -c unlimited; sudo sysctl -q -w kernel.core_pattern=/tmp/core.%e.%p || true
emulator -avd probe -no-window $quiet -no-boot-anim -no-snapshot -gpu "$GPU" $args -memory 4096 -cores 4 > "$out/emulator.log" 2>&1 &
emulator=$!
trap 'kill $emulator ${host:-} ${screen:-} 2>/dev/null || true' EXIT
sleep 5; kill -0 $emulator 2>/dev/null || { echo 'the emulator ended:'; cat "$out/emulator.log"; exit 1; }
timeout 300 adb wait-for-device
if [ -n "${SOUND:-}" ] && grep "audio driver" "$out/emulator.log"; then echo 'the emulator has no sound'; exit 1; fi
for _ in $(seq 1 150); do [ "$(adb shell getprop sys.boot_completed 2>/dev/null | tr -d '\r')" = 1 ] && break; kill -0 $emulator || { tail -30 "$out/emulator.log"; exit 1; }; sleep 2; done
[ "$(adb shell getprop sys.boot_completed | tr -d '\r')" = 1 ] || { echo 'the emulator did not start'; exit 1; }
for a in window_animation_scale transition_animation_scale animator_duration_scale; do adb shell settings put global $a 0; done
adb shell settings put system screen_off_timeout 1800000
# The emulator's own home screen can be too slow right after the start; its "isn't responding" window would
# cover the app. The app's own crashes and hangs are read from the system's log.
adb shell settings put global hide_error_dialogs 1
adb shell input keyevent 82
# A keyboard app that keeps the letters, for the test of a real keyboard (`gameKeys`).
bash "$here/key-eater/build.sh" "$out/key-eater.apk"; export KEY_EATER=$out/key-eater.apk
PROBE_DRIVES=yes node "$here/host.mjs" "$out" http://10.0.2.2:8080 > "$out/host.log" 2>&1 & host=$!
for _ in $(seq 1 50); do curl -fsS http://127.0.0.1:8081/state > /dev/null 2>&1 && break; sleep 0.2; done
node "$here/run.mjs" "$apk" "$out" ${STEPS:+--only=$STEPS} || {
  failed=$?
  # The emulator of API 34 ended by itself now and then (12-20): what the system says about it.
  if ! kill -0 $emulator 2>/dev/null; then wait $emulator && ended=0 || ended=$?; { echo "the emulator ended with $ended"; sudo dmesg | tail -15; free -m
    core=$(ls -t /tmp/core.* 2>/dev/null | head -1); if [ -n "$core" ]; then sudo apt-get install -y -qq gdb > /dev/null 2>&1; program=$(file "$core" | sed -n "s/.*execfn: '\([^']*\)'.*/\1/p"); timeout 240 gdb -batch -ex 'bt 40' -ex 'info sharedlibrary' "$program" "$core" 2>&1 | grep -E '^#|signal|^0x' | cut -c1-220; fi
  } | tee "$out/emulator-end.txt"; fi
  exit $failed
}
