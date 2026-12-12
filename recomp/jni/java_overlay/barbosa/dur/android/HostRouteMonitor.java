package dur.android;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.concurrent.Executors;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.TimeUnit;

/** Optional overlay for the installed host that already provides HostNetworkState. */
final class HostRouteMonitor {
    final HostNetworkState state = new HostNetworkState();
    private final ScheduledExecutorService worker = Executors.newSingleThreadScheduledExecutor(task -> {
        Thread thread = new Thread(task, "dur-route-observer");
        thread.setDaemon(true);
        return thread;
    });
    private boolean reportedFailure;
    private volatile long lastSuccess;

    HostRouteMonitor() {
        Path jar;
        try {
            jar = Path.of(HostRouteMonitor.class.getProtectionDomain().getCodeSource().getLocation().toURI());
        } catch (Exception error) {
            System.err.println("UnityRecomp: route observer cannot locate host JAR: "
                    + error.getClass().getSimpleName());
            return;
        }
        Path helper = jar.resolveSibling("unityrecomp-route-observer.exe");
        worker.scheduleWithFixedDelay(() -> refresh(helper), 0, 5, TimeUnit.SECONDS);
    }

    boolean hasStaleObservation() {
        long observed = lastSuccess;
        return observed != 0 && !fresh(observed);
    }

    boolean fresh() {
        return fresh(lastSuccess);
    }

    private static boolean fresh(long observed) {
        return observed != 0 && System.nanoTime() - observed < TimeUnit.SECONDS.toNanos(20);
    }

    private void refresh(Path helper) {
        try {
            if (!Files.isRegularFile(helper)) throw new IOException("observer executable absent");
            var data = OwnedHostProcess.read(new ProcessBuilder(helper.toString()), 4);
            var snapshot = HostNetworkState.Snapshot.parse(new String(data, StandardCharsets.UTF_8));
            state.update(snapshot);
            if (lastSuccess == 0 || reportedFailure)
                System.err.println("UnityRecomp: Windows route observation ready: interfaces="
                        + snapshot.adapters().size() + " default_routes=" + snapshot.routes().size());
            lastSuccess = System.nanoTime();
            reportedFailure = false;
        } catch (IOException | RuntimeException error) {
            if (!reportedFailure)
                System.err.println("UnityRecomp: Windows route observation unavailable: " + error.getClass().getSimpleName()
                        + (error instanceof OwnedHostProcess.ChildFailure ? ": " + error.getMessage() : ""));
            reportedFailure = true;
        } catch (InterruptedException interrupted) {
            Thread.currentThread().interrupt();
        }
    }
}
