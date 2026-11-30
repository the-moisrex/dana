#!/usr/bin/env python3
"""A tiny stdio LSP server used by the dana lsp.* integration test.

It answers just enough of the protocol to exercise symbols, definition,
references, hover, rename and diagnostics. Set FAKE_LSP_START_LOG to a path and
every start appends a line, so the test can prove the broker reused one server.
"""

import json
import os
import sys


def log_start():
    path = os.environ.get("FAKE_LSP_START_LOG")
    if path:
        with open(path, "a", encoding="utf-8") as handle:
            handle.write("start\n")


def read_message():
    headers = {}
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        line = line.rstrip(b"\r\n")
        if not line:
            break
        name, _, value = line.partition(b":")
        headers[name.strip().lower()] = value.strip()
    length = int(headers.get(b"content-length", b"0"))
    body = sys.stdin.buffer.read(length)
    if not body:
        return None
    return json.loads(body.decode("utf-8"))


def write_message(message):
    body = json.dumps(message).encode("utf-8")
    sys.stdout.buffer.write(b"Content-Length: %d\r\n\r\n" % len(body))
    sys.stdout.buffer.write(body)
    sys.stdout.buffer.flush()


def location(uri, line=0, character=0):
    return {
        "uri": uri,
        "range": {
            "start": {"line": line, "character": character},
            "end": {"line": line, "character": character + 4},
        },
    }


def main():
    log_start()
    opened = set()
    while True:
        message = read_message()
        if message is None:
            return 0

        method = message.get("method")
        params = message.get("params") or {}
        msg_id = message.get("id")

        def document_uri():
            return (params.get("textDocument") or {}).get("uri")

        def require_open(uri):
            if uri not in opened:
                write_message({"jsonrpc": "2.0", "id": msg_id, "result": None})
                return False
            return True

        if method == "initialize":
            write_message({
                "jsonrpc": "2.0",
                "id": msg_id,
                "result": {
                    "capabilities": {
                        "positionEncoding": "utf-16",
                        "general": {"positionEncodings": ["utf-16"]},
                        "documentSymbolProvider": True,
                        "workspaceSymbolProvider": True,
                        "definitionProvider": True,
                        "referencesProvider": True,
                        "renameProvider": True,
                        "hoverProvider": True,
                    },
                    "serverInfo": {"name": "fake-lsp"},
                },
            })
        elif method == "initialized":
            pass
        elif method == "shutdown":
            write_message({"jsonrpc": "2.0", "id": msg_id, "result": None})
        elif method == "exit":
            return 0
        elif method == "textDocument/didOpen":
            uri = params["textDocument"]["uri"]
            opened.add(uri)
            write_message({
                "jsonrpc": "2.0",
                "method": "textDocument/publishDiagnostics",
                "params": {
                    "uri": uri,
                    "diagnostics": [
                        {
                            "range": {
                                "start": {"line": 1, "character": 2},
                                "end": {"line": 1, "character": 5},
                            },
                            "severity": 2,
                            "source": "fake-lsp",
                            "message": "a fake warning",
                        }
                    ],
                },
            })
        elif method == "textDocument/didChange":
            uri = params["textDocument"]["uri"]
            write_message({
                "jsonrpc": "2.0",
                "method": "textDocument/publishDiagnostics",
                "params": {"uri": uri, "diagnostics": []},
            })
        elif method == "textDocument/didClose":
            opened.discard(params["textDocument"]["uri"])
        elif method == "textDocument/documentSymbol":
            uri = document_uri()
            if not require_open(uri):
                continue
            write_message({
                "jsonrpc": "2.0",
                "id": msg_id,
                "result": [
                    {
                        "name": "main",
                        "kind": 12,
                        "range": {
                            "start": {"line": 3, "character": 0},
                            "end": {"line": 5, "character": 1},
                        },
                        "selectionRange": {
                            "start": {"line": 3, "character": 5},
                            "end": {"line": 3, "character": 9},
                        },
                        "children": [
                            {
                                "name": "helper",
                                "kind": 12,
                                "range": {
                                    "start": {"line": 4, "character": 0},
                                    "end": {"line": 4, "character": 10},
                                },
                                "selectionRange": {
                                    "start": {"line": 4, "character": 5},
                                    "end": {"line": 4, "character": 11},
                                },
                            }
                        ],
                    }
                ],
            })
        elif method == "workspace/symbol":
            write_message({
                "jsonrpc": "2.0",
                "id": msg_id,
                "result": [
                    {
                        "name": params.get("query") or "main",
                        "kind": 12,
                        "location": location("file:///tmp/fake/main.cpp", 3, 5),
                    }
                ],
            })
        elif method == "textDocument/definition":
            uri = document_uri()
            if not require_open(uri):
                continue
            write_message({"jsonrpc": "2.0", "id": msg_id, "result": location(uri, 3, 5)})
        elif method == "textDocument/references":
            uri = document_uri()
            if not require_open(uri):
                continue
            write_message({
                "jsonrpc": "2.0",
                "id": msg_id,
                "result": [location(uri, 3, 5), location(uri, 4, 5)],
            })
        elif method == "textDocument/hover":
            if not require_open(document_uri()):
                continue
            write_message({
                "jsonrpc": "2.0",
                "id": msg_id,
                "result": {
                    "contents": {"kind": "markdown", "value": "int main()"},
                    "range": {
                        "start": {"line": 3, "character": 5},
                        "end": {"line": 3, "character": 9},
                    },
                },
            })
        elif method == "textDocument/rename":
            uri = document_uri()
            if not require_open(uri):
                continue
            write_message({
                "jsonrpc": "2.0",
                "id": msg_id,
                "result": {
                    "changes": {
                        uri: [
                            {
                                "range": {
                                    "start": {"line": 3, "character": 5},
                                    "end": {"line": 3, "character": 9},
                                },
                                "newText": params.get("newName", "renamed"),
                            }
                        ]
                    }
                },
            })
        elif method == "textDocument/diagnostic":
            if not require_open(document_uri()):
                continue
            write_message({"jsonrpc": "2.0", "id": msg_id, "result": {"items": []}})
        elif msg_id is not None:
            write_message({"jsonrpc": "2.0", "id": msg_id, "result": None})


if __name__ == "__main__":
    sys.exit(main())
