# UnityRecomp — atualização universal da Unity (PROGRESS)

Registro das mudanças, decisões, testes, falhas e próximos passos da atualização
universal (iniciada em 2026-12-08). O histórico anterior continua em `PROGRESSO.md`,
`PROGRESSO_UNO.md`, `PROGRESSO_SUBWAYSURFERS.md` e `RELATORIO_RUNTIME.md`.

Legenda de status: **PASS** (verificado com evidência), **FAIL** (testado, falhou),
**BLOCKED** (impedido por algo que não será contornado), **NOT TESTED**, **WARN**.

---

## 2026-12-08

### Fase 0 — Junção do UNO-isolated e limpeza

* O `build/UNO-isolated` foi incorporado ao projeto principal (UNO funcionava só lá).
  * Há backup de cada arquivo alterado em `backups/merge_uno_20261208/` (inclui `LEIA-ME.txt`).
  * As fontes do UNO estão em `backups/uno_isolated_src_20261208.zip`.
* O merge foi feito em três vias com finais de linha normalizados (havia conflito CRLF/LF no arquivo inteiro).
* Decisões que mantêm os jogos antigos como estavam:
  * O Looper Java na thread do jogo (do UNO) só liga com `java_game_looper` no `pipeline.json`. O Subway continua com `java_unity_looper`.
  * WindowManager/PhoneWindow do UNO só valem quando o `NativeRuntime` está pronto. Fora isso, fica o `HostWindowManager` antigo.
  * `getSystemServiceName` foi unificado num método só, com os mapeamentos do UNO e fallback para o framework.
  * As duas funções `android_path_jars` duplicadas viraram uma, a do principal. A do UNO quebraria o protocolo `--` do rewriter.
* Teste: `dur.bat test-jni`, **PASS** com 96/96 verificações. A camada 3 passou a linkar `android_graphics`/`dialog_window`/`webview`.
* Limpeza feita: restos do UNO-isolated, 37 `__pycache__`, PDB temporário e uma referência ARM64 incompleta. O disco C: ficou com 131 GB livres.
* Não apagado: os caches `obj` de SubwaySurfers (antigo), TempleRun e Ticket (~1,8 GB). Ficam a critério do usuário.

### Fase 1 — Auditoria (resumo)

* Pipeline existente:
  * O código ARM64 da `libil2cpp.so` é traduzido estaticamente para C++ (técnica GoSRecomp).
  * O runtime libil2cpp nativo é compilado das fontes do editor.
  * O `UnityPlayer.dll` é o oficial da mesma versão.
  * Os dados Android são convertidos.
  * JNI roda numa JVM (JDK 21) com o framework Android (Robolectric android-all).
* Layouts IL2CPP suportados antes da atualização:
  * Só v24 (2018.4/2019.4) e v31 (2021.3/2022.3), escritos à mão em `il2cpp_versions.LAYOUTS`.
  * O 2018 e o 2021.3.56f2 eram escolhidos por comparação de string com a variável de ambiente.
* Regressão — onde estão os jogos que precisam continuar funcionando:
  * As pastas `jogos/AmongUs`, `HeartPotion`, `TempleRun` e `SubwaySurfers372` foram apagadas pelo usuário antes desta sessão. A `SubwaySurfers372` está na Lixeira.
  * Os jogos empacotados que funcionam estão em `Desktop\Recomps`: TempleRun-PC, SubwaySurfers-PC, UNO-PC, Suspects e ZombieTsunami (este é um port SDL, não Unity).

### Fase 2 — Scanner (`dur.bat scan PASTA`)

* Arquivo `tools/apk_scanner.py`. Lê APK, XAPK, splits aninhados e pastas extraídas sem executar nada.
* Gera `reports/unity_inventory.{json,csv,md}`, com cache em `reports/.scan_cache.json`.
* Para cada pacote extrai:
  * manifesto;
  * versão Unity pela `libunity` e pelos cabeçalhos SerializedFile/bundle;
  * changeset;
  * backend e ABIs;
  * classificação da metadata (`tools/il2cpp_metadata_check.py`);
  * ELF: máquina, seção `il2cpp`, DT_NEEDED, relocações compactadas;
  * bibliotecas nativas por categoria;
  * SDKs do DEX, OBB e bloqueios.
* Resultado: 20 pacotes, das versões 3.5.7f6 a 6000.6.4f1. As versões foram confirmadas nos arquivos, não pelo nome. Diferenças em relação à tabela do pedido:
  * Chungus é **2020.3.48f1**, não 2018.3.
  * Free Fire MAX é 2018.4.12f1 com changeset `(0)`, ou seja, engine compilada das fontes pelo publisher.
* Correções durante a fase:
  * BeatStack era detectado pela versão do editor nos "default resources". Agora sai 2023.1.15f1.
  * Um arquivo que some durante o scan passou a ser pulado.

### Fase 3 — Gerenciador de versões (`dur.bat unity list|install|info`)

* Arquivo `tools/unity_versions.py`.
  * A fonte é a API oficial `services.api.unity.com/unity/editor/release/v1/releases`, que dá changeset, URLs, tamanhos e MD5 por módulo. Nada é fixo no código.
  * Há perfis modulares: unity3, unity4, unity5, 2017 a 2023, unity6 e `future`. O `future` cobre 6000.7 e 7.x por extrapolação, marcada como tal.
  * Os instaladores NSIS são extraídos sem serem executados (`tools/nsis_extract.py`).
  * Para cada versão grava `unity/<v>/install.json` (componentes, SHA-256, MD5 oficial) e `metadata_layout.json`.
  * Os downloads são retomáveis, só sob demanda e ficam em `downloads/unity/<v>/`.
* Decisão: o MD5 oficial é a verificação de integridade. O tamanho que a API publica é arredondado: o editor 2018.4.12f1 tem 582.322.872 bytes reais contra 582.322.176 listados. Antes isso abortava a instalação. Agora só o `Content-Length` do servidor é obrigatório e diferenças viram aviso.
* Versões que o serviço não lista, com o motivo verificado:
  * 2021.3 depois de 45f2 e 2022.3 depois de 62f3: LTS de suporte estendido (Unity Enterprise), não distribuídas publicamente.
  * Anteriores à Unity 5: só existem no arquivo antigo.
* **Unity 2018.4.12f1 instalada** pelos canais oficiais (changeset 59ddc4c59b4f):
  * MD5 oficial conferido no editor e nos suportes Windows IL2CPP e Mono.
  * 1.593 fontes libil2cpp.
  * Players win32/win64 IL2CPP e Mono.
  * Layout derivado: v24, 33 tabelas.

### Fase 3b — Comandos de diagnóstico (`dur.bat unity detect|doctor|test|test-all`, `compat`, `report`)

* `tools/unity_cli.py` e `tools/unity_tests.py`, ligados ao `dur.py`.
* O legado `dur.bat unity JOGO` continua igual. Os subcomandos só valem quando não existe `jogos/<nome>` com o mesmo nome.
* O `doctor` deixou de chamar de BLOCKED as bibliotecas de proteção (libnms, libpglarmor), porque o Subway roda com elas. Agora:
  * BLOCKED: metadata ilegível.
  * WARN: bibliotecas de proteção, com o aviso de que nada é contornado.
* `compat`: matriz de 14 etapas. As etapas de execução só passam com evidência em `reports/tests/games/<jogo>.json`.

### Fase 4 — Layouts IL2CPP derivados das fontes (em andamento)

* Antes, o layout de cada versão era escrito à mão e escolhido por comparação de string.
* Agora `il2cpp_layouts.pipeline_layout()` lê das fontes da versão exata do jogo tudo o que o pipeline usa:
  * cabeçalho;
  * linhas TypeDefinition/MethodDefinition com o índice de cada campo;
  * bit `byref` do `Il2CppType` (16+8+`num_mods`);
  * offsets de `Il2CppCodeRegistration` e `Il2CppCodeGenModule` em 64 bits;
  * aridade do `InvokerMethod`.
* `il2cpp_versions.layout()` usa o derivado sempre que `unity/<versão>/editor_data/il2cpp` existe.
  * Se a versão da metadata e a das fontes divergem, ou se falta algo no layout, o pipeline para com erro. Não há fallback silencioso.
  * Sem fontes, usa o layout manual e avisa no stderr.
  * `UNITYRECOMP_LAYOUT_SOURCE=manual` força o layout manual para comparação.
* Testes reais:

  | Verificação | Resultado |
  |---|---|
  | Derivado = manual em 2018.4.12f1, 2019.4.9f1, 2021.3.56f2, 2022.3.62f2/62f3/68f1/76f1 | **PASS** |
  | UNO (2022.3.62f2): `methods.json` com derivado vs manual | **PASS**, idênticos byte a byte e iguais ao `methods.json` existente |
  | UNO: `generated_set` derivado vs manual | **PASS**, idênticos (45.990 funções fora da seção) |
  | ManagedJniProbe (2018.4.12f1, projeto próprio): `methods.json` derivado vs manual | **PASS**, idênticos (10.276 métodos) |
  | 2019.4.30f1 | **WARN**: a metadata continua v24, mas o `CodeRegistration` ganhou `genericAdjustorThunks` e o `CodeGenModule` ganhou adjustors. O layout manual v24 leria ponteiros errados nessa versão; o pipeline agora usa o derivado. Bug latente, nenhum jogo atual usa essa versão. |

* `dur.bat unity test-all`: 106 PASS, 1 WARN (o 2019.4.30f1 acima), 1 BLOCKED (metadata do Free Fire), 0 FAIL e 31 NOT TESTED (versões não instaladas).
* O nome de duas tabelas mudou de 2021 para 2022 (`unresolvedVirtualCall*` → `unresolvedIndirectCall*`), nas mesmas posições. O layout de 2021 agora usa o nome das fontes de 2021.

### Free Fire MAX (FF.xapk) — bloqueio documentado

* Unity 2018.4.12f1 com engine compilada das fontes pelo publisher (changeset `(0)`).
* `global-metadata.dat` de 57 MB:
  * não tem a assinatura 0xFAB11BAF;
  * tem zero nomes de tipo legíveis;
  * a entropia é 4,3, compatível com uma transformação byte a byte.
* **BLOCKED**: a metadata não é interpretável sem a chave do jogo e não será revertida (regra do projeto).
* Bibliotecas de proteção presentes: libGGP, libgpdeku. Não são contornadas.
* Uma nota antiga (`RELATORIO_RUNTIME.md`) fala em "metadata 31" para outro XAPK de Free Fire (`jogos/FreeFireXAPK`, que não existe mais). O FF.xapk atual não tem metadata legível.
* O suporte a 2018 continua sendo desenvolvido com o projeto próprio ManagedJniProbe:
  * já recompilado e executado no UnityPlayer 2018.4.12f1 com JNI **PASS** em 2026-12-04 (`build/Unity2018-Lab/WinRuntime-v15/runs/20261204-030850-630854`);
  * agora o layout 2018 das ferramentas compartilhadas também é derivado das fontes.

### Fase 4 (cont.) — Integração no pipeline e primeiro jogo v29

* `dur_setup.verificar` e `dur_setup.unity` passaram a usar o layout derivado e o gerenciador de versões, que confere o MD5 oficial.
  * Uma metadata sem layout manual não bloqueia mais o `novo`: o layout vem das fontes instaladas por `dur.bat unity JOGO`.
* **Unity 2022.3.11f1 instalada**, com MD5 oficial conferido.
  * Layout v29 derivado: MethodDefinition de 32 B, sem `returnParameterToken`. Difere do v31 sem nenhuma linha escrita à mão.
  * A metadata do Racing Fever confere com as fontes.
* Racing Fever (2022.3.11f1, ARM64, seção `il2cpp`, sem bibliotecas nativas extras) entrou no pipeline real:
  * `localizar` **PASS**: CodeRegistration `0x2398858`, MetadataRegistration `0x2442620`.
  * `analyze` **PASS**.
  * `translate` **PASS**: 125.317 funções, 100% traduzidas, 5.427.824 instruções. 61 locais de chamada nativa ficaram sem assinatura.
  * `glue` **PASS**: 374 vínculos. As 88 funções de runtime sem vínculo são armadilhas que registram FATAL e chamam `abort()`, não stubs silenciosos.
  * `build`: em andamento.
* Correções de infraestrutura encontradas no caminho:
  * `build_ref_arm64.py` apontava para o NDK em `outro projeto`, que não existe mais. Agora usa `deps/ndk` do projeto e para com erro claro se o sysroot faltar. Antes compilava 301 de 314 fontes com erro e seguia.
  * `installed()` contava como "player" as pastas de variação que os instaladores de módulo trazem com 1 ou 2 arquivos. Agora exige o executável.
  * Desde o Unity 6 o serviço lista também o editor Windows **ARM64**, e o gerenciador pegava o primeiro da lista. Foram baixados 7,8 GB de editores ARM64 (MD5 ok, arquitetura errada); foram apagados. Agora a escolha é por `architecture == X86_64`.

### Fase 5 — Caminho Mono (`dur.bat mono JOGO [APK]`)

* O código Mono é CIL portátil, então nada é traduzido. Arquivo `tools/mono_path.py`.
* Análise estática com um leitor ECMA-335 próprio (TypeRef, AssemblyRef, ModuleRef, ImplMap). Classifica cada P/Invoke como:
  * resolvido pelo Windows ou pelo player;
  * só da BCL, em caminhos Unix;
  * biblioteca ARM do APK, que é um problema real;
  * biblioteca do Android.
* Também detecta o uso da ponte Java (AndroidJavaObject/Class/Proxy, AndroidJNI).
* Monta o jogo com o player Windows Mono da **mesma versão**:
  * mantém os módulos `UnityEngine*.dll` do Windows (combinam com as icalls do `UnityPlayer.dll`);
  * troca a BCL Android pela do perfil Windows (`unityjit-win32` desde a divisão por plataforma, `unityjit` antes, `Mono/lib/mono/2.0` no runtime Mono antigo);
  * resolve transitivamente as referências faltantes (`netstandard` e outras fachadas), como o build da Unity faz;
  * converte os dados de 13 para 19.
* Defeito corrigido no teste: sem as fachadas, o `UnityEngine.CoreModule` (que referencia `netstandard`) não carregava e o player caía logo após iniciar. O leitor CIL mostrou a referência faltante.
* O `install --mono` agora extrai também a BCL Windows do instalador oficial do editor. A escolha da BCL segue o runtime do player (Mono antigo ou MonoBleedingEdge).
* Resultados (run_test + capturas conferidas visualmente):

  | Jogo | Unity | Resultado |
  |---|---|---|
  | BeatStack 1.4 | 2023.1.15f1 | Engine, cena, renderização (cena 3D + HUD) e estabilidade de 44 s **PASS**. Áudio, controles e jogabilidade NOT TESTED. |
  | My Mammott | 5.4.0f3 (Mono antigo) | Engine, cena e estabilidade **PASS**. Controles **PASS**: cliques reais fazem o ovo eclodir e o HUD aparecer. Renderização e jogabilidade **FAIL**: os modelos 3D dos personagens ficam invisíveis, só as sombras aparecem. O build só tem shaders GLES2; com `-force-gles30` a tela fica preta. Causa não confirmada. Problemas previstos pela análise: Vuforia e Everyplay (P/Invoke em `.so` ARM). |

* O run_test ganhou três recursos:
  * evidências por etapa em `reports/tests/games/<jogo>.json`;
  * clique automático no diálogo de resolução do player (Unity até 2018);
  * script de entrada `--acoes` com cliques e teclas reais, mais capturas extras.
* Correção de evidência falsa: a renderização dava PASS ao capturar o diálogo de resolução da Unity 5. Agora só conta uma captura da janela `UnityWndClass`. A tela é analisada por um decodificador PNG próprio (cores distintas e desvio de luminância).

### Fase 9 — ARMv7 (sondagem)

* Não há APK IL2CPP x86 no conjunto. Três jogos são IL2CPP só ARMv7: Angry Birds, Killer Bean e Paper Toss.
* Sondagem da `libil2cpp` do Paper Toss (2017.2):
  * sem seção `il2cpp`;
  * 34.554 funções no `.ARM.exidx`;
  * amostra de 3.142 funções: cerca de 98% em modo ARM e só 1,5% em Thumb;
  * 1.719 instruções VFP/NEON, 178 atômicas/barreiras e 309 funções com literal pools dentro do código.
* O tradutor ARM32 ainda não existe: **BLOCKED** para esses três jogos. O código IL2CPP de 32 bits assume ponteiros e objetos de 32 bits, então o alvo natural é o player Windows **x86**. Os players `win32_*_il2cpp` já são instalados junto.

### Fase 10 — Free Fire

* Relatório completo em `reports/FREEFIRE.md`. Resultado: **BLOCKED**.
* Fato novo: os SerializedFiles do jogo são do formato **22** com a versão "2018.4.12f1". A 2018.4 oficial grava o formato 17, então é mais uma evidência de engine modificado, junto com o changeset `(0)`.

### Racing Fever (2022.3.11f1, IL2CPP v29): primeiro jogo novo IL2CPP jogável

* Resultado (run_test + capturas conferidas, `reports/tests/games/racingfever.json`, capturas em `reports/tests/games/racingfever_shots/`):
  * executável, engine, primeira cena, renderização, controles, menu, jogabilidade e estabilidade (150 s): **PASS**;
  * áudio: NOT TESTED;
  * ressalva na corrida: a cena fica muito escura, os carros de tráfego aparecem pretos e a pista não mostra textura. Pode ser iluminação/shader; ainda não investigado.
* Defeitos encontrados e corrigidos (todos genéricos, valem para os próximos jogos):
  1. **Dobra de código idêntico (ICF)**. O linker do jogo juntou `il2cpp_codegen_initialize_runtime_metadata` (void) e `..._inline` (retorna `void*`) no mesmo endereço, e o código do jogo usa o retorno como classe.
     * Ligado à versão void, `object_new` recebia o endereço do slot. A exceção criada não tinha classe e o processo caía em `Class::IsAssignableFrom`.
     * `match_runtime_elf.py` agora registra os "gêmeos" (mesmo objeto, mesmo corpo completo, mesmas chamadas).
     * `gen_runtime_imports.py` liga ao gêmeo que retorna valor quando o nome casado é declarado `void` nas fontes.
  2. **Adapters por símbolo/assinatura de icall**: `Utf16ToUtf8` (as duas sobrecargas), `FormatInvalidCastException` (std::string NDK em x8), `__clang_call_terminate` e `Interlocked::CompareExchange` (sobrecargas 2022 escolhidas pela assinatura da icall). Antes só funcionavam no UNO, por nomes manuais.
  3. **Reconhecimento por literais**: `_Unwind_Resume` (4.530 landing pads) é identificado pelas strings do libunwind e ligado ao `ResumeUnwind`.
  4. **Código C# gerado fora da tabela**: `classify_frontier.py` classificou 50 helpers gerados, que agora são traduzidos via `supplemental_functions.json`.
     * O `glue` passou a incluir os alvos de runtime chamados por esse código suplementar.
     * O `glue` também passou a tirar da lista de importações os endereços já traduzidos: um handler de importação tem prioridade sobre `FindFunction`.
  5. Nomes manuais com evidência: `LastError::StoreLastError`, `os::Time::GetTicks100NanosecondsMonotonic` e `Type::AppendAssemblyNameIfNecessary` (`jogos/RacingFever/manual_names.json`).
  6. `run_test.py`: a linha informativa "unmapped (abort if called)" não conta mais como erro fatal.
* Ainda sem vínculo: 29 funções de runtime, que continuam como armadilhas FATAL. A maioria é COM/RCW (sem uso no Android), libunwind interno e `std::terminate`.
* Verificação de regressão: gerei a glue do UNO com o gerador novo. A única diferença é `FormatInvalidCastException`, que passa de armadilha para o adapter correto.

### Unity 6 (6000.5.11f1 / 6000.6.4f1): instaladores x64 baixados (MD5 ok), extração pendente

* Os instaladores Unity 6 x64 são NSIS **sólidos**: um único fluxo LZMA em +39 bytes do primeiro cabeçalho (flags 0x70). O header de 6,7 MB vem primeiro, prefixado pelo tamanho.
* O `nsis_extract.py` só suporta o modo não sólido, por isso a falha "invalid stored block lengths". É preciso implementar a extração em fluxo (4 GB, sequencial).

### Barbosa (Free Fire 1.97.1, 2018.4.11f1): tela de carregamento do próprio jogo renderizada, 122 s sem erro fatal

* Teste 20261208_191812: executável, engine, primeira cena, **render** (790 cores) e estabilidade (122 s) **PASS**. Captura: [tela de carregamento](reports/barbosa/java_jni/20261208_191812_loading_screen.png), com o [Player.log](reports/barbosa/java_jni/20261208_191812_Player.log) ao lado.
  * O que aparece é a arte de carregamento do jogo, desenhada pela Unity a partir dos assets do APK. **Não** é o logo da Garena; ele ainda não foi visto em nenhum teste.
  * Áreas pretas: um retângulo no canto superior direito e a faixa inferior.
* Correções genéricas:
  * **engine modificada da Garena**: o `ResourceManager` traz um int32 a mais (total de dependências). `unity_data.resource_manager_compat` remove esse campo só quando os dois layouts batem byte a byte e está ligado ao `dados`;
  * adaptadores para os métodos de `os::FastMutex` (`Lock`, `Unlock` e destrutor) e para `operator new`/`new[]` definidos dentro da imagem;
  * **ABI de exceções C++ embutida na imagem** (libc++abi estático acessado por stubs `$relative`): o glue gera `g_inImageAbi`, e `RegisterExceptionImports` registra os handlers nesses endereços. Os outros jogos precisam rodar `dur glue` antes do próximo build;
  * nomes manuais com evidência: `Class::Init`, `Reflection::GetAssemblyObject`, `__cxa_*` e `_Unwind_Resume` (13 no total).
* Java/JNI (resolvido):
  * **JVM**: o código de 2018 chama `InternalCalls::Resolve` direto, e a exceção vinha antes da busca JNI. Agora o `ResolveIcallApi` só lança no fim;
  * **bibliotecas nativas**: `libmain`, `anort`, `anogs` e `tprt` traduzidas e instaladas;
  * **janela**: o diálogo de resolução foi desligado via `player_settings_compat.py` (1 byte);
  * **`Class.forName`**: chamado da thread da Unity, usa o class loader do app;
  * **Looper**: preparado na thread UnityMain;
  * **`FFMainActivity.onCreate`** roda até o fim, com o `super.onCreate` reescrito para o equivalente do host;
  * **`ActivityThread` do processo**: criado no host sem attach ao `system_server`. O Android 12+ usa ele no `getSplashScreen`;
  * **`getDefaultActivityIcon`** implementado.
* Runtime 2018 / .NET 3.5:
  * `CurrentSystemTimeZone::GetTimeZoneData` com 3 argumentos;
  * `ThreadPool::Queue` nomeado;
  * `GetSerializedCulture` e `get_current_locale_name`: adaptadores fiéis à fonte;
  * `create_names_array_idx`, `create_group_sizes_array` e os dois comparadores de `bsearch` traduzidos via `supplemental_functions.json`;
  * `bsearch` com comparador traduzido, mais `strcmp`, `strncmp`, `memcmp`, `memchr`, `isalpha`, `strtol` e `strtod` na libc da GameAssembly.
* Genéricas, para qualquer jogo:
  * **STL da imagem**: detectada pelo glue (gnustl COW vs libc++). As strings devolvidas por adaptadores seguem o layout da imagem; destrutor `_ZNSsD2Ev` da gnustl adicionado;
  * **`il2cpp_defaults`**: o código de runtime traduzido o lia da cópia do jogo, que nunca é inicializada. O slot do GOT, achado via `il2cpp_get_corlib`, agora aponta para o `il2cpp_defaults` nativo.
* Anticheat: o `anort` inicializa e tenta se conectar a `anc2.bsmobile.fun:9090` (timeout); o `tprt` carrega no `onCreate`. Nenhuma verificação foi desativada, simulada ou contornada; até agora não há veredito.
* **AnimationClip do fork**: quando `m_MuscleClipSize == 0`, a engine da Garena omite o `m_MuscleClip`, e o player oficial rejeitava o arquivo inteiro ("corrupted / Position out of bounds").
  * `tools/animation_clip_compat.py` insere o campo vazio só quando o layout oficial falha e o layout sem o campo fecha byte a byte, e confere o resultado com a type tree oficial completa;
  * resultado: 829 clipes convertidos em 812 arquivos. Está ligado ao `dados`; backup em `backups/barbosa_clips_pre/`;
  * 1.208 clipes já estavam no layout oficial;
  * 235 usam outro formato do fork (`StreamedClip.curveCount` com o bit 31 ligado e `DenseClip` em blocos de 4 floats, provavelmente coeficientes). Ficaram intactos; o formato precisa ser lido no `libunity.so`;
  * teste 20261208_193750: nenhum erro "corrupted".
* **Ícone**: `tools/exe_icon.py` pega o `android:icon` do manifest (resolvido pelo `resources.arsc`, maior PNG), gera ícones de 16 a 256 px e substitui o grupo de ícone do executável. Está ligado ao `dados`. O Barbosa.exe já usa o ícone do Free Fire; backup em `backups/Barbosa.exe.pre_icon`.
* **AssetBundles com build target 13 (Android)**: o player Windows recusa esses bundles. O usuário autorizou converter e atualizar os hashes do `fileinfo`. Os bundles vêm de três origens:
  * **StreamingAssets** (15 bundles UnityFS dentro de gzip): `tools/gzip_bundle_compat.py` retargeta para 19, recomprime e atualiza SHA-1, tamanhos e nomes no `fileinfo`. Está ligado ao `dados`. O `app.apk` do host espelha o resultado (`java_apk_mirrors_streaming_assets` no pipeline.json). Backup em `backups/barbosa_streaming_pre/`;
  * **cache de conteúdo** (`LocalLow/LuchsStudio/Free Fire/contentcache`, hot update 1.97.14 que o próprio jogo baixou, UnityFS sem compressão externa):
    * `--cache` converteu os 61 bundles do Compulsory, que continuam convertidos entre execuções;
    * os pacotes Optional (`optionallocres`, `optionalpetres` etc.) não têm a linha da pasta no topo do `fileinfo` e ficam em `gameassetbundles/`. A ferramenta foi corrigida e converteu 6;
    * o jogo **revalida os pacotes Optional no servidor a cada execução**, apaga os arquivos convertidos e baixa de novo (teste 20261208_200359: `loc_pt-br` voltou ao target 13). Converter depois não resolve esses pacotes;
  * **conversão no carregamento** (`recomp/xlat/bundle_target.cpp`, genérica): o resolvedor de icalls envolve `AssetBundle.LoadFromFile(Async)_Internal`.
    * Se o arquivo é um UnityFS com outro build target, uma cópia retargetada e sem compressão é gravada uma vez em `dur_bundle_cache\`, ao lado do executável, e o player recebe essa cópia. O arquivo do jogo nunca é alterado, então as verificações de hash do jogo continuam vendo o que o servidor mandou;
    * suporta LZ4/LZ4HC e blocos sem compressão. LZMA, ou um cabeçalho inválido, é registrado no log com o motivo e o player recebe o arquivo original;
    * `LoadFromMemory` e `LoadFromStream` não são convertidos; quando usados, aparecem no log.
* Teste 20261208_200359 (com `Type::AppendAssemblyNameIfNecessary` nomeado, chamado pelo `IFix.Core.PatchManager::Load`): 150 s vivo, sem FATAL, 960 cores. Continua na tela de carregamento; a faixa inferior e o retângulo do canto seguem pretos.
* Teste seguinte: o conversor no carregamento funcionou (`loc_pt-br`: build target 13 → 19, carregado de `dur_bundle_cache\`). Sem erro de build target.
* **Looper principal do Android morria**: NPE em `Activity.initWindowDecorActionBar` ← `addContentView` ← `com.garena.unity.webview.UnityWebViewProxy`, porque o `mActivityInfo` era nulo. Sem o Looper, nada que o jogo posta na thread de UI rodava. Correção (genérica):
  * `HostActivity.attach` preenche o `mActivityInfo` (PackageManager) e aplica o tema da activity ou da aplicação, como fazem `Activity.attach` e `ActivityThread.performLaunchActivity`;
  * `android_manifest.py` passa a ler o `android:theme` dos componentes;
  * o `ApplicationInfo.theme` vem do manifest.
* **Serviço `notification`** (`HostNotificationManager`, genérico): o Windows não tem a bandeja de notificações do Android, então nada é exibido e cada post vai para o log. O serviço guarda canais e notificações ativas, e `areNotificationsEnabled` responde false (verdade neste host). O `FFLocalNotification.clearAllNotifications` lançava NPE no meio da inicialização; depois da correção o jogo **carregou a cena seguinte**.
* Runtime: `MetadataCache::GetGenericMethod` e `Runtime::GetGenericVirtualMethod` foram nomeados. O adaptador `GenericMethodGetMethod` agora também existe para v24 (antes só para v27+).
* **Icall do fork da Garena** `GameObject.Internal_AddComponentUncheckedWithType`: no `libunity.so` (0x35383c) difere do oficial (0x3537d0) só nas verificações. Não recusa o `MonoBehaviour` puro e tenta mais uma busca para tipos que não são da engine, que termina no mesmo erro. Para tipos `Component`, os dois fazem o mesmo, então o resolvedor encaminha para o icall oficial e registra isso no log.
* `capture.ps1`: janela minimizada (player em tela cheia que perdeu o foco) agora é informada como tal, e não mais como "no visible window".
* Teste 20261208_203547: o jogo chega a montar `UIRoot/UILogin/LoginPanel`. **Crash nativo** em `mecanim::animation::Clip::Transfer` ← `AnimatorController::AwakeFromLoad`: um dos 235 AnimationClips no formato `DenseClip` do fork. **É o próximo bloqueio**: o formato precisa ser lido no `libunity.so` da Garena e convertido para o layout oficial.
* Pendentes vistos no log, nenhum fatal: `PackageManager.queryIntentServices` (AdvertisingId), serviços `connectivity`, `telephony`, `sensor`, `vibrator`, `display` e `accessibility`.
* **AnimationClip de 16 bits do fork** (formato lido no `libunity.so` da Garena), convertido por `tools/animation_clip_compat.py`:
  * **StreamedClip**: com o bit 31 de `curveCount`, `data` traz quadros de 16 bits (`uint16` tempo, `uint16` nº de chaves; chave = índice + 4 coeficientes `uint16`), seguidos de `minTime`, `timeRange` e `ranges` (`CurveKey16BitRange {float4 start; float4 range}`, cada `float4` serializado como array de 4).
    * Tempo: 0 → -∞, 0xFFFF → +∞, senão `minTime + (q−1)·timeRange/65533` (amostrador em 0x2569c4).
    * Coeficiente: 0xFFFF → +∞, senão `start + range·q/65534`.
    * Validado pela continuidade das curvas: o fim de cada segmento bate com o valor da chave seguinte, com erro mediano da ordem da quantização de 16 bits.
  * **DenseClip**: com o bit 31 de `m_CurveCount`, `m_SampleArray` vem vazio, seguido de `m_16BitSampleArray` (quadros × curvas) e `m_16BitSampleRanges` (`{start, range}` por curva). Em todo clipe do jogo cada curva vai exatamente de 0 a 65535, então `valor = start + range·q/65535`.
  * A conversão só é aplicada quando a decodificação vai até o fim exato dos dados e o objeto resultante fecha byte a byte com a type tree oficial.
  * Resultado: 221 clipes convertidos; 2.258 no layout oficial; 14 ainda em outro layout (deixados como estão, a investigar). Backup do estado anterior em `backups/barbosa_clips_pre_s16/`.
* **Teste 20261208_211921: TELA DE LOGIN do jogo.** 150 s vivo, sem FATAL nem crash. Captura: [tela de login](reports/barbosa/java_jni/20261208_211921_login_screen.png), com o [Player.log](reports/barbosa/java_jni/20261208_211921_Player.log) ao lado.
  * A UI de login do jogo aparece: "REGIÃO: LOG OUT REGION", "Eu li e aceito os Termos de Serviço", "Convidado", "or" e "Debug".
  * **Todas as imagens estão pretas** (fundo, botões, logos); só o texto aparece. Hipótese a confirmar: os pacotes baixados são da variante ASTC (`versioninfo` = `587_ASTC`), um formato de textura de celular que o player OpenGL do Windows não exibe. O log não acusa erro de textura.
  * Também aparece a chave de tradução sem texto `T_28_P_G_FB_ENTRANCE`.
  * Nada foi clicado: o login como convidado contata os servidores da Garena e fica a critério do usuário.
* Build: com `DUR_RECOMP_FAST_MISSING=1`, o código traduzido sem `.obj` otimizado compila com `/Od`. Sem essa variável, o `recomp_061.cpp` passou de 2 h com `/O1`.
* Shaders: [relatório](reports/barbosa/shaders/RELATORIO.md).
  * 457 shaders, 450 deles só com GLES2;
  * 8.588 de 8.590 programas GLES2 compilaram e linkaram na RTX 5050 num contexto ES 2.0. Nenhum precisou de conversão;
  * os 2 que falharam são do LUT 3D e dependem de `GL_OES_texture_3D`; a correção está pendente de validação no jogo;
  * ferramentas novas: `tools/shader_inventory.py` e `tools/gles_shader_probe.cpp`.

* **Texturas ASTC → DXT** (`tools/texture_astc_compat.py`):
  * Com ASTC as imagens ficavam pretas, embora o contexto GLES liste `GL_KHR_texture_compression_astc_ldr`.
  * Primeira tentativa, ETC2: o player do Windows recusa ("RGB Compressed ETC2 UNorm format is not supported, decompressing texture") e descomprime na CPU. A tela ficou toda preta (teste 20261208_214214).
  * Alvo atual: DXT1 (10) para RGB e DXT5 (12) para RGBA, via etcpak, com verificação de ida e volta (erro médio por canal ≤ 12).
    * Resultado: 5.160 convertidas em 4.969 arquivos; 11 recusadas pelo limite de erro (efeitos, ícones, prédios).
    * Também ficaram como estavam 20 ETC1 (skybox `WS_Sky_*`) e 5 ETC2 (ícones).
    * Os originais estão em `backups/barbosa_data_pre_astc/`.
  * Validação: logo "FREE FIRE", `FF_UI_Logo` e o fundo `FF_fakeloading_img` decodificados do DXT ficam corretos. No jogo aparecem o fundo da tela de carregamento, o botão "SAIR", o ícone de "Convidado" e a moldura da caixa de seleção.
* **Desempenho: de 1,5 fps para 30 fps** na tela de login (720p, RTX 5050).
  * Ferramenta nova, `tools/sample_profiler.cpp`, genérica:
    * suspende cada thread, percorre a pilha com DbgHelp e conta as funções exclusivas e inclusivas, com símbolos do PDB;
    * uso: `build/tools/sample_profiler.exe PID SEGUNDOS [INTERVALO_MS] [TOP]`.
  * Causa medida: a thread principal passava cerca de 60% do tempo em `VirtualQuery`.
    * A chamada vinha de `recomp::CallNativeFallback`, que verificava se o alvo era executável e travava um mutex global **a cada** chamada nativa por ponteiro.
    * O Free Fire faz milhares dessas chamadas por frame: os patches do IFix (Tencent InjectFix) rodam num interpretador IL, `IFix.Core.VirtualMachine::Execute`, que chama métodos por reflexão (`MonoMethod::Invoke`).
  * Correção em `recomp/xlat/recomp_runtime.cpp`: a verificação continua, mas uma vez por alvo e por thread (cache `thread_local`).
  * Depois da correção:
    * 30,0 fps estáveis, 33,3 ms/frame;
    * a thread principal fica ocupada cerca de 3% do tempo (aproximadamente 1 ms de CPU por frame).
  * O limite de 30 é do próprio jogo: o monitor (`DUR_FPS=1`) agora registra `targetFrameRate 30, vSyncCount 0`, lidos da engine. No Android o Free Fire também começa em 30, e 60 é opção nas configurações gráficas do jogo.
* **Login:**
  * O anticheat (`libanort`) resolve `anc2.bsmobile.fun` (129.121.41.138) e tenta a porta 9090: ETIMEDOUT.
  * Fora do jogo, o `Test-NetConnection` do próprio Windows também falha na 9090, enquanto o ping e a porta 443 respondem. **O bloqueio é externo** (servidor ou rede), não da camada de sockets. Nada foi contornado.
  * Única outra conexão: HTTP porta 80 para um IP Cloudflare.
  * Sem esse aperto de mão, a região fica "LOG OUT REGION" e o botão "Convidado" fica cinza. A relação causal ainda não foi confirmada no código.
* Ainda faltam na tela de login a arte de fundo e o fundo dos botões, além do retângulo preto no lugar do logo na tela de carregamento.
  * As texturas estão corretas, assim como o shader do logo (`Unlit/TransparentAlphaSeperate`, `_MainTex` + `_AlphaTex`).
  * A causa ainda está em investigação: o elemento desenhado e seu material.
* **Regressão:** UNO e RacingFever não linkavam mais com o runtime atual (`g_inImageAbi`, `g_guestDefaultsSlot` e `g_gnuStlStrings` ausentes). Os dois tinham glue gerada antes desses símbolos; `dur glue` refez a glue e os dois voltaram a linkar.

* **Tela de login, análise do prefab** (`UIRoot/UILogin`, arquivo `ec31eb6009662ac47b6e7906b228798d`, NGUI):
  * O fundo (`BgPanel/Bg2`, `UITexture`) e o `Deco` vêm **desativados** no prefab; o código do jogo é que os liga. O mesmo vale para o botão do Facebook (`BtnLoginFB`) e os outros provedores: o jogo escolhe os botões pela região e pela configuração do servidor. Isso bate com o "LOG OUT REGION" sem resposta do servidor.
  * O fundo dos botões (`FF_log_Btn`, `UI_btn_Cancel_01`) vem do atlas `FF_UI_Common_assets` (`sharedassets0.assets`), que usa o mesmo shader do logo (`Unlit/TransparentAlphaSeperate`).
  * **Experimento**: as duas texturas do atlas em RGBA32 sem compressão não mudaram nada (teste 20261208_230203). **A compressão DXT não é a causa**; o arquivo foi restaurado.
  * O texto "Convidado" aparece cinza e a caixa de termos está desmarcada. No jogo os botões de login dependem do aceite dos termos, que é decisão do usuário, então não foi marcado.

* **Entrada (cliques) no login** (teste 20261208_230735, com `DUR_TRACE_INPUT=1`, log novo e opcional no adaptador de toque):
  * O jogo lê toques (`Input.touchCount` e `Input.GetTouch`), e o adaptador entrega o botão esquerdo como um dedo.
  * Cada clique, inclusive os do usuário na caixa de termos (Unity ≈ 23,65, de baixo para cima), chega como toque com fase Began (0) e depois Ended (3), com a posição correta.
  * Mesmo assim, a UI não reage. **A entrada chega à API de entrada da Unity**; a falha está depois dela: no raycast do NGUI (colisores) ou num bloqueio da própria UI.
  * Próximo passo: registrar o que o raycast do clique atinge.

* **Inicialização do login (controlador NGUI)**:
  * `PackageManager.queryIntentServices` não estava implementado. Uma `AndroidJavaException` abortava a inicialização, e o prefab ficava cru.
  * Agora `tools/android_manifest.py` extrai os `<intent-filter>` (ações, categorias, esquemas, hosts, tipos). `HostPackageManager.queryIntentServices` resolve os serviços do próprio app pelo componente explícito ou pelos filtros, com as regras do AOSP, e devolve uma lista vazia quando nada casa.
  * Resultado: botão do Facebook, versão, caixas de seleção e partículas de fogo aparecem.
  * A requisição de versão (`DUR_TRACE_WEB=1`, log novo de `UnityWebRequest`) devolve a região BR.
* **Crash no GC**: `os::Thread::~Thread` (0x19ba480), chamada por `Thread_free_internal` traduzido, não tinha binding. Foi adicionado `OsThreadDtor` (`custom_imports.cpp`, `gen_runtime_imports.py`, `manual_names.json`).
* **Arte Spine do login invisível: CAUSA E CORREÇÃO** (teste 20261209_012852):
  * Investigação com o `gl_trace`:
    * o programa do Spine (17) desenha milhares de índices com os atlas (texturas GL 55–58);
    * `_Alpha` = 1, blend PMA, vértices, UVs, cores e matrizes válidos, dentro da tela;
    * pular o desenho da UI não revela nada.
  * Contagem de texels no `glTexSubImage2D` (opção nova): os 4 atlas `NB_Sys_Login_*` (ETC2_RGBA8, formato 47) chegam à GPU com **0 texels não nulos**. No bundle os mesmos atlas decodificam corretamente (UnityPy).
  * Causa no UnityPlayer.dll do Windows: `DecompressNativeTextureFormat` (RVA 0x739b90, achada pelo PDB) só tem os decodificadores de desktop, ou seja, um switch nos formatos 10–27 (DXT/BC). Para ETC1, ETC2, EAC e ASTC ela devolve `false` sem escrever nada. O player envia o buffer zerado depois do aviso "…ETC2 UNorm format is not supported, decompressing texture".
    * Isso explica a tela preta do teste 20261208_214214 (ETC2).
    * Também explica por que só os bundles baixados em runtime (contentcache, ainda ETC2) ficavam vazios: o `Barbosa_Data` já tinha sido convertido para DXT.
  * Correção universal, `recomp/winbuild/texture_decode_compat.cpp`:
    * localiza a função no UnityPlayer.dll por assinatura de código (única no binário) e a desvia, com trampolim do prólogo de 15 bytes;
    * decodifica ETC1 (34), EAC R/RG (41–44) e ETC2 RGB/RGBA1/RGBA8 (45–47) para RGBA32 na CPU, com um decodificador próprio escrito pela especificação Khronos;
    * os outros formatos seguem para o código original;
    * se a assinatura não for encontrada, registra o motivo e não altera nada;
    * `DUR_ETC_DECODE=0` desliga o desvio.
  * Validação offline: o decodificador é bit a bit igual ao UnityPy (diferença máxima 0) em 3 texturas ETC1 e 7 ETC2_RGBA8, incluindo os 4 atlas do Spine.
  * No jogo, o log registra o desvio e o formato 47 decodificado. A tela de login fica igual à do celular: arte da colaboração com personagens e olhos, logo, Facebook, Convidado, Mais, caixas de seleção e versão. Capturas em [tela de login com Spine](reports/barbosa/etc_decode/20261209_012852_login_spine.png).
  * Nenhuma textura foi reconvertida: a correção atua só na hora da descompressão.
* `gl_trace` (diagnóstico) ganhou:
  * vetores completos de uniforms;
  * vértices lidos de cópias-sombra dos buffers (o contexto ES não tem `glGetBufferSubData`);
  * pular desenhos por textura ou programa;
  * contagem de texels não nulos e com alpha em `glTexSubImage2D` RGBA8;
  * dump de GLSL (`GL_TRACE_SHADER=texto`).

* **Java 21, `InaccessibleObjectException`**: o Gson do SDK de login (`j.d.d`) serializa por reflexão o resultado da sessão, que contém um `Throwable` (`detailMessage`). O ART não tem módulos. `tools/java_runtime.py` agora gera `--add-opens=java.base/java.lang=ALL-UNNAMED`, só esse pacote. A JVM aceitou as 12 opções (teste 20261209_013553).
* **`HostPackageManager`**: `queryIntentActivities`, `queryIntentContentProviders` e `resolveActivity` passam pela mesma resolução por intent-filter dos serviços, com a regra `MATCH_DEFAULT_ONLY` do AOSP.
* **Mouse travado a cada clique** (relato do usuário):
  * Medido com log das icalls (teste 20261209_015125): a cada toque Began o próprio jogo chama `Cursor.visible = false` e `Cursor.lockState = Locked`.
  * No Android isso não tem efeito. No player do Windows o cursor some e fica preso no centro, e o "mouse up" passava a ser registrado no centro (666,375).
  * Correção universal (`custom_imports.cpp`, `cursor_android`): os setters guardam o estado e os getters o devolvem, sem esconder nem prender o cursor do sistema, como no alvo Android. `DUR_CURSOR_NATIVE=1` mantém o comportamento do Windows; `DUR_TRACE_CURSOR=1` registra as chamadas.
  * Validado (teste 20261209_020040): o jogo continua pedindo Locked, mas o cursor fica livre e os "up" ficam na posição do "down".
* **Login como convidado** (autorizado pelo usuário). Quatro bloqueios em sequência:
  1. **Flags perdidas pelo dex2jar**:
     * no DEX, `Login$LoginRsp.this$0` é `final synthetic` (0x1010); no jar convertido era só `final` (0x0010);
     * o Gson ignora campos sintéticos; sem a flag, percorria o `Login` inteiro e quebrava em campos de `java.lang`/`java.lang.ref` (Java 21);
     * novo `tools/dex_flags_restore.py`, chamado pelo `java_runtime.py` depois do dex2jar: devolve `ACC_SYNTHETIC` (campos) e `SYNTHETIC`/`BRIDGE`/`VARARGS` (métodos) lidos do DEX, só acrescentando flags. 2.599 membros corrigidos no Free Fire; idempotente;
     * o `--add-opens` provisório foi **retirado**: não é necessário.
  2. **`UnitySendMessage` descartava tudo** ("Native libraries not loaded - dropping message for GarenaMSDK.OnLogin"):
     * `jni_unity_natives.cpp` registra `UnityPlayer.nativeUnitySendMessage`: fila entregue na thread da janela Unity via `GameObject.Find` + `SendMessage(..., DontRequireReceiver)`, chamada a cada invocação gerenciada (`engine_compat.cpp`);
     * registra também `NativeLoader.load` (true: o player já está no processo), depois de o `UnityPlayer` carregar o `main.dll`;
     * `HostRuntime.markUnityNativeLoaded` roda o método do próprio `UnityPlayer` que liga a flag, achado pela assinatura `private static void (ApplicationInfo)`;
     * validado: `UnitySendMessage: delivered GarenaMSDK.OnLogin`.
  3. **"Sem rede"**: o SDK testa `ConnectivityManager.getActiveNetworkInfo().isConnected()` antes de tudo, e o host não tinha esse serviço. Novo `HostConnectivityManager`: estado real das interfaces do Windows (ativa, não loopback, não virtual, endereço roteável; Wi-Fi ou Ethernet). Os demais métodos reportam `Unimplemented`. A primeira versão passou `null` ao construtor, o que derrubou o jogo aos 22 s (tela preta); corrigido com um serviço que reporta cada chamada.
  5. **Activities do próprio app no processo** (`HostActivityLauncher`, `HostIntents`, `HostActivityTask`, redirecionamento em `WindowBindings`):
     * `startActivityForResult` agora abre Activities do app, explícitas ou por intent-filter, de forma assíncrona no Looper principal: `attach`, token próprio, `onCreate`/`onStart`/`onPostCreate`/`onResume`/`onPostResume`;
     * `finish` fecha a Activity e entrega `dispatchActivityResult` → `onActivityResult` a quem chamou;
     * correções que isso exigiu:
       - fragment host anexado antes do `onCreate`;
       - `mComponent` (`getComponentName`);
       - `getSystemServiceName(Class)` pela tabela do próprio framework;
       - `overridePendingTransition` aceito sem efeito (sem janelas Android para animar);
       - `ActivityThread.mBoundApplication.processName` = pacote, para `Application.getProcessName()`;
     * `HostAccountManager`: contas que o app adiciona (o SDK grava a conta de convidado), persistidas em `userdata/android/system/accounts.json`.
  6. **LOGIN DO SDK CONCLUÍDO** (teste 20261209_025703):
     * com `DUR_TRACE_UNITYMSG=1` (log novo, que mostra só o tamanho de tokens e ids), `GarenaMSDK.OnLogin` = `{"accessToken":<66 chars>,"errCode":0,"mainPlatform":4,"openID":<34 chars>,"platform":4}` (convidado);
     * depois o jogo abre a `UnityWebViewActivity`, que vai até `onResume` e fecha; o jogo continua vivo aos 200 s;
     * a etapa seguinte (conexão TCP ao servidor do jogo e lobby) ainda não foi verificada: as capturas pegaram o VS Code na frente da janela.
  7. **Tela cheia ao sair da splash** (relato do usuário, causa do clique errado no "OKAY"):
     * o jogo chama `Screen.SetResolution(..., FullScreenMode)` pedindo tela cheia, e o player do Windows troca o modo da janela;
     * `screen_android` (`custom_imports.cpp`): largura e altura continuam valendo, mas o modo fica o da janela (escolha de lançamento ou Alt+Enter), como o modo de exibição de um app Android;
     * `DUR_SCREEN_NATIVE=1` volta ao comportamento do Windows. Compilado e instalado, ainda não validado.
  8. **A investigar**: ao fechar a WebView, `UWVActivityProxy` chama `Process.killProcess(pid)`. No celular o pid é o processo `:webview`; aqui é o próprio processo, e só o `UnsatisfiedLinkError` de `Process.sendSignal` impediu o fim do jogo.
  4. **Bloqueio anterior** (teste 20261209_023133): o SDK segue o fluxo real (`i.E` → `g.U` → `g.l` → `startActivityForResult`) e abre a Activity de autenticação da Garena. O `HostIntents` só abre URLs, então dá `ActivityNotFoundException`. Próximo passo: lançar Activities do próprio app dentro do processo, com resultado de volta (`onActivityResult`).
* **Pendente:** o SDK da Garena abre `UnityWebViewActivity`, uma Activity do próprio app, via `startActivity`. O `HostIntents` só trata URLs http(s) e devolve `ActivityNotFoundException`.
  9. **Depois do login (testes 20261209_030741 a 033717)**:
     * Tela "TOQUE PARA COMEÇAR" com o botão "SAIR", o que confirma a sessão de convidado aceita. A janela continua em janela: o `screen_android` foi validado ("the game asks for FullScreenMode 1 (1334x750); the window keeps mode 3").
     * O `tools/run_test.py --foreground` agora traz a janela do jogo para frente antes de cada print (a captura copia o retângulo da tela).
     * O toque chega como touch (Began/Ended com `DUR_TRACE_INPUT=1`), mas o `UIModelLogin.RequestLogin` (a requisição de login ao servidor do jogo) caía em três pontos:
       1. `FFAPI.checkPackageName` → `PackageManager.getLaunchIntentForPackage` não existia. Agora implementado como no AOSP (MAIN+INFO, depois MAIN+LAUNCHER, intent explícito NEW_TASK, null se não houver). Só este app está instalado no host.
       2. `GCommon.Checker…EAFJGAEHOGK` → `new DirectoryInfo(FFAPI.getNativeLibraryDir())` com `ApplicationInfo.nativeLibraryDir` nulo (achado com `DUR_TRACE_RAISE=1` + `tools/raise_stacks.py`). Agora o `java_runtime.py` (`install_native_libs`) copia as `lib/arm64-v8a/*.so` originais do APK e dos splits, sem alterar, para `run/JOGO/java/lib/arm64`, como faz o instalador. O `app.json` ganhou `nativeLibraryDir`, e `HostApp`/`HostPackageManager` preenchem o campo.
       3. **BLOQUEIO REAL**: `GGP.getEVData` (dados de ambiente da requisição de login) chama por P/Invoke `libGGP.so!cxa_current_primary_mal_exception` → `DllNotFoundException`. A `libGGP.so` é **empacotada/cifrada**:
          * cerca de 2,4 MB da região de código com entropia ≈ 7,2 (dados cifrados, não instruções ARM64);
          * os símbolos exportados são `ret`, e os nomes da tabela dinâmica estão embaralhados;
          * o código real só existe depois de a biblioteca se decifrar ao carregar.
          A tradução estática (`dur.bat native`) não tem o que traduzir. Desempacotá-la seria contornar a proteção (regra: não desativar nem contornar mecanismos de segurança), e criar um stub falsificaria os dados de ambiente enviados ao servidor. **Parado aqui; precisa de decisão do usuário.**
  11. **Emulador ARM64 para a `libGGP` (2026-12-09, autorizado pelo usuário)**: executar a biblioteca como ela é, sem desempacotar nem alterar.
      * Novo `recomp/jni/ggp_emu.cpp` (+ `.h`): núcleo Unicorn carregado sob demanda (`unicorn.dll` ao lado do `GameAssembly.dll`, cópia em `recomp/thirdparty/unicorn`), sem dependência de link para os outros jogos. Mapeia a `.so` como o bionic faria (segmentos RWX pois ela se decifra no lugar), aplica relocações (RELATIVE/GLOB_DAT/JUMP_SLOT), roda o `INIT_ARRAY`, e resolve exports pela tabela de hash em memória (pós-INIT). Desvio em `custom_imports.cpp ResolvePInvoke` quando o módulo é "GGP"; ABI registrada por `RegisterTypedTarget`. Camada de serviço de SO: syscalls (getpid, mmap, clock_gettime, getrandom, openat/read/close etc.) e um `/proc/self/maps` **verídico** refletindo as regiões que o emulador mapeou (como faz o qemu-user) — sem inventar aparelho falso.
      * Resultado: o emulador carrega a `libGGP`, roda a **auto-decifração** (`init[0]`) de verdade, que lê o `/proc/self/maps`. Mas o `init[1]` chama ponteiro nulo. Diagnóstico (dump de registradores no fault): `x16=0x..310e08` (GOT), `x17=0`, `lr=0x..2ded24` — um stub de PLT com a entrada de GOT zerada.
      * **Achado**: a `libGGP` traz o **próprio linker dinâmico**. As importações normais (`tan`/`sigaction`) são iscas. Ela resolve as funções da C **localizando as bibliotecas de sistema do Android (`libc.so`, `libdl.so`, `liblog.so`, `libm.so`, `libstdc++.so`, `libz.so`) no `/proc/self/maps` e percorrendo a tabela de símbolos delas**, e então preenche a própria GOT. Meu mapa só listava a `libGGP`/pilha/heap, sem libc, então a GOT ficou zerada.
      * **Escala do que falta**: para rodar fiel, o emulador precisa de um **ambiente bionic/libc ARM64 real** carregado (as `.so` de sistema do Android), para o linker da `libGGP` resolver contra elas — além de serventar os syscalls que a própria bionic faz. É praticamente um mini espaço de usuário Android dentro do emulador. E a camada de integridade é feita para detectar execução fora de um aparelho real, então mesmo completo o servidor pode recusar (bloqueio honesto, a documentar). **Decisão do usuário: trazer o bionic/libc para o emulador (subsistema grande) ou parar aqui.**
  12. **Libc fornecida ao emulador (2026-12-09, autorizado)**: tentativa de fornecer a libc que o linker da `libGGP` resolve, sem rodar bionic real.
      * `recomp/jni/ggp_emu.cpp` ganhou uma camada de runtime C: syscalls (openat/read/close/mmap servindo arquivos virtuais; `/proc/self/maps` verídico), e **bibliotecas de sistema sintéticas** (`libc.so`, `libdl.so`, `liblog.so`, `libm.so`, `libc++_shared.so`) montadas como ELF padrão em memória (ELF header + program headers + `.dynsym`/`.dynstr`/`.hash` **e** `.gnu.hash`), listadas no `/proc/self/maps`, cada export apontando para um trampolim implementado em C++ (`OnImport`: `memcpy`, `malloc`, `strcmp`, `pthread_*`, etc. — runtime C de verdade). Nomes dos exports: os 551 símbolos reais importados pelas próprias `.so` do jogo (`recomp/jni/ggp_libc_syms.h`, gerado).
      * Resultado (testes 044143 → 051509): o emulador roda a auto-decifração, o `init[0]` lê o `/proc/self/maps`, acha as libs sintéticas e **lê o cabeçalho ELF + os program headers de cada uma**. Mas resolve a GOT para apenas 2 símbolos **internos** da `libGGP` e deixa os 11 externos em **zero** — mesmo com `.hash`, `.gnu.hash` e os 551 nomes.
      * **Diagnóstico decisivo**: a tabela de símbolos da minha `libc.so` fica em `sym=+0x1d78`/`str=+0x4880`/`dyn=+0x5d98`, mas o resolvedor **só lê até o offset `0x78`** (cabeçalho + 2 program headers) e **nunca lê o `.dynamic` nem os símbolos** — descarta a lib na estrutura. Uma `libc.so` real do Android tem vários program headers (múltiplos `PT_LOAD`, `PT_NOTE` build-id, `PT_GNU_RELRO`, `PT_TLS`, `PT_GNU_EH_FRAME`); a sintética tem 2. **O linker do packer valida que as bibliotecas de sistema são genuínas e recusa uma libc fornecida/sintética — é a camada de integridade verificando que o ambiente é um aparelho real.**
      * **Parede real**: satisfazer isso exigiria (a) descobrir exatamente o que o resolvedor valida — analisar o código interno da proteção (decifrado), proibido; ou (b) carregar bibliotecas **bionic genuínas** no emulador (as `.so` reais do Android), com todo o runtime bionic e seus syscalls — um mini Android completo — e mesmo assim a proteção pode detectar a emulação por outros meios (tempo, ptrace, checagens próprias) e o servidor recusar. O emulador (`ggp_emu.cpp`, Unicorn sob demanda) fica como infraestrutura que **roda a decifração real e o linker próprio da `libGGP`**. Daqui, só com decisão do usuário sobre o caminho (b).
  13. **Bibliotecas bionic genuínas no emulador (2026-12-09, autorizado) — testado por inteiro**: `ggp_emu.cpp` passou a carregar as `.so` ARM64 **reais** do NDK (`deps/ndk/android-ndk-r27c`, API 30) — `libc.so`, `libm.so`, `libdl.so`, `liblog.so`, `libz.so`, `libstdc++.so` — byte-exatas, com os program headers, a nota de build-id e as tabelas de símbolo verdadeiras, copiadas para `run/Barbosa/sys/`, listadas no `/proc/self/maps` com caminhos `/system/lib64/...`. As chamadas às funções resolvidas são serventadas pelo runtime C do host (`ServiceImport`, por endereço→nome via `.gnu.hash`; contagem exata de símbolos pela `.gnu.hash`). Carregou todas as 6 libs `DT_NEEDED` corretamente (1368 funções da libc etc.).
      * **Resultado idêntico ao das libs sintéticas**: o `init[0]` continua **zerando a PLT GOT externa** (`0 0 0 <interno> 0 0 0 0 0 <interno> 0 0 0`) — 2 símbolos internos resolvidos, 11 externos em zero — **independentemente** de estrutura, `.hash`/`.gnu.hash`, conjunto completo de símbolos ou das libs genuínas. Com o `init` tolerante a falha para sondar: `init[1]` e `init[2]` também quebram (derefs nulos por causa da GOT zerada), e o export `cxa_current_primary_mal_exception` **nem é resolvível por nome** na tabela da `libGGP` (os nomes de export só se tornam válidos após uma inicialização que não completa fora de um aparelho).
      * **Conclusão (parede final, bem evidenciada)**: fornecer um ambiente Android genuíno (libc real + todas as `DT_NEEDED` + símbolos completos) **não** faz a `libGGP` inicializar — ela zera a própria GOT e aborta, comportamento consistente com a camada de integridade **detectando a execução fora de um aparelho real** e se recusando a rodar. Passar disso exige **encontrar e neutralizar essa detecção = reverter o anti-tamper**, que é exatamente a linha que o usuário proibiu ("sem mexer no anti-cheat"). Todos os caminhos legítimos foram esgotados. O emulador fica como infraestrutura funcional (roda a decifração real); o `RunInit` falha honestamente quando a `libGGP` se auto-aborta. **Fim da estrada fiel para o GGP.**
     * Erros esperados de um aparelho sem Google Play, tratados pelo próprio jogo: `NameNotFoundException com.google.android.gms` e `CookieApiException` (Google Play Instant).
  10. **Análise do bloqueio `libGGP` (2026-12-09, sem tocar no anti-cheat)**: busca de um caminho legítimo para executar a biblioteca como ela é.
      * `COW.UIModelLogin::CreateLoginReqInfoData` (0x2405d50) e `RequestLogin` (0x24050a4) **não têm tabela de exceção** (ausentes de `lsda.json`): a `DllNotFoundException` do `getEVData` **não é capturada** e sobe até o `EventDelegate` do botão. Ou seja, `getEVData` é **obrigatório** — sem ele o pedido de login ao servidor do jogo nunca é montado.
      * A `libGGP.so` é empacotada: ~2,4 MB da região de código com entropia ≈ 7,2 e símbolos exportados que só são `ret`. O código verdadeiro só existe depois que ela se decifra em memória, ao carregar.
      * O runtime do projeto é **AOT puro** (`ElfExecution`: tabela de funções já traduzidas + SHA-256 da imagem; `Dispatch` mapeia endereço→função traduzida). Não há interpretador. Nenhum caminho do projeto — tradução estática (`dur.bat native`) ou loader dinâmico — executa código que se gera em tempo de execução.
      * O ambiente não tem emulador de CPU (`unicorn`/`qemu` ausentes).
      * **Conclusão**: a única forma fiel de rodar a `libGGP` como ela é (deixá-la se decifrar e executar, como num celular) seria **adicionar um emulador ARM64 de espaço de usuário** só para essa biblioteca — um subsistema novo e grande, que muda o projeto de "recompilador" para "recompilador + emulador". E, mesmo assim, os dados de ambiente que ela calcula refletem um PC Windows, não um aparelho Android, então o servidor da Garena/FF pode recusar o login (resultado honesto, previsto no plano: documentar, não simular). As alternativas em processo — desempacotar a `.so`, criar stub do `getEVData`, ou corrigir o jogo para pular a verificação — **todas cruzam a linha do anti-cheat** e estão proibidas. **Decisão do usuário necessária: construir o emulador ARM64 (grande, e pode ser recusado pelo servidor) ou parar o Free Fire aqui.**

### Próximos passos

1. Free Fire: a exceção `InaccessibleObjectException` do SDK de login da Garena no Java 21 (`java.lang` não aberto ao módulo sem nome). Correção de compatibilidade legítima (`--add-opens`), sem contornar autenticação. Implementar também `queryIntentActivities` e `queryIntentContentProviders`. Fazer a regressão dos outros jogos com o desvio ETC.
2. Racing Fever: investigar a cena escura da corrida (iluminação/shader).
2. `nsis_extract.py` em modo sólido. Depois instalar 6000.5.11f1/6000.6.4f1, derivar e validar os layouts e identificar v107/v108.
3. Ponte Java para o caminho Mono: registrar as icalls `AndroidJNI*` na JVM do projeto via `mono_add_internal_call`, carregada por um assembly próprio listado em `RuntimeInitializeOnLoads.json`, sem alterar o código do jogo.
4. Unity 4.3.4 e 3.5.7 (arquivo oficial, sem MD5 publicado): Spaceships e Smash It pelo caminho Mono.
5. Regressão dos pacotes de `Desktop\Recomps` e matriz final (Fase 11).
