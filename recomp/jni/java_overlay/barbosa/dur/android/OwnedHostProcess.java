package dur.android;

import java.io.IOException;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.FutureTask;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;

/** One bounded stdout exchange with a process launched by this host. */
final class OwnedHostProcess {
    private static final int MAX_OUTPUT = 65536;

    private OwnedHostProcess() {}

    static final class ChildFailure extends IOException {
        ChildFailure(String reason) { super(reason); }
    }

    static byte[] read(ProcessBuilder command, int timeoutSeconds) throws IOException, InterruptedException {
        return exchange(command, new byte[0], timeoutSeconds);
    }

    static byte[] exchange(ProcessBuilder command, byte[] request, int timeoutSeconds)
            throws IOException, InterruptedException {
        if (request.length > 4096 || timeoutSeconds <= 0)
            throw new IllegalArgumentException("Invalid helper exchange bounds");
        long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(timeoutSeconds);
        byte[] input = request.clone();
        Process child = command.redirectError(ProcessBuilder.Redirect.DISCARD).start();
        FutureTask<byte[]> response = new FutureTask<>(() -> {
            try (var stdin = child.getOutputStream()) {
                stdin.write(input);
            }
            return child.getInputStream().readNBytes(MAX_OUTPUT + 1);
        });
        Thread reader = new Thread(response, "dur-helper-stdout");
        reader.setDaemon(true);
        try {
            reader.start();
            byte[] data = response.get(deadline - System.nanoTime(), TimeUnit.NANOSECONDS);
            if (data.length > MAX_OUTPUT)
                throw new ChildFailure("output limit");
            if (!child.waitFor(deadline - System.nanoTime(), TimeUnit.NANOSECONDS))
                throw new ChildFailure("timeout");
            if (child.exitValue() != 0)
                throw new ChildFailure("exit " + child.exitValue());
            return data;
        } catch (ExecutionException error) {
            throw new IOException("stdout error", error.getCause());
        } catch (TimeoutException timeout) {
            throw new ChildFailure("timeout");
        } finally {
            response.cancel(true);
            try {
                if (child.isAlive()) {
                    child.destroyForcibly();
                    child.waitFor(1, TimeUnit.SECONDS);
                }
            } finally {
                child.getInputStream().close();
            }
        }
    }
}
