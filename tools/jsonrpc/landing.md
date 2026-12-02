Reference documentation for the JSON-RPC API exposed by [Kodi](https://kodi.tv), the open source media center. It covers every request/response method, every server-initiated notification, every schema type and the error taxonomy, and is generated directly from the machine-readable schema shipped inside Kodi itself.

## How the API works

The API is [JSON-RPC 2.0](https://www.jsonrpc.org/specification) served over three transports:

- **WebSocket** - default port 9090; carries request/response and server-initiated notifications.
- **Raw TCP** - port 9090; a newline-free stream of JSON objects over a plain socket, carrying the same two.
- **HTTP** - POST the request envelope to `/jsonrpc` (default port 8080). Request/response only: notifications are never delivered over HTTP, so a client on this transport can only learn that something happened by asking again. Requires the 'Allow remote control via HTTP' setting to be enabled.

**Which to use.** Prefer a socket transport for anything that outlives a single call. Kodi announces what it is doing - playback starting, a library item changing, the skin finishing its load - and a client holding a socket open is told, while a client on HTTP has to poll for the same thing and will miss anything that starts and finishes between two polls. HTTP suits one-shot calls and environments where keeping a connection open is impractical. A client on HTTP that needs to know when the interface is up reads `ready` on `GUI.GetProperties`; the web server answering proves only that the JSON-RPC service is running.

Preferring a socket does not mean turning the web server off. It also serves the artwork and file endpoints (`/image/`, `/vfs/`) that several methods hand back URLs for, so a client doing its calls over a socket still fetches those over HTTP.

There is a single endpoint: the method is selected by the `method` member of the request envelope, not by the URL. Authentication over HTTP is basic auth when a username and password are configured. A permissions model gates the methods; each method page states the permission it requires.

## Worked examples

Each example shows the exact envelopes on the wire. The curl command targets the HTTP transport; the same request envelope works over WebSocket and raw TCP verbatim.

{examples}

## Discovering the API at runtime

This site and the artifacts below describe a release. [JSONRPC.Introspect]({v}/methods/JSONRPC.Introspect.html) describes the instance you are connected to. Call it for three things.

{runtime-enums}

**What your connection may call.** Introspect reports the methods your permissions and your transport allow, not every method that exists. Calling one your permissions leave out returns [BadPermission]({v}/errors.html); one not served over the transport you used, or one that does not exist at all, returns MethodNotFound.

**Which version you are talking to.** Call `JSONRPC.Version`, then Introspect if you need the shape as well as the number. Do this before assuming any behaviour described here.

For code generation, offline tooling and comparing one release against another, use the artifacts below instead.

Introspect answers with the whole description by default, which is large. Narrow it:

```
{
  "jsonrpc": "2.0",
  "id": 1,
  "method": "JSONRPC.Introspect",
  "params": {
    "filter": {
      "type": "type",
      "id": "GUI.Window"
    },
    "getDescriptions": false
  }
}
```

`filter.type` accepts `method`, `namespace`, `type`, `notification` and `error`. `getDescriptions` and `getMetadata` strip the documentation out of the answer; a method's `deprecated` note is reported either way.

## About this documentation

This site is generated from the machine-readable schema shipped inside Kodi (`xbmc/interfaces/json-rpc/schema`) on every change, so it cannot drift from the implementation. The same schema is served live by a running Kodi instance via the [JSONRPC.Introspect]({v}/methods/JSONRPC.Introspect.html) method.

Machine-readable artifacts:

- [openrpc.json]({v}/openrpc.json) - [OpenRPC](https://open-rpc.org/) document covering all request/response methods
- [asyncapi.json]({v}/asyncapi.json) - [AsyncAPI](https://www.asyncapi.com/) document covering the notifications

## Upgrading

{upgrading-banner}

{upgrading-links}

## Reference

{reference}
