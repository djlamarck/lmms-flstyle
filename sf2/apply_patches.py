#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Copia os fontes originais do Sf2Player e do MidiImport (LMMS 34aab9f) para uma pasta de saida e
aplica os remendos que fazem os dois usarem flDefaultSf2() em vez de ConfigManager::sf2File().

Motivo: no LMMS compilado sem FluidSynth, ConfigManager::sf2File() e o membro m_sf2File NAO existem no
objeto real. Compilar os plugins com LMMS_HAVE_FLUIDSYNTH ligado faria o plugin ler memoria fora do objeto."""
import re, shutil, sys
from pathlib import Path

lmms, out = Path(sys.argv[1]), Path(sys.argv[2])
for name in ("Sf2Player", "MidiImport"):
    shutil.copytree(lmms / "plugins" / name, out / name, dirs_exist_ok=True)

def patch(path, subs):
    s = path.read_text(encoding="utf-8")
    for pattern, repl, regex in subs:
        new, n = (re.subn(pattern, repl, s, flags=re.S) if regex else (s.replace(pattern, repl), s.count(pattern)))
        if n == 0:
            sys.exit(f"remendo nao se aplicou em {path.name}: {pattern[:50]!r}")
        s = new
    path.write_text(s, encoding="utf-8")

INC = '#include "flsf2default.h"\n'

# --- Sf2Player: ao criar um instrumento novo, carrega o SoundFont padrao
patch(out / "Sf2Player" / "Sf2Player.cpp", [
    ('#include "ConfigManager.h"\n', '#include "ConfigManager.h"\n' + INC, False),
    ("loadFile(ConfigManager::inst()->sf2File());", "loadFile(flDefaultSf2());", False),
])

# --- MidiImport: usa o Sf2 Player quando ha SoundFont; mensagem propria quando nao ha
NOVA_MSG = (
    '#if 1\n'
    '\tif (gui::getGUI() != nullptr && flDefaultSf2().isEmpty())\n'
    '\t{\n'
    '\t\tQMessageBox::information(gui::getGUI()->mainWindow(),\n'
    '\t\t\ttr("Setup incomplete"),\n'
    '\t\t\ttr("Nenhum SoundFont General MIDI foi encontrado, ent\\u00e3o nenhum som tocar\\u00e1 ap\\u00f3s importar este arquivo MIDI. "\n'
    '\t\t\t\t"Instale um (por exemplo: sudo apt install fluid-soundfont-gm), ou coloque um arquivo .sf2 em "\n'
    '\t\t\t\t"~/Documents/lmms/samples/soundfonts/, ou defina LMMS_SF2=/caminho/arquivo.sf2, e tente de novo."));\n'
    '\t}\n'
    '#else\n'
)
patch(out / "MidiImport" / "MidiImport.cpp", [
    ('#include "MidiImport.h"\n', '#include "MidiImport.h"\n' + INC, False),
    (r'#ifdef LMMS_HAVE_FLUIDSYNTH\n\tif \(gui::getGUI\(\) != nullptr && ConfigManager::inst\(\)->sf2File\(\)\.isEmpty\(\)\).*?#else\n', NOVA_MSG.replace('\\', '\\\\'), True),
    ("#ifdef LMMS_HAVE_FLUIDSYNTH", "#if 1", False),
    ("ConfigManager::inst()->sf2File()", "flDefaultSf2()", False),
])
print("remendos aplicados em", out)
