# Temple Run PC profile

The historical PC edition used this hand-authored PC settings template with Unity 2022.3.62f2. It sets resolution, fullscreen, FPS, audio, input sensitivity and key mappings and names the managed hooks used by the launcher. Use it only with a compatible local build.

1. Use the main pipeline with the folder name `TempleRun`, then run `dur.bat jvm TempleRun` after staging the player data.
2. Copy [PCSettings.json](PCSettings.json) to `run\TempleRun\PCSettings.json` to enable the existing Windows input settings. Match any managed names to your locally analyzed game version.
3. To make a self-contained local directory for your authorized input, open an x64 MSVC developer prompt, build the included launcher and use the existing PowerShell packaging helper.

~~~bat
cl /nologo /utf-8 /EHsc /std:c++17 /MT /Fo:build\TempleRun\temple_pc_launcher.obj tools\temple_pc_launcher.cpp /link /SUBSYSTEM:WINDOWS /OUT:build\TempleRun\TempleRun-PC.exe user32.lib
powershell -NoProfile -File tools\package_temple_run_pc.ps1 -Destination "D:\local\TempleRun-PC"
~~~

The tool stages locally generated output, the Windows player, Java files and the original APK from your own environment. The helper starts with a fresh userdata directory. Keep the result private unless you hold the necessary distribution rights.
