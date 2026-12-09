package dur.android.gen;

import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.Enumeration;
import java.util.HashMap;
import java.util.Map;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import java.util.zip.ZipOutputStream;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;

/**
 * Links the APK's classes (dex2jar output) to dur.android.AndroidPaths for the
 * java.io.File members whose value depends on the name separator: on Android it
 * is '/', on HotSpot for Windows '\'. Rewritten:
 *   invokevirtual File.getPath/getAbsolutePath/getCanonicalPath/getParent/toString
 *       -> invokestatic AndroidPaths.same(File)   (same stack effect)
 *   getstatic File.separator / separatorChar -> the constant "/" / '/'
 * Also repairs dex2jar method references for static and special interface calls.
 * Usage: AndroidPathsRewriter IN.jar OUT.jar [IN.jar OUT.jar ...] -- CLASSPATH.jar [...]
 */
public final class AndroidPathsRewriter {
    private static final String FILE = "java/io/File";
    private static final String PATHS = "dur/android/AndroidPaths";
    private static final Map<String, String> METHODS = Map.of(
            "getPath", "()Ljava/lang/String;",
            "getAbsolutePath", "()Ljava/lang/String;",
            "getCanonicalPath", "()Ljava/lang/String;",
            "getParent", "()Ljava/lang/String;",
            "toString", "()Ljava/lang/String;");

    private static final String UNITY_ACTIVITY = "com/unity3d/player/UnityPlayerActivity";

    static int calls, fields, interfaceRefs, superCalls;

    static byte[] rewrite(byte[] original, Map<String, Boolean> interfaceOwners) {
        ClassReader reader = new ClassReader(original);
        ClassWriter writer = new ClassWriter(reader, 0);
        int before = calls + fields + interfaceRefs + superCalls;
        reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
            @Override public MethodVisitor visitMethod(int access, String name, String desc, String signature, String[] exceptions) {
                return new MethodVisitor(Opcodes.ASM9, super.visitMethod(access, name, desc, signature, exceptions)) {
                    @Override public void visitMethodInsn(int opcode, String owner, String mname, String mdesc, boolean itf) {
                        // super.onCreate of a UnityPlayerActivity subclass: the part that builds the
                        // Android UnityPlayer view over libunity.so has a Windows equivalent in the
                        // host (the Windows player renders); the app's own onCreate code runs as is
                        if (opcode == Opcodes.INVOKESPECIAL && UNITY_ACTIVITY.equals(owner) && "onCreate".equals(mname)
                                && "(Landroid/os/Bundle;)V".equals(mdesc)) {
                            super.visitMethodInsn(Opcodes.INVOKESTATIC, "dur/android/HostActivity", "unityPlayerActivityOnCreate",
                                    "(Landroid/app/Activity;Landroid/os/Bundle;)V", false);
                            superCalls++;
                            return;
                        }
                        if (opcode == Opcodes.INVOKEVIRTUAL && FILE.equals(owner) && mdesc.equals(METHODS.get(mname))) {
                            super.visitMethodInsn(Opcodes.INVOKESTATIC, PATHS, mname, "(Ljava/io/File;)Ljava/lang/String;", false);
                            calls++;
                            return;
                        }
                        if (!itf && (opcode == Opcodes.INVOKESTATIC || opcode == Opcodes.INVOKESPECIAL)
                                && Boolean.TRUE.equals(interfaceOwners.get(owner))) {
                            itf = true;
                            interfaceRefs++;
                        }
                        super.visitMethodInsn(opcode, owner, mname, mdesc, itf);
                    }

                    @Override public void visitFieldInsn(int opcode, String owner, String fname, String fdesc) {
                        if (opcode == Opcodes.GETSTATIC && FILE.equals(owner)) {
                            if ("separator".equals(fname) && "Ljava/lang/String;".equals(fdesc)) {
                                super.visitLdcInsn("/");
                                fields++;
                                return;
                            }
                            if ("separatorChar".equals(fname) && "C".equals(fdesc)) {
                                super.visitIntInsn(Opcodes.BIPUSH, '/');
                                fields++;
                                return;
                            }
                        }
                        super.visitFieldInsn(opcode, owner, fname, fdesc);
                    }
                };
            }
        }, 0);
        return calls + fields + interfaceRefs + superCalls == before ? original : writer.toByteArray();
    }

    public static void main(String[] args) throws Exception {
        int separator = java.util.Arrays.asList(args).indexOf("--");
        if (separator <= 0 || separator % 2 != 0)
            throw new IllegalArgumentException("Expected input/output jar pairs followed by -- and the source jars");

        Map<String, Boolean> interfaceOwners = new HashMap<>();
        for (int i = separator + 1; i < args.length; i++) {
            try (ZipFile zip = new ZipFile(args[i])) {
                for (Enumeration<? extends ZipEntry> e = zip.entries(); e.hasMoreElements();) {
                    ZipEntry entry = e.nextElement();
                    if (!entry.getName().endsWith(".class") || entry.getName().startsWith("META-INF/"))
                        continue;
                    try (InputStream bytes = zip.getInputStream(entry)) {
                        ClassReader type = new ClassReader(bytes);
                        interfaceOwners.putIfAbsent(type.getClassName(), (type.getAccess() & Opcodes.ACC_INTERFACE) != 0);
                    }
                }
            }
        }
        for (int i = 0; i < separator; i += 2)
            rewriteJar(Path.of(args[i]), Path.of(args[i + 1]), interfaceOwners);
    }

    private static void rewriteJar(Path in, Path out, Map<String, Boolean> interfaceOwners) throws Exception {
        calls = fields = interfaceRefs = superCalls = 0;
        Path part = out.resolveSibling(out.getFileName() + ".part");
        int classes = 0;
        try (ZipFile zip = new ZipFile(in.toFile());
             ZipOutputStream zos = new ZipOutputStream(Files.newOutputStream(part))) {
            for (Enumeration<? extends ZipEntry> e = zip.entries(); e.hasMoreElements();) {
                ZipEntry entry = e.nextElement();
                byte[] data;
                try (InputStream s = zip.getInputStream(entry)) {
                    ByteArrayOutputStream b = new ByteArrayOutputStream();
                    s.transferTo(b);
                    data = b.toByteArray();
                }
                if (!entry.isDirectory() && entry.getName().endsWith(".class")) {
                    data = rewrite(data, interfaceOwners);
                    classes++;
                }
                zos.putNextEntry(new ZipEntry(entry.getName()));
                zos.write(data);
                zos.closeEntry();
            }
        }
        Files.move(part, out, StandardCopyOption.REPLACE_EXISTING);
        System.out.printf("%s: %d classes, %d File path calls, %d separator reads, %d interface references fixed, %d UnityPlayerActivity.onCreate super calls%n",
                out.getFileName(), classes, calls, fields, interfaceRefs, superCalls);
    }
}
