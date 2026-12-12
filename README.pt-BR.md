# UnityRecomp

[English](README.md)

O UnityRecomp recompila builds Unity IL2CPP Android ARM64 compatíveis para Windows x64. O pipeline traduz o código nativo para C++, compila uma `GameAssembly.dll` para Windows e usa o player oficial da versão exata da Unity. Cada build requer arquivos locais de origem autorizada.

## v0.3.0

Esta atualização adiciona regressões para o tradutor ARM64 e para o runtime híbrido de bibliotecas nativas, amplia a compatibilidade Android/JNI e do host Windows e inclui diagnósticos de assets serializados, layouts do motor e gráficos. Consulte o [changelog](CHANGELOG.md) e a [matriz de versões e compatibilidade](COMPATIBILITY.md).

## Instalação e uso

Instale Python, Visual Studio Build Tools com C++, MSYS2 UCRT64, o Android NDK e os componentes da versão correspondente da Unity. Siga o [guia de configuração](docs/SETUP.md) e execute no Prompt de Comando, a partir do checkout.

~~~bat
setup.bat
dur.bat tudo MeuJogo "C:\caminho\MeuJogo.xapk"
run\MeuJogo\MeuJogo.exe
~~~

O pipeline aceita APK, XAPK e APKS. As etapas são `novo`, `unity`, `localizar`, `all`, `build` e `dados`. Mantenha o arquivo de entrada e os resultados gerados no ambiente local. Veja os [avisos de terceiros](THIRD_PARTY_NOTICES.md) para os requisitos de SDKs.

Execute `dur.bat test-tradutor` para a regressão independente de jogos. `dur.bat test-hibrido` também exige Unicorn. A release é experimental e distribui código-fonte. Metadata cifrada, relocações ou imports sem cobertura, shaders específicos da plataforma, plugins proprietários e serviços online podem impedir a execução.
