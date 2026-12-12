/* 固件适配：把共享的 mcp::Tool 注册进小智官方 McpServer。
 * 工具定义本身在各模块的 *_mcp.cc 里（与 PC 模拟器共用），
 * 这里只做参数/返回值在两套类型之间的转换，不含任何业务逻辑。
 */
#ifndef MCP_SERVER_ADAPTER_H
#define MCP_SERVER_ADAPTER_H

#include "mcp_tools.h"

class McpServer;

/* 注册全部应用工具（计时器/闹钟/天气/汉字/音乐）。仅固件编译。 */
void RegisterAppMcpTools(McpServer& server);

#endif  // MCP_SERVER_ADAPTER_H
