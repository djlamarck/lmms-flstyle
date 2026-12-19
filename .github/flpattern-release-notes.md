# LMMS 1.3.0-alpha FLstyle + SoundFont2 (Pattern Editor / FLPattern)

AppImage x86_64 do LMMS 1.3.0-alpha (commit `34aab9f`) com o módulo **FLstyle**, SoundFont2
(SF2/FluidSynth) e as mudanças de sequenciamento estilo FL Studio.

## Novidades desta build

- **Pattern Editor nativo como sequencer**: arraste arquivo(s) de áudio para a janela do Pattern Editor
  (`Ctrl+2`, botão do topo ou `F6`). Cada arquivo vira um canal `InstrumentTrack + AudioFileProcessor`
  no padrão atual, com os botões de passos nativos de 16 passos. Não há janela separada de Channel Rack.
- **Drop no Song Editor preservado**: continua criando clipe linear em `SampleTrack` com detecção de BPM
  e diálogo de ajuste/editor de clipe.
- **Topo reorganizado**: barra compacta estilo FL Studio com as cores originais do LMMS, sem o laranja
  dos controles antigos. Inclui `PAT`/`SONG`, Stop/Play/Record, `ARM`, `MON`, medidor de nível, `VOCAL`,
  tempo/posição, editores, volume mestre e CPU.
- **Gravação vocal estilo FL Studio**: captura pelo microfone padrão via PulseAudio/PipeWire, WAV em
  `<amostras do usuário>/FL-style/recordings/`, inserção automática de `SampleTrack`/`SampleClip` no Song
  Editor, monitoração (`MON`) e armar gravação (`ARM`).
- **Atalhos anteriores mantidos**: `Ctrl+C/X/V/B` no Song Editor e `Ctrl+A/B` no Piano Roll.
- **SoundFont2**: `libsf2player.so`, `libmidiimport.so` e FluidSynth empacotados (importação de MIDI com SF2).

## Como usar

```bash
chmod +x LMMS-1.3.0-alpha-FLstyle-SF2-x86_64-FLPattern.AppImage
./LMMS-1.3.0-alpha-FLstyle-SF2-x86_64-FLPattern.AppImage
```

Para montar patterns, abra o **Pattern Editor** (`Ctrl+2` ou `F6`) e arraste os arquivos de áudio para ele.
Para clipes lineares com ajuste de BPM, arraste para o **Song Editor**.

## Código-fonte

- LMMS: https://github.com/LMMS/lmms (GPL-2.0-or-later, commit `34aab9f`)
- Módulo FLstyle: este repositório (`src/`, `build.sh`, GPL)
