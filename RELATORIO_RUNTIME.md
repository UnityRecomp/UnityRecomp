# Relatório do runtime UnityRecomp

4 de dezembro de 2026

## Unity 2018 e JNI

O ManagedJniProbe foi recompilado de Android ARM64 para Windows x64 e executado no UnityPlayer 2018.4.12f1, com HotSpot 21 dentro do processo. O teste gerenciado confirmou o retorno estático `own-apk`, o retorno de instância `42` e o retorno `managed:jni` da chamada Java de volta ao C#. O próprio teste escreveu `DUR_MANAGED_JNI_PASSED: static, instance, and Java-to-managed proxy callback` no `Player.log`. Na execução final, o processo usou o carregador ELF compartilhado, continuou ativo cinco segundos após a mensagem e foi encerrado pelo teste aos 6,88 segundos. [Player.log](build/Unity2018-Lab/WinRuntime-v15/runs/20261204-030850-630854/Player.log) · [Status da execução](build/Unity2018-Lab/WinRuntime-v15/runs/20261204-030850-630854/status.json)

As entradas foram conferidas contra o APK e os hashes informados. O ELF e o arquivo de símbolos do projeto têm o Build ID `3dac40fe2d84e55446f252f261aaf50e0b0146cf`. Os registros recuperados para essa imagem são `g_CodeRegistration` em `0x9f29e0`, `g_MetadataRegistration` em `0x9f2a50` e as opções em `0x7ed7a1`. O parser enumerou 10.276 métodos com código. O tradutor gerou 22.814 funções C++ e a geração de pontes encontrou 4.405 entradas e um callback reverso. Os vínculos reaproveitáveis do laboratório anterior foram associados pelos nomes das funções presentes nos dois ELFs. As unidades traduzidas e os registros do V15 foram gerados do APK próprio. [Proveniência do registro](build/Unity2018-Lab/WinRuntime-v15/build/registration.json) · [Geração final](build/Unity2018-Lab/WinRuntime-v15/build/prepare-final.log)

O laboratório corrigiu a resolução antecipada dos icalls JNI, o despacho com tipos conhecidos, a leitura dos dois DEX do APK e a variante de `ReflectionHelper` com handles de 32 bits. A criação do proxy chama `_AndroidJNIHelper.CreateJavaProxy` e a invocação Java chama `_AndroidJNIHelper.InvokeJavaProxyMethod` do próprio IL2CPP. Também foram corrigidos vínculos de barreira de memória, reflexão e chamadas do UnityPlayer encontradas durante a execução, incluindo a chamada de log usada pelo teste. [GameAssembly.dll](build/Unity2018-Lab/WinRuntime-v15/player/GameAssembly.dll) · [Compilação e link](build/Unity2018-Lab/WinRuntime-v15/build/compile-final.log)

O V14 produziu uma janela de 800 × 600 em OpenGL ES, manteve o processo ativo por 22 segundos e registrou callbacks de renderização. O log também contém avisos sobre métodos removidos do build Android. Um novo ensaio headless com dados próprios reserializados de formato 22 de volta para 17 carregou a cena com 299 objetos preservados. Esse ensaio usa dados e tipos conhecidos do projeto próprio. [V14 gráfico](build/Unity2018-Lab/WinRuntime-v14/runs/20261203-215942-663603/result.json) · [Regressão de assets](build/Unity2018-Lab/WinRuntime-v15/build/asset-roundtrip/status.json)

## Runtime compartilhado e regressões

| Alteração | Verificação |
| --- | --- |
| Validação dos segmentos, tabelas dinâmicas, nomes, símbolos e destinos de relocação do ELF | Fixture ARM64 carregada em Windows, com relocação relativa, símbolo de dados explicitamente resolvido e valores conferidos após reaplicação. Sete variantes inválidas foram rejeitadas em execução. |
| Diagnóstico de `DT_NEEDED` e resolução de imports ELF | O teste leu e relocou as imagens do ManagedJniProbe, AmongUs, Suspects e TempleRun. Dados externos sem resolução ficam nulos e são diagnosticados. Funções com entrada PLT continuam pelo despacho de imports. |
| Seleção do layout 2018.4.12f1 nas ferramentas compartilhadas | Os resultados para o APK próprio coincidiram com o parser de laboratório. Para Unity 2019.4.9f1, 2021.3.56f2 e 2022.3.62f2, os JSONs de métodos e callbacks reversos coincidiram byte a byte com as versões anteriores das ferramentas. |
| SerializedFile, UnityFS, LZ4, LZMA e arquivos divididos | O candidato foi corrigido para permitir nova extração sobre os mesmos arquivos e foi promovido. Foram comparados os bytes de cinco arquivos de cena próprios, os dados de um UnityFS real de 2021 e fixtures de formatos 6 e 7. A junção valida a sequência de partes antes de publicar o resultado. |
| ABI de bibliotecas abertas | Teste x64 com dados próprios passou para zlib, FreeType, HarfBuzz e LAME. Incluiu heap personalizado, callbacks e totais de fluxo acima de 32 bits. |

[Carregador ELF](build/Unity2018-Lab/WinRuntime-v15/build/elf_test.log) · [Layout IL2CPP](build/Unity2018-Lab/WinRuntime-v15/build/layout-regression.log) · [Assets](build/Unity2018-Lab/WinRuntime-v15/build/asset-final.log) · [ABI aberta](build/Unity2018-Lab/WinRuntime-v15/build/open-abi-final.log) · [Regressão sintética](build/Unity2018-Lab/WinRuntime-v15/build/regression.log)

A validação de ELF segue os limites de segmentos mapeados e das tabelas dinâmicas. O carregador aceita `ABS64`, `GLOB_DAT`, `JUMP_SLOT` e `RELATIVE`. Formatos de relocação compactada e tipos desconhecidos geram erro explícito. A lista `DT_NEEDED` é diagnóstica e o carregamento de dependências Android continua a exigir implementações e vínculos por biblioteca. [ELF Program Loading](https://gabi.xinuos.com/elf/07-pheader.html) · [ELF Dynamic Linking](https://gabi.xinuos.com/elf/08-dynamic.html)

O suporte ao layout de 2018 entrou nos parsers, no conjunto de funções geradas e no gerador de pontes compartilhados. O runtime Windows 2018 continua no laboratório V15, com vínculos verificados para o APK próprio. O inventário do V15 ainda aponta 22 vínculos sem implementação e o tradutor assinala 304 locais de chamada cuja assinatura não foi inferida estaticamente. O ELF também declarou três símbolos fortes de dados sem resolução, `_ctype_`, `__sF` e `environ`. O despacho tipado em execução cobre o caminho JNI exercitado. [Inventário de vínculos pendentes](build/Unity2018-Lab/WinRuntime-v15/build/unresolved.json) · [Diagnóstico do runtime](build/Unity2018-Lab/WinRuntime-v15/runs/20261204-030850-630854/unityrecomp_recomp.log)

A preparação dos dados foi executada duas vezes, com hashes idênticos entre as execuções para 165 arquivos de Suspects e 568 de TempleRun. Com as GameAssembly.dll já existentes, AmongUs, Suspects e TempleRun registraram o IL2CPP, chegaram à cena e ficaram ativos durante os 12 segundos do teste headless em cópias isoladas. AmongUs e TempleRun terminaram o ensaio sem exceções registradas. Suspects registrou a ausência de `Context.getResources()` no host Android e do componente JNI de Vuplex. A preparação de Suspects também continuou reportando um export ausente no SDK Firebase desktop. Os ensaios cobrem a inicialização e o carregamento de cena. [Preparação repetida](build/Unity2018-Lab/WinRuntime-v15/build/stage-final.log) · [Unity 2019](build/Unity2018-Lab/WinRuntime-v15/build/player-regression-2019.log) · [Unity 2021 e 2022](build/Unity2018-Lab/WinRuntime-v15/build/player-regression.log)

## Free Fire 1.132.1

Foi feita leitura estática da pasta importada do XAPK. A metadata tem 56.970.552 bytes, magic `0xFAB11BAF`, versão 31 e 31 pares de offset e tamanho dentro do arquivo. A inspeção estrutural anterior indicou 43.627 definições de tipo e 336.329 de método, com tamanhos aparentes de 88 e 40 bytes. O layout de método de 36 bytes usado pelo pipeline Unity 2022 diverge do observado. A semântica dos campos adicionais permanece indeterminada.

O ELF ARM64 tem 184.044.016 bytes e carece da seção `il2cpp` esperada pela fronteira do pipeline. O índice existente registra 457.819 intervalos distintos em `.text` a partir de unwind. É necessário reunir evidência adicional para associá-los a métodos gerenciados. Os cabeçalhos de 116 assets amostrados, incluindo `globalgamemanagers` e `level0`, anunciam `2018.4.12f1` e usam SerializedFile 22. A combinação desse cabeçalho com metadata 31 deixa a versão exata do runtime inconclusiva. Os assets exigem validação dos esquemas e dos formatos efetivamente usados, incluindo shaders e texturas. [Leitura do XAPK](build/Unity2018-Lab/WinRuntime-v15/build/xapk-static.log) · [Índice de unwind](build/FreeFire-XAPK-Lab/locator_summary.json) · [Inventário da importação](jogos/FreeFireXAPK/verificacao.json)

- **Componentes abertos.** FreeType, HarfBuzz e LAME têm equivalentes Windows testados isoladamente. A integração ainda depende da correspondência de versões, exports, layouts e convenções de chamada. O teste também cobriu zlib em Windows.
- **SDKs de terceiros.** Os plugins Firebase precisam dos binários desktop e dos exports da versão do SDK utilizada, além de configuração e credenciais autorizadas quando aplicável.
- **Componentes proprietários.** O `DT_NEEDED` de `libil2cpp.so` inclui `libanort.so`. O APK também traz `libanogs.so`, `libff_voice_engine.so`, `libffutil.so`, `libgpdeku.so` e `libunity_encoder_plugin.so`. A integração requer contratos de ABI, componentes desktop ou código-fonte fornecido pelo desenvolvedor, e documentação para autenticação, integridade, anti-cheat e serviços. Essas dependências são bloqueios para uma execução compatível.

## Arquivos e backups

- V15. `prepare.py`, `build_player.py`, `run_player.py`, `test_elf_loader.py`, `elf_loader_test.cpp`, arquivos gerados em `glue` e `recomp_gen`, registros em `build` e player em `player`.
- Runtime IL2CPP/ELF. `recomp/runtime/elf_image.cpp`, `recomp/runtime/elf_image.h` e `recomp/winbuild/codegen_registration.cpp`.
- JNI. `recomp/jni/jni_icalls.cpp`, `recomp/jni/jni_icalls.h` e `recomp/jni/jni_unity_natives.cpp`. O despacho tipado está habilitado no build V15.
- Ferramentas IL2CPP e assets. `tools/il2cpp_versions.py`, `tools/il2cpp_metadata.py`, `tools/generated_set.py`, `tools/gen_bridges.py`, `tools/unity_data.py`, `tools/unity_data_candidate.py` e `tools/dur_setup.py`.
- Ensaio de bibliotecas. `build/FreeFire-Lab/Dev/open_abi.py` recebeu a opção de compilação `Z_SOLO` para usar o cabeçalho zlib do UCRT com MSVC. O teste usa a API de fluxo, independente da API de arquivos gzip.
- Cópias de segurança das ferramentas principais em [runtime_20261204](backups/runtime_20261204/). O backup anterior está em [upgrade_20261204_020830](backups/upgrade_20261204_020830/). A limitação de processos por RAM já estava integrada a `build_gameassembly.py`. A atualização KeepIfSame já estava presente e o benchmark sintético de 500 mil funções foi reaproveitado como evidência histórica.

O V15 pode ser reproduzido a partir da raiz, em CMD com as ferramentas do workspace.

```bat
call tools\vsenv.cmd
python build\Unity2018-Lab\WinRuntime-v15\prepare.py
python build\Unity2018-Lab\WinRuntime-v15\build_player.py
python build\Unity2018-Lab\WinRuntime-v15\run_player.py
```
