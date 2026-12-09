package dur.test;

// Target of tests/jni/jni_bridge_test.cpp: one member of every kind the
// UnityEngine.AndroidJNI icalls reach (independent of any game).
public class DurJniTest extends DurJniBase implements Runnable {
    public static boolean sBool = true;
    public static byte sByte = -5;
    public static char sChar = 'Ω';
    public static short sShort = -1234;
    public static int sInt = 123456789;
    public static long sLong = 1234567890123L;
    public static float sFloat = 1.5f;
    public static double sDouble = -2.25;
    public static String sString = "estático ✓";
    public static Object sObject = null;

    public boolean iBool;
    public byte iByte;
    public char iChar;
    public short iShort;
    public int iInt;
    public long iLong;
    public float iFloat;
    public double iDouble;
    public String iString;
    public Object iObject;
    public int runs;

    public DurJniTest() { iInt = 7; iString = "init"; }
    public DurJniTest(int v, String s) { iInt = v; iString = s; }

    public static boolean notBool(boolean b) { return !b; }
    public static byte negByte(byte b) { return (byte) -b; }
    public static char nextChar(char c) { return (char) (c + 1); }
    public static short twiceShort(short s) { return (short) (s * 2); }
    public static int add(int a, int b) { return a + b; }
    public static long mulLong(long a, int b) { return a * b; }
    public static float halfFloat(float f) { return f / 2; }
    public static double sumMixed(int a, float b, double c, long d) { return a + b + c + d; }
    public static String concat(String a, String b) { return a + b; }
    public static Object identity(Object o) { return o; }
    public static void touch() { sInt++; }
    public static int sum(int[] values) { int s = 0; for (int v : values) s += v; return s; }
    public static String[] words() { return new String[] { "um", "dois", "três" }; }
    public static int fail(String why) { throw new IllegalStateException(why); }
    public static native int nativeTwice(int v);
    public static int callNative(int v) { return nativeTwice(v) + 1; }

    public int addInstance(int v) { iInt += v; return iInt; }
    public String describe() { return iString + ":" + iInt; }
    public void run() { runs++; }
    @Override public String baseName() { return "derived"; }
}

class DurJniBase {
    public String baseName() { return "base"; }
}
