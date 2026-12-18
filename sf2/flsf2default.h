// SPDX-License-Identifier: GPL-2.0-or-later
// SoundFont padrao para o Sf2 Player e para a importacao de MIDI.
//
// O LMMS deste build foi compilado sem FluidSynth: o nucleo nao guarda o "Default SF2" e a janela de
// Configuracoes nao tem essa opcao. Por isso o SoundFont padrao e procurado aqui, nesta ordem:
//   1. variavel de ambiente LMMS_SF2=/caminho/arquivo.sf2
//   2. o primeiro .sf2 da pasta de SoundFonts do usuario (normalmente ~/Documents/lmms/samples/soundfonts/)
//   3. SoundFonts General MIDI comuns do sistema (pacotes fluid-soundfont-gm, timgm6mb-soundfont...)
#pragma once

#include <QDir>
#include <QFileInfo>
#include <QString>
#include <QStringList>

#include "PathUtil.h"

inline QString flDefaultSf2()
{
	const QString env = qEnvironmentVariable("LMMS_SF2");
	if (!env.isEmpty() && QFileInfo(env).isFile()) { return env; }

	auto firstSf2In = [](const QString& dir) -> QString {
		const QStringList l = QDir(dir).entryList({"*.sf2", "*.SF2"}, QDir::Files, QDir::Name);
		return l.isEmpty() ? QString() : QDir(dir).filePath(l.first());
	};

	const QString userDir = QDir::cleanPath(lmms::PathUtil::baseLocation(lmms::PathUtil::Base::UserSample)) + "/soundfonts";
	if (const QString f = firstSf2In(userDir); !f.isEmpty()) { return f; }

	for (const char* p : {"/usr/share/sounds/sf2/FluidR3_GM.sf2", "/usr/share/soundfonts/FluidR3_GM.sf2",
			 "/usr/share/sounds/sf2/default-GM.sf2", "/usr/share/soundfonts/default.sf2", "/usr/share/sounds/sf2/TimGM6mb.sf2"})
	{
		if (QFileInfo(p).isFile()) { return QString::fromUtf8(p); }
	}
	for (const char* d : {"/usr/share/sounds/sf2", "/usr/share/soundfonts"})
	{
		if (const QString f = firstSf2In(QString::fromUtf8(d)); !f.isEmpty()) { return f; }
	}
	return QString();
}
