# UnityRecomp

**v0.1.0 · Lançamento experimental**

Ferramentas de recompilação estática para aplicativos Unity IL2CPP de Android ARM64 executarem nativamente no Windows x64 sem emulador Android.

O UnityRecomp analisa o ELF ARM64 e a metadata IL2CPP para localizar métodos gerenciados e chamadas ao runtime. O tradutor emite C++, e o MSVC e o Clang compilam o código traduzido, as pontes de ABI e o runtime nativo em uma GameAssembly.dll x64. O player oficial da mesma versão da Unity carrega a DLL e os dados convertidos localmente. A camada de compatibilidade trata relocations ELF, TLS, exceções e chamadas nativas. Para jogos que chamam Java, a integração JNI usa uma JVM OpenJDK no mesmo processo e uma camada de compatibilidade com APIs Android.

A recompilação estática traduz as instruções antes de abrir o aplicativo. Na execução, o processador roda diretamente o código x64 gerado, com adaptações para as chamadas que dependem do Android.

    APK / XAPK
        ↓
    Extração
        ↓
    Análise ELF e IL2CPP
        ↓
    Tradução ARM64 para C++
        ↓
    Compilação nativa Windows x64
        ↓
    Runtime Windows da Unity + camada de compatibilidade
        ↓
    Aplicativo Windows

## Instalação e uso

Use Windows x64, Python 3.12, Visual Studio 2022 ou Build Tools com C++ x64 e Windows SDK, MSYS2 UCRT64 com Clang e binutils, o sysroot do Android NDK, OpenJDK 21 e componentes da versão exata da Unity. O [guia de instalação](docs/SETUP.md) detalha os caminhos, pacotes Java e a obtenção dos módulos da Unity. O [requirements.txt](requirements.txt) lista os pacotes Python. Use um APK, XAPK ou APKS obtido legalmente e cujo uso você possa autorizar.

No Prompt de Comando, a partir da raiz do projeto e com as ferramentas nativas configuradas:

~~~bat
setup.bat
dur.bat novo MeuJogo "D:\entradas\meu-jogo.xapk"
dur.bat unity MeuJogo
dur.bat localizar MeuJogo
dur.bat all MeuJogo
dur.bat build MeuJogo
dur.bat dados MeuJogo
~~~

Se o jogo depende de Java, consulte `dur.bat java MeuJogo` e prepare o ambiente com `dur.bat jvm MeuJogo` após `dados`. O executável local fica em `run\MeuJogo\MeuJogo.exe`. `dur.bat tudo MeuJogo ARQUIVO` encadeia as etapas até a preparação dos dados. A [referência de comandos](docs/COMMANDS.md) detalha opções e o que fazer quando a análise automática exigir intervenção.

## Compatibilidade

Há adaptações usadas com Among Us (2020), Heart Potion, Temple Run, UNO e Suspects: Mystery Mansion. O UNO usa uma [variante isolada](variants/uno/README.md). A [matriz de compatibilidade](COMPATIBILITY.md) registra o que ocorreu no ambiente histórico e o que o código preserva. A edição pública passou por revisão estática e ainda aguarda validação de ponta a ponta. O suporte depende dos layouts Unity/IL2CPP, das instruções traduzidas, das APIs Android e da disponibilidade de plugins com ABI compatível. Metadata cifrada e jogos que exigem mecanismos antiviolação ficam fora do pipeline suportado.

## Créditos e licenças

O tradutor e o runtime adaptam trabalho do GoSRecomp. A ponte de recursos Android inclui portas do Robolectric. Os [avisos de terceiros](THIRD_PARTY_NOTICES.md) identificam as licenças e atribuições aplicáveis. A licença geral do código próprio depende da decisão do titular. Consulte também as [notas de lançamento](CHANGELOG.md) e o [canal de segurança](SECURITY.md).

[Read in English](README.md)
