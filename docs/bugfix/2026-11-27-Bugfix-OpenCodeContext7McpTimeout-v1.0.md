# OpenCode context7 MCP 服务反复启动失败「Request timed out」

**Goal:** 诊断并修复 OpenCode 全局 MCP server `context7` 在 `opencode mcp list` 中长期显示 `✗ failed: Request timed out`（2026-11-11 ~ 2026-11-27 多次）；恢复上下文文档服务（Context7）可用。

**Tech Stack:** OpenCode 2.4.2（MCP local stdio transport）、`cmd /c npx -y @upstash/context7-mcp`（npx 11.13.0 / node v24）、npm registry（`registry.npmmirror.com`）。

**依据文档:** `C:\Users\dsm\.config\opencode\opencode.jsonc`（context7 block、`mcp.timeout.startup=120000`）。

**约束:** 不暴露密钥；context7 为本地 stdio、无认证要求。

---

## 0. 现场证据

现象：OpenCode server 日志 `C:\Users\dsm\.local\share\opencode/log/opencode.log` 中 recurring：

```text
level=WARN ... message="mcp connect failed" server=context7 status.status=failed status.error="Request timed out"
```

期间多次成功（`level=INFO ... message="mcp connected" server=context7 tools=2`），失败/成功交替，多起于 2026-11-27 06:20 ~ 06:40 UTC。

npm debug 日志 `C:\Users\dsm\AppData\Local\npm-cache\_logs\2026-11-27T06_38_52_346Z-debug-0.log` 实证失败窗口内 npx 执行全部网络拉取超时：

```text
7 verbose title npm exec @upstash/context7-mcp
14 http fetch GET https://registry.npmmirror.com/@upstash%2fcontext7-mcp attempt 1 failed with ETIMEDOUT
15 http fetch GET https://registry.npmmirror.com/@upstash%2fcontext7-mcp attempt 2 failed with ETIMEDOUT
```

同一窗口内 `npm exec @executeautomation/playwright-mcp-server`、`npm exec @modelcontextprotocol/server-github` 同样 `attempt 1/2 failed with ETIMEDOUT`。三者恰为失败时状态最差的全部 npx 系 local stdio server（context7 / playwright / github）。

伴随系统性网络抖动：`Failed to fetch models.dev ... Operation timed out after '10s'`、`update check failed ... The operation timed out`。

## 1. 根因

1. context7 MCP 配置为 `type: "local"` + `command: ["cmd", "/c", "npx", "-y", "@upstash/context7-mcp"]`：每次 MCP 连接都由 npx 解析并准备包。
2. 期间 npm registry（npmmirror）访问抖动/不可达 → npx 包拉取 `ETIMEDOUT` → npx 进程失败 → MCP server 未就绪 → OpenCode 侧 MCP initialize 握手超时（`mcp.timeout.startup=120000`）→ `mcp connect failed status.status=failed status.error="Request timed out"`。
3. 网络恢复后（`npm ping` → PONG 150 ms）服务可重新连通，失败呈间歇性，与瞬时网络波动吻合，非 context7 服务端自身崩溃。

## 2. 修复

1. `npm install -g @upstash/context7-mcp@4.8.0` — npx 解析改走全局已装包（`npm ls -g @upstash/context7-mcp` → `@upstash/context7-mcp@4.8.0`；`npx -y @upstash/context7-mcp --version` → `4.8.0`），运行时不再依赖 registry 拉取。
2. 同步预装其余 npx 系 server：`npm install -g @executeautomation/playwright-mcp-server`、`npm install -g @modelcontextprotocol/server-github`（github 经 `gh-mcp.cmd` → `npx -y @modelcontextprotocol/server-github`）。
3. `opencode service restart` 后复查。

## 3. 验证

```text
○ caura              disabled
✓ clion              connected
✓ context7           connected
○ desktop-commander  disabled
○ eclipse-ide        disabled
✓ github             connected
✓ opencode_console   connected
✓ playwright         connected
```

- `opencode mcp list` 全部 server 状态恢复为 `connected`；context7 `tools=2`。
- 重启后 `opencode.log` 无新的 `mcp connect failed`（仅 benign `server-discover-probe` 未知 message ID 的 transport error 后随 connected 收敛）。

## 4. 教训与建议

1. 本地 stdio MCP server 若通过 `npx -y <pkg>` 且未全局预装/版本钉死，网络抖动会直接导致「服务启动超时」类失败，表现为 OpenCode 侧 `Request timed out`。
2. 建议：npx 命令固定版本（如 `@upstash/context7-mcp@4.8.0`）；或改用 Context7 官方远程 MCP（`https://mcp.context7.com/mcp`）消除本地 npx 依赖；`enabled` 建议显式声明。
