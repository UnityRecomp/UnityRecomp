package dur.android.gen;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.HashSet;
import java.util.Properties;
import java.util.Set;
import java.util.TreeMap;
import java.util.zip.ZipFile;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.Type;

/** Gives static AOSP framework natives a Java body when the host implements their exact ABI. */
public final class ResourceBindings {
    private record Method(String name, String descriptor) {}

    public static void main(String[] args) throws IOException {
        Path classes = Path.of(args[1]);
        try (ZipFile framework = new ZipFile(args[0])) {
            for (String owner : new String[]{"android/content/res/ApkAssets", "android/content/res/AssetManager",
                    "android/content/res/StringBlock", "android/content/res/XmlBlock", "android/view/MotionEvent", "android/view/VelocityTracker", "android/view/KeyEvent",
                    "android/view/KeyCharacterMap"}) {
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
            bindTypedArrayAddresses(framework, classes);
            bindImageDecoderStreams(framework, classes);
            bindJavaRuntime(framework, classes);
            bindOsConstants(framework, classes, Path.of(args[2]));
        }
    }

    private static void bindOsConstants(ZipFile framework, Path classes, Path values) throws IOException {
        String owner = "android/system/OsConstants";
        String entry = owner + ".class";
        Properties source = new Properties();
        try (var input = Files.newInputStream(values)) { source.load(input); }
        var constants = new TreeMap<String, Integer>();
        for (String key : source.stringPropertyNames())
            constants.put(key.substring("os.constants.".length()), Integer.parseInt(source.getProperty(key)));
        ClassReader reader;
        try (var input = framework.getInputStream(framework.getEntry(entry))) { reader = new ClassReader(input); }
        var writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
        reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
            private final Set<String> fields = new HashSet<>();

            @Override public org.objectweb.asm.FieldVisitor visitField(int access, String name, String desc,
                    String signature, Object value) {
                int mask = Opcodes.ACC_PUBLIC | Opcodes.ACC_STATIC | Opcodes.ACC_FINAL;
                if ((access & mask) == mask && "I".equals(desc))
                    fields.add(name);
                return super.visitField(access, name, desc, signature, value);
            }

            @Override public MethodVisitor visitMethod(int access, String name, String descriptor,
                    String signature, String[] exceptions) {
                var target = super.visitMethod(access, name, descriptor, signature, exceptions);
                if (!name.equals("<clinit>"))
                    return target;
                return new MethodVisitor(Opcodes.ASM9, target) {
                    @Override public void visitMethodInsn(int opcode, String cls, String method, String desc,
                            boolean isInterface) {
                        if (opcode != Opcodes.INVOKESTATIC || !owner.equals(cls) || !"initConstants".equals(method)
                                || !"()V".equals(desc)) {
                            super.visitMethodInsn(opcode, cls, method, desc, isInterface);
                            return;
                        }
                        if (!constants.keySet().containsAll(fields))
                            throw new IllegalStateException("Android 14 OsConstants table does not cover this framework");
                        for (var constant : constants.entrySet()) {
                            if (fields.contains(constant.getKey())) {
                                super.visitLdcInsn(constant.getValue());
                                super.visitFieldInsn(Opcodes.PUTSTATIC, owner, constant.getKey(), "I");
                            }
                        }
                    }
                };
            }
        }, 0);
        var output = classes.resolve(entry);
        Files.createDirectories(output.getParent());
        Files.write(output, writer.toByteArray());
    }

    private static void bindJavaRuntime(ZipFile framework, Path classes) throws IOException {
        for (String owner : new String[] {"android/util/LruCache", "android/app/ActivityThread", "android/os/EventLogTags"}) {
            String entry = owner + ".class";
            ClassReader reader;
            try (var input = framework.getInputStream(framework.getEntry(entry))) { reader = new ClassReader(input); }
            var writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
            reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
                @Override public MethodVisitor visitMethod(int access, String name, String descriptor,
                        String signature, String[] exceptions) {
                    var target = super.visitMethod(access, name, descriptor, signature, exceptions);
                    if (owner.equals("android/os/EventLogTags") &&
                            (name.equals("writeServiceManagerSlow") || name.equals("writeServiceManagerStats"))) {
                        target.visitCode();
                        for (int i = 0; i < Type.getArgumentTypes(descriptor).length; i++) {
                            var type = Type.getArgumentTypes(descriptor)[i];
                            target.visitVarInsn(type.getOpcode(Opcodes.ILOAD), i);
                        }
                        target.visitMethodInsn(Opcodes.INVOKESTATIC, "dur/android/FrameworkLog", name, descriptor, false);
                        target.visitInsn(Opcodes.RETURN);
                        target.visitMaxs(0, 0);
                        target.visitEnd();
                        return null;
                    }
                    if (owner.equals("android/util/LruCache") && name.equals("trimToSize")) {
                        return new MethodVisitor(Opcodes.ASM9, target) {
                            @Override public void visitMethodInsn(int opcode, String cls, String method, String desc,
                                    boolean itf) {
                                if (cls.equals("java/util/LinkedHashMap") && method.equals("eldest")
                                        && desc.equals("()Ljava/util/Map$Entry;")) method = "firstEntry";
                                super.visitMethodInsn(opcode, cls, method, desc, itf);
                            }
                        };
                    }
                    if (owner.equals("android/app/ActivityThread") && name.equals("currentApplication")) {
                        return new MethodVisitor(Opcodes.ASM9, target) {
                            @Override public void visitInsn(int opcode) {
                                if (opcode == Opcodes.ACONST_NULL) {
                                    super.visitMethodInsn(Opcodes.INVOKESTATIC, "dur/android/HostApplication", "get",
                                            "()Landroid/app/Application;", false);
                                } else {
                                    super.visitInsn(opcode);
                                }
                            }
                        };
                    }
                    return target;
                }
            }, 0);
            var output = classes.resolve(entry);
            Files.createDirectories(output.getParent());
            Files.write(output, writer.toByteArray());
        }
    }

    private static void bindImageDecoderStreams(ZipFile framework, Path classes) throws IOException {
        String owner = "android/graphics/ImageDecoder";
        String entry = owner + ".class";
        ClassReader reader;
        try (var input = framework.getInputStream(framework.getEntry(entry))) { reader = new ClassReader(input); }
        var writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
        reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
            @Override public MethodVisitor visitMethod(int access, String name, String descriptor,
                    String signature, String[] exceptions) {
                var target = super.visitMethod(access, name, descriptor, signature, exceptions);
                if (!name.equals("createFromAsset") || !descriptor.startsWith(
                        "(Landroid/content/res/AssetManager$AssetInputStream;"))
                    return target;
                return new MethodVisitor(Opcodes.ASM9, target) {
                    @Override public void visitVarInsn(int opcode, int variable) {
                        if (opcode == Opcodes.LLOAD && variable == 4) {
                            // Use the stream-backed decoder with the original source and ownership semantics.
                            super.visitVarInsn(Opcodes.ALOAD, 0);
                            super.visitIntInsn(Opcodes.SIPUSH, 16384);
                            super.visitIntInsn(Opcodes.NEWARRAY, Opcodes.T_BYTE);
                        } else {
                            super.visitVarInsn(opcode, variable);
                        }
                    }
                    @Override public void visitMethodInsn(int opcode, String cls, String method, String desc,
                            boolean itf) {
                        if (cls.equals("android/content/res/AssetManager$AssetInputStream")
                                && method.equals("getNativeAsset") && desc.equals("()J")) {
                            // The JVM AssetManager stores Java handles, not AOSP Asset pointers.
                            super.visitInsn(Opcodes.POP);
                            super.visitInsn(Opcodes.LCONST_0);
                        } else if (cls.equals(owner) && method.equals("nCreate") && desc.startsWith("(JZ")) {
                            super.visitMethodInsn(opcode, cls, method, "(Ljava/io/InputStream;[B" + desc.substring(2), itf);
                        } else {
                            super.visitMethodInsn(opcode, cls, method, desc, itf);
                        }
                    }
                };
            }
        }, 0);
        var output = classes.resolve(entry);
        Files.createDirectories(output.getParent());
        Files.write(output, writer.toByteArray());
    }

    private static void bindTypedArrayAddresses(ZipFile framework, Path classes) throws IOException {
        String entry = "android/content/res/TypedArray.class";
        var reader = new ClassReader(framework.getInputStream(framework.getEntry(entry)));
        var writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
        reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
            @Override public MethodVisitor visitMethod(int access, String name, String descriptor,
                    String signature, String[] exceptions) {
                var target = super.visitMethod(access, name, descriptor, signature, exceptions);
                return new MethodVisitor(Opcodes.ASM9, target) {
                    @Override public void visitMethodInsn(int opcode, String owner, String method, String desc,
                            boolean isInterface) {
                        if (opcode == Opcodes.INVOKEVIRTUAL && owner.equals("dalvik/system/VMRuntime")
                                && method.equals("addressOf") && desc.equals("(Ljava/lang/Object;)J")) {
                            super.visitInsn(Opcodes.SWAP);
                            super.visitInsn(Opcodes.POP);
                            super.visitMethodInsn(Opcodes.INVOKESTATIC, "dur/android/natives/Addresses",
                                    "addressOf", desc, false);
                        } else {
                            super.visitMethodInsn(opcode, owner, method, desc, isInterface);
                        }
                    }
                };
            }
        }, 0);
        Files.write(classes.resolve(entry), writer.toByteArray());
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
                if (owner.equals("android/view/VelocityTracker") && name.equals("<init>")) {
                    return new MethodVisitor(Opcodes.ASM9,
                            super.visitMethod(access, name, descriptor, signature, exceptions)) {
                        @Override public void visitMethodInsn(int opcode, String cls, String method, String desc,
                                boolean itf) {
                            if (cls.equals("android/hardware/input/InputManagerGlobal")
                                    && method.equals("getVelocityTrackerStrategy") && desc.equals("()Ljava/lang/String;")) {
                                super.visitMethodInsn(Opcodes.INVOKESTATIC, backend, "strategy",
                                        "(Landroid/hardware/input/InputManagerGlobal;)Ljava/lang/String;", false);
                            } else {
                                super.visitMethodInsn(opcode, cls, method, desc, itf);
                            }
                        }
                    };
                }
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
