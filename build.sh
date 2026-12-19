#!/usr/bin/env bash
# Compila libflstyle.so para o LMMS 1.3.0-alpha (commit 34aab9f).
# Baixa os cabeçalhos do LMMS desse commit (só eles são usados) e gera os arquivos
# de configuração que o CMake do LMMS normalmente produz.
set -euo pipefail

LMMS_COMMIT="34aab9f"
HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="${WORK:-$HERE/.build}"
OUT="${OUT:-$HERE/libflstyle.so}"

for cmd in g++ curl tar pkg-config; do
	command -v "$cmd" >/dev/null || { echo "faltando o programa: $cmd" >&2; exit 1; }
done
for pkg in Qt5Widgets Qt5Xml rubberband sndfile samplerate libpulse-simple; do
	pkg-config --exists "$pkg" || {
		echo "faltando o pacote de desenvolvimento: $pkg" >&2
		echo "Ubuntu/Zorin: sudo apt install g++ qtbase5-dev librubberband-dev libsndfile1-dev libsamplerate0-dev libfftw3-dev libpulse-dev" >&2
		exit 1
	}
done

mkdir -p "$WORK/gen" "$WORK/lmms"
if [ ! -f "$WORK/lmms/include/Song.h" ]; then
	echo "Baixando o código do LMMS ($LMMS_COMMIT)..."
	curl -fsSL "https://github.com/LMMS/lmms/archive/$LMMS_COMMIT.tar.gz" | tar xz -C "$WORK/lmms" --strip-components=1
fi

# Opções do build original do LMMS 1.3.0-alpha (as mesmas que aparecem em `lmms --version`)
{
	echo "#define LMMS_BUILD_LINUX"
	echo "#define LMMS_HOST_X86_64"
	for o in ALSA JACK JACK_PRENAME WEAKJACK SNDFILE_MP3 OGGVORBIS OSS PULSEAUDIO VST SF_COMPLEVEL \
		PTHREAD_H UNISTD_H SYS_TYPES_H SYS_IPC_H SEMAPHORE_H SYS_TIME_H SYS_TIMES_H SYS_PRCTL_H \
		SCHED_H SYS_SOUNDCARD_H FCNTL_H SYS_IOCTL_H LOCALE_H; do
		echo "#define LMMS_HAVE_$o"
	done
} > "$WORK/gen/lmmsconfig.h"
cat > "$WORK/gen/lmmsversion.h" <<EOT
#define LMMS_VERSION "1.3.0-alpha.1.1022+$LMMS_COMMIT"
#define LMMS_PROJECT_COPYRIGHT "Copyright (c) 2008-2026 LMMS Developers"
#define LMMS_BUILD_OPTIONS ""
EOT
cat > "$WORK/gen/lmms_export.h" <<'EOT'
#ifndef LMMS_EXPORT_H
#define LMMS_EXPORT_H
#define LMMS_EXPORT __attribute__((visibility("default")))
#endif
EOT

echo "Compilando..."
# shellcheck disable=SC2046
g++ -std=c++20 -O2 -fPIC -shared -fvisibility=hidden -Wall -Wno-unused-function -Wno-unused-parameter \
	-I"$WORK/gen" -I"$WORK/lmms/include" $(pkg-config --cflags Qt5Widgets Qt5Xml libpulse-simple) \
	"$HERE/src/flstyle.cpp" "$HERE/src/flaudio.cpp" "$HERE/src/flrack.cpp" "$HERE/src/fldsp.cpp" \
	-Wl,-rpath,'$ORIGIN/..' -o "$OUT" $(pkg-config --libs Qt5Widgets Qt5Xml rubberband sndfile)
echo "Pronto: $OUT"
