"""Exercise z-lsp through its public, byte-framed stdio interface."""

import json
from pathlib import Path
import subprocess
import sys
import threading


def frame(data):
    header = f"Content-Length: {len(data)}\r\nContent-Type: application/vscode-jsonrpc; charset=utf-8\r\n\r\n"
    server.stdin.write(header.encode("ascii") + data)
    server.stdin.flush()


def send(method, params, request_id=None, escaped=False):
    rpc = {"jsonrpc": "2.0", "method": method, "params": params}
    if request_id is not None:
        rpc["id"] = request_id
    frame(json.dumps(rpc, ensure_ascii=escaped).encode("utf-8"))


def receive():
    header = server.stdout.readline()
    assert header.startswith(b"Content-Length: "), header
    assert server.stdout.readline() == b"\r\n"
    size = int(header.split(b":")[1])
    msg = json.loads(server.stdout.read(size))
    assert msg["jsonrpc"] == "2.0", msg
    return msg


def call(method, params=None, request_id=1, error=None):
    send(method, params, request_id)
    reply = receive()
    assert reply["id"] == request_id, reply
    if error is not None:
        assert reply["error"]["code"] == error, reply
        return
    assert "result" in reply, reply
    return reply["result"]


def pos(row, col):
    return {"line": row, "character": col}


def span(row, start, end):
    return {"start": pos(row, start), "end": pos(row, end)}


def diagnostics(uri, version):
    reply = receive()
    assert reply["method"] == "textDocument/publishDiagnostics", reply
    p = reply["params"]
    assert p["uri"] == uri and p["version"] == version, reply
    return p["diagnostics"]


def opened(uri, text, escaped=False):
    info = {"uri": uri, "languageId": "z", "version": 1, "text": text}
    send("textDocument/didOpen", {"textDocument": info}, escaped=escaped)
    return diagnostics(uri, 1)


def change(uri, version, *edits):
    send("textDocument/didChange", {"textDocument": {"uri": uri, "version": version},
                                    "contentChanges": edits})


def replace(uri, version, text):
    change(uri, version, {"text": text})
    return diagnostics(uri, version)


def query(uri, method, row=0, col=0, **extra):
    return call("textDocument/" + method, {"textDocument": {"uri": uri},
                                           "position": pos(row, col), **extra})


def hover(uri, row, col):
    return query(uri, "hover", row, col)["contents"]["value"]


def labels(uri, row, col):
    return {item["label"] for item in query(uri, "completion", row, col)}


def protocol():
    call("shutdown", error=-32002)
    frame(b'{"bad":"\\ud800"}')
    assert receive()["error"]["code"] == -32700
    caps = call("initialize", {"capabilities": {}, "processId": None}, 'init"😀')["capabilities"]
    assert caps["positionEncoding"] == "utf-16" and caps["textDocumentSync"]["change"] == 2
    send("initialized", {})
    call("initialize", error=-32600)
    call("textDocument/unknown", error=-32601)
    call("textDocument/hover", {}, error=-32602)
    send("$/cancelRequest", {"id": 100})
    assert query("untitled:missing", "definition") is None


def navigation():
    uri = "file:///例子/point.z"
    other = "untitled:read.z"
    point = Path("examples/point.z").read_text(encoding="utf-8")
    assert opened(uri, point) == []
    assert opened(other, Path("examples/read_chunk.z").read_text(encoding="utf-8")) == []
    outline = query(uri, "documentSymbol")
    assert [s["name"] for s in outline] == ["Point", "offset", "main"]
    assert [s["name"] for s in outline[0]["children"]] == ["x", "y"]
    assert outline[1]["selectionRange"] == span(5, 3, 9)
    assert outline[1]["range"] == {"start": pos(5, 0), "end": pos(7, 1)}
    assert "Size: 8 bytes" in hover(uri, 10, 18)
    assert "peak frames:" in hover(uri, 11, 17)
    assert hover(uri, 14, 11) == "var moved: Point"
    assert query(uri, "definition", 11, 19) == {"uri": uri, "range": span(5, 3, 9)}
    assert query(uri, "definition", 14, 16)["range"] == span(1, 4, 5)
    assert query(uri, "definition", 6, 22)["range"] == span(5, 10, 11)
    refs = query(uri, "references", 1, 4, context={"includeDeclaration": False})
    assert [r["range"]["start"]["line"] for r in refs] == [6, 6, 10, 13, 14], refs
    assert labels(uri, 13, 17) == {"x", "y"}
    assert {"fn", "using", "usize", "file", "origin", "offset"} <= labels(uri, 13, 4)
    assert "dx" not in labels(uri, 13, 4)
    sig = query(uri, "signatureHelp", 11, 31)
    assert sig["activeParameter"] == 1 and sig["signatures"][0]["parameters"][1]["label"] == "dx: i32"
    assert hover(other, 2, 10) == "using f: File"
    assert hover(other, 4, 9) == "let data: mut []u8"
    assert hover(other, 11, 8) == "for b: u8"
    assert "file.read(" in hover(other, 5, 23)
    assert query(other, "signatureHelp", 5, 29)["activeParameter"] == 1
    send("textDocument/didClose", {"textDocument": {"uri": uri}})
    assert diagnostics(uri, 1) == []
    assert query(uri, "hover", 10, 18) is None
    assert "checksum" in hover(other, 6, 13)


def editing():
    uri = "untitled:中文😀.z"
    prefix = '    print("你好😀"); print('
    col = len(prefix.encode("utf-16-le")) // 2
    source = "fn main() {\r\n" + prefix + "bad)\r\n}\r\n"
    issue, = opened(uri, source, escaped=True)
    assert issue["range"] == span(1, col, col + 3), issue
    assert "unknown variable 'bad'" in issue["message"] and issue["severity"] == 1
    # The second edit uses the document after the inserted line.
    change(uri, 2, {"range": span(1, 0, 0), "text": "    let n: u64 = 10\r\n"},
           {"range": span(2, col, col + 3), "text": "n"})
    assert diagnostics(uri, 2) == []
    change(uri, 1, {"text": ""})  # ignored stale notification
    assert query(uri, "definition", 2, col)["range"] == span(1, 8, 9)
    assert hover(uri, 2, col) == "let n: u64"
    assert labels(uri, 2, 13) == set()
    send("textDocument/didSave", {"textDocument": {"uri": uri}})
    assert diagnostics(uri, 2) == []
    # An invalid edit must not commit any earlier changes from the same batch.
    change(uri, 3, {"text": "fn main() {}"}, {"range": span(7, 0, 0), "text": "x"}, {"text": ""})
    assert hover(uri, 2, col) == "let n: u64"
    for version, (text, error) in enumerate([
        ("fn main() { 😀 }", "unexpected character"),
        ("fn main() {", "unterminated block"),
        ("fn main() { let a: u8 = 300 }", "out of range"),
        ("fn main() { main() }", "recursion"),
        ('fn main() { print("', "unterminated string"),
        ("", "missing fn main"),
    ], 3):
        issue, = replace(uri, version, text)
        assert error in issue["message"], issue
        if version == 3:
            assert issue["range"] == span(0, 12, 14)
    for version in range(9, 80):
        assert replace(uri, version, f"fn main() {{ let n = {version} }}") == []
    assert hover(uri, 0, 16) == "let n: i32"
    change(uri, 80, *[{"range": span(0, 0, 0), "text": "// 😀\n"} for _ in range(50)])
    assert diagnostics(uri, 80) == []
    assert hover(uri, 50, 16) == "let n: i32"


def scopes():
    uri = "untitled:scope"
    source = """fn main() {
    let n = 1
    {
        let n = n + 1
        print(n)
    }
    print(n)
    print("n") // n
    for i in 0..n { print(i) }
}"""
    assert opened(uri, source) == []
    outer = span(1, 8, 9)
    assert query(uri, "definition", 3, 16)["range"] == outer
    assert query(uri, "definition", 4, 14)["range"] == span(3, 12, 13)
    assert query(uri, "definition", 6, 10)["range"] == outer
    assert query(uri, "definition", 7, 11) is None
    assert query(uri, "definition", 7, 19) is None
    assert labels(uri, 7, 19) == set()
    refs = query(uri, "references", 1, 8, context={"includeDeclaration": True})
    assert [r["range"]["start"]["line"] for r in refs] == [1, 3, 6, 8], refs
    assert "i" in labels(uri, 8, 22) and "i" not in labels(uri, 9, 0)


def members():
    uri = "untitled:members"
    source = """struct P { x: i32 }
fn main() -> !void {
    using file = try file.open("input")
    var buf: [256]u8 = zero
    let n = try file.read(file, buf[..])
    print(buf[..n].len)
    let p = P { x: 42 }
    print((p).x)
}"""
    assert opened(uri, source) == []
    assert hover(uri, 4, 22).startswith("file.read(")
    assert query(uri, "definition", 4, 27)["range"] == span(2, 10, 14)
    assert labels(uri, 5, 19) == {"len"}
    assert hover(uri, 5, 20) == "len: usize"
    assert query(uri, "definition", 7, 14)["range"] == span(0, 11, 12)


def incomplete():
    uri = "untitled:partial"
    assert opened(uri, "fn main() { file.")
    assert labels(uri, 0, 17) == {"open", "read"}
    for version, (text, expected) in enumerate([
        ("fn main() { mem.", {"temp", "alloc", "bytes"}),
        ("fn main() { args.g", {"get"}),
        ("struct P { v: i32 }\nfn main() { let p = P { v: 0 }; p.", {"v"}),
        ("fn main() { var data: [4096]u8 = zero; data.", {"len"}),
        ('fn main() { let s = "file.({" ; s.', {"len"}),
    ], 2):
        assert replace(uri, version, text)
        assert labels(uri, text.count("\n"), len(text.splitlines()[-1])) == expected
    text = "fn add(a: i32, b: i32) -> i32 { return a+b }\nfn main() { add(add(1, 2), "
    assert replace(uri, 7, text)
    sig = query(uri, "signatureHelp", 1, len(text.splitlines()[-1]))
    assert sig["activeParameter"] == 1 and sig["signatures"][0]["label"].startswith("fn add(")


with subprocess.Popen([*sys.argv[1:], "--stdio"], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as server:
    timeout = threading.Timer(40, server.kill)
    timeout.start()
    try:
        for test in (protocol, navigation, editing, scopes, members, incomplete):
            test()
            print("ok lsp -", test.__name__)
        assert call("shutdown") is None
        call("shutdown", error=-32600)
        send("exit", None)
        assert server.wait(timeout=5) == 0
        assert server.stdout.read() == b""
    finally:
        timeout.cancel()
        if server.poll() is None:
            server.kill()
