# Control PhotoCrap with MCP

[Français](../MCP.md)

PhotoCrap includes a local MCP server so Codex, Claude or another compatible
client can inspect and edit documents in the running application. The
`photocrap-mcp` server ships with PhotoCrap and needs no Python or Node.js runtime.

## Connect

1. Install PhotoCrap in its permanent location and open the application.
2. Open **Settings → Assistants (MCP)** and enable **Allow local control via MCP**.
3. Click **Copy for Codex**, then run the copied command in a terminal.
   Use PowerShell on Windows.
4. For Claude, click **Copy for Claude** and add the `photocrap` entry to
   your `mcpServers` configuration.
5. Reload MCP servers in your assistant. Keep PhotoCrap open and close its
   dialogs before requesting edits.

The copied configuration uses this installation’s path. Copy it again if you
move the application. On Linux, an AppImage configuration uses its permanent
path and the `--mcp` argument.

Example for macOS:

```sh
codex mcp add photocrap -- '/Applications/PhotoCrap.app/Contents/MacOS/photocrap-mcp'
```

**Copy for Claude** produces a configuration such as:

```json
{
  "mcpServers": {
    "photocrap": {
      "command": "/Applications/PhotoCrap.app/Contents/MacOS/photocrap-mcp",
      "args": []
    }
  }
}
```

## Tools

| Tool | Purpose |
| --- | --- |
| `list_documents` | Open documents and their stable ids |
| `get_document` | Dimensions, every layer, parameters, history and operation state |
| `get_preview` | PNG composite preview, up to 1024 px |
| `get_adjustments` | Names, defaults and parameter schemas for all adjustments or the requested `type` |
| `create_document`, `open_document`, `activate_document` | Create, open and choose documents |
| `add_adjustment`, `set_adjustment` | Add editable adjustment layers and change parameters |
| `set_layer` | Layer visibility, opacity, name or locking |
| `history` | Undo or redo one step |
| `retouch_portrait` | Create automatic portrait retouch layers and masks |
| `save_project`, `export_image` | Save an editable `.pcr` or export an image |

For black and white conversion, call `add_adjustment` with
`{"type":"blackWhite"}`. This layer lets you adjust the brightness of reds,
yellows, greens, cyans, blues and magentas independently. To brighten reds
and yellows, call `set_adjustment` with the returned `activeLayerId` as
`layer_id` and `{"reds":49,"yellows":88}` as `parameters`. The other ranges
keep their settings. For a tinted version, set `tintEnabled` to true and
provide a `tintColor` in `#RRGGBB` format.

File paths are absolute. Layers use stable `layerId` values rather than changing
indices. Layers inside collapsed groups remain accessible without expanding
those groups in the UI.

After asynchronous loading, retouching or saving, the assistant must poll
`get_document` until `busy: false` and inspect `lastError`, then request a preview.
Each adjustment edit is one undo step. Saving and exporting require an explicit
path; replacing an existing file requires `overwrite: true`.

Control is disabled by default and belongs to one running PhotoCrap instance
per user session. The **MCP active** indicator shows the latest command in its
tooltip. Disable the option to stop the server.

## Development

Clients launch `photocrap-mcp` over **stdio**. It exposes MCP tools and forwards
calls to PhotoCrap through an IPC channel restricted to the current user. It
opens no network port. Tool discovery works with PhotoCrap closed; document
operations then explain how to open the application and enable MCP.

Protocol negotiation supports compatible revisions through `2025-11-25`.
Messages, previews, arguments and adjustment parameters are bounded and validated.
Edits respect locked layers and are refused while an incompatible dialog or
operation is active.

```sh
cmake --build build --target photocrap_mcp_tests PhotoCrap
ctest --test-dir build -R '^(mcp|mcp_ui)$' --output-on-failure
```

For the optional interoperability test with the official Python SDK v2, install
`mcp` in a test environment and set `PHOTOCRAP_MCP_SDK_PYTHON` to that environment’s
Python executable before running `ctest`. This is a test-only dependency.

[MCP specification](https://modelcontextprotocol.io/specification/2025-11-25/basic/lifecycle)
· [Official Python SDK](https://github.com/modelcontextprotocol/python-sdk)
