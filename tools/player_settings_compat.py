"""PlayerSettings conversions for the Windows player (dur.bat dados), in place.

    python tools/player_settings_compat.py DATA_DIR

displayResolutionDialog: the Windows player of Unity <= 2019.2 shows its "Configuration"
(screen selector) dialog before the game window when this is 1 (Enabled) or 2 (Hidden
by default; Alt at start). Android builds keep whatever the project had, and Android never
shows the dialog, so the converted game would wait on a modal dialog the original never
had. The field becomes 0 (Disabled), like the Android behaviour.

Safety: the object must re-serialize byte for byte with UnityPy's type tree for this
version (engine forks may change layouts), and the change must touch only the bytes of
that field; the file is patched in place, everything else stays byte-identical.
Runs without -I (UnityPy lives in the user site), like texture_compat.py.
"""
import os
import sys

import UnityPy
from UnityPy.helpers import TypeTreeHelper as T

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import unity_data  # noqa: E402


def serialize(obj, node, tree):
    w = T.EndianBinaryWriter(endian="<")
    T.write_typetree(tree, node, w, obj.assets_file)
    return bytes(w.bytes)


def fix(path):
    env = UnityPy.load(path)
    for obj in env.objects:
        if obj.type.name != "PlayerSettings":
            continue
        tree = obj.read_typetree()
        value = tree.get("displayResolutionDialog")
        if value in (None, 0):
            return 0
        raw = bytes(obj.get_raw_data())
        node = obj._get_typetree_node()
        if serialize(obj, node, tree) != raw:
            print("  [AVISO] PlayerSettings de %s não reserializa byte a byte (layout de engine modificada?): "
                  "diálogo de resolução mantido" % os.path.basename(path))
            return 0
        new = serialize(obj, node, dict(tree, displayResolutionDialog=0))
        diff = [i for i in range(len(raw)) if raw[i] != new[i]]
        if len(new) != len(raw) or not diff or diff[-1] - diff[0] >= 4:
            print("  [AVISO] PlayerSettings: a mudança não ficou restrita ao campo; nada alterado")
            return 0
        data = open(path, "rb").read()
        table = unity_data.object_table(data)
        start = next((o[1] for o in table[1] if o[0] == obj.path_id), None) if table else None
        if start is None or data[start:start + len(raw)] != raw:
            print("  [AVISO] PlayerSettings: objeto não localizado no arquivo; nada alterado")
            return 0
        with open(path, "r+b") as f:
            f.seek(start + diff[0])
            f.write(new[diff[0]:diff[-1] + 1])
        print("  %s: PlayerSettings.displayResolutionDialog %d -> 0 (o Android não mostra o diálogo de "
              "configuração do player Windows)" % (os.path.basename(path), value))
        return 1
    return 0


def main():
    sys.stdout.reconfigure(encoding="utf-8", errors="backslashreplace")
    data = sys.argv[1]
    path = os.path.join(data, "globalgamemanagers")
    if os.path.exists(path):
        fix(path)


if __name__ == "__main__":
    main()
