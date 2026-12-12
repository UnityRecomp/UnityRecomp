package dur.android;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Base64;

/** Independent probe of the installed route parser and the native observer. */
public final class RouteObserverProbe {
    private static void require(boolean ok, String check) {
        if (!ok) throw new AssertionError(check);
        System.out.println("PASS " + check);
    }

    private static ProcessBuilder child(String mode, Path pidFile) {
        var java = Path.of(System.getProperty("java.home"), "bin", "java.exe");
        return new ProcessBuilder(java.toString(), "-cp", System.getProperty("java.class.path"),
                RouteObserverProbe.class.getName(), mode, pidFile.toString());
    }

    public static void main(String[] args) throws Exception {
        if (args[0].equals("--soak")) {
            long end = System.nanoTime() + java.util.concurrent.TimeUnit.SECONDS.toNanos(120);
            int snapshots = 0;
            do {
                var bytes = OwnedHostProcess.read(new ProcessBuilder(args[1]), 4);
                var snapshot = HostNetworkState.Snapshot.parse(new String(bytes, StandardCharsets.UTF_8));
                if (!snapshot.routes().stream().allMatch(route -> snapshot.adapters().containsKey(route.index())))
                    throw new AssertionError("route without an observed owner");
                snapshots++;
                Thread.sleep(250);
            } while (System.nanoTime() < end);
            require(Thread.getAllStackTraces().keySet().stream().noneMatch(t -> t.getName().equals("dur-helper-stdout")),
                    "no helper reader remained alive after " + snapshots + " local snapshots in 120 seconds");
            return;
        }
        if (args[0].equals("--hang")) {
            Files.writeString(Path.of(args[1]), Long.toString(ProcessHandle.current().pid()));
            Thread.sleep(30000);
            return;
        }
        if (args[0].equals("--fail")) System.exit(7);
        if (args[0].equals("--overflow")) {
            Files.writeString(Path.of(args[1]), Long.toString(ProcessHandle.current().pid()));
            System.out.write(new byte[131072]);
            return;
        }
        if (args[0].equals("--echo")) {
            System.out.write(System.in.readNBytes(4097));
            return;
        }
        var helper = Path.of(args[0]).toAbsolutePath();
        var data = OwnedHostProcess.read(new ProcessBuilder(helper.toString()), 4);
        var snapshot = HostNetworkState.Snapshot.parse(new String(data, StandardCharsets.UTF_8));
        require(snapshot.routes().stream().allMatch(route -> snapshot.adapters().containsKey(route.index())),
                "native snapshot parsed by the installed route parser and route owners match");
        require(!snapshot.adapters().isEmpty(), "Windows reported at least one active adapter");
        System.out.printf("Observed %d adapters and %d default routes%n",
                snapshot.adapters().size(), snapshot.routes().size());

        Path pidFile = Files.createTempFile("unityrecomp-route-probe-", ".pid");
        try {
            try {
                OwnedHostProcess.read(child("--hang", pidFile), 3);
                throw new AssertionError("expected deadline");
            } catch (OwnedHostProcess.ChildFailure expected) {
                require("timeout".equals(expected.getMessage()), "deadline expires for our hung helper");
            }
            long pid = Long.parseLong(Files.readString(pidFile));
            require(ProcessHandle.of(pid).filter(ProcessHandle::isAlive).isEmpty(),
                    "the timed-out child has exited");
            try {
                OwnedHostProcess.read(child("--fail", pidFile), 3);
                throw new AssertionError("expected child failure");
            } catch (OwnedHostProcess.ChildFailure expected) {
                require("exit 7".equals(expected.getMessage()), "nonzero child status propagates");
            }
            try {
                OwnedHostProcess.read(child("--overflow", pidFile), 3);
                throw new AssertionError("expected output limit");
            } catch (OwnedHostProcess.ChildFailure expected) {
                require("output limit".equals(expected.getMessage()), "overlong IPC frame is rejected");
            }
            long overflowPid = Long.parseLong(Files.readString(pidFile));
            require(ProcessHandle.of(overflowPid).filter(ProcessHandle::isAlive).isEmpty(),
                    "producer blocked by output limit was reaped");
            byte[] frame = {0, -1, 5, 42};
            require(java.util.Arrays.equals(frame, OwnedHostProcess.exchange(child("--echo", pidFile), frame, 3)),
                    "real stdin/stdout IPC preserves binary bytes");
        } finally {
            Files.deleteIfExists(pidFile);
        }
        if (args.length > 1) {
            String legacy = Files.readString(Path.of(args[1]));
            Path powershell = Path.of(System.getenv("SystemRoot"),
                    "System32", "WindowsPowerShell", "v1.0", "powershell.exe");
            observeLegacy(powershell, "-Command", legacy);
            String encoded = Base64.getEncoder().encodeToString(legacy.getBytes(StandardCharsets.UTF_16LE));
            observeLegacy(powershell, "-EncodedCommand", encoded);
        }
    }

    private static void observeLegacy(Path powershell, String mode, String command) throws InterruptedException {
        try {
            var data = OwnedHostProcess.read(new ProcessBuilder(
                    powershell.toString(), "-NoProfile", "-NonInteractive", mode, command), 8);
            var snapshot = HostNetworkState.Snapshot.parse(new String(data, StandardCharsets.UTF_8));
            System.out.printf("Legacy %s: %d adapters, %d default routes%n", mode,
                    snapshot.adapters().size(), snapshot.routes().size());
        } catch (OwnedHostProcess.ChildFailure failure) {
            System.out.println("Legacy " + mode + ": " + failure.getMessage());
        } catch (Exception failure) {
            System.out.println("Legacy " + mode + ": " + failure.getClass().getSimpleName());
        }
    }
}
