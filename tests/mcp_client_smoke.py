"""Optional interoperability test using the official MCP Python SDK v2.

Run by McpTest when PHOTOCRAP_MCP_SDK_PYTHON points to a Python with mcp installed.
Only edits the isolated synthetic document created by that test fixture.
"""

import asyncio
import base64
import json
import sys

from mcp import Client, StdioServerParameters


def wire(value):
    return value.model_dump(mode="json", by_alias=True)


async def main():
    server = StdioServerParameters(command=sys.argv[1], args=["--socket", sys.argv[2]])
    async with Client(server, raise_exceptions=True, read_timeout_seconds=10) as client:
        tools = wire(await client.list_tools())["tools"]
        assert len(tools) == 14

        async def call(name, arguments=None):
            result = wire(await client.call_tool(name, arguments or {}))
            if result.get("isError", False):
                print(f"MCP tool {name}: {result}", file=sys.stderr, flush=True)
            assert not result.get("isError", False), result
            data = result.get("structuredContent")
            if data is None:
                data = json.loads(next(item["text"] for item in result["content"] if item["type"] == "text"))
            return data, result

        document, _ = await call("get_document")
        assert document["width"] == 48 and document["height"] == 32
        catalog, _ = await call("get_adjustments", {"type": "blackWhite"})
        (bw,) = catalog["adjustments"]
        assert bw["type"] == "blackWhite" and "yellows" in bw["defaults"]
        bw_added, _ = await call("add_adjustment", {"type": "blackWhite"})
        assert any(layer["layerId"] == bw_added["activeLayerId"] and layer["adjustmentType"] == "blackWhite"
                   for layer in bw_added["layers"])
        await call("history", {"action": "undo"})
        added, _ = await call("add_adjustment", {"type": "exposure"})
        layer_id = added["activeLayerId"]
        adjusted, _ = await call("set_adjustment", {"layer_id": layer_id, "parameters": {"exposure": -1}})
        assert any(layer["layerId"] == layer_id and layer["parameters"]["exposure"] == -1
                   for layer in adjusted["layers"])
        _, preview = await call("get_preview", {"max_size": 64})
        image = next(item for item in preview["content"] if item["type"] == "image")
        assert image["mimeType"] == "image/png"
        assert base64.b64decode(image["data"]).startswith(b"\x89PNG\r\n\x1a\n")
        undone, _ = await call("history", {"action": "undo"})
        assert any(layer["layerId"] == layer_id and layer["parameters"]["exposure"] == 0
                   for layer in undone["layers"])
        print("Official MCP SDK: discovery, edit, PNG preview and undo passed.")


asyncio.run(main())
