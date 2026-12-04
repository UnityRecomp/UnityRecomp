package dur.android;

import android.content.SharedPreferences;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.OutputStreamWriter;
import java.io.Writer;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.WeakHashMap;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import javax.xml.parsers.DocumentBuilderFactory;
import org.w3c.dom.Element;
import org.w3c.dom.Node;
import org.w3c.dom.NodeList;

/**
 * SharedPreferences of the app on the host: one file per name in
 * data/shared_prefs/NAME.xml inside the game's private data folder, in the same
 * XML format Android writes (so the data reads the same on both). Semantics as
 * android.app.SharedPreferencesImpl: an editor's clear() applies before its puts,
 * commit() writes synchronously and reports success, apply() updates memory at
 * once and writes in the background, listeners run on the main thread.
 */
final class HostSharedPreferences implements SharedPreferences {
    private static final ExecutorService writer = Executors.newSingleThreadExecutor(r -> {
        Thread t = new Thread(r, "SharedPreferences-writer");
        t.setDaemon(true);
        return t;
    });

    private final File file;
    private final Map<String, Object> map = new HashMap<>();
    private final WeakHashMap<OnSharedPreferenceChangeListener, Object> listeners = new WeakHashMap<>();
    private long generation, written;

    HostSharedPreferences(File file) {
        this.file = file;
        load();
    }

    private void load() {
        if (!file.exists())
            return;
        try {
            Element root = DocumentBuilderFactory.newDefaultInstance().newDocumentBuilder().parse(file).getDocumentElement();
            NodeList items = root.getChildNodes();
            for (int i = 0; i < items.getLength(); i++) {
                Node n = items.item(i);
                if (!(n instanceof Element))
                    continue;
                Element e = (Element) n;
                String name = e.getAttribute("name"), v = e.getAttribute("value");
                switch (e.getTagName()) {
                    case "string": map.put(name, e.getTextContent()); break;
                    case "int": map.put(name, Integer.parseInt(v)); break;
                    case "long": map.put(name, Long.parseLong(v)); break;
                    case "float": map.put(name, Float.parseFloat(v)); break;
                    case "boolean": map.put(name, Boolean.parseBoolean(v)); break;
                    case "set": {
                        Set<String> set = new HashSet<>();
                        NodeList ss = e.getElementsByTagName("string");
                        for (int j = 0; j < ss.getLength(); j++)
                            set.add(ss.item(j).getTextContent());
                        map.put(name, set);
                        break;
                    }
                    default: Log.w("dur-host", "SharedPreferences " + file + ": unknown element <" + e.getTagName() + ">");
                }
            }
        } catch (Exception ex) {
            // Android logs and starts empty when the file is unreadable
            Log.e("dur-host", "SharedPreferences " + file + " unreadable: " + ex);
        }
    }

    private static String esc(String s) {
        StringBuilder b = new StringBuilder(s.length());
        for (char c : s.toCharArray())
            switch (c) {
                case '&': b.append("&amp;"); break;
                case '<': b.append("&lt;"); break;
                case '>': b.append("&gt;"); break;
                case '"': b.append("&quot;"); break;
                default: b.append(c);
            }
        return b.toString();
    }

    private static byte[] serialize(Map<String, Object> m) throws IOException {
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        try (Writer w = new OutputStreamWriter(bytes, StandardCharsets.UTF_8)) {
            w.write("<?xml version='1.0' encoding='utf-8' standalone='yes' ?>\n<map>\n");
            for (Map.Entry<String, Object> e : m.entrySet()) {
                String k = esc(e.getKey());
                Object v = e.getValue();
                if (v instanceof String)
                    w.write("    <string name=\"" + k + "\">" + esc((String) v) + "</string>\n");
                else if (v instanceof Integer)
                    w.write("    <int name=\"" + k + "\" value=\"" + v + "\" />\n");
                else if (v instanceof Long)
                    w.write("    <long name=\"" + k + "\" value=\"" + v + "\" />\n");
                else if (v instanceof Float)
                    w.write("    <float name=\"" + k + "\" value=\"" + v + "\" />\n");
                else if (v instanceof Boolean)
                    w.write("    <boolean name=\"" + k + "\" value=\"" + v + "\" />\n");
                else if (v instanceof Set) {
                    w.write("    <set name=\"" + k + "\">\n");
                    for (Object s : (Set<?>) v)
                        w.write("        <string>" + esc(String.valueOf(s)) + "</string>\n");
                    w.write("    </set>\n");
                }
            }
            w.write("</map>\n");
        }
        return bytes.toByteArray();
    }

    /** Writes a snapshot atomically (temporary file, then rename); false on failure. */
    private boolean write(Map<String, Object> snapshot, long gen) {
        synchronized (file) {
            if (gen <= written)
                return true;  // a newer snapshot is already on disk
            try {
                file.getParentFile().mkdirs();
                File tmp = new File(file.getPath() + ".tmp");
                try (FileOutputStream o = new FileOutputStream(tmp)) {
                    o.write(serialize(snapshot));
                    o.getFD().sync();
                }
                Files.move(tmp.toPath(), file.toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
                written = gen;
                return true;
            } catch (IOException ex) {
                Log.e("dur-host", "SharedPreferences write " + file + " failed: " + ex);
                return false;
            }
        }
    }

    @Override public synchronized Map<String, ?> getAll() { return new HashMap<>(map); }
    @Override public synchronized String getString(String k, String d) { Object v = map.get(k); return v != null ? (String) v : d; }
    @SuppressWarnings("unchecked")
    @Override public synchronized Set<String> getStringSet(String k, Set<String> d) {
        Object v = map.get(k);
        return v != null ? new HashSet<>((Set<String>) v) : d;
    }
    @Override public synchronized int getInt(String k, int d) { Object v = map.get(k); return v != null ? (Integer) v : d; }
    @Override public synchronized long getLong(String k, long d) { Object v = map.get(k); return v != null ? (Long) v : d; }
    @Override public synchronized float getFloat(String k, float d) { Object v = map.get(k); return v != null ? (Float) v : d; }
    @Override public synchronized boolean getBoolean(String k, boolean d) { Object v = map.get(k); return v != null ? (Boolean) v : d; }
    @Override public synchronized boolean contains(String k) { return map.containsKey(k); }
    @Override public Editor edit() { return new EditorImpl(); }

    @Override public synchronized void registerOnSharedPreferenceChangeListener(OnSharedPreferenceChangeListener l) { listeners.put(l, Boolean.TRUE); }
    @Override public synchronized void unregisterOnSharedPreferenceChangeListener(OnSharedPreferenceChangeListener l) { listeners.remove(l); }

    private final class EditorImpl implements Editor {
        private final Map<String, Object> changes = new HashMap<>();
        private boolean clear;

        @Override public synchronized Editor putString(String k, String v) { changes.put(k, v == null ? this : v); return this; }
        @Override public synchronized Editor putStringSet(String k, Set<String> v) { changes.put(k, v == null ? this : new HashSet<>(v)); return this; }
        @Override public synchronized Editor putInt(String k, int v) { changes.put(k, v); return this; }
        @Override public synchronized Editor putLong(String k, long v) { changes.put(k, v); return this; }
        @Override public synchronized Editor putFloat(String k, float v) { changes.put(k, v); return this; }
        @Override public synchronized Editor putBoolean(String k, boolean v) { changes.put(k, v); return this; }
        @Override public synchronized Editor remove(String k) { changes.put(k, this); return this; }  // "this" marks removal
        @Override public synchronized Editor clear() { clear = true; return this; }

        /** Applies the changes to memory; returns the snapshot to write, or null if nothing changed. */
        private Map<String, Object> commitToMemory(List<String> changed, long[] gen) {
            synchronized (HostSharedPreferences.this) {
                boolean any = false;
                synchronized (this) {
                    if (clear && !map.isEmpty()) {
                        map.clear();
                        any = true;
                    }
                    clear = false;
                    for (Map.Entry<String, Object> e : changes.entrySet()) {
                        String k = e.getKey();
                        Object v = e.getValue();
                        if (v == this) {
                            if (!map.containsKey(k))
                                continue;
                            map.remove(k);
                        } else {
                            if (v.equals(map.get(k)))
                                continue;
                            map.put(k, v);
                        }
                        changed.add(k);
                        any = true;
                    }
                    changes.clear();
                }
                if (!any)
                    return null;
                gen[0] = ++generation;
                return new HashMap<>(map);
            }
        }

        private void notifyListeners(List<String> changed) {
            final List<OnSharedPreferenceChangeListener> ls;
            synchronized (HostSharedPreferences.this) {
                ls = new ArrayList<>(listeners.keySet());
            }
            if (ls.isEmpty() || changed.isEmpty())
                return;
            Runnable r = () -> {
                for (int i = changed.size() - 1; i >= 0; i--)
                    for (OnSharedPreferenceChangeListener l : ls)
                        l.onSharedPreferenceChanged(HostSharedPreferences.this, changed.get(i));
            };
            Looper main = Looper.getMainLooper();
            if (main == null || Looper.myLooper() == main)
                r.run();
            else
                new Handler(main).post(r);
        }

        @Override public boolean commit() {
            List<String> changed = new ArrayList<>();
            long[] gen = new long[1];
            Map<String, Object> snapshot = commitToMemory(changed, gen);
            boolean ok = snapshot == null || write(snapshot, gen[0]);
            notifyListeners(changed);
            return ok;
        }

        @Override public void apply() {
            List<String> changed = new ArrayList<>();
            long[] gen = new long[1];
            Map<String, Object> snapshot = commitToMemory(changed, gen);
            if (snapshot != null)
                writer.execute(() -> write(snapshot, gen[0]));
            notifyListeners(changed);
        }
    }
}
