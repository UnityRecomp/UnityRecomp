package dur.android.gen;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.zip.ZipFile;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;

/**
 * Framework classes that open files of the device image by literal path (the system font
 * configuration: SystemFonts, FontListParser, Typeface) get each such string constant
 * passed through dur.android.AndroidPaths.systemPath, which resolves /system and /product
 * under the host's Android root (ANDROID_ROOT). The patched classes go into the host jar,
 * ahead of android-all on the class path.
 *   SystemPaths ANDROID_ALL_JAR CLASSES_DIR CLASS...
 */
public final class SystemPaths {
    public static void main(String[] args) throws IOException {
        Path classes = Path.of(args[1]);
        try (ZipFile framework = new ZipFile(args[0])) {
            for (int i = 2; i < args.length; i++) {
                String entry = args[i] + ".class";
                ClassReader source;
                try (var input = framework.getInputStream(framework.getEntry(entry))) {
                    source = new ClassReader(input);
                }
                int[] count = {0};
                ClassWriter output = new ClassWriter(source, ClassWriter.COMPUTE_MAXS);
                source.accept(new ClassVisitor(Opcodes.ASM9, output) {
                    @Override public MethodVisitor visitMethod(int access, String name, String descriptor, String signature, String[] exceptions) {
                        return new MethodVisitor(Opcodes.ASM9, super.visitMethod(access, name, descriptor, signature, exceptions)) {
                            @Override public void visitLdcInsn(Object value) {
                                super.visitLdcInsn(value);
                                if (value instanceof String s && (s.equals("/system") || s.startsWith("/system/")
                                        || s.equals("/product") || s.startsWith("/product/"))) {
                                    super.visitMethodInsn(Opcodes.INVOKESTATIC, "dur/android/AndroidPaths", "systemPath",
                                            "(Ljava/lang/String;)Ljava/lang/String;", false);
                                    count[0]++;
                                }
                            }
                        };
                    }
                }, 0);
                Path destination = classes.resolve(entry);
                Files.createDirectories(destination.getParent());
                Files.write(destination, output.toByteArray());
                System.out.println("SystemPaths: " + args[i] + ": " + count[0] + " paths");
            }
        }
    }
}
