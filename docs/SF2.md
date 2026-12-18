# SoundFont2 (SF2) e MIDI sem recompilar o LMMS

O LMMS 1.3.0-alpha (`34aab9f`) deste projeto foi compilado com `WANT_SF2=ON`, mas **sem o FluidSynth** instalado na hora
da compilação. Por isso o plugin Sf2 Player não existe e importar um MIDI mostra "Você não compilou o LMMS com suporte
para o tocador SoundFont2". Em vez de recompilar o LMMS inteiro, esta pasta (`sf2/`) compila só os dois plugins que
faltam e uma `libfluidsynth` mínima.

## Por que não basta ligar `LMMS_HAVE_FLUIDSYNTH` nos plugins

A opção muda o **layout de uma classe do núcleo** (`ConfigManager` ganha o membro `m_sf2File` e o getter `sf2File()`),
e a janela de Configurações só mostra "Default SF2" com ela ligada. Como o executável original foi compilado sem a
opção, um plugin compilado *com* ela leria memória fora do objeto real. Os plugins são compilados **sem** a opção e
`sf2/apply_patches.py` troca `ConfigManager::inst()->sf2File()` por `flDefaultSf2()` (`sf2/flsf2default.h`).

Consequência: a janela Edit > Settings continua sem o campo "Default SF2".

## Compilar

```bash
sudo apt install g++ cmake qtbase5-dev qtbase5-dev-tools libfluidsynth-dev libsamplerate0-dev libsndfile1-dev libglib2.0-dev
bash sf2/build-fluidsynth.sh   # libfluidsynth.so.3 mínima (só o sintetizador, sem drivers de áudio)
bash sf2/build-sf2.sh          # libsf2player.so e libmidiimport.so
```

A `libfluidsynth` da distribuição liga SDL2, PipeWire, JACK, PulseAudio, readline e libinstpatch; sem essas bibliotecas o
plugin não carrega. A versão mínima depende só de glib, libsndfile e libc/libstdc++.

## Instalar

Copie `libsf2player.so`, `libmidiimport.so` (substitui o original) e `libfluidsynth.so.3.2.2` (com o atalho
`libfluidsynth.so.3`) para `lib/lmms/` do LMMS. No AppImage, coloque a `libfluidsynth` em `usr/lib/` e os plugins em
`usr/lib/lmms/` (veja [EMPACOTAR-APPIMAGE.md](EMPACOTAR-APPIMAGE.md)).

## SoundFont

O módulo procura o SoundFont padrão nesta ordem:

1. variável de ambiente `LMMS_SF2=/caminho/arquivo.sf2`;
2. o primeiro `.sf2` de `~/Documents/lmms/samples/soundfonts/`;
3. SoundFonts comuns do sistema (`/usr/share/sounds/sf2/FluidR3_GM.sf2`, `default-GM.sf2`, `TimGM6mb.sf2`...).

```bash
sudo apt install fluid-soundfont-gm    # FluidR3_GM, ~130 MB
sudo apt install timgm6mb-soundfont    # leve, ~6 MB
```

Sem nenhum SoundFont, a importação de MIDI mostra um aviso explicando como resolver.

## O que foi testado

- Reproduzido o aviso original com o AppImage sem SF2; com os plugins novos, importar um MIDI (piano e baixo) cria
  duas trilhas Sf2 Player com o SoundFont carregado e o projeto renderiza áudio com energia nas notas esperadas.
- Todos os símbolos do LMMS usados pelos plugins existem no executável (checado com `nm`).

Não testado: bateria (canal 10), o SoundFont FluidR3_GM (o teste usou o TimGM6mb) e reprodução ao vivo.
