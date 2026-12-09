# UnityRecomp — progresso

Projeto experimental separado (não mexe em `outro projeto` nem nos APKs).
Objetivo: rodar jogos Unity IL2CPP de Android no Windows com o `UnityPlayer.dll`
oficial da mesma versão da engine e um `GameAssembly.dll` x64 cujo código de jogo
vem da tradução estática do ARM64 da `libil2cpp.so`.

Base: técnica do GoSRecomp (Castlevania: Grimoire of Souls, MIT), clonado em
`ref/cv-recomp` (commit c8e9cbd8).

## Jogos

| Jogo | Pacote | Unity | Metadata | libil2cpp arm64 | Seção `il2cpp` | Libs nativas extras |
|---|---|---|---|---|---|---|
| Among Us (pequeno, 1º alvo) | com.innersloth.spacemafia | 2019.4.9f1 (50fe8a171dd9) | v24 | 32 MB | 16,3 MB, 4.075.897 instr. | nenhuma |
| Traffic Rider | com.skgames.trafficrider | 6000.5.11f1 (5c3a1087d8e4) | v107 | 68 MB | ? | FMOD, Firebase, burst, pglarmor, resonance |

Origem dos arquivos (cópias do Lunaria, os originais não são alterados):
* Among Us: `<projeto anterior>\cache\packages\native-v1-6003149575075af0\inst`
* Traffic Rider: `<projeto anterior>\cache\packages\native-v1-158dfad6237b7f4b\inst` (XAPK em `Downloads\TrafficRider.xapk`)

## Fatos medidos

* `libil2cpp.so` do Android também tem a seção `il2cpp` separada (como no iOS/macOS):
  fronteira exata entre código gerado e runtime (`.text` = libil2cpp + libc++).
* Interface código gerado → resto (Among Us): 418 funções do runtime em `.text`
  + 36 via PLT (`memcpy`, `__cxa_*`, `_Unwind_Resume`...). `jogos/AmongUs/interface.json`.
* Relocações: só RELATIVE (234.700), ABS64, GLOB_DAT, JUMP_SLOT.
* `UnityPlayer.dll` 2019.4.9f1 usa 231 nomes `il2cpp_*`; a `libil2cpp.so` exporta 229.
* Instaladores oficiais (download.unity3d.com) existem para as duas versões.
  O de suporte IL2CPP traz `UnityPlayer.dll` **com PDB**.

## Ferramentas

* `tools/nsis_extract.py`: extrai instaladores NSIS da Unity sem executá-los.
* `tools/probe_unity.py`, `tools/elf_interface.py`.
* Toolchains: MSVC 2022, MSYS2 clang 23 (clang-cl, lld-link, alvo aarch64),
  NDK r27c (`deps\ndk`), .NET 8 runtime, Python (capstone, unicorn, pyelftools).
* Bloqueado pelo verificador de permissões: executar binários baixados (7-Zip).

## Plano (estratégia híbrida do GoSRecomp)

1. Runtime nativo: compilar a libil2cpp 2019.4.9f1 (fontes do editor) para Windows x64.
2. Carregar a `libil2cpp.so` ARM64 como dados (loader ELF, relocações) e entregar
   as tabelas de registro do jogo à libil2cpp nativa.
3. Subir o `UnityPlayer.dll` com os dados do Android convertidos para o layout do
   Windows (shaders GLES3 via `-force-gles`, alvo das serialized files).
4. Traduzir a seção `il2cpp` (tradutor do GoSRecomp adaptado para ELF; limites
   pelas FDEs do `.eh_frame`).
5. Identificar as 418 funções do runtime (compilação ARM64 com símbolos das mesmas
   fontes + casamento por grafo de chamadas) e ligá-las às nativas.
6. Exceções (LSDA do ELF), pontes nativo→jogo, icalls tipadas.

## Estado

### Marco 1 — engine + runtime nativo + dados do Android (Among Us) — ALCANÇADO
* `GameAssembly.dll` = libil2cpp 2019.4.9f1 + Boehm + zlib compilados com MSVC
  (`build.bat AmongUs`), exporta as 229 funções `il2cpp_*` que o UnityPlayer usa.
* `libil2cpp.so` ARM64 carregada como dados (`recomp/runtime/elf_image.cpp`):
  234.700 relocações RELATIVE, 274 imports.
* Registro: CodeRegistration 0x1c4f0f0, MetadataRegistration 0x1c4f828 (via slot GOT
  0x1d5aaf8), CodeGenOptions 0x176b4b1; `il2cpp_init` inicializa com a metadata do
  jogo (26.789 tipos, 11.284 classes genéricas, 3.590 invokers, 42 módulos).
* Dados: `data.unity3d` desempacotado (UnityFS/LZ4, `tools/unity_data.py`), alvo
  13 → 19 nas serialized files (cópias). O UnityPlayer cria **OpenGL ES 3.2** (pelas
  PlayerSettings do Android): shaders GLES3 do Android usados como estão.
* Carrega `globalgamemanagers` e começa `level0`; chama código gerenciado
  (cctors, `MonoBehaviour::.ctor`), que no modo diagnóstico cai em stubs.
* Para em `TransferField<AnimationCurve>`: construtor gerenciado (stub) não criou o
  objeto nativo. Esperado — falta o código traduzido.
* Diferenças de plataforma vistas: classes `UnityEngine.Windows.*` ausentes no
  CoreModule do Android (só avisos); vídeo por Media Foundation desativado em GLES.

### Fronteira nativo → jogo (descoberta)
O engine e a libil2cpp nativa só chamam código do jogo por ponteiros de assinatura
FIXA: invokers `void*(ptr, method, obj, args)`, geradores de atributos
`void(cache)`, funções de interop `(void*, void*)`. Ponteiros de método podem ficar
como endereços da imagem (o código traduzido os chama via CallIndirect). Logo as
pontes nativas não precisam das assinaturas de cada método.

### Marco 2 — Among Us RODANDO com código traduzido (30/11–01/12/2026)
* `GameAssembly.dll` (94 MB): libil2cpp nativa + 82.700 funções ARM64 traduzidas para C++
  (clang-cl /O1) + 389 funções do runtime ligadas às nativas + 11.142 pontes.
* Testado com `tools/play_test.ps1`: menu principal, diálogo de privacidade (clique), menu
  principal em português (idioma do Windows), Partida Livre → The Skeld, personagem andando
  até Administração, bots, tarefas, UI. Capturas em `run/AmongUs/test_*.png`.
* Correções descobertas no caminho (todas genéricas para Unity 2019.4):
  - `br` sempre como switch local (tabelas de salto `ldrsw; add` sem shift);
  - `ldxr/stxr` emulados como compare-and-swap;
  - icalls com trampolim de ajuste (`and w1,w1,#1; b impl`);
  - icall vazia no ARM (`IL2CPP_UNREACHABLE`) aponta para a função seguinte
    (ReportThreadStatus → RequestWorkerThread);
  - `PInvokeArguments`: nome do módulo `char` (Android) vs `wchar_t` (Windows) → adaptador;
  - método gerenciado ausente (classe removida pelo stripping, ex. NativeInputSystem) chamado
    pelo UnityPlayer do Windows → no-op registrado (`engine_compat.cpp`);
  - jogos Android que só leem toque → mouse = um dedo (`custom_imports.cpp`).

### Recompilador reutilizável (01/12/2026)
* `dur.bat tudo JOGO ARQUIVO` = novo → unity → localizar → all → build → dados; documentado em
  `LEIA-ME.md`. Testado do zero numa cópia (AmongUs2): 8 min até a pasta do jogo.
* Identificação automática melhorada (corpos de instruções, alinhamento de subsequência,
  callees parciais, icalls aliasadas pelo conteúdo da fonte). É conservadora: sem os nomes
  manuais, AmongUs2 para limpo no 1º helper não identificado (endereço no log) em vez de
  usar um nome errado. Os nomes manuais do Among Us (com evidências) ficam como guia.
* Among Us reconstruído do zero com o pipeline final: menu → Partida Livre → The Skeld OK.

### Traffic Rider — tentativa, estado e bloqueios
* `dur.bat novo` aceita o XAPK: Unity 6000.5.11f1 (5c3a1087d8e4), seção `il2cpp` presente
  (34 MB de código gerado), metadata **v107**.
* Bloqueios, na ordem em que aparecem:
  1. O instalador da Unity 6 (NSIS) usa compressão sólida com filtro (BCJ2/x86); o
     extrator Python só cobre o formato da Unity 2019. Saída: 7-Zip (bloqueado pelo
     verificador de permissões nesta sessão; o usuário pode liberar) ou implementar BCJ2.
  2. Metadata v107 e estruturas de registro da Unity 6: `il2cpp_metadata.py`,
     `generated_set.py`, `gen_bridges.py` e `localizar` precisam da versão nova (layouts das
     fontes 6000.5 depois de extraídas).
  3. libil2cpp da Unity 6 depende de baselib (o GoSRecomp usou `baselib.dll.lib` do player).
  4. 18 libs nativas extras: Burst (`lib_burst_generated.so`, código C# compilado que o jogo
     chama — teria de ser traduzido como o il2cpp), FMOD (áudio), Firebase, AppLovin e os
     SDKs de proteção `libpglarmor.so`/`libnms.so` (não contornados; se forem obrigatórios,
     o jogo fica bloqueado).
  5. Gráficos: o player Windows da Unity 6 não tem GLES; os dados teriam de trazer shaders
     Vulkan (não confirmado: os blobs de shader são LZ4 dentro do objeto Shader).

### Unity 2022 (metadata v31) — em andamento (01/12/2026), jogo de teste: Temple Run 2022.3.62f2
Feito e genérico (vale para outros jogos 2022):
* `nsis_extract.py` lê os instaladores novos da Unity (NSIS "big installer": comprimento de
  64 bits, entradas de 9 ints com offset de dados de 64 bits, códigos de string 1–4).
* `tools/il2cpp_versions.py`: layouts por versão (v24 = 2019, v31 = 2022) usados pelo leitor
  de metadata, `generated_set`, `gen_bridges`, `localizar`. Saída v24 idêntica à anterior.
* Build nativo da libil2cpp 2022 com baselib (`baselib.dll.lib` do player) e C++17;
  `g_CodegenRegistration` no lugar de `RegisterRuntimeInitializeAndCleanup`;
  invokers de 5 argumentos; `moduleInitializer` com ponte `void()`.
* Referência ARM64 2022 com baselib Android; `.splitN` dos dados juntados no `dados`.
* Player 2022 também cria **OpenGL ES 3.2** com os dados do Android (modo stub: cena carrega).
* Tradutor: `.rodata` fora do segmento executável (NDK novo) → strings lidas da imagem toda;
  `mrs tpidr_el0` (canário do stack protector do Bionic) → bloco TLS por thread;
  `fmin/fmax` vetoriais.
* Headers de icalls que mudaram de pasta (`vm-utils/icalls/...`) vêm das linhas `>` do
  `libil2cpp.icalls`.
* Adaptadores: `GenericMethod::GetMethod(gmethod, bool)` é private na 2022 → reproduzido com
  as duas sobrecargas públicas; **ClassLibraryPAL para Windows** (`pal_windows.cpp`): os
  `SystemNative_*` (stat, diretórios, rename, unlink, erros...) que a BCL Android 2022 chama.
* Funções do runtime cujo endereço o código gerado toma (stubs de invoke de delegates da 2022)
  passam a ser código gerado e são traduzidas.
* Fronteira: `.data.rel.ro` não conta como estado gravável (typeinfo/vtables já relocados) →
  o helper que lança exceção gerenciada (`__cxa_throw` do wrapper) é traduzido.
* **StreamingAssets / Addressables**: `dados` copia `assets/*` do APK (menos `bin`) para
  `<Jogo>_Data/StreamingAssets`; bundles UnityFS têm o build target convertido 13→19
  (`unity_data.retarget_bundle`, regravados sem compressão, mesmos arquivos e offsets).
  O catálogo do Addressables guarda o **CRC de integridade** de cada bundle: o original é
  conferido com o CRC do desenvolvedor (diferença = aborta) e a cópia do catálogo recebe o CRC
  (CRC32 dos dados descomprimidos, igual ao que a Unity calcula) e o tamanho do bundle
  convertido — a verificação continua ativa sobre o que o jogo carrega; CRC 0 continua 0.
* **Caminhos**: a BCL Android usa regras Unix (só `/` inicia caminho absoluto) e prefixa
  `C:/...` com o diretório atual. Na fronteira com o Windows (PAL `SystemNative_*` e icalls
  `MonoIO` com caminho) vale a regra do Windows: o último caminho absoluto (`X:\`/`X:/` após
  um separador) — `recomp/xlat/host_path.h`.
* **Plugins nativos**: tabela `PLUGINS` em `dur_setup.py` — para um `.so` Android conhecido,
  o `dados` baixa o pacote oficial do fornecedor e põe a build Windows x64 da mesma versão
  (Firebase 13.2.0: `FirebaseCppApp-13_2_0.dll`, 1533 exports, os 183 pontos de entrada que
  o jogo usa conferidos).
* **Reverse P/Invoke** (callbacks nativo → gerenciado: SWIG do Firebase, TLS da Mono):
  `il2cpp_metadata.py` gera `reverse_wrappers.json` (token → índice → assinatura) e
  `gen_bridges.py` cria uma ponte tipada por callback (inteiros/ponteiros em x0–x7 e pilha,
  float/double em v0–v7, structs inteiras de 8 bytes por valor, de 16 bytes por referência
  no Win64). Temple Run: 90 de 90. `ScopedThreadAttacher` (anexa threads nativas) ligado por
  adaptador (construtor/destrutor in-place).
* PLT de símbolos que a própria imagem define (libc++ estática com visibilidade padrão):
  tratados como chamada local — a definição é traduzida e a entrada PLT aponta para ela.
* Diagnóstico `DUR_TRACE_RAISE=1`: origem (lr do convidado e cadeia x29) de cada exceção
  gerenciada lançada pelo código traduzido.

* `ScopedThreadAttacher`, `__cxa_guard_*` (estáticas locais), funções só com estáticas
  locais privadas sob guarda, nomes sobre tipos `std::__ndk1` (não ligáveis) → traduzidos.
* Instruções PAC/BTI do espaço HINT (`paciasp`, `autiasp`, `bti`...) = NOP, como num ARMv8.0.
* Fuso horário: a BCL Android monta `TimeZoneInfo.Local` só pelo icall
  `CurrentSystemTimeZone.GetTimeZoneData`, que na libil2cpp Windows devolve `false` de
  propósito (a BCL Windows lê o registro) → adaptador com os dados do Windows
  (`GetTimeZoneInformationForYear`) nas convenções da versão POSIX.
* Divisão estável das funções traduzidas entre arquivos (hash do endereço): retradução
  incremental recompila só os arquivos afetados (segundos em vez de ~27 min).

Estado do Temple Run (01/12/2026), medido:
* Roda 60 s+ sem FATAL e sem NullReferenceException; renderiza o mundo 3D (templo, ponte,
  rochas, água — `run/TempleRun/test_1.png`), a interface com texto localizado; Firebase
  Windows inicializa; o diálogo do próprio jogo responde ao clique (OK fecha).
* **Bloqueio atual — dependências do Java do Android**: o código do jogo foi compilado com as
  implementações `_Android` de rotinas que chamam o framework Android via JNI, que não existe
  no Windows:
  - `ImangiSystemUtilities_Android.GetAndroidVersionNumber` (lê `android.os.Build.VERSION`)
    → `FeatureStateConfigData` inválida → diálogo "Configuration Parse Error 1246";
  - `PrivacyManager.StartCMPFlow` → SDK Google Mobile Ads escolhe o cliente pela plataforma;
    fora do Android procura `GoogleMobileAds.Unity` (cliente de editor, ausente no build) →
    `Activator.CreateInstance(null)` → a corrotina de promo/consentimento morre e o menu
    principal não aparece (cena do templo sem interface; toques não têm efeito).
  Resolver exigiria emular o framework Android/JNI e inventar respostas (versão do Android,
  resultado de consentimento) — fora das regras do projeto; registrado como limite.
  O mesmo vale para qualquer jogo cujo fluxo inicial dependa de SDKs Java.

### Heart Potion Sort (Unity 2022.3.62f3) — JOGÁVEL (01/12/2026)
Segundo jogo 2022, sem SDKs (`dur.bat java`: só o wrapper Play Asset Delivery da Unity).
Testado com cliques reais (`tools/play_test.ps1`, `run/HeartPotion/test_*.png`): abertura
animada → Level 1 → selecionar garrafa e despejar em outra funciona com a lógica do jogo
(camadas de cor movidas corretamente em duas jogadas seguidas). Sem FATAL, sem exceções.
O que entrou no recompilador por causa dele (genérico):
* Tradutor: `shll/shll2`, `shrn/shrn2`, `fcvtn/fcvtn2`, `subhn/addhn(2)`, `sli/sri`, `orn`
  vetoriais, `fsqrt` e `frint*` vetoriais (139.170 de 139.170 funções traduzidas).
* **GC incremental**: o `boot.config` do jogo (`gc-max-time-slice=N`) decide como a
  libil2cpp nativa é compilada (`IL2CPP_ENABLE_WRITE_BARRIERS`, fatia de tempo), como a Unity
  faz na build; o código gerado chama a barreira de escrita do GC nesses jogos.
* **Nomes de jogos irmãos** (`tools/sibling_names.py`, automático no `analyze`): jogos já
  resolvidos da mesma família Unity e metadata emprestam nomes por corpo normalizado idêntico
  (único nos dois lados) ou pela mesma sequência de ≥3 chamadas nomeadas (tamanho ±15%).
  O Heart Potion herdou 11 nomes do Temple Run (inclusive os 5 manuais); 2 manuais novos.
* libm: `sincos(f)`, `asin`, `sinh/cosh/tanh`, `log2`, `logb`, `hypot`, `scalbn`, `acosf`,
  `logf`, `ldexpf`.
Observação: o player Windows avisa "Failed to decompress ... ETC2" para algumas texturas
(formato de compressão do Android); as visíveis no jogo aparecem corretas.

## Suspects (Unity 2021.3.56f2, metadata v31) - bindings em lote (2026-12-02)
Crash anterior: `FATAL: translated code called runtime function 0xc77d10 (?)`.
Estratégia sistemática (não mais uma função por crash):
* `tools/classify_frontier.py JOGO [--apply]`: classifica toda a fronteira por evidência
  do binário (região do `.text` antes do runtime, chamadas a métodos gerenciados / código
  gerado / API `il2cpp_codegen_*`, TLS/syscalls, globais). Relatório em
  `jogos/Suspects/frontier_classes.json`. 0xc77d10 era código **gerado** (lambda de `finally`
  dos sockets: Monitor.Enter/Exit, SafeHandle, SocketException), não runtime.
  108 funções promovidas para tradução (107 helpers gerados + `PlatformAndroidGetMemoryUsage`,
  plugin nativo `__Internal` da telemetria).
* **Bug corrigido em `tools/runtime_frontier.py`**: só olhava `.text`, então métodos
  gerenciados da seção il2cpp chamados por helpers traduzidos entravam na fronteira como
  "no FDE" e o stub `Unbound` registrado para eles **sobrepunha a função traduzida** no
  `CallImport` (44 casos: Monitor.Enter/Exit, Array.Clear, Interlocked.CompareExchange...).
* `tools/refrontier.py JOGO`: refaz só interface + fronteira (sem o `analyze` completo).
* `tools/callsig_match.py JOGO frontier`: nomeia funções do runtime pela sequência de
  chamadas nomeadas comparada às 3 referências compiladas. 11 nomes verificados (ordem
  das chamadas idêntica) em `jogos/Suspects/manual_names.json` (junto com as 6 correções
  manuais anteriores, que agora sobrevivem a um `analyze`).
* Adaptador `RaiseExceptionForNotFoundInterface` (estática no runtime nativo).
* Stubs: 183 -> 19 (3 são patches do erratum 843419, nunca chamados; 2 throw do libc++ NDK;
  14 funções de GC/threads/COM sem nome, fora do caminho atual).
* `tools/run_test.py JOGO --seconds N`: roda com timeout, arquiva logs em
  `run/JOGO/test_runs/<data>/` e resume FATAL, crash nativo e exceções gerenciadas.
Resultado: sem FATAL; o jogo fica vivo (loop de Update/LateUpdate do AppDelegate, câmera,
Mirror), mas a **tela fica preta**: o boot assíncrono (UniTask) do AppDelegate falha com
`Exception: Field currentActivity ... not found` (JNI `UnityPlayer.currentActivity` - não há
JVM no player Windows). Próximos bloqueios conhecidos: camada JNI/Java; plugins nativos
`libAkUnitySoundEngine.so` (Wwise) e `libpitaya-android.so` (rede) sem build Windows.

### Suspects — camada Android/JVM, Wwise, boot (2026-12-02/03) — PAUSADO
Estado medido (relato do usuário + logs `run/Suspects/test_runs/2026120*`):
* **Sai da tela preta**: a interface de consentimento aparece e o **áudio (Wwise) funciona**.
* **Bloqueio atual**: a janela fica "Não está respondendo" e o carregamento fica em 0%.
  A captura das pilhas de todas as threads (cdb -pv, `scratchpad/hang_stacks.sh`) ainda não
  foi obtida: na última tentativa o processo caiu antes (crash nativo `0xC0000005` logo após
  `[Identification] AccountID`, run `20261203_012608`) — também a investigar (não é
  determinístico: o run `20261203_012500` passou desse ponto).
Feito (genérico, vale para os jogos com `unityrecomp_java.cfg`):
* JVM JDK 21 dentro do processo (`recomp/jni`), 193 icalls `AndroidJNI`, classes do APK
  (dex→jar) e framework Android (android-all 14 robolectric) + classes host
  `recomp/jni/java/dur/android` (Context, PackageManager com manifesto/metadata, Looper,
  ContentResolver, SharedPreferences). Métodos abstratos não implementados são gerados
  (StubGen) e **registram-se como não implementados** (nada de retorno falso).
* `Application.platform` = Android (11), `identifier`/`version` do manifesto (`java/app.json`)
  → resolveu as 4063 NREs (`WindowsFacebookGameObject.Update`) e o BundleId da identificação.
* ServiceManager do host (`BinderInternal.getContextObject` → `HostServiceManager`):
  serviços `mount` (HostStorageManager: um volume emulado montado, `external/`) e `package`
  (HostIPackageManager). Corrigiu a NPE do Topaz `getFirstInstallId`
  (`Environment.getExternalStorageState`) que impedia o `StartupCoroutine` (tela preta).
* **Wwise**: integração oficial 2025.1.13 (mesmo conjunto de 1401 exports `CSharp_`), adaptador
  gerado (`tools/pinvoke_adapter.py`, `tools/wwise_plugin.py`): numeração `__SWIG_N`,
  strings LPStr→LPWStr, caminhos de assets → StreamingAssets. 1391 alvos resolvidos.
* **P/Invoke tipado** (`tools/gen_pinvoke_abi.py` + `recomp/xlat/pinvoke_typed.cpp`):
  AAPCS64 → Win64 com float/double/HFA (Vector3 por valor).
* `DUR_TRACE_RAISE=1` também registra os throws do C++ do host (VEH) e
  `tools/raise_stacks.py` mapeia a pilha para métodos.
Pendente no Suspects: pilhas do travamento (função exata), AssetManager natives /
`getResources()`, `resolveContentProvider`, `telephony_subscription_service`, Pitaya
(`libpitaya-android`: DLL Windows da Steam exporta as 18 funções, versão/ABI não verificadas),
Vuplex, GME, pasta de cache LocalLow da Unity, ligar `wwise_plugin` no `dados`.

### Suspects — diagnóstico nativo do TextGenerator (2026-12-03)

* Reproduzido em CDB ao vivo (`test_runs/20261203_021332_live/cdb-live.txt`). O log e o minidump de `20261203_012608` confirmam 9,5 s, `0xC0000005` e gravação em `0x000002d000000500` no parâmetro `uint32_t* error`, em `TextGenerator.cpp:892`.
* `methods.json`: `184e640` e `184e300` são sobrecargas de `TextGenerator.Populate_Internal`; `184e1f8` é `PopulateAlways`, `184e168` é `PopulateWithError` e `184dfb8` é `PopulateWithErrors`. `InvokeFontTextureRebuiltCallback` chama `FontUpdateTracker.RebuildForFont`, que reentra por `Graphic.DoMeshGeneration` e `Text.OnPopulateMesh`.
* Causa confirmada na disassembly em `20261203_012608/cdb-args.txt`: a DLL de 01:20 escreve o ponteiro no slot ARM64 `sp+0x40`, mas a ponte o lê em `sp+0x20` e também lê inteiros a cada 4 bytes. A correção genérica de `tools/recomp/abi.py` para os slots de 8 bytes já existia no código gerado de 01:44. A compilação incremental encontrada em andamento ainda não chegou à linkedição; o objeto de `f_184e640` já foi recompilado.
* `test_runs/20261203_021441_live`: captura PNG do consentimento em 0% e pilhas das 102 threads. A thread principal estava em `GfxDeviceClient::WaitForPendingPresent` e a `UnityGfxDeviceWorker` em `SwapBuffers` → NVIDIA → espera de VBlank. Uma amostra dessa espera também pode ocorrer num frame normal; falta confirmar a responsividade e se a mesma espera persiste em amostras sucessivas.


### Suspects — validação do ABI, dependências e menu

* Link de validação em `build/Suspects/abi_validation`. Reutilizei os objetos novos, preservei `/Od` em `recomp_000.cpp` e usei `/Od` nos três arquivos ainda pendentes da compilação otimizada (`062`, `076`, `079`). A disassembly de `f_184e640` no objeto novo lê `error` de `sp+0x40`. DLL e PDB anteriores arquivados em `test_runs/20261203_021841_before_aapcs`.
* Três execuções com a correção passaram do crash, duas padrão e uma com `-force-gfx-st`. As janelas responderam a `WM_NULL` durante a tela em 0%, e não foi necessário alterar a configuração gráfica. As pilhas em 0% mostram esperas de apresentação de quadro, sem um deadlock demonstrado.
* Pitaya: extraí os 18 nomes dos wrappers ARM64 e verifiquei todos no ELF e no PE oficiais. Conferi os argumentos das funções de inicialização, requisição binária e caminho do certificado em disassembly. Android contém OpenSSL 1.1.1q e Steam contém 1.1.1b. A cópia experimental `run/Suspects/libpitaya-android.dll` executou `pc_unity_init_log_function` e `pc_unity_lib_init`, e eliminou a exceção da classe no boot. Certificados, callbacks de rede e uma partida continuam por validar. A instalação da Steam foi usada somente para leitura.
* A consulta do Google Billing usa Intent com pacote explícito `com.android.vending`. `HostPackageManager.queryIntentServices` agora retorna zero serviços para consultas restritas a pacotes que não existem no host. Esse foi o comportamento testado em `20261203_022238_package_query`, que avançou para a cena 3D. O Play Core registrou por conta própria `AgeSignalsService: onError(-2)` porque a Play Store está ausente.
* GME: os 14 wrappers Android de `TencentGME` encontrados têm exports Windows correspondentes. Com as cópias locais `TencentGME.dll` e `gmesdk.dll` fornecidas pelo jogo da Steam, a execução chegou ao menu e apresentou o formulário de apelido (`20261203_022358_gme/shot-29.png`). Viveu 75 s e respondeu a `WM_NULL`. A chamada Java `GMESDK.setApplicationContext` ainda não está disponível; voz não foi verificada. `getResources` e `AssetManager` ainda falham, e a Vuplex Android depende de uma ponte distinta da DLL desktop.


### Suspects — teclado no Windows e início da partida

* O formulário de apelido recebeu cliques, mas o log registrava repetidamente `MissingMethodException: UnityEngine.TouchScreenKeyboard::IsInPlaceEditingAllowed()`. O adaptador em `recomp/xlat/custom_imports.cpp` fornece edição de texto local quando esse icall não existe no player Windows.
* Build final em `build/Suspects` e implantado em `run/Suspects`: o build incremental do teclado recompilou só `custom_imports.cpp`, reutilizou as 97 unidades traduzidas da compilação anterior e preservou `/Od` de `recomp_000.cpp`. A execução `20261203_022738_keyboard` abriu o menu com o perfil salvo, e o log deixou de registrar a exceção de teclado.
* O botão Jogar abriu a coleta oficial de idade (`20261203_022738_keyboard/play.png`), à espera de preenchimento pelo jogador. A janela ficou aberta.
* Vuplex: o módulo Android exporta `JNI_OnLoad`, ausente na DLL Windows, cujos exports pertencem à integração desktop. GME: o módulo Android tem 59 exports JNI, ausentes no `gmesdk.dll`, embora 89 símbolos coincidam entre os binários. Esses pontos de entrada Java permanecem pendentes.


* Após o preenchimento da verificação oficial pelo jogador, a mesma execução entrou em uma sala pública Iniciante, em português, no mapa A Mansão (`20261203_022738_keyboard/match-status.png`). A sala aguarda o mínimo de seis jogadores.


* A navegação real também criou uma sala privada no modo Clássico. A interface mostra o jogador como anfitrião com o botão Começar desativado até haver quatro jogadores. A movimentação dentro de uma partida segue pendente. O jogo continua aberto.
* Ao carregar A Mansão, o Wwise registrou `AK_FileNotFound` para bancos por evento. Por exemplo, `play_amb_dinning` figura como evento de `amb_internal_general.bnk` nos dados do APK. O áudio inicial continua funcional; o áudio ambiente da partida precisa de validação.


**Pausa do Suspects (2026-12-03).** Cópia da distribuição funcional em "C:\UnityRecomp\build\Suspects\paused_20261203_024516/runtime", com hashes conferidos dos executáveis, DLLs, PDB e configuração Java. O original continua em run/Suspects com o perfil e os logs, preservados fora da cópia. A versão arquivada inclui os ajustes de ABI do TextGenerator, teclado, consulta de serviços e plugins locais. Menu e salas pública e privada validados. O último teste terminou antes de uma partida completa.


### Temple Run — retomada (2026-12-03)

* Base 1.44.0 (29906702), Unity 2022.3.62f2. Reativei `unityrecomp_java.cfg` a partir da cópia pausada. O run `20261203_024619` confirmou HotSpot 21, AndroidJNI e 121 bindings de framework, além de reproduzir `ResourcesImpl.<clinit>` → `ImangiLocale.GetCurrentLocale` → `RecordManager.Awake`. O cache nativo foi reutilizado.
* `ResourceBindings` liga métodos estáticos do framework aos equivalentes de mesma assinatura da porta Java de recursos. `HostContext.getResources/getAssets` carrega a tabela e os assets originais do APK. `NativeAllocationRegistry` libera os recursos com o Cleaner do JDK 21. O jogo confirmou país, idioma e fuso do Windows em `20261203_025022` e o Billing detectou Play Store ausente com `BillingUnavailable`.
* Depois da falha Java, rastreei o próximo erro de `RecordManager.Awake` até o stub de Firebase Analytics da DLL desktop. Encaminhei as operações de usuário, coleta e eventos à SDK Java do APK. A execução `20261203_025452` passou por elas, carregou a configuração de cenário e registrou uma solicitação real de consentimento no UMP. O jogo registrou timeout com `IsCMPDone = False`. Nenhuma resposta de consentimento foi criada.
* `FeatureStateConfigData.get_ErrorCode` devolve literalmente 1246 no ARM64, o que identifica a família de configuração associada ao diálogo antigo. O 1246 ainda não reapareceu com a JVM ativa. A disponibilidade do arquivo de defaults foi verificada no APK e na cópia, com o mesmo JSON vazio de origem.


### Temple Run PC Edition (2026-12-03)

* A base Android recompilada chegou ao menu e iniciou uma corrida pela ação original MainMenu.OnPlayClicked. Foram reutilizados o Android Host, o JDK 21 e os recursos originais do APK. O UMP fez a solicitação real e o jogo prosseguiu pelo próprio timeout (IsCMPDone=False).
* A cópia independente está na Área de Trabalho, em TempleRun-PC, e abre pelo TempleRun-PC.exe. O PCSettings.json configura resolução, tela cheia, 60/120/ilimitado (0), volume, sensibilidade e teclas. Os logs ficam em logs e os dados graváveis em userdata. A DLL e o JAR originais de run/TempleRun mantiveram os hashes do backup. O Suspects segue arquivado em build/Suspects/paused_20261203_024516/runtime.
* A ponte reutiliza os swipes, o acelerômetro e os icalls originais da Unity. O teste gerou um gesto por acionamento mantido para pulo, deslize e ambas as curvas, além de inclinação ±0,85 com retorno a zero. O ESC exibiu a pausa real. O teste identificou uma chamada duplicada de pausa na retomada e a última build passou a delegar o ESC físico ao jogo. O XInput mantém a rota pela camada de compatibilidade.
* Evidências no pacote: validation_20261203_050028/current.png mostra uma corrida com 7.480 pontos e 20 moedas. validation_20261203_050232/audio.txt registra áudio da sessão. validation_20261203_050454_controls contém capturas 16:9 e o teste de pausa. A Unity recebeu 1920×1080 e o ambiente de teste mostrou uma janela de 1600×900. O teste mediu 60 FPS e amostras de 118,3 e 118,7 FPS no modo 120. PCSettings.json voltou para 60.
* Validação interrompida a pedido do usuário. Faltou confirmar cada ação no personagem durante uma corrida completa, a retomada com o último binário, a restauração de um progresso novo, 1920×1080 observado, XInput com controle físico e o modo ilimitado. O jogo gravou os arquivos locais durante os testes.

### Android Host — armazenamento e caminhos (2026-12-03, a partir do UNO)

* `libcore.io.Linux.statvfs/fstatvfs` nativos com `GetDiskFreeSpaceExW` (64 bits) e mapeamento dos caminhos Android para as pastas do Host; `ANDROID_DATA`/`EXTERNAL_STORAGE` reais antes da JVM; `StorageManager.getAllocatableBytes/allocateBytes` e serviço `storagestats`. Corrigiu o "Espaço insuficiente" do UNO (`StatFs` lançava `UnsatisfiedLinkError`).
* `tools/java_runtime.py`: as classes do APK usam `/` como separador de `java.io.File` (`dur.android.AndroidPaths`, reescrita ASM em `java/apk-android`), como no Android.
* Detalhes e medições em `build/UNO-isolated/PROGRESSO.md`. As cópias já implantadas do Temple Run e do Suspects não foram alteradas nem testadas com o novo Host; valem a partir do próximo `dur.bat build`/`jvm` de cada jogo.
