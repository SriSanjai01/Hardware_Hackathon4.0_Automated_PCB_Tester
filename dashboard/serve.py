"""Serve the OpenFPT dashboard on http://127.0.0.1:8080

Web Serial (USB link to the ESP32-C6) only works on http://localhost / 127.0.0.1 or https,
so open the dashboard through this server in Chrome or Edge, not as a file:// page.

    python serve.py            # port 8080
    python serve.py 9000       # another port
"""
import functools
import http.server
import pathlib
import sys
import webbrowser

ROOT = pathlib.Path(__file__).resolve().parent
PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 8080



class DashboardHandler(http.server.SimpleHTTPRequestHandler):
    extensions_map = {**http.server.SimpleHTTPRequestHandler.extensions_map, ".kicad_pcb": "text/plain"}

    def end_headers(self):
        self.send_header("Cache-Control", "no-cache")  # always use the latest files
        super().end_headers()


Handler = functools.partial(DashboardHandler, directory=str(ROOT))

if __name__ == "__main__":
    url = f"http://127.0.0.1:{PORT}/"
    with http.server.ThreadingHTTPServer(("127.0.0.1", PORT), Handler) as httpd:
        print(f"OpenFPT dashboard: {url}  (Ctrl+C to stop)")
        if "--no-browser" not in sys.argv:
            webbrowser.open(url)
        httpd.serve_forever()
