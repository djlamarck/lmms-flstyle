# lmms-flstyle

Atalhos e recursos de áudio no estilo do FL Studio para o **LMMS 1.3.0-alpha** (build `34aab9f`).
É um módulo (`libflstyle.so`) que o LMMS carrega sozinho a partir da pasta de plugins; o executável
do LMMS não é alterado.

> Projeto independente. Não é afiliado ao LMMS nem à Image-Line (FL Studio é marca da Image-Line).

## O que faz

**Pattern Editor (sequencer nativo)**
- Abra o **Pattern Editor** (`Ctrl+2`, botão do topo ou `F6`) e arraste arquivo(s) de áudio para ele.
- Cada arquivo vira um canal `InstrumentTrack + AudioFileProcessor` no padrão atual, com os **botões de
  passos nativos de 16 passos** para montar patterns. Não há janela separada de Channel Rack: o sequencer é
  o próprio Pattern Editor do LMMS.
- `PAT`/`SONG` na barra do topo alternam a reprodução entre o pattern em loop e o Song Editor.

**Song Editor**
- `Ctrl+C` / `Ctrl+X` copiam e recortam os clipes selecionados (sem seleção, agem no clipe sob o mouse).
- `Ctrl+V` cola no cursor de reprodução; com o mouse sobre outra trilha do mesmo tipo, cola nela.
- `Ctrl+B` duplica a seleção logo depois dela, sem mexer na área de transferência.

**Piano Roll**
- `Ctrl+A` seleciona todas as notas na hora (sem precisar soltar o Ctrl).
- `Ctrl+B` duplica as notas selecionadas logo depois delas.

**Arrastar áudio para o projeto**
- Soltar um arquivo de áudio (wav, mp3, ogg, flac, aif...) no **Song Editor** cria um clipe de áudio numa
  faixa de amostra: a faixa sob o mouse, se for de amostra, ou uma faixa nova. A posição segue o mouse e o snap.
- O BPM do arquivo é estimado e você escolhe **Ajustar ao BPM do projeto** (cria uma cópia esticada)
  ou **Manter como está**. O valor é editável (`÷2`, `×2`, "o arquivo tem N compassos").
- Soltar no **Pattern Editor** cria canais de áudio com clipes de passos (16 passos) no padrão atual,
  prontos para programar sequências.

**Transporte e gravação vocal (estilo FL Studio)**
- Barra superior compacta com ações de projeto, metrônomo, `PAT`/`SONG`, Stop/Play/Record, `ARM`, `MON`,
  medidor de nível, `VOCAL`, tempo/posição, editores, volume mestre e CPU, usando as cores originais do
  LMMS (tema escuro e verdes `#08993E`/`#02ee89`).
- `VOCAL` (ou `F9`) abre o painel de gravação; `F10` grava/para. A captura usa o microfone padrão via
  PulseAudio/PipeWire, salva um WAV em `<amostras do usuário>/FL-style/recordings/` e insere uma
  `SampleTrack` com `SampleClip` no Song Editor na posição do playhead.

**Clique duplo num clipe de áudio**
- Abre uma janela com BPM/tempo, tom (semitons e cents, sem mudar a duração), ganho, normalizar,
  reverter e fades. **Aplicar** renderiza uma cópia; **Restaurar original** volta ao arquivo de origem.

## Limites (leia)

- O LMMS 1.3 não estica áudio em tempo real. Cada ajuste gera um WAV novo em
  `<amostras do usuário>/FL-style/` (normalmente `~/Documents/lmms/samples/FL-style/`). O original nunca é
  alterado. Se mudar o BPM do projeto depois, abra o clipe e clique em Aplicar de novo.
- A detecção de BPM é uma **estimativa**. Nas 27 amostras reais do próprio LMMS (que trazem o BPM no nome),
  20 (74%) saíram dentro de ±1,5 BPM; em padrões sintéticos, 9 de 12. Os erros são de oitava (metade/dobro) ou
  de razão 2/3 e 4/5, em loops de baixo e synth com pouco ataque.
- "Tom" é transposição em semitons/cents; não há detecção de tonalidade.
- Não há botão de prévia: aplique e toque o projeto.
- Não implementado: stretch em tempo real, marcadores de tempo, fatiar por transientes.
- Feito para **este build** do LMMS (build-id `222f412494b135778b09aafd91cc9921c7e4e4f1`). Em outro build o
  módulo se desativa e avisa no terminal, porque ele depende do layout interno de classes do LMMS.
- Só Linux x86_64, Qt 5.

## Compilar

Precisa de `g++`, `curl` e dos pacotes de desenvolvimento (Ubuntu/Zorin):

```bash
sudo apt install g++ qtbase5-dev librubberband-dev libsndfile1-dev libsamplerate0-dev libfftw3-dev libpulse-dev
bash build.sh        # gera ./libflstyle.so (baixa os cabeçalhos do LMMS 34aab9f sozinho)
```

## Usar

Copie `libflstyle.so` para a pasta de plugins do LMMS (`lib/lmms/`, ao lado de `libamplifier.so` etc.) e
abra o LMMS. Na máquina que for rodar também é preciso `sudo apt install librubberband2` e
`libpulse-simple.so.0` (do pacote `libpulse0`), carregada em tempo de execução para a gravação vocal.
Para gerar um AppImage com tudo dentro, veja [docs/EMPACOTAR-APPIMAGE.md](docs/EMPACOTAR-APPIMAGE.md).

### AppImage do LMMS com SoundFont2 (SF2) e FLstyle2

O workflow `.github/workflows/lmms-sf2-appimage.yml` compila o LMMS 1.3.0-alpha (commit `34aab9f`)
com `-DWANT_SF2=ON`, confere no resumo do CMake que o FluidSynth foi encontrado
(`SoundFont2 player : OK`), compila o `libflstyle.so` com `build.sh`, injeta o módulo junto com
`librubberband.so.2` e `libfftw3.so.3` no AppImage do LMMS (que já leva `libsf2player.so` e
`libfluidsynth.so.3`), reempacota e publica na aba Releases com a tag
`lmms-1.3.0-alpha-flstyle2-sf2`. Para rodar de novo: Actions → `lmms-sf2-appimage` → Run workflow.

> **Atenção:** o AppImage gerado por esse workflow compila um LMMS *diferente* do que este módulo acompanha
> (por exemplo, build-id `e8f3b533…` em vez de `222f4124…`). O módulo confere o build-id e **se desativa** nele
> (`AVISO: este módulo foi feito para outro build do LMMS … desativado`): o SoundFont2 funciona, mas os atalhos,
> o arrastar áudio, o BPM e o editor de clipe ficam desligados.

### SoundFont2 sem recompilar o LMMS

Para o LMMS 1.3.0-alpha original (compilado sem FluidSynth) dá para ter SoundFont2 **sem recompilar o núcleo**:
`sf2/` compila só o `libsf2player.so`, o `libmidiimport.so` e uma `libfluidsynth` mínima, que funcionam junto com
o módulo FLstyle:

```bash
bash sf2/build-fluidsynth.sh   # libfluidsynth.so.3 mínima (só o sintetizador)
bash sf2/build-sf2.sh          # libsf2player.so e libmidiimport.so
```

Explicação, instalação e como o SoundFont padrão é escolhido: [docs/SF2.md](docs/SF2.md). Na aba Releases fica o
AppImage pronto com tudo junto (LMMS original + FLstyle + SF2), incluindo o asset
`LMMS-1.3.0-alpha-FLstyle-SF2-x86_64-FLPattern.AppImage`.

`LMMS_FLSTYLE_DEBUG=1 lmms` mostra no terminal o que o módulo está fazendo.

## Como funciona

O `PluginFactory` do LMMS carrega qualquer `lib*.so` da pasta de plugins; uma biblioteca sem
`lmms_plugin_main` é tratada como auxiliar. No carregamento, o módulo instala um filtro de eventos do Qt.
Como as classes de interface do LMMS (`SongEditor`, `ClipView`, `PianoRoll`) não são exportadas, o módulo
trabalha só com o que o executável exporta (`Song`, `Track`, `Clip`, `MidiClip`, `DataFile`...), com
métodos inline dos cabeçalhos e com o sistema de objetos do Qt. O núcleo de áudio (`src/fldsp.*`) não depende
do LMMS: leitura/escrita com libsndfile, detecção de BPM (fluxo espectral, autocorrelação e grade de pulsos)
e stretch/pitch com [Rubber Band](https://breakfastquay.com/rubberband/).

## Testes

```bash
bash tests/run.sh /caminho/do/lmms/share/lmms/samples
```

Mede a taxa de acerto do detector de BPM nas amostras do LMMS e em sinais sintéticos, e verifica
time-stretch (duração e BPM re-detectado), pitch (frequência medida), ganho, normalização, fades e reverso.
Os recursos de interface foram testados rodando o LMMS num X virtual (Xvfb), com eventos de teclado e mouse
reais e um arrasto real do Qt.

## Licença

GPL-2.0-or-later (ver `LICENSE`). O módulo usa os cabeçalhos do LMMS (GPL-2.0-or-later) e se liga ao
Rubber Band (GPL), ao libsndfile (LGPL) e ao Qt (LGPL).
