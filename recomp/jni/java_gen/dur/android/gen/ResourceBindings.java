package dur.android.gen;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.HashSet;
import java.util.Set;
import java.util.zip.ZipFile;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.Type;

/** Gives static AOSP resource natives a Java body when the host implements their exact ABI. */
public final class ResourceBindings {
    private record Method(String name, String descriptor) {}

    public static void main(String[] args) throws IOException {
        Path classes = Path.of(args[1]);
        try (ZipFile framework = new ZipFile(args[0])) {
            for (String name : new String[]{"ApkAssets", "AssetManager", "StringBlock", "XmlBlock"}) {
                String owner = "android/content/res/" + name;
                String backend = "dur/android/natives/" + owner + "Natives";
                Set<Method> methods = new HashSet<>();
                new ClassReader(Files.readAllBytes(classes.resolve(backend + ".class"))).accept(new ClassVisitor(Opcodes.ASM9) {
                    @Override public MethodVisitor visitMethod(int access, String method, String descriptor, String signature, String[] exceptions) {
                        int flags = Opcodes.ACC_PUBLIC | Opcodes.ACC_STATIC | Opcodes.ACC_NATIVE;
                        if ((access & flags) == (Opcodes.ACC_PUBLIC | Opcodes.ACC_STATIC))
                            methods.add(new Method(method, descriptor));
                        return null;
                    }
                }, ClassReader.SKIP_CODE);
                generate(framework, classes, owner, backend, methods);
            }
        }
    }

    private static void generate(ZipFile framework, Path classes, String owner, String backend, Set<Method> methods)
            throws IOException {
        String entry = owner + ".class";
        ClassReader source;
        try (var input = framework.getInputStream(framework.getEntry(entry))) {
            source = new ClassReader(input);
        }
        ClassWriter output = new ClassWriter(source, ClassWriter.COMPUTE_MAXS);
        source.accept(new ClassVisitor(Opcodes.ASM9, output) {
            @Override public MethodVisitor visitMethod(int access, String name, String descriptor, String signature, String[] exceptions) {
                int flags = Opcodes.ACC_NATIVE | Opcodes.ACC_STATIC;
                if ((access & flags) != flags || !methods.contains(new Method(name, descriptor)))
                    return super.visitMethod(access, name, descriptor, signature, exceptions);
                MethodVisitor target = super.visitMethod(access & ~Opcodes.ACC_NATIVE, name, descriptor, signature, exceptions);
                target.visitCode();
                int slot = 0;
                for (Type param : Type.getArgumentTypes(descriptor)) {
                    target.visitVarInsn(param.getOpcode(Opcodes.ILOAD), slot);
                    slot += param.getSize();
                }
                target.visitMethodInsn(Opcodes.INVOKESTATIC, backend, name, descriptor, false);
                target.visitInsn(Type.getReturnType(descriptor).getOpcode(Opcodes.IRETURN));
                target.visitMaxs(0, 0);
                target.visitEnd();
                return null;
            }
        }, 0);
        Path destination = classes.resolve(entry);
        Files.createDirectories(destination.getParent());
        Files.write(destination, output.toByteArray());
    }
}
