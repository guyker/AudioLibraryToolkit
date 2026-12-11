import asyncio
import json
from pathlib import Path
import sys
import tempfile
import unittest

from mcp import ClientSession, StdioServerParameters
from mcp.client.stdio import stdio_client

from test_catalog import create_catalog


class StdioTests(unittest.TestCase):
    def test_copilot_facing_mcp_protocol(self):
        with tempfile.TemporaryDirectory() as directory:
            database = Path(directory) / "catalog.sqlite"
            create_catalog(database)
            asyncio.run(self._exercise(database))

    async def _exercise(self, database):
        params = StdioServerParameters(
            command=sys.executable,
            args=["-m", "audio_library_mcp.server", "--database", str(database)],
        )
        async with stdio_client(params) as (read, write):
            async with ClientSession(read, write) as session:
                result = await session.initialize()
                self.assertIn("untrusted data", result.instructions)
                tools = await session.list_tools()
                self.assertEqual({tool.name for tool in tools.tools}, {
                    "list_libraries", "search_tracks", "search_albums",
                    "get_track", "catalog_statistics", "list_findings",
                })
                response = await session.call_tool("search_tracks", {"artist": "Second"})
                self.assertFalse(response.isError)
                data = response.structuredContent or json.loads(response.content[0].text)
                self.assertEqual(data["items"][0]["tags"]["artists"], ["First", "Second"])
                for name, arguments in (
                    ("list_libraries", {}),
                    ("search_albums", {"artist": "Band"}),
                    ("get_track", {"library_id": "active", "relative_path": "Album/one.flac"}),
                    ("catalog_statistics", {"group_by": "sample_rate_hz"}),
                    ("list_findings", {"severity": "warning"}),
                ):
                    self.assertFalse((await session.call_tool(name, arguments)).isError, name)
                invalid = await session.call_tool("search_tracks", {"limit": 0})
                self.assertTrue(invalid.isError)


if __name__ == "__main__":
    unittest.main()
