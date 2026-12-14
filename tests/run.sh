#!/usr/bin/env bash
# Testa o núcleo de áudio (BPM, stretch, pitch, ganho, fades).
# Uso: tests/run.sh /caminho/para/lmms/share/lmms/samples   (as amostras do LMMS trazem o BPM no nome)
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
SAMPLES="${1:?informe a pasta de amostras do LMMS (share/lmms/samples)}"
# shellcheck disable=SC2046
g++ -std=c++20 -O2 -I"$HERE/src" "$HERE/tests/dsptest.cpp" "$HERE/src/fldsp.cpp" -o "$HERE/.dsptest" $(pkg-config --cflags --libs rubberband sndfile)
"$HERE/.dsptest" "$SAMPLES"
