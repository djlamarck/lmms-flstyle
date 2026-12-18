#!/usr/bin/env bash
# Compila uma libfluidsynth MINIMA (so o sintetizador) para acompanhar libsf2player.so.
#
# Por que: a libfluidsynth da distribuicao liga todos os drivers de audio (SDL2, PipeWire, JACK, PulseAudio,
# readline, libinstpatch...), o que quebra o plugin em maquinas sem essas bibliotecas. O LMMS so usa o
# sintetizador, sem driver nenhum. Esta versao depende apenas de glib, libsndfile e libc/libstdc++.
set -euo pipefail

FS_VERSION="2.3.4"   # mesma versao das distribuicoes (API/ABI libfluidsynth.so.3)
HERE="$(cd "$(dirname "$0")/.." && pwd)"
WORK="${WORK:-$HERE/.build}"
OUT="${OUT:-$HERE}"

for cmd in cmake make g++ curl tar pkg-config; do
	command -v "$cmd" >/dev/null || { echo "faltando o programa: $cmd" >&2; exit 1; }
done
for pkg in glib-2.0 sndfile; do
	pkg-config --exists "$pkg" || { echo "faltando: $pkg (Ubuntu/Zorin: sudo apt install cmake libglib2.0-dev libsndfile1-dev)" >&2; exit 1; }
done

mkdir -p "$WORK/fluidsynth"
if [ ! -f "$WORK/fluidsynth/src/CMakeLists.txt" ]; then
	echo "Baixando o FluidSynth $FS_VERSION..."
	mkdir -p "$WORK/fluidsynth/src"
	curl -fsSL "https://codeload.github.com/FluidSynth/fluidsynth/tar.gz/refs/tags/v$FS_VERSION" | tar xz -C "$WORK/fluidsynth/src" --strip-components=1
fi

cmake -S "$WORK/fluidsynth/src" -B "$WORK/fluidsynth/build" -DCMAKE_BUILD_TYPE=Release \
	-Denable-alsa=OFF -Denable-aufile=OFF -Denable-dbus=OFF -Denable-jack=OFF -Denable-ladspa=OFF \
	-Denable-libinstpatch=OFF -Denable-midishare=OFF -Denable-network=OFF -Denable-oss=OFF -Denable-dsound=OFF \
	-Denable-waveout=OFF -Denable-opensles=OFF -Denable-oboe=OFF -Denable-pulseaudio=OFF -Denable-pipewire=OFF \
	-Denable-portaudio=OFF -Denable-readline=OFF -Denable-sdl2=OFF -Denable-openmp=OFF -Denable-lash=OFF \
	-Denable-coreaudio=OFF -Denable-coremidi=OFF -Denable-systemd=OFF -Denable-winmidi=OFF \
	-Denable-libsndfile=ON -Denable-threads=ON >/dev/null
cmake --build "$WORK/fluidsynth/build" --target libfluidsynth -j"$(nproc)"

cp -a "$WORK/fluidsynth/build/src/libfluidsynth.so.3.2.2" "$OUT/"
ln -sf libfluidsynth.so.3.2.2 "$OUT/libfluidsynth.so.3"
echo "Pronto: $OUT/libfluidsynth.so.3 (-> libfluidsynth.so.3.2.2)"
