#!/usr/bin/env bash
# Compila libsf2player.so e libmidiimport.so (com suporte a SoundFont2) para o LMMS 1.3.0-alpha (34aab9f),
# SEM recompilar o nucleo do LMMS. Veja apply_patches.py para o motivo dos remendos.
set -euo pipefail

LMMS_COMMIT="34aab9f"
HERE="$(cd "$(dirname "$0")/.." && pwd)"
WORK="${WORK:-$HERE/.build}"
OUT="${OUT:-$HERE}"

for cmd in g++ curl tar python3 moc uic rcc pkg-config; do
	command -v "$cmd" >/dev/null || { echo "faltando o programa: $cmd" >&2; exit 1; }
done
for pkg in Qt5Widgets Qt5Xml fluidsynth samplerate; do
	pkg-config --exists "$pkg" || {
		echo "faltando o pacote de desenvolvimento: $pkg" >&2
		echo "Ubuntu/Zorin: sudo apt install g++ qtbase5-dev qtbase5-dev-tools libfluidsynth-dev libsamplerate0-dev libsndfile1-dev" >&2
		exit 1
	}
done

mkdir -p "$WORK/gen" "$WORK/lmms"
if [ ! -f "$WORK/lmms/include/Song.h" ]; then
	echo "Baixando o codigo do LMMS ($LMMS_COMMIT)..."
	curl -fsSL "https://github.com/LMMS/lmms/archive/$LMMS_COMMIT.tar.gz" | tar xz -C "$WORK/lmms" --strip-components=1
fi

# portsmf (leitura de MIDI) e um submodulo do git e nao vem no tarball: baixa a revisao que o LMMS fixa
PORTSMF_COMMIT="081261bcfd8faca4cee8560010de34831c0dea97"
if [ ! -f "$WORK/lmms/plugins/MidiImport/portsmf/include/allegro.h" ]; then
	echo "Baixando o portsmf ($PORTSMF_COMMIT)..."
	mkdir -p "$WORK/lmms/plugins/MidiImport/portsmf"
	curl -fsSL "https://codeload.github.com/portsmf/portsmf/tar.gz/$PORTSMF_COMMIT" | tar xz -C "$WORK/lmms/plugins/MidiImport/portsmf" --strip-components=1
fi

# Cabecalhos gerados. IMPORTANTE: LMMS_HAVE_FLUIDSYNTH fica DESLIGADO, porque o executavel do LMMS foi
# compilado sem ele (o layout de ConfigManager muda com essa opcao).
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
cat > "$WORK/gen/plugin_export.h" <<'EOT'
#ifndef PLUGIN_EXPORT_H
#define PLUGIN_EXPORT_H
#define PLUGIN_EXPORT __attribute__((visibility("default")))
#endif
EOT

# Fontes dos dois plugins, ja remendados
P="$WORK/sf2src"
rm -rf "$P"; mkdir -p "$P"
python3 "$HERE/sf2/apply_patches.py" "$WORK/lmms" "$P"
cp "$HERE/sf2/flsf2default.h" "$P/"

QT="$(pkg-config --cflags Qt5Widgets Qt5Xml)"
# o moc so entende -I e -D (ele leria "-pthread" como "-p thread")
MOCFLAGS="$(pkg-config --cflags Qt5Widgets Qt5Xml fluidsynth samplerate | tr ' ' '\n' | grep -E '^-[ID]' | tr '\n' ' ')"
INC="-I$WORK/gen -I$WORK/lmms/include -I$P"
CXX="g++ -std=c++20 -O2 -fPIC -shared -fvisibility=hidden -w"

# ---------------- Sf2 Player
S="$P/Sf2Player"; B="$WORK/obj/sf2player"; mkdir -p "$B"
uic "$S/PatchesDialog.ui" -o "$B/ui_PatchesDialog.h"
for h in Sf2Player.h PatchesDialog.h; do
	# shellcheck disable=SC2086
	moc -DPLUGIN_NAME=sf2player $INC $MOCFLAGS -I"$S" -I"$B" "$S/$h" -o "$B/moc_${h%.h}.cpp"
done
{
	echo "<RCC>"; echo "	<qresource prefix=\"artwork/sf2player\">"
	for f in "$S"/*.png; do echo "		<file alias=\"$(basename "$f")\">$f</file>"; done
	echo "	</qresource>"; echo "</RCC>"
} > "$B/sf2player.qrc"
rcc --name sf2player "$B/sf2player.qrc" -o "$B/qrc_sf2player.cpp"
# shellcheck disable=SC2046,SC2086
$CXX -DPLUGIN_NAME=sf2player $INC $QT -I"$S" -I"$B" $(pkg-config --cflags fluidsynth samplerate) \
	"$S/Sf2Player.cpp" "$S/PatchesDialog.cpp" "$B/moc_Sf2Player.cpp" "$B/moc_PatchesDialog.cpp" "$B/qrc_sf2player.cpp" \
	-o "$OUT/libsf2player.so" $(pkg-config --libs Qt5Widgets Qt5Xml fluidsynth samplerate)

# ---------------- Importador de MIDI
S="$P/MidiImport"; B="$WORK/obj/midiimport"; mkdir -p "$B"
# shellcheck disable=SC2086
moc -DPLUGIN_NAME=midiimport $INC $MOCFLAGS -I"$S" "$S/MidiImport.h" -o "$B/moc_MidiImport.cpp"
# shellcheck disable=SC2046,SC2086
$CXX -DPLUGIN_NAME=midiimport $INC $QT -I"$S" -I"$S/portsmf/include" \
	"$S/MidiImport.cpp" "$S/portsmf/src/allegro.cpp" "$S/portsmf/src/mfmidi.cpp" "$S/portsmf/src/strparse.cpp" \
	"$S/portsmf/src/allegrosmfrd.cpp" "$S/portsmf/src/allegrord.cpp" "$B/moc_MidiImport.cpp" \
	-o "$OUT/libmidiimport.so" $(pkg-config --libs Qt5Widgets Qt5Xml)

echo "Pronto: $OUT/libsf2player.so e $OUT/libmidiimport.so"
