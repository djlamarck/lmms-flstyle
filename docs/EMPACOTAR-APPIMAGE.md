# Gerar um AppImage com o módulo

Resumo do processo usado para gerar o AppImage autossuficiente. Parte de um LMMS 1.3.0-alpha (build
`34aab9f`) já instalado com `bin/lmms`, `lib/lmms/*` e `share/lmms/*`.

1. Monte o AppDir (`usr/bin/lmms`, `usr/lib/lmms/*`, `usr/share/lmms/*`, `.desktop`, ícones e os hooks de
   `cmake/linux/apprun-hooks` do código do LMMS) e deixe o `linuxdeploy` (com o plugin Qt) empacotar as
   bibliotecas dos plugins:

   ```bash
   export QMAKE=/usr/bin/qmake NO_STRIP=1
   ./linuxdeploy-x86_64.AppImage --appdir LMMS.AppDir --desktop-file LMMS.AppDir/usr/share/applications/lmms.desktop \
       --plugin qt --deploy-deps-only LMMS.AppDir/usr/lib/lmms/ --deploy-deps-only LMMS.AppDir/usr/lib/lmms/ladspa/ \
       --exclude-library '*libgallium*'
   ```

2. Acrescente o módulo e as duas bibliotecas novas (Rubber Band e FFTW em precisão dupla):

   ```bash
   cp libflstyle.so LMMS.AppDir/usr/lib/lmms/
   cp -L /usr/lib/x86_64-linux-gnu/librubberband.so.2 /usr/lib/x86_64-linux-gnu/libfftw3.so.3 LMMS.AppDir/usr/lib/
   ```

   Para incluir o SoundFont2 (veja [SF2.md](SF2.md)), copie também os plugins e a `libfluidsynth` mínima
   (o `libmidiimport.so` substitui o original):

   ```bash
   cp libsf2player.so libmidiimport.so LMMS.AppDir/usr/lib/lmms/
   cp -a libfluidsynth.so.3.2.2 LMMS.AppDir/usr/lib/ && ln -sf libfluidsynth.so.3.2.2 LMMS.AppDir/usr/lib/libfluidsynth.so.3
   ```

   Para a gravação vocal via PulseAudio, copie também a `libpulse-simple` (carregada via `dlopen` pelo
   módulo FLstyle):

   ```bash
   cp -L /usr/lib/x86_64-linux-gnu/libpulse-simple.so.0 LMMS.AppDir/usr/lib/
   ```

3. Ajuste as permissões e gere o AppImage com o `appimagetool`:

   ```bash
   chmod -R a+rX LMMS.AppDir && chmod a+rx LMMS.AppDir/AppRun
   ARCH=x86_64 ./appimagetool LMMS.AppDir LMMS-FLstyle-x86_64.AppImage
   ```

O AppImage precisa de uma distribuição com a mesma glibc (ou mais nova) do sistema em que foi gerado.
Ao distribuir o AppImage, lembre que ele contém software GPL (LMMS, Rubber Band): ofereça também o código-fonte.
