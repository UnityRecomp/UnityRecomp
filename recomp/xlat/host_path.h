// Paths built by the Android class library on Windows (UnityRecomp).
//
// The BCL compiled into an Android libil2cpp uses Unix path rules: only a
// leading '/' makes a path absolute. A Windows absolute path such as
// "C:/Game/Game_Data/StreamingAssets/x" (what the Windows Unity player
// reports) is therefore taken as relative and prefixed with the current
// directory: "C:\Game/C:/Game/Game_Data/StreamingAssets/x".
//
// On Windows ':' can only appear in a path as the drive separator, so a drive
// root ("X:\" or "X:/") right after a separator can only come from such a
// combination. Windows path rules (Path.Combine) keep the last absolute
// component, and so does HostPath: it returns a pointer to the last drive
// root that follows a separator, or the path itself. It never copies,
// allocates or changes the string.
#pragma once

namespace recomp
{
    template <typename C>
    inline const C* HostPath(const C* p)
    {
        if (!p)
            return p;
        const C* last = p;
        for (const C* q = p + 1; q[0] && q[1] && q[2]; ++q)
        {
            bool sep_before = q[-1] == C('/') || q[-1] == C('\\');
            bool letter = (q[0] >= C('A') && q[0] <= C('Z')) || (q[0] >= C('a') && q[0] <= C('z'));
            if (sep_before && letter && q[1] == C(':') && (q[2] == C('/') || q[2] == C('\\')))
                last = q;
        }
        return last;
    }

    template <typename C>
    inline C* HostPath(C* p) { return const_cast<C*>(HostPath(static_cast<const C*>(p))); }
}
