import json
import os
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from tempfile import TemporaryDirectory
from urllib.request import urlopen


class ScoreCard:
    def __init__(self, owner, scores):
        self.owner = owner
        self.scores = list(scores)

    def add(self, score):
        if score < 0:
            raise ValueError("score must be non-negative")
        self.scores.append(score)


class HealthHandler(BaseHTTPRequestHandler):
    def do_GET(self):
        body = json.dumps({"status": "ok"}).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, format_string, *args):
        pass


card = ScoreCard("Ada", [4, 6])
card.add(5)

try:
    card.add(-1)
except ValueError as error:
    caught_error = str(error)

labels = {"stable", "core", "stable"}
labels.add("python")

server = ThreadingHTTPServer(("127.0.0.1", 0), HealthHandler)
worker = threading.Thread(target=server.serve_forever, daemon=True)
worker.start()
try:
    with urlopen(f"http://127.0.0.1:{server.server_port}/health", timeout=5) as response:
        health = json.loads(response.read().decode("utf-8"))
finally:
    server.shutdown()
    worker.join()
    server.server_close()

with TemporaryDirectory() as directory:
    data_path = Path(directory) / "summary.json"
    payload = {
        "owner": card.owner,
        "scores": card.scores,
        "labels": sorted(labels),
        "health": health["status"],
    }
    data_path.write_text(json.dumps(payload), encoding="utf-8")
    loaded = json.loads(data_path.read_text(encoding="utf-8"))
    assert os.path.isfile(data_path)
    assert Path(data_path).exists()
    print(
        f"{loaded['owner']}:{sum(loaded['scores'])}:"
        f"{len(loaded['labels'])}:{loaded['health']}:{caught_error}"
    )
