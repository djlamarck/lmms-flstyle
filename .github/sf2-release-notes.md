# LMMS 1.3.0-alpha FLstyle2 com SoundFont2 (SF2 / FluidSynth)

AppImage x86_64 do LMMS 1.3.0-alpha (commit `34aab9f`) com o módulo **FLstyle2**
(`libflstyle.so` + Rubber Band + FFTW) e, novidade desta build, **SoundFont2**:
compilado com `-DWANT_SF2=ON`, FluidSynth 2.2+ encontrado pelo CMake e empacotado junto
(`libfluidsynth.so.3` + `libsf2player.so`).

## O que muda em relação ao `LMMS-1.3.0-alpha-FLstyle2-x86_64.AppImage`

- O plugin `sf2player` (SoundFont2) passa a existir e o `libmidiimport.so` é recompilado com
  `LMMS_HAVE_FLUIDSYNTH`.
- A importação de MIDI deixa de mostrar "Você não compilou o LMMS com suporte para o tocador
  SoundFont2" e já cria as tracks com o `sf2player`.
- Atalhos/recursos FL Studio do módulo FLstyle2 continuam iguais.
- Mesma revisão `34aab9f` (1.3.0-alpha.1.1022).

## Como usar

```bash
chmod +x LMMS-*-FLstyle2-sf2-x86_64.AppImage
./LMMS-*-FLstyle2-sf2-x86_64.AppImage
```

Ao importar um MIDI, o LMMS pede o banco `.sf2` (por exemplo um General MIDI como
`FluidR3_GM.sf2`). Escolha o arquivo e os canais tocam pelo FluidSynth.

## Verificação

```bash
./LMMS-*-FLstyle2-sf2-x86_64.AppImage --appimage-extract
ls squashfs-root/usr/lib/lmms | grep -E 'sf2player|flstyle'
ldd squashfs-root/usr/lib/lmms/libsf2player.so | grep fluidsynth
```

## Código-fonte

- LMMS: https://github.com/LMMS/lmms (GPL-2.0-or-later, commit `34aab9f`)
- Módulo FLstyle2: este repositório (`src/`, `build.sh`, GPL)
- Workflow que gera o AppImage: `.github/workflows/lmms-sf2-appimage.yml`
