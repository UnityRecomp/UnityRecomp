package dur.hibrido;

// Java side of the hybrid JNI test (tests/hybrid/teste_android.cpp registers the natives)
public class Teste {
    public static native int somar(int a, int b);
    public static native String eco(String s);

    public static int dobroDaSoma(int a, int b) { return 2 * somar(a, b); }
    public static String ecoDuplo(String s) { return eco(eco(s)); }
}
