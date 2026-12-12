// UnityRecomp diagnostic player script (our own code; none of the game's code runs).
// Registered through RuntimeInitializeOnLoads.json of the diagnostic copy only.
//
// Command line:
//   -durOut DIR            results (diag.jsonl + PNG captures)
//   -durResources FILE     lines "path<TAB>class" for Resources.Load (ResourceManager container)
//   -durScenes 1,5,10      build indices of scenes to load and capture
//   -durWait 4             seconds to wait after each scene load before capturing
using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Text;
using UnityEngine;
using UnityEngine.SceneManagement;

public static class DurDiagBoot
{
    [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.AfterSceneLoad)]
    public static void Boot()
    {
        var go = new GameObject("DurDiag");
        UnityEngine.Object.DontDestroyOnLoad(go);
        go.AddComponent<DurDiagRunner>();
    }
}

// Measures what FMOD actually decodes for a playing clip, then silences it (nothing is heard).
public class DurAudioProbe : MonoBehaviour
{
    public double energy;
    public int samples;
    void OnAudioFilterRead(float[] data, int channels)
    {
        double e = 0;
        for (int i = 0; i < data.Length; ++i) { e += data[i] * data[i]; data[i] = 0; }
        lock (this) { energy += e; samples += data.Length; }
    }
}

public class DurDiagRunner : MonoBehaviour
{
    void Update() { Debug.developerConsoleVisible = false; }

    string outDir = ".";
    string log;
    Camera cam;

    static string Arg(string name, string def)
    {
        var a = Environment.GetCommandLineArgs();
        for (int i = 0; i + 1 < a.Length; ++i)
            if (a[i] == name) return a[i + 1];
        return def;
    }

    static string J(string s)
    {
        if (s == null) return "null";
        var b = new StringBuilder("\"");
        foreach (char c in s)
        {
            if (c == '"' || c == '\\') b.Append('\\').Append(c);
            else if (c < 32) b.Append(' ');
            else b.Append(c);
        }
        return b.Append('"').ToString();
    }

    void Emit(string json)
    {
        File.AppendAllText(log, json + "\n");
    }

    IEnumerator Start()
    {
        outDir = Arg("-durOut", Application.dataPath + "/../durdiag");
        Directory.CreateDirectory(outDir);
        log = Path.Combine(outDir, "diag.jsonl");
        float wait = float.Parse(Arg("-durWait", "4"), CultureInfo.InvariantCulture);
        Emit("{\"evento\":\"inicio\",\"unity\":" + J(Application.unityVersion) + ",\"gfx\":" + J(SystemInfo.graphicsDeviceVersion) +
             ",\"cenas_no_build\":" + SceneManager.sceneCountInBuildSettings + "}");

        string resFile = Arg("-durResources", "");
        if (resFile.Length > 0 && File.Exists(resFile))
            yield return StartCoroutine(Resources_(resFile));

        string scenes = Arg("-durScenes", "");
        foreach (var s in scenes.Split(new[] { ',' }, StringSplitOptions.RemoveEmptyEntries))
        {
            int idx;
            if (!int.TryParse(s, out idx)) continue;
            yield return StartCoroutine(Scene_(idx, wait));
        }
        Emit("{\"evento\":\"fim\"}");
        yield return new WaitForSeconds(0.5f);
        Application.Quit();
    }

    // ---------------------------------------------------------------- resources

    IEnumerator Resources_(string file)
    {
        var shown = new List<UnityEngine.Object>();
        foreach (var line in File.ReadAllLines(file))
        {
            var parts = line.Split('\t');
            string path = parts[0], expected = parts.Length > 1 ? parts[1] : "";
            UnityEngine.Object o = null;
            string err = null;
            float t0 = Time.realtimeSinceStartup;
            try { o = Resources.Load(path); }
            catch (Exception e) { err = e.GetType().Name + ": " + e.Message; }
            var sb = new StringBuilder("{\"evento\":\"recurso\",\"path\":" + J(path) + ",\"esperado\":" + J(expected));
            sb.Append(",\"ms\":" + ((Time.realtimeSinceStartup - t0) * 1000).ToString("F1", CultureInfo.InvariantCulture));
            if (o == null) sb.Append(",\"ok\":false,\"erro\":" + J(err ?? "Resources.Load devolveu null"));
            else
            {
                sb.Append(",\"ok\":true,\"tipo\":" + J(o.GetType().Name) + ",\"nome\":" + J(o.name));
                Describe(o, sb);
                if (o is AudioClip)
                {
                    var a = (AudioClip)o;
                    if (a.loadState != AudioDataLoadState.Loaded) a.LoadAudioData();
                    float t1 = Time.realtimeSinceStartup;
                    while (a.loadState == AudioDataLoadState.Loading && Time.realtimeSinceStartup - t1 < 5) yield return null;
                    sb.Append(",\"audio_estado\":" + J(a.loadState.ToString()));
                    if (a.loadState == AudioDataLoadState.Loaded)
                    {
                        // decoded by FMOD from the game's FSB5 bank; measured pre-mix and silenced
                        var holder = new GameObject("DurAudio");
                        var src = holder.AddComponent<AudioSource>();
                        var probe = holder.AddComponent<DurAudioProbe>();
                        src.clip = a;
                        src.Play();
                        float t2 = Time.realtimeSinceStartup;
                        while (Time.realtimeSinceStartup - t2 < Mathf.Min(0.6f, a.length)) yield return null;
                        src.Stop();
                        double e; int ns;
                        lock (probe) { e = probe.energy; ns = probe.samples; }
                        sb.Append(",\"audio_amostras_decodificadas\":" + ns + ",\"audio_rms\":" +
                                  (ns > 0 ? Math.Sqrt(e / ns) : 0).ToString("G4", CultureInfo.InvariantCulture));
                        Destroy(holder);
                    }
                }
                if (o is Texture2D || o is Material || o is GameObject) shown.Add(o);
            }
            Emit(sb.Append("}").ToString());
            yield return null;
        }
        yield return StartCoroutine(Gallery(shown));
    }

    static void Describe(UnityEngine.Object o, StringBuilder sb)
    {
        var tex = o as Texture2D;
        if (tex) sb.Append(",\"w\":" + tex.width + ",\"h\":" + tex.height + ",\"formato\":" + J(tex.format.ToString()) + ",\"mips\":" + tex.mipmapCount);
        var mat = o as Material;
        if (mat) sb.Append(",\"shader\":" + J(mat.shader ? mat.shader.name : null) + ",\"shader_suportado\":" + (mat.shader && mat.shader.isSupported ? "true" : "false") + ",\"passes\":" + mat.passCount);
        var sh = o as Shader;
        if (sh) sb.Append(",\"suportado\":" + (sh.isSupported ? "true" : "false") + ",\"passes\":" + sh.passCount);
        var mesh = o as Mesh;
        if (mesh) sb.Append(",\"vertices\":" + mesh.vertexCount + ",\"submeshes\":" + mesh.subMeshCount);
        var clip = o as AnimationClip;
        if (clip) sb.Append(",\"duracao\":" + clip.length.ToString("F3", CultureInfo.InvariantCulture) + ",\"fps\":" + clip.frameRate.ToString(CultureInfo.InvariantCulture) + ",\"legacy\":" + (clip.legacy ? "true" : "false") + ",\"eventos\":" + clip.events.Length);
        var audio = o as AudioClip;
        if (audio) sb.Append(",\"duracao\":" + audio.length.ToString("F3", CultureInfo.InvariantCulture) + ",\"canais\":" + audio.channels + ",\"freq\":" + audio.frequency + ",\"tipo_carga\":" + J(audio.loadType.ToString()));
        var go = o as GameObject;
        if (go)
        {
            int r = go.GetComponentsInChildren<Renderer>(true).Length;
            int missing = 0;
            foreach (var c in go.GetComponentsInChildren<Component>(true)) if (c == null) missing++;
            sb.Append(",\"renderers\":" + r + ",\"componentes_sem_script\":" + missing);
        }
    }

    IEnumerator Gallery(List<UnityEngine.Object> items)
    {
        // a grid of quads with the loaded textures (game materials where we have them) and instantiated prefabs
        var root = new GameObject("DurGallery");
        Shader unlit = Shader.Find("Unlit/Texture") ?? Shader.Find("Sprites/Default");
        int n = 0;
        foreach (var o in items)
        {
            float x = (n % 8) * 1.3f, y = -(n / 8) * 1.3f;
            if (o is Texture2D && unlit)
            {
                var q = GameObject.CreatePrimitive(PrimitiveType.Quad);
                q.transform.SetParent(root.transform);
                q.transform.position = new Vector3(x, y, 0);
                q.GetComponent<Renderer>().sharedMaterial = new Material(unlit) { mainTexture = (Texture2D)o };
            }
            else if (o is Material)
            {
                var q = GameObject.CreatePrimitive(PrimitiveType.Quad);
                q.transform.SetParent(root.transform);
                q.transform.position = new Vector3(x, y, 0);
                q.GetComponent<Renderer>().sharedMaterial = (Material)o;
            }
            else if (o is GameObject)
            {
                var g = (GameObject)Instantiate((GameObject)o, root.transform);
                g.transform.position = new Vector3(x, y, 0);
                var b = Bounds(g);
                float s = b.size.magnitude > 0.001f ? 1.0f / b.size.magnitude : 1;
                g.transform.localScale *= s;
            }
            else continue;
            if (++n >= 64) break;
        }
        Emit("{\"evento\":\"galeria\",\"itens\":" + n + ",\"shader_unlit\":" + J(unlit ? unlit.name : null) + ",\"shader_unlit_suportado\":" + (unlit && unlit.isSupported ? "true" : "false") + "}");
        Frame(Bounds(root));
        yield return new WaitForSeconds(2);
        yield return StartCoroutine(Capture("galeria"));
        Destroy(root);
    }

    // ---------------------------------------------------------------- scenes

    IEnumerator Scene_(int idx, float wait)
    {
        float t0 = Time.realtimeSinceStartup;
        string err = null;
        AsyncOperation op = null;
        try { op = SceneManager.LoadSceneAsync(idx, LoadSceneMode.Single); }
        catch (Exception e) { err = e.Message; }
        if (op != null) while (!op.isDone) yield return null;
        yield return new WaitForSeconds(wait);
        var scene = SceneManager.GetActiveScene();
        var rends = FindObjectsOfType<Renderer>();
        int visible = 0, badShader = 0, particles = 0, skinned = 0;
        long verts = 0;
        var shaders = new HashSet<string>();
        foreach (var r in rends)
        {
            if (r.enabled && r.gameObject.activeInHierarchy) visible++;
            if (r is ParticleSystemRenderer) particles++;
            if (r is SkinnedMeshRenderer) { skinned++; var sm = ((SkinnedMeshRenderer)r).sharedMesh; if (sm) verts += sm.vertexCount; }
            var mf = r.GetComponent<MeshFilter>();
            if (mf && mf.sharedMesh) verts += mf.sharedMesh.vertexCount;
            foreach (var m in r.sharedMaterials)
                if (m && m.shader) { shaders.Add(m.shader.name); if (!m.shader.isSupported) badShader++; }
        }
        int missing = 0, objs = 0;
        foreach (var go in scene.GetRootGameObjects())
            foreach (var c in go.GetComponentsInChildren<Component>(true)) { objs++; if (c == null) missing++; }
        var cams = FindObjectsOfType<Camera>();
        var b = new Bounds();
        bool have = false;
        foreach (var r in rends)
        {
            if (!r.enabled || r is ParticleSystemRenderer) continue;
            if (!have) { b = r.bounds; have = true; } else b.Encapsulate(r.bounds);
        }
        Emit("{\"evento\":\"cena\",\"indice\":" + idx + ",\"nome\":" + J(scene.name) + ",\"erro\":" + J(err) +
             ",\"s\":" + (Time.realtimeSinceStartup - t0).ToString("F1", CultureInfo.InvariantCulture) +
             ",\"renderers\":" + rends.Length + ",\"visiveis\":" + visible + ",\"particulas\":" + particles + ",\"skinned\":" + skinned +
             ",\"vertices\":" + verts + ",\"shaders\":" + shaders.Count + ",\"materiais_shader_nao_suportado\":" + badShader +
             ",\"componentes\":" + objs + ",\"componentes_sem_script\":" + missing + ",\"cameras_do_jogo\":" + cams.Length +
             ",\"bounds\":" + J(have ? b.ToString() : "") + "}");
        if (have) Frame(b);
        yield return new WaitForSeconds(1);
        yield return StartCoroutine(Capture("cena_" + idx + "_" + scene.name + "_geral"));
        Renderer best = null;
        int bestV = -1;
        foreach (var r in rends)
        {
            if (!r.enabled || r is ParticleSystemRenderer) continue;
            var mf = r.GetComponent<MeshFilter>();
            int v = mf && mf.sharedMesh ? mf.sharedMesh.vertexCount : 0;
            if (v > bestV) { bestV = v; best = r; }
        }
        if (best)
        {
            var bb = best.bounds;
            foreach (var r in rends)
                if (r.enabled && !(r is ParticleSystemRenderer) && (r.bounds.center - bb.center).magnitude < bb.extents.magnitude * 3 + 10)
                    bb.Encapsulate(r.bounds);
            Frame(bb);
            Emit("{\"evento\":\"cena_detalhe\",\"indice\":" + idx + ",\"objeto\":" + J(best.name) + ",\"vertices\":" + bestV + ",\"bounds\":" + J(bb.ToString()) + "}");
            yield return new WaitForSeconds(1);
            yield return StartCoroutine(Capture("cena_" + idx + "_" + scene.name + "_detalhe"));
        }
    }

    static Bounds Bounds(GameObject g)
    {
        var b = new Bounds(g.transform.position, Vector3.zero);
        bool have = false;
        foreach (var r in g.GetComponentsInChildren<Renderer>())
        {
            if (!have) { b = r.bounds; have = true; } else b.Encapsulate(r.bounds);
        }
        return b;
    }

    void Frame(Bounds b)
    {
        if (!cam)
        {
            var go = new GameObject("DurDiagCamera");
            DontDestroyOnLoad(go);
            cam = go.AddComponent<Camera>();
            cam.clearFlags = CameraClearFlags.SolidColor;
            cam.backgroundColor = new Color(0.18f, 0.2f, 0.24f);
            cam.depth = 100;
        }
        float r = Mathf.Max(b.extents.magnitude, 0.5f);
        cam.nearClipPlane = Mathf.Max(0.01f, r * 0.01f);
        cam.farClipPlane = r * 20;
        cam.transform.position = b.center + new Vector3(0.6f, 0.5f, -1f).normalized * r * 2.2f;
        cam.transform.LookAt(b.center);
    }

    IEnumerator Capture(string name)
    {
        yield return new WaitForEndOfFrame();
        string safe = name;
        foreach (char c in Path.GetInvalidFileNameChars()) safe = safe.Replace(c, '_');
        var tex = ScreenCapture.CaptureScreenshotAsTexture();
        File.WriteAllBytes(Path.Combine(outDir, safe + ".png"), tex.EncodeToPNG());
        Destroy(tex);
        Emit("{\"evento\":\"captura\",\"arquivo\":" + J(safe + ".png") + "}");
    }
}
