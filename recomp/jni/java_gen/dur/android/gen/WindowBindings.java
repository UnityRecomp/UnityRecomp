package dur.android.gen;

import java.nio.file.Files;
import java.nio.file.Path;
import java.util.zip.ZipFile;
import org.objectweb.asm.*;

/** Redirects framework WindowManagerImpl presentation to the software host. */
public final class WindowBindings implements Opcodes {
    private static final String MANAGER = "android/view/WindowManagerImpl";
    private static final String COMPAT = "android/compat/Compatibility$BehaviorChangeDelegate";
    private static final String CHOREOGRAPHER = "android/view/Choreographer";
    private static final String ACTIVITY = "android/app/Activity";
    private static final String WEBVIEW = "android/webkit/WebViewFactory";
    private static final String RIPPLE = "android/graphics/drawable/RippleDrawable";
    private static final String DISPLAY = "android/view/Display";
    private static final String DECOR = "com/android/internal/policy/DecorView";
    private static final String HOST = "android/view/DurSoftwareDialog";
    private static final String VIEW_CLASS = "android/view/View";
    private static final String VIEW = "Landroid/view/View;";
    private static final String PARAMS = "Landroid/view/ViewGroup$LayoutParams;";
    private static final String CONTEXT = "Landroid/content/Context;";

    /** Runs `host` first when the Activity has no ActivityThread (this.mMainThread == null). */
    private static MethodVisitor withoutActivityThread(MethodVisitor dest, java.util.function.Consumer<MethodVisitor> host) {
        return new MethodVisitor(ASM9, dest) {
            @Override public void visitCode() {
                super.visitCode();
                var android = new Label();
                super.visitVarInsn(ALOAD, 0);
                super.visitFieldInsn(GETFIELD, ACTIVITY, "mMainThread", "Landroid/app/ActivityThread;");
                super.visitJumpInsn(IFNONNULL, android);
                host.accept(mv);
                super.visitLabel(android);
                super.visitFrame(F_SAME, 0, null, 0, null);
            }
        };
    }

    public static void main(String[] args) throws Exception {
        try (var framework = new ZipFile(args[0])) {
            for (String owner : new String[] { MANAGER, DISPLAY, COMPAT, CHOREOGRAPHER, CHOREOGRAPHER + "$FrameHandler", RIPPLE, RIPPLE + "$RippleState", VIEW_CLASS, WEBVIEW, ACTIVITY, DECOR }) {
                String entry = owner + ".class";
                try (var input = framework.getInputStream(framework.getEntry(entry))) {
                    ClassReader reader = new ClassReader(input);
                    ClassWriter writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
                    reader.accept(new ClassVisitor(ASM9, writer) {
                        @Override public MethodVisitor visitMethod(int access, String name, String desc,
                                String signature, String[] exceptions) {
                            MethodVisitor dest = super.visitMethod(access, name, desc, signature, exceptions);
                            if (owner.equals(ACTIVITY)) {
                                // An Activity the host runs has no ActivityThread (mMainThread):
                                // what it would ask the system server goes to the host instead.
                                String launch = "(Landroid/app/Activity;Ljava/lang/String;Landroid/content/Intent;ILandroid/os/Bundle;)V";
                                if (name.equals("startActivityForResult")
                                        && desc.equals("(Landroid/content/Intent;ILandroid/os/Bundle;)V"))
                                    return withoutActivityThread(dest, mv -> {
                                        mv.visitVarInsn(ALOAD, 0);
                                        mv.visitInsn(ACONST_NULL);
                                        mv.visitVarInsn(ALOAD, 1);
                                        mv.visitVarInsn(ILOAD, 2);
                                        mv.visitVarInsn(ALOAD, 3);
                                        mv.visitMethodInsn(INVOKESTATIC, "dur/android/HostIntents", "launch", launch, false);
                                        mv.visitInsn(RETURN);
                                    });
                                if (name.equals("startActivityForResult")
                                        && desc.equals("(Ljava/lang/String;Landroid/content/Intent;ILandroid/os/Bundle;)V"))
                                    return withoutActivityThread(dest, mv -> {  // from a Fragment (who)
                                        mv.visitVarInsn(ALOAD, 0);
                                        mv.visitVarInsn(ALOAD, 1);
                                        mv.visitVarInsn(ALOAD, 2);
                                        mv.visitVarInsn(ILOAD, 3);
                                        mv.visitVarInsn(ALOAD, 4);
                                        mv.visitMethodInsn(INVOKESTATIC, "dur/android/HostIntents", "launch", launch, false);
                                        mv.visitInsn(RETURN);
                                    });
                                if (name.equals("getActivityOptions") && desc.equals("()Landroid/app/ActivityOptions;"))
                                    return withoutActivityThread(dest, mv -> {  // the host starts without options
                                        mv.visitInsn(ACONST_NULL);
                                        mv.visitInsn(ARETURN);
                                    });
                                if (name.equals("overridePendingTransition") && desc.equals("(III)V"))
                                    return withoutActivityThread(dest, mv -> mv.visitInsn(RETURN));  // Windows windows: no task transition
                                return dest;
                            }
                            if (owner.equals(DECOR)) {
                                // The legacy navigation bar background (onLayout, updateColorViews...) asks
                                // the window's ViewRootImpl to redraw its root RenderNode; a window the
                                // host draws has none.
                                return new MethodVisitor(ASM9, dest) {
                                    @Override public void visitMethodInsn(int opcode, String target, String method,
                                            String descriptor, boolean itf) {
                                        if (target.equals("android/view/ViewRootImpl")
                                                && method.equals("requestInvalidateRootRenderNode") && descriptor.equals("()V")) {
                                            super.visitMethodInsn(INVOKESTATIC, HOST, method,
                                                    "(Landroid/view/ViewRootImpl;)V", false);
                                        } else {
                                            super.visitMethodInsn(opcode, target, method, descriptor, itf);
                                        }
                                    }
                                };
                            }
                            if (owner.equals(WEBVIEW)) {
                                if (!name.equals("getProvider") || !desc.equals("()Landroid/webkit/WebViewFactoryProvider;"))
                                    return dest;
                                dest.visitCode();
                                dest.visitMethodInsn(INVOKESTATIC, "android/webkit/DurWebView", "provider", desc, false);
                                dest.visitInsn(ARETURN);
                                dest.visitMaxs(0, 0);
                                dest.visitEnd();
                                return null;
                            }
                            if (owner.equals(VIEW_CLASS)) {
                                if (name.equals("updatePositionUpdateListener") && desc.equals("()V")) {
                                    return new MethodVisitor(ASM9, dest) {
                                        @Override public void visitCode() {
                                            super.visitCode();
                                            var attached = new Label();
                                            super.visitVarInsn(ALOAD, 0);
                                            super.visitFieldInsn(GETFIELD, VIEW_CLASS, "mAttachInfo", "Landroid/view/View$AttachInfo;");
                                            super.visitJumpInsn(IFNONNULL, attached);
                                            super.visitInsn(RETURN);
                                            super.visitLabel(attached);
                                            super.visitFrame(F_SAME, 0, null, 0, null);
                                        }
                                    };
                                }
                                if (!name.equals("recordGestureClassification") || !desc.equals("(I)V")) return dest;
                                // This method only writes Android framework telemetry to statsd, which the host lacks.
                                dest.visitCode();
                                dest.visitInsn(RETURN);
                                dest.visitMaxs(0, 0);
                                dest.visitEnd();
                                return null;
                            }
                            if (owner.startsWith(RIPPLE)) {
                                return new MethodVisitor(ASM9, dest) {
                                    @Override public void visitFieldInsn(int opcode, String target, String field,
                                            String descriptor) {
                                        if (opcode == PUTFIELD && target.equals(RIPPLE + "$RippleState")
                                                && field.equals("mRippleStyle") && descriptor.equals("I")) {
                                            // Skia's bundled version lacks the AGSL used by the patterned ripple.
                                            super.visitInsn(POP);
                                            super.visitInsn(ICONST_0); // Android's solid ripple, including its input feedback.
                                        }
                                        super.visitFieldInsn(opcode, target, field, descriptor);
                                    }
                                };
                            }
                            if (owner.equals(CHOREOGRAPHER + "$FrameHandler") && name.equals("handleMessage")) {
                                return new MethodVisitor(ASM9, dest) {
                                    @Override public void visitMethodInsn(int opcode, String target, String method,
                                            String descriptor, boolean itf) {
                                        super.visitMethodInsn(opcode, target, method, descriptor, itf);
                                        if (target.equals("android/view/DisplayEventReceiver$VsyncEventData")
                                                && method.equals("<init>") && descriptor.equals("()V")) {
                                            super.visitInsn(DUP);
                                            super.visitMethodInsn(INVOKESTATIC, HOST, "setSoftwareFrameTimeline",
                                                    "(Landroid/view/DisplayEventReceiver$VsyncEventData;)V", false);
                                        }
                                    }
                                };
                            }
                            if (owner.equals(CHOREOGRAPHER)) {
                                if (name.equals("getRefreshRate") && desc.equals("()F")) {
                                    dest.visitCode();
                                    dest.visitMethodInsn(INVOKESTATIC, HOST, "systemRefreshRate", "()F", false);
                                    dest.visitInsn(FRETURN);
                                    dest.visitMaxs(0, 0);
                                    dest.visitEnd();
                                    return null;
                                }
                                if (name.equals("setFPSDivisor")) {
                                    return new MethodVisitor(ASM9, dest) {
                                        @Override public void visitMethodInsn(int opcode, String target, String method,
                                                String descriptor, boolean itf) {
                                            if (target.equals("android/view/ThreadedRenderer")
                                                    && method.equals("setFPSDivisor") && descriptor.equals("(I)V")) {
                                                super.visitInsn(POP); // No hardware render thread owns this window.
                                            } else {
                                                super.visitMethodInsn(opcode, target, method, descriptor, itf);
                                            }
                                        }
                                    };
                                }
                                if (!name.equals("<clinit>")) return dest;
                                return new MethodVisitor(ASM9, dest) {
                                    private boolean vsyncProperty;
                                    @Override public void visitLdcInsn(Object value) {
                                        vsyncProperty = "debug.choreographer.vsync".equals(value);
                                        super.visitLdcInsn(value);
                                    }
                                    @Override public void visitInsn(int opcode) {
                                        // Android's own Handler-driven Choreographer when no SurfaceFlinger is present.
                                        super.visitInsn(vsyncProperty && opcode == ICONST_1 ? ICONST_0 : opcode);
                                        vsyncProperty = false;
                                    }
                                };
                            }
                            if (owner.equals(COMPAT)) {
                                return new MethodVisitor(ASM9, dest) {
                                    @Override public void visitMethodInsn(int opcode, String target, String method,
                                            String descriptor, boolean itf) {
                                        if (target.equals("java/lang/System") && method.equals("logW")
                                                && descriptor.equals("(Ljava/lang/String;)V")) {
                                            super.visitMethodInsn(INVOKESTATIC, "dur/android/FrameworkLog", "warn",
                                                    descriptor, false);
                                        } else {
                                            super.visitMethodInsn(opcode, target, method, descriptor, itf);
                                        }
                                    }
                                };
                            }
                            if (owner.equals(DISPLAY)) {
                                if (!name.equals("updateDisplayInfoLocked") || !desc.equals("()V"))
                                    return dest;
                                return new MethodVisitor(ASM9, dest) {
                                    @Override public void visitCode() {
                                        super.visitCode();
                                        var realDisplay = new Label();
                                        super.visitVarInsn(ALOAD, 0);
                                        super.visitFieldInsn(GETFIELD, DISPLAY, "mGlobal",
                                                "Landroid/hardware/display/DisplayManagerGlobal;");
                                        super.visitJumpInsn(IFNONNULL, realDisplay);
                                        super.visitInsn(RETURN);
                                        super.visitLabel(realDisplay);
                                        super.visitFrame(F_SAME, 0, null, 0, null);
                                    }
                                };
                            }

                            if (desc.equals("(" + VIEW + PARAMS + ")V") &&
                                    (name.equals("addView") || name.equals("updateViewLayout"))) {
                                dest.visitCode();
                                dest.visitVarInsn(ALOAD, 1);
                                dest.visitVarInsn(ALOAD, 2);
                                dest.visitMethodInsn(INVOKESTATIC, HOST, name, desc, false);
                                dest.visitInsn(RETURN);
                            } else if (desc.equals("(" + VIEW + ")V") &&
                                    (name.equals("removeView") || name.equals("removeViewImmediate"))) {
                                dest.visitCode();
                                dest.visitVarInsn(ALOAD, 1);
                                dest.visitMethodInsn(INVOKESTATIC, HOST, "removeView", desc, false);
                                dest.visitInsn(RETURN);
                            } else if (name.equals("getDefaultDisplay") || name.equals("getCurrentWindowMetrics")
                                    || name.equals("getMaximumWindowMetrics")) {
                                dest.visitCode();
                                dest.visitVarInsn(ALOAD, 0);
                                dest.visitFieldInsn(GETFIELD, MANAGER, "mContext", CONTEXT);
                                dest.visitMethodInsn(INVOKESTATIC, HOST, name.equals("getDefaultDisplay") ? "display" : "metrics",
                                        "(" + CONTEXT + desc.substring(1), false);
                                dest.visitInsn(ARETURN);
                            } else {
                                return dest;
                            }
                            dest.visitMaxs(0, 0);
                            dest.visitEnd();
                            return null;
                        }
                    }, 0);
                    Path destination = Path.of(args[1], entry);
                    Files.createDirectories(destination.getParent());
                    Files.write(destination, writer.toByteArray());
                }
            }
        }
    }
}
