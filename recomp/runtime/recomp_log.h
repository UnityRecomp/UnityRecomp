#pragma once

namespace recomp
{
    // Writes a line to stderr (Unity copies it into Player.log) and to
    // unityrecomp.log next to GameAssembly.dll.
    void Log(const char* format, ...);
}
