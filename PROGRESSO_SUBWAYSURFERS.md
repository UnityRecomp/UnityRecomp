# Subway Surfers 3.72.20 (98913) no Windows

## 5 de dezembro de 2026

Trabalho feito sobre a compilação existente da Unity 2022.3.76f1, com metadata IL2CPP v31. Os builds incrementais reutilizaram os 97 objetos da tradução ARM64. O APK, a Unity, os bundles convertidos e os oito JARs foram reutilizados. Os backups da DLL em uso, do JAR do host, das configurações, dos fontes alterados e dos logs originais estão em `backups/subwaysurfers_codex_20261205/`.

### Runtime e ABI

| Endereço | Binding e evidência |
| --- | --- |
| `0x1e72c78` | `il2cpp::os::Time::GetTicks100NanosecondsMonotonic()`, retorno de 64 bits sem argumentos. Comparei com `os__Posix__Time.o` da referência ARM64 da mesma versão. Os dois corpos chamam `clock_getres`, `clock_gettime` e `gettimeofday` nessa ordem e fazem as mesmas conversões para unidades de 100 ns. O caller em `0x4306e94` passa pelo thunk em `0x1e3aab4`. O binding usa `os/Time.h` e a implementação Win32 da Unity. |
| `0x1e8ab78` e `0x1e8ab80` | Duas sobrecargas de `StringUtils::Utf16ToUtf8`. O primeiro corpo coloca `-1` em `w1` e passa ao segundo. Em `0x1e196f0`, o caller passa o destino por `x8`. Depois lê o discriminador e o comprimento inline ou o ponteiro no deslocamento 16. O adaptador usa a conversão original da Unity e escreve os 24 bytes da representação libc++ ARM64. A memória longa usa o mesmo alocador do par `_Znwm` e `_ZdlPv` do runtime. |
| `0x1e878e8` | `il2cpp::vm::Type::AppendAssemblyNameIfNecessary(Il2CppString*, const MethodInfo*)`. O corpo obtém os caracteres UTF-16, converte, chama `TypeNameParser::Parse` e, quando necessário, concatena o separador e o nome da imagem antes de criar uma string gerenciada. O caller em `0x1e9c778` invoca o resolvedor primeiro com o nome qualificado e, se o resultado for nulo, com o nome original. |
| `0x1e7a358` | Construtor de `il2cpp::vm::ScopedThreadAttacher`. O binário e a referência ARM64 inicializam o campo com nulo e só registram a thread em IL2CPP se a consulta de TLS não encontra uma thread atual. Reaproveitei o adaptador por placement new do projeto. |
| `0x1e5ca88` | Sobrecarga `Interlocked::CompareExchange(int*, int, int, bool*)`. O convidado compara valores de 32 bits e grava o indicador de sucesso por `x3`. A seleção explícita elimina a ambiguidade no MSVC. |
| `0x1e459b8` | `FormatInvalidCastException` usa a implementação da Unity e o mesmo adaptador de retorno de string Android em `x8`, preservando a mensagem original da exceção. |
| `0x1e51d24` e `0x1e51d2c` | O binário ARM64 retorna `/` e `:` para os separadores da BCL Android. Reproduzi esses valores nos dois bindings do jogo. Com isso, o armazenamento de analytics passou a criar e encontrar seus arquivos no Windows após a conversão de caminhos do PAL. |
| `0x1e4e2fc` | `threadpool_ms_begin_invoke(Il2CppDomain*, Il2CppObject*, MethodInfo*, void**)`. O caller de `DelegateBeginInvoke` passa em `x0–x3` o domínio atual, o delegate, seu método e o vetor de parâmetros. O corpo coincide com a sequência de criação de mensagem e resultado assíncrono da Unity. O finalizador correspondente em `0x1e4e54c` já tinha binding. |

As entradas originais para `InitializeRuntimeMetadata`, `StoreLastError` e `Interlocked::CompareExchange(int*, int, int)` continuam ativas no código gerado.

O comparador `tools/callsig_match.py` agora seleciona a referência da versão da Unity do jogo. O relatório de candidatos está em `backups/subwaysurfers_codex_20261205/callsig-frontier.txt`. A primeira classificação, antes de associar `0x1e878e8`, encontrou 83 possíveis helpers gerados, 29 funções de runtime sem nome e 6 funções com nome e exclusão explícita. Os resultados por assinatura de chamadas são candidatos para análise. Por exemplo, `0x1e76a4c` obteve a nota máxima para `Thread::CurrentInternal()`, mas o binário carrega mais um campo da estrutura da thread. A identidade requer evidência adicional antes de aplicar o binding.

O runtime também ganhou bindings de libc com contrato estável entre as plataformas para `ftello`, `fputc`, `strlcpy`, `strstr`, `strrchr`, `wmemchr` e `__memmove_chk`. O `wmemchr` compara elementos de 32 bits. O `__memmove_chk` mantém a verificação de tamanho e aborta quando há escrita fora do limite. `ftello` usa a posição de 64 bits e reaproveita a validação de streams do host.

O fatal em `0x1dc7560` ocorreu em código gerado de limpeza de exceção, chamado a partir de `0x3abdf10`. Esse endereço fica dentro da região de código gerado e chama sete helpers IL2CPP conhecidos. A tabela suplementar em `jogos/SubwaySurfers/supplemental_functions.json` inclui os 83 helpers classificados, mais dois helpers de limpeza adjacentes identificados pelas chamadas em `0x1de8b08` e `0x1de8b5c`. Foram traduzidos 85 corpos completos com 8.072 instruções. Nenhum ficou com chamada direta nova fora da tabela original e seus imports. O novo build reutilizou os 97 objetos originais e compilou dois objetos suplementares.

### Android Looper

O log registrou a interface Android em `Thread[#21,main,5,main]` e a JVM na thread da Unity em `Thread[#1,main,5,main]`. O host e ambas as threads usavam o mesmo `AppClassLoader`. O `prepareMainLooper()` inicializa o `ThreadLocal` apenas da thread 21. O bytecode de `UnityBridge.registerMessageHandler` chama o construtor de `Handler` sem argumentos na thread 1, e `runOnUnityThread` usa esse mesmo Handler para postar callbacks ao código gerenciado.

Ativei `java_unity_looper` no pipeline deste jogo. A thread da Unity prepara seu próprio Looper e o Windows despacha a fila nessa thread, com limite de mensagens a cada chamada. A fila da interface Android continua em `Looper.loop()` na thread dela. Regenerar o host com `dur.bat jvm SubwaySurfers` mantém a opção.

A conversão DEX para JAR produziu um `Methodref` para uma chamada estática à interface `WindowMetricsCalculator`. A etapa que prepara os JARs para Windows identifica interfaces por seus cabeçalhos de classe e corrige a categoria da referência JVM. O `javap` confirmou `InterfaceMethodref` em `getSmallestDisplayWidthDp`, e a execução seguinte avançou para a consulta de métricas. Os JARs originais de dex2jar foram preservados.

`AppCoreLoader.Start` chama `ApplyOrientationPolicy` antes de iniciar `DelayedStart`. A Activity agora retorna um `WindowManager` com as métricas máximas do monitor e as métricas atuais do cliente Win32. Também alinhei os dois relógios Android a uma origem comum de interrupção Windows. `dur.bat test-jni` passou com 96 verificações de JNI e cobertura dos 193 icalls esperados. As verificações do host também exercitaram a entrega de um callback da thread de interface para a thread da Unity e o retângulo de uma janela real de teste.

### Testes registrados

- `run/SubwaySurfers/test_runs/20261205_030419/` passou pelo relógio, reproduziu a exceção do Handler e parou no retorno libc++ de `0x1e8ab78`.
- `run/SubwaySurfers/test_runs/20261205_030738/` iniciou o Looper da Unity e passou pelo retorno libc++. A exceção do Handler deixou de aparecer. O log confirmou OpenGL ES 3.2 na RTX 5050, entrada inicializada e PhysX. A captura mostrou a janela preta. O fatal seguinte foi `0x1e878e8` ao inicializar o Firebase. O log da Unity também registrou exceções de WorkManager e `PackageManager.queryIntentActivities`.
- `run/SubwaySurfers/test_runs/20261205_031117/` passou por `0x1e878e8`, registrou 69 imports PLT diretamente e avançou até o construtor em `0x1e7a358` durante um callback do Firebase.
- `run/SubwaySurfers/test_runs/20261205_031405/` e `boot_388.png` mostram a tela de carregamento real, incluindo a imagem, o logo e a barra em 0%. Renderização da cena inicial, UI e textura da tela confirmadas. O teste permaneceu 80 segundos em execução sem fatal de binding. Surgiu a incompatibilidade de referência de interface Java.
- `run_390/` contém as capturas em 0% e a exceção de `getCurrentWindowMetrics`. Os rastros de armazenamento registraram `stat` bem-sucedido para a pasta e o arquivo de analytics após a correção dos separadores.
- `run_390_display/` registrou o fatal em `0x1dc7560` antes do bootstrap. A tradução suplementar foi acrescentada a partir desse resultado.
- `run_390_plus85/` passou pelo helper suplementar, mediu a janela Android e iniciou os itens do bootstrap. `BootstrapStreamingAssets` tentou abrir `Application.dataPath` como um arquivo e recebeu o diretório `SubwaySurfers_Data` do player Windows. O stack aponta para `FileStream` e `BootstrapStreamingAssets.DoExecute`. A opção de pipeline para o caminho de dados Android fornece o APK original local, que contém `assets/aa/catalog.json` e os 3.827 bundles. A adaptação está restrita a este jogo.
- `retrato.png` mostra a janela vertical em execução a 4%. Foram solicitados 540 × 960 e a área cliente capturada mediu 540 × 900.
- `run/SubwaySurfers/Jogar - janela.bat` passou a iniciar em retrato, com dimensões solicitadas de 540 × 960.
- `teste_codex_threadpool_missing.log` passou pela leitura do APK e prosseguiu até a inicialização de rede. `threadpool_missing_unityrecomp.log` registra o fatal seguinte, em `0x1e4e2fc`. A inicialização de rede também registrou que o host ainda não implementa o serviço Android `connectivity`.
- `teste_codex_marshal_crash.log` avançou pelo ThreadPool e registrou uma violação de execução em `Marshal::PtrToStructure`. O minidump apontou para `0x3fb1a4c` dentro da imagem ARM64, o construtor gerenciado da classe de marshaling `Mono.Unity.UnityTls/unitytls_interface_struct`. O binding em `0x1e71920` agora invoca construtores pelo invoker IL2CPP e reaproveita o marshaler já registrado. O log também registrou chamadas de identificação de instalação e assinatura ainda sem suporte e `IdentityNotAvailableException`. Os resultados dessas APIs permanecem os do host atual.
- `teste_codex_tls_abi.log` passou pelo construtor e revelou um segundo problema de ABI em `unitytls_errorstate_create`, identificado pelos símbolos do player Windows. A chamada ARM64 lê os 16 bytes do retorno em `x0:x1`, enquanto Win64 escreve em um buffer oculto. O despacho tipado agora associa o ponteiro real exposto na interface UnityTLS e chama a função original do player com o ABI Win64.

O catálogo local de Addressables lista 3.827 bundles locais e todos existem em disco. O mesmo catálogo lista 2.614 identificadores com esquema `sybo://`. A existência de um arquivo em disco confirma a disponibilização local e a captura do splash confirma que os recursos daquela cena são renderizados.

### Pendências

- O manifesto original declara `androidx.work.WorkManagerInitializer` sob `androidx.startup.InitializationProvider`. O host cria a Application e a Activity, mas ainda carece do ciclo de inicialização de ContentProviders. `queryIntentActivities` também precisa da resolução de intents conforme o manifesto e os handlers disponíveis no host.
- `__sF` é uma relocação de dados forte `R_AARCH64_GLOB_DAT` no endereço `0x4acb8c8`. O array de streams da bionic precisa de tratamento compatível com `FILE` do Android, sem expor um ponteiro de `FILE` do CRT do Windows como se tivesse o layout da bionic. Continuam pendentes funções de pthread, funções largas ou variádicas da libc e objetos da libc++.
- O gerador principal registra 393 bindings, 111 stubs e 87 entradas PLT. Dos 111 stubs de runtime, 83 endereços são tratados pela tabela suplementar antes da consulta ao stub. Os dois helpers adicionais aparecem apenas nas chamadas internas da tradução suplementar. Os helpers de gravação de campo agora selecionam explicitamente o retorno `void` e preservam a implementação original com barreira de escrita. `__clang_call_terminate` e `GC_unpromote_black_lists` continuam excluídos.
- A validação das cenas de menu e partida, dos shaders dessas cenas, do áudio e dos controles depende do avanço da inicialização.

### Retomada da inicialização no Windows

- Os minidumps mais recentes apontaram para a mesma violação de escrita em `UnityPlayer.dll+0xc166c2`, dentro de `unitytls_errorstate_create`. O adaptador comparava o endereço nativo com `Il2CppDelegate::invoke_impl`. A implementação de `PlatformInvoke::MarshalFunctionPointerToDelegate` da Unity guarda o ponteiro nativo em `delegate_trampoline`. Ao registrar esse campo, a chamada passou pelo adaptador de retorno de 16 bytes para Win64.
- `run/SubwaySurfers/test_runs/20261205_100108/` registra 56,8 segundos de execução sem crash nativo e uma captura do carregamento em 50%. O bootstrap chegou a `FirebaseAnalyticsInternal.SetConsentWithInts`, onde a DLL desktop 12.10.1 retornou `internal::IsInitialized()`.
- O adaptador de Firebase Analytics 12.10.1 lê o mapa pelos exports da DLL que o alocou e encaminha as entradas para `FirebaseAnalytics.setConsent` do SDK Android. A metadata IL2CPP confirmou a ordem dos quatro tipos e dos dois estados no SDK Unity. O JNI usa os nomes dos enums Java para preservar o valor de cada entrada.
- `run/SubwaySurfers/test_runs/20261205_100646/` registrou a chamada de consentimento, concluiu o carregamento e chegou à corrida do tutorial. A captura em 540 × 900 mostra HUD, cenário, personagem e 194 pontos após 75,7 segundos de execução sem crash nativo. O SDK Android ainda registra falha assíncrona na inicialização da coleta, em `PackageManager.resolveContentProvider`. As compras pelo Google Play também reportam serviço indisponível.
- Em `run/SubwaySurfers/test_runs/20261205_100810_gestos/05_toque_pausa.png`, o clique do mouse no botão de pausa abriu a tela de missões com os botões **Sair** e **Retomar**. Os testes visuais confirmam a renderização do tutorial e dessa tela.
- A sequência de testes com arrastos do mouse registrou a missão **Salte 5 vezes** em 5/5 na captura `run/SubwaySurfers/test_runs/20261205_100846_gestos/06_sair.png`. A verificação isolada de cada gesto, do menu principal e do áudio continua pendente.
- `dur.bat test-jni` passou com 96 verificações, cobertura de 193 icalls e testes do host Android.
