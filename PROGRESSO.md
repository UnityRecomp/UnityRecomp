# UnityRecomp — progresso

Projeto experimental separado (não modifica os APKs originais).
Objetivo: rodar jogos Unity IL2CPP de Android no Windows com o `UnityPlayer.dll`
oficial da mesma versão da engine e um `GameAssembly.dll` x64 cujo código de jogo
vem da tradução estática do ARM64 da `libil2cpp.so`.

Base: técnica do GoSRecomp (Castlevania: Grimoire of Souls, MIT), clonado em
`ref/cv-recomp` (commit c8e9cbd8).

## Jogos

| Jogo | Pacote | Unity | Metadata | libil2cpp arm64 | Seção `il2cpp` | Libs nativas extras |
|---|---|---|---|---|---|---|
| Among Us (pequeno, 1º alvo) | com.innersloth.spacemafia | 2019.4.9f1 (50fe8a171dd9) | v24 | 32 MB | 16,3 MB, 4.075.897 instr. | nenhuma |

Origem dos arquivos: cópias locais dos jogos para teste; os originais não são alterados.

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
  NDK r27c (`ANDROID_NDK_HOME` ou `ANDROID_NDK_ROOT`), .NET 8 runtime, Python (capstone, unicorn, pyelftools).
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

### Cópia de teste (UnityRecomp-Teste) — Temple Run, investigação JNI (01/12/2026)
Trabalho só nesta pasta (o projeto original segue em paralelo).

**Patches experimentais aplicados antes (scripts em Downloads), avaliação:**
| patch | efeito | avaliação |
|---|---|---|
| `patch_jni_trace` | loga a resolução dos icalls AndroidJNI | diagnóstico genérico — mantido e ampliado (abaixo) |
| `patch_host_memory_test` | `ImangiSystemUtilities_Android.GetTotalMemory` devolve a RAM real do Windows | dado verdadeiro, mas editado à mão em `recomp_060.cpp` gerado: some numa retradução |
| `patch_android_release_test` | `AndroidVersion.get_RELEASE` devolve `DUR_ANDROID_RELEASE` | **valor inventado** (não há versão de Android no Windows); editado em `recomp_051.cpp` |
| `patch_android_factory_test` + `client_runtime_test` | fazem as fábricas dos SDKs Google verem plataforma Android (2→11) | levam a `com/google/android/libraries/ads/mobile/sdk/*` e `com/google/unity/ads/nextgen/*`, **classes ausentes do próprio APK** — o caminho escolhido nem num celular funcionaria; editados em `recomp_069/083/034/004/049.cpp` |
Todos os quatro últimos são opt-in por variável de ambiente e reversíveis (`--undo`); nenhum
deles destrava o menu.

**Correções desta etapa:**
* `iterate.ps1`: só encerra processos cujo executável está em `run\JOGO` desta cópia (antes
  fechava qualquer `TempleRun.exe`, inclusive o do projeto original).
* `DUR_TRACE_JNI=1` agora também registra, por nome, cada `FindClass`, `GetMethodID`,
  `GetStaticMethodID`, `GetFieldID`, `GetStaticFieldID` e se o player devolveu NULL
  (`custom_imports.cpp`, `jni_trace`; resultados passados adiante sem alteração).
* Isolamento de dados: o player guarda dados em `%USERPROFILE%\AppData\LocalLow\Imangi
  Studios\TempleRun` e preferências em `HKCU\Software\Imangi Studios\TempleRun` — caminhos
  definidos pelo UnityPlayer.dll (empresa/produto), **compartilhados** com a cópia original;
  não há opção de linha de comando para mudá-los.

**Medido (`run\TempleRun\unityrecomp_recomp.log`, DUR_TRACE_JNI=1):** no player Windows *toda*
`FindClass` devolve NULL sem exceção Java pendente — a JNI da Unity no Windows é um stub.
Classes pedidas na abertura, em ordem: `com/imangi/imangiutilities/ImangiFileSystem`,
`com/unity3d/player/ReflectionHelper` (proxies da Unity), `java/lang/reflect/Field`,
`com/imangi/imangiutilities/ImangiLocale`, `ImangiAndroidLog`, `java/util/Locale`,
`android/os/Build$VERSION`, `ImangiXLSHelper`, (com o patch de fábrica)
`com/google/android/libraries/ads/mobile/sdk/MobileAds`, `java/lang/System`,
`com/google/unity/ads/nextgen/UnityMobileAds`, `com/applovin/mediation/unity/MaxUnityPlugin`,
`MaxUnityAdManager$BackgroundCallback`.

**Fluxo até o menu (análise estática das chamadas + log):**
1. `PromoFile.ProcessPromo` → `FinishPromoProcessing` → `PrivacyManager.StartCMPFlow`.
2. País/idioma: `ImangiLocaleManager_Android.GetCurrentLocale_Internal` → Java
   `ImangiLocale.GetCurrentLocale()` → NULL no Windows → `IsConsentRequiredForCountry` não
   decide. (Com país conhecido e não regulado o jogo chama `CMPFlowFinished` sem SDK.)
3. Caminho de consentimento UMP + `StartBootCMPWatchdog` (fallback do próprio jogo:
   `"timed_out"` após N s se o SDK não responder).
4. **Bloqueio**: tanto o fim normal (`CMPFlowFinished` → `"completed"`) quanto o fallback
   (`BootCMPWatchdogCoroutine` → `"timed_out"`) chamam `GameController.LogBootConsentOutcome`
   **antes** de seguir (`RequestATTAfterCMP`). Esse log monta `AdServiceStateParams`, que
   consulta o AppLovin MAX → `MaxSdkAndroid..cctor`:
   `new AndroidJavaClass("com.applovin.mediation.unity.MaxUnityPlugin")` +
   `CallStatic("setBackgroundCallback", proxy)` → FindClass NULL → "JNI: Init'd
   AndroidJavaObject with null ptr!" → `TypeInitializationException` → a corrotina morre e o
   menu não aparece. `MaxSdk : MaxSdkAndroid` é escolhido em tempo de compilação
   (`#if UNITY_ANDROID`), então esse caminho é JNI em qualquer caso.

**Caminho JVM (prova de conceito, `scratchpad\jvmpoc`):** o JDK 21 instalado
(`C:\Program Files\Microsoft\jdk-21.0.13.103-hotspot`) sobe dentro do processo pela JNI
Invocation API (`jvm.dll`, `JNI_CreateJavaVM`, `-Xrs`); `java.util.Locale.getDefault()` =
`pt-BR` (valor real do Windows); classe ausente → `NoClassDefFoundError` pendente (o que o C#
da Unity converte em `AndroidJavaException`, como num aparelho). A API `UnityEngine.AndroidJNI`
espelha a JNI 1:1 (`jvalue` com o mesmo layout), então os ~150 icalls podem ser
implementados sobre `JNIEnv` de forma genérica.
O que faltaria para o menu, em camadas:
1. Backend AndroidJNI→JVM (genérico; viável): java.* reais, exceções Java reais.
2. Código Java do APK na JVM: `classes*.dex` → `.class` (dex2jar, ferramenta de terceiros)
   no classpath; natives de `com.unity3d.player.ReflectionHelper` (`nativeProxyInvoke`...)
   implementados para que `AndroidJavaProxy` funcione.
3. Framework Android (`android.*`): o SDK AppLovin precisa de `Context`/`Activity`
   (`UnityPlayer.currentActivity`); sem framework, `isInitialized`/`initializeSdk` lançam
   exceções Java → `AdServiceStateParams` continuaria quebrando. Com `android.jar` de stubs
   os métodos lançam "Stub!"; com Robolectric (framework AOSP para JVM) seria preciso o
   sandbox dele. `Build.VERSION.RELEASE` não tem fonte verdadeira no Windows.
Conclusão: chegar ao menu sem inventar respostas exige as três camadas — na prática uma
camada de compatibilidade Android (escala do Android Translation Layer) ou um emulador.

### Camada de compatibilidade Android (cópia de teste, 01/12/2026)
Objetivo: rodar a parte Java de jogos Unity Android no Windows sem emulador, de forma
genérica. Arquitetura (referência: Android Translation Layer): o código Java real roda numa
JVM HotSpot dentro do processo do jogo; o framework AOSP real (Robolectric android-all) roda
sobre natives implementados pelo host; nada responde no lugar do Java — o que o host não
oferece vira exceção Java, como num aparelho.

**Camada 1 — `UnityEngine.AndroidJNI` numa JVM real** (`recomp/jni/jvm_host.*`, `jni_icalls.*`,
`jni_managed_il2cpp.cpp`; ligada em `custom_imports.cpp` → `ResolveIcall`):
* JDK 17+ instalado (`tools/jdk.py`: DUR_JDK, JAVA_HOME, PATH, pastas padrão); `jvm.dll`
  carregada em tempo de execução pela JNI Invocation API; build só inclui a ponte se há JDK.
* Os 161 icalls `AndroidJNI` que os jogos usam (iguais em Temple Run e Heart Potion): classes,
  métodos, campos, chamadas de todos os tipos, arrays, strings UTF-16, exceções, referências
  locais/globais/fracas, frames locais, buffers diretos, `RegisterNatives`, threads (anexadas
  como daemon na primeira chamada). Handle nulo → `NullPointerException` Java em vez de derrubar a JVM.
* Ativada por `run/JOGO/unityrecomp_java.cfg`; sem ele (ou `DUR_JNI=off`) o jogo usa os stubs do player.
* `DUR_TRACE_JNI=1`: cada FindClass/Get*ID com nomes e resultado.

**Camada 2 — código Java do APK** (`tools/java_runtime.py`, `dur.bat jvm JOGO`):
* dex2jar oficial (pxb1988/dex2jar v2.4, GitHub) converte `classes*.dex` do APK original
  (só leitura) → `run/JOGO/java/apk/*.jar`; Temple Run: 11 dex em ~1 min.
* Natives da `libunity` para proxies (`com.unity3d.player.ReflectionHelper`:
  `nativeProxyInvoke`, `nativeProxyFinalize`, `nativeProxyJNIFreeGCHandle`,
  `nativeProxyLogJNIInvokeException`) → `_AndroidJNIHelper.InvokeJavaProxyMethod` gerenciado,
  anexando a thread Java à IL2CPP (`recomp/jni/jni_unity_natives.cpp`).

**Camada 3 — framework Android no host** (`recomp/jni/android_natives.cpp`, `recomp/jni/java`):
* Robolectric android-all 14 (Maven Central) no classpath; 120 natives do framework
  implementados com dados do Windows: SystemClock, MessageQueue (Looper/Handler reais com
  eventos Win32), Process, Binder (sem IPC), Trace, Log, VMRuntime (ART) e libcore.io.Linux
  (identidade do processo); `SystemProperties` lê `java/android.properties`, que descreve o
  framework que está de fato rodando (AOSP 14 / API 34) e identifica o aparelho como o host
  Windows (UnityRecomp), não como algum celular.
* `dur.android.HostRuntime`: Looper principal numa thread `main`, `HostActivity` +
  `HostContext` (pastas reais do app em `userdata/android/PACOTE`), publica
  `UnityPlayer.currentActivity/currentContext`; `ActivityManager.getMemoryInfo` com a RAM real.
* Substituição de classe do framework (como no ATL): `libcore.util.NativeAllocationRegistry`
  sobre `java.lang.ref.Cleaner` (o original usa `sun.misc.Cleaner`, removido do JDK 9+).

**Testes automáticos sem jogo** (`dur.bat test-jni`): camada 1 — 86 verificações + cobertura
161/161 icalls, com `-Xcheck:jni`; camada 3 — 15 verificações (Build/SystemProperties,
Looper+Handler na thread main com espera real, Activity e pastas, memória real, SystemClock,
Log, VMRuntime). Ambos passam.

**Patches do ChatGPT**: os quatro que editavam `recomp_gen` foram desfeitos com o próprio
`--undo` (hashes conferidos) e os `.cpp` gerados recompilados; substituídos por: RAM real
(ActivityManager do host), versão do Android (SystemProperties do framework rodando), e o
patch de fábrica não tem substituto (levava a classes que não existem no APK). O rastreio
JNI virou parte da ponte.

**Isolamento da cópia**: `iterate.ps1` só encerra processos de `run\JOGO` desta cópia (e
insiste até saírem); `recomp/xlat/isolation.cpp` (com `unityrecomp_isolate.cfg`) redireciona as
pastas/registro que o `UnityPlayer.dll` importa; JVM com `user.home`/tmp em `run\JOGO\java\home`;
dados do app Android em `userdata\android`. Limite medido: o player abre a chave de
PlayerPrefs antes de carregar o GameAssembly.dll, então o registro **não** fica isolado por
esse gancho (a chave isolada continua vazia); isolar desde o início exige um lançador que
aplique o redirecionamento com o processo suspenso.

**Estado do Temple Run com as três camadas**: JVM sobe (HotSpot 21), classes do APK carregam,
host Android publica a Activity, exceções Java chegam ao C# com pilha Java completa. Fronteira
atual: `ImangiLocale.GetCurrentLocale` → `Resources.getSystem()` → `AssetManager` (67 natives
de `AssetManager`/`ApkAssets`; no Android, a `libandroidfw`). Próximo passo: ligar esses natives
ao port Java da libandroidfw do Robolectric (`org.robolectric.res.android.CppAssetManager2`,
`LoadedArsc`) usando o `resources.arsc` do framework que já vem no android-all, e carregar a
`robolectric-nativeruntime.dll` (Windows x64, Maven Central) para gráficos/SQLite. Depois:
PackageManager (do manifesto do APK), e então os fluxos dos SDKs (AppLovin, UMP) em ambiente de teste.
