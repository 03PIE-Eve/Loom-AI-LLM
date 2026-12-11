"""Audit an installed standalone LLM's image approval and text-only follow-up."""

import base64
import contextlib
import hashlib
import json
import os
from pathlib import Path
import re
import sqlite3
import struct
import subprocess
import sys
import tempfile
import threading
import zlib
from urllib.parse import urlsplit

from local_wire_audit import AuditHandler, audit_model_calls


MODEL = "loom-fixture-vision"
SOURCE = "private-swatch-source.png"
METADATA = b"PRIVATE_SOURCE_PNG_COMMENT"
PROMPT = "What color is the left half of the image? Reply with one English color word."
FOLLOWUP = "Repeat the color you just answered, using the same one word."
IMAGE_ANSWER = "The fixture saw red and blue pixels."
TEXT_ANSWER = "The text-only follow-up arrived."
SIGNATURE = bytes.fromhex("89504e470d0a1a0a")
RED = (224, 33, 42)
BLUE = (26, 78, 223)
WIDTH, HEIGHT = 96, 64
EXPECTED_PIXELS = ([RED] * (WIDTH // 2) + [BLUE] * (WIDTH // 2)) * HEIGHT


def chunk(kind, content):
    return struct.pack(">I", len(content)) + kind + content + struct.pack(">I", zlib.crc32(kind + content))


def source_png(pixels):
    rgb = bytearray()
    for offset in range(0, len(pixels), WIDTH):
        rgb.append(0)
        for pixel in pixels[offset:offset + WIDTH]:
            rgb.extend(pixel)
    return (SIGNATURE + chunk(b"IHDR", struct.pack(">IIBBBBB", WIDTH, HEIGHT, 8, 2, 0, 0, 0)) +
            chunk(b"tEXt", b"Comment\0" + METADATA) + chunk(b"IDAT", zlib.compress(rgb)) + chunk(b"IEND", b""))


def paeth(left, above, corner):
    estimate = left + above - corner
    return min((left, above, corner), key=lambda sample: abs(estimate - sample))


def check_image(png, expected_pixels=EXPECTED_PIXELS):
    assert png.startswith(SIGNATURE) and METADATA not in png
    encoded = bytearray()
    scan = 8
    colors = None
    while scan < len(png):
        size, kind = struct.unpack_from(">I4s", png, scan)
        data = png[scan + 8:scan + 8 + size]
        assert png[scan:scan + 12 + size] == chunk(kind, data)
        scan += 12 + size
        if kind == b"IHDR":
            assert colors is None, "duplicate PNG image header"
            width, height, bits, colors, compression, filter_method, interlaced = struct.unpack(">IIBBBBB", data)
            assert (width, height, bits, compression, filter_method, interlaced) == (WIDTH, HEIGHT, 8, 0, 0, 0)
            assert colors in (2, 6), "expected RGB or RGBA pixels"
        elif kind == b"IDAT":
            encoded += data
        else:
            assert kind not in (b"tEXt", b"zTXt", b"iTXt", b"eXIf"), "source metadata entered the model request"
    assert colors is not None, "missing PNG image header"
    channels = 3 if colors == 2 else 4
    stride = WIDTH * channels
    decoded = zlib.decompress(encoded)
    assert len(decoded) == HEIGHT * (stride + 1)
    prior = bytearray(stride)
    pixels = []
    for offset in range(0, len(decoded), stride + 1):
        mode = decoded[offset]
        row = bytearray(decoded[offset + 1:offset + 1 + stride])
        assert 0 <= mode <= 4
        for i in range(stride):
            left, corner = (row[i - channels], prior[i - channels]) if i >= channels else (0, 0)
            above = prior[i]
            predictors = (0, left, above, (left + above) // 2, paeth(left, above, corner))
            row[i] = (row[i] + predictors[mode]) % 256
        pixels += [tuple(row[i:i + 3]) for i in range(0, stride, channels)]
        assert channels == 3 or row[3::4] == b"\xff" * WIDTH
        prior = row
    assert pixels == expected_pixels, "normalized image differs from the approved pixels"


class FixtureResponses(AuditHandler):
    def forward(self, event, _payload):
        reply = IMAGE_ANSWER if event == "image" else TEXT_ANSWER
        packet = {"choices": [{"index": 0, "delta": {"content": reply}, "finish_reason": "stop"}]}
        data = f"data: {json.dumps(packet)}\n\ndata: [DONE]\n\n".encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def check_history(root, image, answers):
    uri = (root / "history/history.sqlite3").as_uri() + "?mode=ro"
    with contextlib.closing(sqlite3.connect(uri, uri=True)) as db:
        rows = db.execute("""SELECT tasks.prompt, runs.status, runs.text, runs.conversation
                             FROM runs JOIN tasks ON tasks.id=runs.task ORDER BY runs.rowid""").fetchall()
        assert [row[:3] for row in rows] == [(PROMPT, "completed", answers["image"]),
                                            (FOLLOWUP, "completed", answers["text-only"])]
        assert rows[0][3] == rows[1][3]
        snapshots = db.execute("""SELECT t.prompt,s.name,s.content,s.mime_type,s.sha256
                                  FROM task_image_snapshots_v1 s JOIN tasks t ON t.id=s.task""").fetchall()
        assert snapshots == [(PROMPT, SOURCE, image, "image/png", hashlib.sha256(image).hexdigest().encode())]
        assert db.execute("SELECT COUNT(*) FROM materials").fetchone() == (0,)


def run(args, root):
    (root / SOURCE).write_bytes(source_png(EXPECTED_PIXELS))
    (root / "replacement.png").write_bytes(source_png(list(reversed(EXPECTED_PIXELS))))
    validated_images = []
    approved_calls = []
    lock = threading.Lock()
    upstream = os.environ.get("LOOM_AI_TEST_IMAGE_ENDPOINT")
    model = os.environ.get("LOOM_AI_TEST_IMAGE_MODEL", "qwen35-4b") if upstream else MODEL
    answers = {} if upstream else {"image": IMAGE_ANSWER, "text-only": TEXT_ANSWER}

    if upstream:
        configured = urlsplit(upstream)
        assert (configured.path == "/v1/chat/completions" and not configured.query and not configured.fragment), (
            "LOOM_AI_TEST_IMAGE_ENDPOINT requires a complete local /v1/chat/completions URL")

    class AuditedResponses(FixtureResponses):
        def forward(self, event, payload):
            if upstream:
                AuditHandler.forward(self, event, payload)
            else:
                super().forward(event, payload)

        def response_lines(self, event, response):
            fragments = []
            for line in super().response_lines(event, response):
                if line.strip() == b"data: [DONE]":
                    answers[event] = "".join(fragments)
                elif line.startswith(b"data:"):
                    choices = json.loads(line[5:]).get("choices") or []
                    if choices:
                        content = choices[0].get("delta", {}).get("content")
                        if isinstance(content, str):
                            fragments.append(content)
                yield line

    def admit(event):
        with lock:
            expected = "image" if not approved_calls else "text-only" if approved_calls == ["image"] else None
            if event != expected:
                return None
            approved_calls.append(event)
            return event

    def classify(packet):
        messages = packet.get("messages")
        shape = {"model": model, "stream": True, "stream_options": {"include_usage": True}, "messages": messages}
        if packet != shape:
            return None
        if "image" in answers and messages == [{"role": "user", "content": PROMPT}, {"role": "assistant", "content": answers["image"]},
                        {"role": "user", "content": FOLLOWUP}]:
            return admit("text-only")
        if not isinstance(messages, list) or len(messages) != 1 or messages[0].get("role") != "user":
            return None
        try:
            url = messages[0]["content"][1]["image_url"]["url"]
            prefix = "data:image/png;base64,"
            assert url.startswith(prefix)
            assert messages == [{"role": "user", "content": [{"type": "text", "text": PROMPT},
                                                             {"type": "image_url", "image_url": {"url": url}}]}]
            image = base64.b64decode(url[len(prefix):], validate=True)
            check_image(image)
        except (KeyError, IndexError, TypeError, ValueError, AssertionError, struct.error, zlib.error) as error:
            print(f"Invalid audited image payload: {error}", flush=True)
            return None
        event = admit("image")
        if event:
            validated_images.append(image)
        return event

    with audit_model_calls(classify, AuditedResponses, upstream=bool(upstream), endpoint_url=upstream) as (endpoint, events):
        env = dict(os.environ, LOOM_AI_IMAGE_TRIAL=str(root), LOOM_AI_VLLM_ENDPOINT=endpoint, LOOM_AI_VLLM_MODEL=model)
        try:
            subprocess.run([*args, "image-attach"], env=env, timeout=195 if upstream else 70, check=True)
        except subprocess.CalledProcessError as error:
            raise AssertionError(f"Installed image acceptance failed after audited calls {events}") from error
        assert events == ["image", "text-only"], f"Unexpected image test traffic: {events}"
    assert len(validated_images) == 1
    if upstream:
        assert all(re.search(r"\bred\b", answers[event], flags=re.IGNORECASE) for event in ("image", "text-only")), answers
    check_history(root, validated_images[0], answers)


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("Installed image attachment acceptance needs Python assertions enabled")
    with tempfile.TemporaryDirectory(prefix="loom-image-wire-") as temp:
        run(sys.argv[1:], Path(temp))
    print("One approved image, exact PNG pixels without source metadata, text-only follow-up and zero model calls for image preview or cold reopen.")
