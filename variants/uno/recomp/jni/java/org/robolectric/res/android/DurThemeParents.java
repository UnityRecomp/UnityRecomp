package org.robolectric.res.android;

import java.lang.reflect.Method;

public final class DurThemeParents {
    private static final Method FIND_ENTRY = findEntryMethod();

    private DurThemeParents() {}

    public static int get(CppAssetManager2 manager, int id) {
        Ref<CppAssetManager2.FindEntryResult> result = new Ref<>(null);
        try {
            ApkAssetsCookie cookie = (ApkAssetsCookie) FIND_ENTRY.invoke(manager, id, (short) 0, result);
            if (cookie.intValue() == -1) return 0;
        } catch (ReflectiveOperationException e) {
            throw new IllegalStateException("Cannot resolve Android style entry", e);
        }
        CppAssetManager2.FindEntryResult found = result.get();
        ResourceTypes.ResTable_entry entry = found.entry;
        if (Util.dtohs(entry.size) < 16 || (Util.dtohs(entry.flags) & 1) == 0) return 0;
        ResourceTypes.ResTable_map_entry map =
                new ResourceTypes.ResTable_map_entry(entry.myBuf(), entry.myOffset());
        Ref<Integer> parent = new Ref<>(Util.dtohl(map.parent.ident));
        if (parent.get() == 0 || found.dynamic_ref_table.lookupResourceId(parent) != 0) return 0;
        return parent.get();
    }

    private static Method findEntryMethod() {
        try {
            Method method = CppAssetManager2.class.getDeclaredMethod(
                    "FindEntry", int.class, short.class, Ref.class);
            method.setAccessible(true);
            return method;
        } catch (ReflectiveOperationException e) {
            throw new ExceptionInInitializerError(e);
        }
    }
}
