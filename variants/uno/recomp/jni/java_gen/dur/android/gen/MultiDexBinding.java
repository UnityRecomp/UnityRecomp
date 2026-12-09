package dur.android.gen;

import java.nio.file.Files;
import java.nio.file.Path;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;

/** Lets AndroidX test the actual HotSpot version using its own version parser. */
public final class MultiDexBinding {
    private static final String MULTIDEX = "androidx/multidex/MultiDex";

    public static void main(String[] args) throws Exception {
        Path file = Path.of(args[0]);
        ClassReader reader = new ClassReader(Files.readAllBytes(file));
        if (!MULTIDEX.equals(reader.getClassName()))
            throw new IllegalArgumentException(reader.getClassName());
        ClassWriter writer = new ClassWriter(reader, 0);
        int[] calls = {0};
        reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
            @Override public MethodVisitor visitMethod(int access, String name, String desc,
                    String signature, String[] exceptions) {
                MethodVisitor method = super.visitMethod(access, name, desc, signature, exceptions);
                if (!"<clinit>".equals(name))
                    return method;
                return new MethodVisitor(Opcodes.ASM9, method) {
                    @Override public void visitMethodInsn(int opcode, String owner, String name,
                            String desc, boolean isInterface) {
                        if (opcode == Opcodes.INVOKESTATIC && MULTIDEX.equals(owner)
                                && "isVMMultidexCapable".equals(name) && "(Ljava/lang/String;)Z".equals(desc)) {
                            super.visitMethodInsn(Opcodes.INVOKESTATIC, "dur/android/HostRuntime", "multiDexVersion",
                                    "(Ljava/lang/String;)Ljava/lang/String;", false);
                            calls[0]++;
                        }
                        super.visitMethodInsn(opcode, owner, name, desc, isInterface);
                    }
                };
            }
        }, 0);
        if (calls[0] != 1)
            throw new IllegalStateException("Unexpected MultiDex version probe count: " + calls[0]);
        Files.write(file, writer.toByteArray());
    }
}
