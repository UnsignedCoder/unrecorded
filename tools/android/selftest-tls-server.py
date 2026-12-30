"""A one-purpose HTTPS server for tools/android/host-selftest.ps1 (ROADMAP 14.1.3).

Serves "ok" on 127.0.0.1 only (the emulator reaches it as 10.0.2.2) with a certificate signed by
the throwaway test CA the runner made. Nothing else listens, and it stops when the runner kills it.

    python -I selftest-tls-server.py <port> <server.pem> <server.key>
"""
import http.server
import ssl
import sys


class Ok(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = b"ok"
        self.send_response(200)
        self.send_header("Content-Type", "text/plain")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, fmt, *args):
        sys.stderr.write("selftest-tls: " + (fmt % args) + "\n")


def main():
    port, cert, key = int(sys.argv[1]), sys.argv[2], sys.argv[3]
    server = http.server.HTTPServer(("127.0.0.1", port), Ok)
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    context.load_cert_chain(cert, key)
    server.socket = context.wrap_socket(server.socket, server_side=True)
    server.serve_forever()


if __name__ == "__main__":
    main()
