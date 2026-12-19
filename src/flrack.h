// SPDX-License-Identifier: GPL-2.0-or-later
// Interface interna entre flaudio.cpp / flstyle.cpp, o drop no Pattern
// Editor nativo e o transporte/gravação vocal estilo FL Studio (flrack.cpp).
#pragma once

#include <QStringList>

class QWidget;

// Pattern Editor / Step Sequencer nativo: adiciona os arquivos como canais
// (InstrumentTrack + AudioFileProcessor com clipes de passos) no PatternStore.
void flpatternDropFiles(const QStringList& paths);

void flrackInit();
void flrackSelfTest();

// Transporte FL (PAT/SONG, Stop/Play/Record, Arm, Monitor) e gravação vocal.
void fltransportInit();
void fltransportSelfTest();
bool fltransportVocalVisible();
void fltransportShowVocalWindow(bool show);
bool fltransportIsRecording();
void fltransportStopEverything();
