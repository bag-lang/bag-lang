# Bag-Lang LSP protocol subset

**Status:** experimental. `bagc lsp` is a stdio JSON-RPC 2.0 server for a subset of the LSP. A server that claims to implement this contract is judged by `tools/lsp/test_protocol.py`, whichever language it is written in.

## Launch

```text
bagc lsp [--project MANIFEST|auto|none] [--target NAME] [--allow S]
```

`--project auto`, the default, searches upward from each opened file for `bag-project.json`.

## Transport contract

Each message is `Content-Length: N\r\n\r\n` followed by exactly N bytes of UTF-8 JSON. Other headers are accepted and ignored. Standard output carries only frames, and logs go to standard error.

| Violation | Result |
|---|---|
| A header line not ending in CRLF | Session ends, status 1 |
| Missing or repeated `Content-Length`, or a value that is not decimal digits | Session ends, status 1 |
| Headers over 8 KiB | Session ends, status 1 |
| A message over 16 MiB | Session ends, status 1 |
| Input ending inside a frame | Session ends, status 1 |
| A body that is not JSON, or nested past 128 levels | `-32700` with a null id; session continues |
| JSON that is not a JSON-RPC 2.0 message, or an `id` not a string, integer or null | `-32600` with a null id; session continues |

Strings are compared by value, not by spelling: `textDocument\/hover` and `textDocument\u002fhover` are the method `textDocument/hover`, and the same holds for member names and URIs. The native server rewrites escaped printable ASCII in each frame before reading it; an escaped non-ASCII character, quote or backslash in a URI is still a different spelling there, and clients percent-encode those.

Known limits, both only for messages that no conforming client sends. Bytes inside a string that are not valid UTF-8 are not reported as an error: the request is handled, `bagc lsp` answers with U+FFFD in place of such bytes in an id, and the native server repeats them unchanged, so that answer is itself not valid UTF-8. A `method` that is not a string counts as an unknown method: `-32601` for a request, ignored without an id.

A broken frame cannot be resynchronised, which is why it ends the session. A message over 16 MiB is treated the same way because this server reads a frame whole before parsing it.

## Lifecycle

| Situation | Result |
|---|---|
| A request before `initialize` | `-32002` |
| A notification before `initialize` | Ignored |
| A second `initialize` | `-32600` |
| A request after `shutdown` | `-32600` |
| `exit` | Status 0 after `shutdown`, otherwise status 1 |
| Input ends with no `exit` | Status 0 after `shutdown`, otherwise status 1 |
| An unknown request | `-32601` |
| An unknown notification, or a client's response | Ignored |
| A failure while handling a request | `-32603`; session continues (hosted: every method; native: guarded methods only, and a native trap exits with status 3 instead, see below) |
| Server resource or memory-budget limit exceeded (64 open documents, open-text store, 16 MiB heap/response limit) | `-32803`; session continues |

In hosted `bagc lsp`, `-32603` is produced by catching unexpected C++ exceptions during request dispatch (`compiler/src/lsp.cpp`), for every method.

Native `bag-lsp` has no exceptions. For `textDocument/documentSymbol`, `$/bag/semanticRecords`, `textDocument/definition` and `textDocument/hover`, a dispatch guard in `ls_handle` (`selfhost/drivers/lsp.bag`) turns a negative handler status that came without a response into `-32603`, and the session continues. **Limitation:** no handler in the qualified native image currently returns such a status, so the guard is defensive and does not fire in production. An internal failure that does occur in a native image (a bounds, overflow or budget violation) is a runtime trap. A trap ends the process with status 3 and sends no `-32603`, and the client must restart the server. `-32603` is therefore guaranteed by the native server only as the wire form for a guarded handler that reports failure. The `initializationOptions.qualForceInternalError` toggle is a non-production qualification hook. It is honoured only when `initializationOptions.qualification` is the boolean `true` in the single `initialize` request, and it drives the same guard so the `-32603` wire form can be verified without changing the binary.

## Methods

| Method | Behaviour |
|---|---|
| `initialize` | Negotiates the position encoding, advertises what follows; `initializationOptions.profile` (`"bounded"` or `"general"`) selects the analysis profile |
| `textDocument/didOpen` | Stores the text and version, publishes diagnostics |
| `textDocument/didChange` | Ignored if the document is not open or the version is not newer. Full-text sync is advertised (`change: 1`). A ranged edit from a client that sends one anyway is applied |
| `textDocument/didSave` | Re-publishes diagnostics |
| `textDocument/didClose` | Publishes an empty list for the document, then refreshes other open documents, since the closed buffer is now its file on disk |
| `textDocument/documentSymbol` | Items with their fields, variants, parameters and locals |
| `textDocument/definition` | One location, or `null` if the name did not resolve |
| `textDocument/hover` | Signature and type, or an "unresolved" note |
| `baglang/context` | Extension: the composed context of a document |

Completion, references, rename, formatting, code actions, semantic tokens, workspace symbols and cancellation are not implemented and not advertised.

## Positions

The server selects the first of `utf-8` and `utf-16` the client offers in `general.positionEncodings`, and otherwise uses `utf-16`. UTF-32 is not offered. In today's language a token can only follow non-ASCII bytes through a comment on an earlier line, because string and character literals are ASCII and comments end a line, so the choice is not yet observable in a valid program's ranges.

Compiler positions are UTF-8 byte offsets; each range is converted against the exact text analysed. `\n` ends a line, so `\r\n` documents work unchanged. An open document's URI is returned exactly as the client sent it.

## Diagnostics

Each has the compiler's code and message, `source: "bagc"`, and the version analysed. Lexical errors stop analysis. Syntax errors are reported per item, and checker results are withheld until the source parses. Checker and ownership errors are reported at most once per item.

Diagnostics are published for open documents only, so an edit that breaks a file you do not have open shows nothing until you open it.

`BAGLSP0001` means no analysis ran, for example because of a bad manifest. It sits at line 0, with the reason as its message.
