"""A TCP relay on 127.0.0.1 that can be cut and restored: the stand's stand-in for a network path.

Relay(listen_port, target_port) listens on 127.0.0.1:listen_port and forwards every connection, both ways,
to 127.0.0.1:target_port. stop() closes the listening socket and every open connection and waits for the
accept thread; start() on the same port works again after that. bytes_forwarded counts the bytes passed on
in both directions since the relay was made (it is not reset by stop/start). Used by ci/stand_paths.py.
"""

import socket
import threading

HOST = "127.0.0.1"


class Relay:
    def __init__(self, listen_port: int, target_port: int) -> None:
        self.listen_port, self.target_port = listen_port, target_port
        self.server = None
        self.thread = None
        self.sockets: list = []
        self.lock = threading.Lock()
        self.count_lock = threading.Lock()
        self._bytes_forwarded = 0

    @property
    def bytes_forwarded(self) -> int:
        with self.count_lock:
            return self._bytes_forwarded

    def start(self) -> None:
        server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        server.bind((HOST, self.listen_port))
        server.listen()
        # macOS does not wake a blocked accept() when the socket is closed; a timeout lets the loop see stop().
        server.settimeout(0.2)
        self.server = server
        self.thread = threading.Thread(target=self._accept_loop, args=(server,), daemon=True)
        self.thread.start()

    def stop(self) -> None:
        server, self.server = self.server, None
        if server is None:
            return
        server.close()
        self.thread.join(timeout=5)
        with self.lock:
            sockets, self.sockets = self.sockets, []
        for sock in sockets:
            try:
                sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            sock.close()

    def _accept_loop(self, server: socket.socket) -> None:
        while True:
            try:
                client, _ = server.accept()
            except TimeoutError:
                continue
            except OSError:
                return
            client.settimeout(None)
            try:
                upstream = socket.create_connection((HOST, self.target_port))
            except OSError:
                client.close()
                continue
            with self.lock:
                self.sockets += [client, upstream]
            for source, target in ((client, upstream), (upstream, client)):
                threading.Thread(target=self._pipe, args=(source, target), daemon=True).start()

    def _pipe(self, source: socket.socket, target: socket.socket) -> None:
        try:
            while True:
                data = source.recv(65536)
                if not data:
                    break
                # counted before the bytes leave: whoever sees them at the far end finds the count already up
                with self.count_lock:
                    self._bytes_forwarded += len(data)
                target.sendall(data)
        except OSError:
            pass
        try:
            target.shutdown(socket.SHUT_WR)
        except OSError:
            pass
