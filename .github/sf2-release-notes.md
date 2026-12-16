# LMMS 1.3.0-alpha com SoundFont2 (SF2 / FluidSynth)

AppImage x86_64 do LMMS 1.3.0-alpha (commit `34aab9f`) compilado com `-DWANT_SF2=ON` e
FluidSynth 2.2+ encontrado pelo CMake, para tocar bancos `.sf2`, instrumentos General MIDI e
arquivos MIDI importados.

## O que muda

- O plugin `sf2player` (SoundFont2) é compilado e traz o `libfluidsynth` empacotado dentro do AppImage.
- O aviso "Você não compilou o LMMS com suporte para o tocador SoundFont2" deixa de aparecer na
  importação de MIDI.
- Todo o resto é o mesmo LMMS 1.3.0-alpha que você já usava (mesma revisão `34aab9f`).

## Como usar

```bash
chmod +x LMMS-*-sf2-x86_64.AppImage
./LMMS-*-sf2-x86_64.AppImage
```

Ao importar um MIDI, o LMMS pergunta pelo banco `.sf2` (por exemplo um General MIDI como
`FluidR3_GM.sf2`). Escolha o arquivo e os canais MIDI tocam pelo FluidSynth.

## Verificação

```bash
./LMMS-*-sf2-x86_64.AppImage --appimage-extract
ldd squashfs-root/usr/lib/lmms/libsf2player.so | grep fluidsynth
```

## Código-fonte

LMMS: https://github.com/LMMS/lmms (GPL-2.0-or-later, commit `34aab9f`).
O workflow que gera este AppImage está em `.github/workflows/lmms-sf2-appimage.yml`.
