package dur.android.gen;

import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.Enumeration;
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
 * Nothing else changes. Usage: AndroidPathsRewriter IN.jar OUT.jar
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

    static int calls, fields;

    static byte[] rewrite(byte[] original) {
        ClassReader reader = new ClassReader(original);
        ClassWriter writer = new ClassWriter(reader, 0);
        int before = calls + fields;
        reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
            @Override public MethodVisitor visitMethod(int access, String name, String desc, String signature, String[] exceptions) {
                return new MethodVisitor(Opcodes.ASM9, super.visitMethod(access, name, desc, signature, exceptions)) {
                    @Override public void visitMethodInsn(int opcode, String owner, String mname, String mdesc, boolean itf) {
                        if (opcode == Opcodes.INVOKEVIRTUAL && FILE.equals(owner) && mdesc.equals(METHODS.get(mname))) {
                            super.visitMethodInsn(Opcodes.INVOKESTATIC, PATHS, mname, "(Ljava/io/File;)Ljava/lang/String;", false);
                            calls++;
                            return;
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
        return calls + fields == before ? original : writer.toByteArray();
    }

    public static void main(String[] args) throws Exception {
        Path in = Path.of(args[0]), out = Path.of(args[1]);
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
                    data = rewrite(data);
                    classes++;
                }
                zos.putNextEntry(new ZipEntry(entry.getName()));
                zos.write(data);
                zos.closeEntry();
            }
        }
        Files.move(part, out, StandardCopyOption.REPLACE_EXISTING);
        System.out.printf("%s: %d classes, %d File path calls and %d separator reads use '/'%n",
                out.getFileName(), classes, calls, fields);
    }
}
