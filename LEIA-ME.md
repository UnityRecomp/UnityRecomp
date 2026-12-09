# UnityRecomp — recompilador de jogos Unity IL2CPP (Android ARM64 → Windows x64)

Pega um jogo Unity IL2CPP de Android (APK, XAPK ou APKS) e gera uma versão para
Windows que roda no **`UnityPlayer.dll` oficial da mesma versão da Unity**. O código do
jogo (o C# compilado pelo IL2CPP para ARM64, dentro da `libil2cpp.so`) é **traduzido
estaticamente para C++** e compilado para x64 dentro de um `GameAssembly.dll`, junto com
a libil2cpp nativa da mesma versão (compilada das fontes que vêm com o editor da Unity).

* Nada no APK é modificado: tudo é feito em cópias (`jogos/<JOGO>/apk`, `run/<JOGO>`).
* Mecanismos de segurança não são contornados: jogos com proteção/cifra de metadata são
  recusados na verificação; a validação HTTPS e os servidores oficiais ficam como estão.
* Técnica baseada no GoSRecomp (Castlevania: Grimoire of Souls, licença MIT), clonado em
  `ref/cv-recomp`; o tradutor ARM64→C++ e o runtime de exceções vêm de lá, adaptados
  para ELF/Android.

**Validado:** Among Us (Unity 2019.4.9f1) — menus, toque pelo mouse, idioma, Partida
Livre no The Skeld com o personagem andando (capturas em `run/AmongUs/test_*.png`).

## Requisitos (já instalados nesta máquina)

Visual Studio 2022 Build Tools (C++ x64), MSYS2 com clang (`C:\msys64\ucrt64\bin`, usado
como `clang-cl` e como compilador ARM64 de referência), o sysroot do Android NDK
(`deps\ndk\android-ndk-r27c`), Python 3 com `capstone` e `pyelftools`.
Os instaladores da Unity são baixados do CDN oficial e **extraídos sem ser executados**
(`tools/nsis_extract.py`).

## Uso — um comando por etapa

Num Prompt de Comando:

```
C:\UnityRecomp\dur.bat tudo  MeuJogo  C:\caminho\jogo.xapk
```

faz tudo em ordem (≈10 min para um jogo do tamanho do Among Us, mais o download da Unity
na primeira vez). As etapas também podem ser rodadas separadas:

| Comando | O que faz |
|---|---|
| `dur.bat novo JOGO ARQUIVO` | copia e descompacta APK/XAPK/APKS (todos os splits), detecta versão e changeset da Unity, verifica se dá (`jogos/JOGO/verificacao.json`) |
| `dur.bat unity JOGO` | baixa e extrai a Unity exata: fontes da libil2cpp + player Windows IL2CPP (com PDB) |
| `dur.bat localizar JOGO` | acha as tabelas de registro do IL2CPP e o tipo de exceção; grava `pipeline.json` e `game_config.cpp` |
| `dur.bat all JOGO` | análise (funções, metadata, fronteira com o runtime, nomes), tradução ARM64→C++ e geração das ligações |
| `dur.bat build JOGO` | compila `build/JOGO/GameAssembly.dll` |
| `dur.bat dados JOGO` | monta `run/JOGO`: player oficial, `GameAssembly.dll`, a `libil2cpp.so` (lida como dados) e os dados do Android convertidos |

Depois: `run\JOGO\JOGO.exe` (janela: `-screen-fullscreen 0 -screen-width 1280 -screen-height 720`).

Ferramentas de desenvolvimento:

* `iterate.ps1 -Game JOGO` — regenera as ligações, recompila, copia e roda alguns segundos
  mostrando os logs (`run/JOGO/unityrecomp_recomp.log`, `unityrecomp_stderr.log`, `player.log`).
* `tools/play_test.ps1 -Game JOGO -Wait 25 -Clicks "0.62,0.79;0.6,0.78"` — roda, clica
  (frações da janela) e tira capturas (`run/JOGO/test_N.png`).
* `tools/who.py jogos/JOGO ENDERECO [LR]` — ajuda a identificar uma função do runtime.
* `dur.bat java JOGO` — levantamento do Java Android que o C# do jogo chama (SDKs de anúncio,
  consentimento, compras, analytics, utilidades do jogo): `jogos\JOGO\java_survey.md`, com cada
  classe Java classificada contra o dex do APK original (framework Android / no APK / ausente).
  Diz de antemão se a abertura do jogo depende de Java (o que não roda no Windows).
* Para jogar: `run\JOGO\Jogar - tela cheia.bat` ou `Jogar - janela.bat` (criados pelo `dados`).
  O player guarda o último modo no registro (`HKCU\Software\<empresa>\<jogo>`), então abrir o
  `.exe` direto repete o modo da última vez; Alt+Enter alterna durante o jogo.
* `DUR_TRACE_INVOKE=1` — registra cada método gerenciado chamado pelo engine.
* `DUR_TRACE_RAISE=1` — registra onde o código traduzido lança exceções gerenciadas (lr do
  convidado; a chamada `noreturn` fica no fim do método anterior: use `lr-4` em `methods.json`).
* `DUR_TRACE_PAL=1` — registra cada `stat` da BCL (caminhos que chegam ao Windows).

## Como funciona (resumo)

```
 Android (ARM64)                              Windows (x64)
 libunity.so (engine)              ──→  UnityPlayer.dll oficial, mesma versão (sem modificação)
 libil2cpp.so  ├ seção il2cpp + geradas ──→  C++ traduzido (82.700 funções no Among Us)
               └ runtime libil2cpp     ──→  libil2cpp nativa, compilada das fontes da Unity
 dados (data.unity3d, GLES3)       ──→  bundle desempacotado, alvo 13→19; shaders GLES3 usados como estão
```

* **Fronteira com o runtime**: as chamadas do código do jogo para o runtime são
  identificadas (exports, strings, grafo de chamadas contra uma libil2cpp ARM64 compilada
  com símbolos das mesmas fontes, ordem dos objetos, corpos de instruções, tabela
  `libil2cpp.icalls`). Funções puras do runtime são traduzidas; as que mexem em estado
  global são ligadas à libil2cpp nativa com a assinatura C++ exata.
* **Pontes**: o engine só chama o jogo por ponteiros de assinatura fixa (invokers,
  geradores de atributos, marshaling), então não é preciso a assinatura de cada método.
* **Exceções**: tabelas LSDA do ELF viram try/catch no C++ traduzido.
* **Diferenças de plataforma tratadas** (todas registradas no log):
  callbacks do engine que o build Android removeu (no-op, `engine_compat.cpp`), nomes de
  módulo de P/Invoke (`char` vs `wchar_t`), icalls vazias no ARM que caem na função
  seguinte, jogos que só leem toque (o mouse vira um dedo), caminhos Unix da BCL Android
  diante de caminhos `C:/` (`host_path.h`), bundles do Addressables (alvo + CRC, ver acima),
  callbacks nativo → gerenciado (pontes de reverse P/Invoke tipadas).

## Quando aparece `FATAL: ... no native binding yet`

Significa que o código traduzido chamou uma função do runtime que a identificação
automática não nomeou (ela é conservadora de propósito: um nome errado causa erros
silenciosos, um nome faltando para limpo com o endereço). Para resolver:

1. `python -I tools\who.py jogos\JOGO 0xENDERECO 0xLR` mostra quem chama e o que a função
   chama (com nomes e strings).
2. Compare com as fontes em `unity\<versão>\editor_data\il2cpp\libil2cpp`.
3. Acrescente em `jogos\JOGO\manual_names.json` o nome (mangled ou `ns::Classe::Metodo(tipos)`)
   e a evidência. `jogos\AmongUs\manual_names.json` tem os casos já resolvidos, com a
   justificativa de cada um — servem de guia para outros jogos da mesma versão.
4. `iterate.ps1 -Game JOGO`. Se o nome mudou a fronteira, rode antes `dur.bat all JOGO`.

## Limites atuais

* **Metadata v24 (Unity 2019.x) e v31 (Unity 2022.x)** (`tools/il2cpp_versions.py`). Outras
  versões precisam dos layouts da versão — ver Traffic Rider (Unity 6) em `PROGRESSO.md`.
* Bibliotecas nativas do jogo além da Unity: as que têm build Windows oficial conhecida
  (tabela `PLUGINS` em `tools/dur_setup.py`; hoje Firebase) são postas pelo `dados`; as
  demais (FMOD, Burst, outros SDKs) viram `DllNotFoundException` gerenciada no P/Invoke.
* Addressables: catálogo JSON (1.x) tem CRC/tamanho dos bundles convertidos atualizados
  (originais conferidos); catálogo binário (Addressables 2.x) ainda não.
* Rede via sockets POSIX traduzidos não é mapeada (as icalls de socket da libil2cpp
  nativa funcionam).
* Jogos com proteção (cifra de metadata, anti-tamper obrigatório) não são suportados.
