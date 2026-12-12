"""模拟器 MCP 客户端（等价语音验收用）。

模拟器启动时设置 XZS_MCP_PORT=8765，本脚本就能像"服务端下发 tools/call"一样
调用**与固件完全相同**的工具定义，验证「语音 → MCP → 业务对象 → 屏幕」链路。

用法：
    py -3 mcp_client.py --list
    py -3 mcp_client.py --call self.timer.create --args '{"seconds":5}'
    py -3 mcp_client.py --script calls.json      # [{"name":..,"arguments":{..},"delay_ms":..}]
"""

from __future__ import annotations

import argparse
import json
import socket
import sys
import time


def request(port: int, payload: dict, timeout: float = 25.0) -> dict:
    with socket.create_connection(("127.0.0.1", port), timeout=timeout) as sock:
        sock.sendall((json.dumps(payload, ensure_ascii=False) + "\n").encode("utf-8"))
        buffer = b""
        while b"\n" not in buffer:
            chunk = sock.recv(65536)
            if not chunk:
                break
            buffer += chunk
    line = buffer.split(b"\n", 1)[0].decode("utf-8", errors="replace")
    return json.loads(line) if line else {}


def call_tool(port: int, name: str, arguments: dict | None = None, request_id: int = 1) -> str:
    response = request(
        port,
        {
            "jsonrpc": "2.0",
            "id": request_id,
            "method": "tools/call",
            "params": {"name": name, "arguments": arguments or {}},
        },
    )
    result = response.get("result") or {}
    texts = [item.get("text", "") for item in result.get("content", [])]
    text = "\n".join(texts)
    if response.get("error"):
        return f"ERROR: {response['error']}"
    return f"ERROR: {text}" if result.get("isError") else text


def main() -> int:
    parser = argparse.ArgumentParser(description="xiaozhi 模拟器 MCP 客户端")
    parser.add_argument("--port", type=int, default=8765)
    parser.add_argument("--list", action="store_true", help="列出全部工具")
    parser.add_argument("--call", default="", help="要调用的工具名")
    parser.add_argument("--args", default="{}", help="JSON 参数")
    parser.add_argument("--script", default="", help="批量调用脚本（JSON 数组）")
    args = parser.parse_args()

    if args.list:
        response = request(args.port, {"jsonrpc": "2.0", "id": 1, "method": "tools/list"})
        tools = (response.get("result") or {}).get("tools", [])
        print(f"共 {len(tools)} 个工具：")
        for tool in tools:
            params = ", ".join((tool.get("inputSchema") or {}).get("properties", {}).keys())
            print(f"  {tool['name']}({params})")
        return 0

    if args.call:
        print(call_tool(args.port, args.call, json.loads(args.args)))
        return 0

    if args.script:
        with open(args.script, "r", encoding="utf-8") as handle:
            calls = json.load(handle)
        for index, item in enumerate(calls, 1):
            delay = int(item.get("delay_ms", 0))
            if delay > 0:
                time.sleep(delay / 1000.0)
            name = item.get("name", "")
            print(f"[{index}] {name} -> {call_tool(args.port, name, item.get('arguments') or {}, index)}")
        return 0

    parser.print_help()
    return 1


if __name__ == "__main__":
    sys.exit(main())
