import com.sun.net.httpserver.HttpsConfigurator;
import com.sun.net.httpserver.HttpsServer;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.Proxy;
import java.net.URI;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.KeyStore;
import javax.net.ssl.HttpsURLConnection;
import javax.net.ssl.KeyManagerFactory;
import javax.net.ssl.SSLContext;
import javax.net.ssl.SSLHandshakeException;
import javax.net.ssl.TrustManagerFactory;

/** Run with a temporary PKCS#12 key store containing a certificate for DNS:localhost. */
public final class LoopbackTlsProbe {
    private static HttpsURLConnection connect(String host, int port, SSLContext trust) throws Exception {
        var connection = (HttpsURLConnection) URI.create("https://" + host + ":" + port + "/probe")
                .toURL().openConnection(Proxy.NO_PROXY);
        connection.setConnectTimeout(3000);
        connection.setReadTimeout(3000);
        if (trust != null) {
            connection.setSSLSocketFactory(trust.getSocketFactory());
        }
        return connection;
    }

    private static void rejected(String host, int port, SSLContext trust, String test) throws Exception {
        var connection = connect(host, port, trust);
        try {
            throw new AssertionError(test + " unexpectedly returned HTTP " + connection.getResponseCode());
        } catch (SSLHandshakeException expected) {
            System.out.println("PASS " + test + " rejected during TLS handshake");
        } finally {
            connection.disconnect();
        }
    }

    public static void main(String[] args) throws Exception {
        char[] password = "loopback-test".toCharArray();
        var keys = KeyStore.getInstance("PKCS12");
        try (var input = Files.newInputStream(Path.of(args[0]))) {
            keys.load(input, password);
        }
        var keyManagers = KeyManagerFactory.getInstance(KeyManagerFactory.getDefaultAlgorithm());
        keyManagers.init(keys, password);
        var serverContext = SSLContext.getInstance("TLS");
        serverContext.init(keyManagers.getKeyManagers(), null, null);

        var trustStore = KeyStore.getInstance("PKCS12");
        trustStore.load(null, null);
        trustStore.setCertificateEntry("fixture", keys.getCertificate("fixture"));
        var trustManagers = TrustManagerFactory.getInstance(TrustManagerFactory.getDefaultAlgorithm());
        trustManagers.init(trustStore);
        var trustedClient = SSLContext.getInstance("TLS");
        trustedClient.init(null, trustManagers.getTrustManagers(), null);

        var address = new InetSocketAddress(InetAddress.getByName("127.0.0.1"), 0);
        var server = HttpsServer.create(address, 0);
        server.setHttpsConfigurator(new HttpsConfigurator(serverContext));
        server.createContext("/probe", exchange -> {
            try (exchange) {
                exchange.sendResponseHeaders(503, -1);
                System.out.println("Fixture negotiated "
                        + ((com.sun.net.httpserver.HttpsExchange) exchange).getSSLSession().getProtocol());
            }
        });
        server.start();
        try {
            int port = server.getAddress().getPort();
            var connection = connect("localhost", port, trustedClient);
            try {
                int status = connection.getResponseCode();
                if (status != 503) throw new AssertionError("expected 503, got " + status);
                System.out.println("PASS received HTTP 503 over HTTPS with trusted certificate and valid hostname");
            } finally {
                connection.disconnect();
            }
            rejected("localhost", port, null, "untrusted certificate");
            rejected("127.0.0.1", port, trustedClient, "certificate hostname mismatch");
        } finally {
            server.stop(0);
        }
    }
}
