# Copilot 的 Codex 规划助手 V1

在当前仓库的 Copilot 会话中，每次触发 `userPromptTransformed` 时，
脚本先通过标准输入把本轮 `prompt` 发给 Codex。Codex 按 `plan.schema.json`
返回操作步骤，由 Copilot 根据完整上下文判断条件和生成最终答复。脚本把建议追加到
Copilot 已展开的 `transformedPrompt` 末尾，保留原有上下文和附件引用。
Copilot 负责执行，工具权限和审批流程保持不变。V1 没有跨轮记忆和自动审查。

## 启用与验证

在运行 Copilot 的主机上使用 Python 3.8+ 和已登录的 Codex CLI。
脚本优先查找 PATH 中的 `codex`，Linux 下也会查找 VS Code 和 VS Code
Remote 的 OpenAI 扩展自带的可执行文件。已测试 Codex CLI 0.177.4。

在仓库根目录运行以下命令。开关保存在 Git 忽略的
`workspace/codex-planner/` 下，新的工作副本默认关闭。

```bash
python3 tools/ai/codex_planner.py --enable
python3 tools/ai/codex_planner.py --status
python3 tools/ai/codex_planner.py --disable
```

三个命令分别用于开启、查看和关闭，按需运行。关闭后脚本直接返回空对象。

1. 在 VS Code 中打开受信任的仓库，选择 **Copilot** 会话目标并新建对话。
2. 发送「如果本条消息末尾附有规划建议，只回复包裹建议的 XML 标签名，否则回复 NONE。不要使用工具。」
3. 运行 `python3 tools/ai/codex_planner.py --status` 确认最近一次时间已更新且结果为
   `injected`。这表示脚本已返回带建议的内容。模型预期回复 `CodexGuidance`，
   单凭回复 `NONE` 无法判定 Hook 是否触发。
4. 如果时间没有更新，输入 `/hooks` 检查 `.github/hooks/codex.json`
   是否加载，并检查 VS Code 用户设置 `chat.useHooks`、工作区信任和组织策略。
   参见 [VS Code Hooks](https://code.visualstudio.com/docs/agent-customization/hooks)
   和 [Copilot Hooks 事件说明](https://docs.github.com/en/copilot/reference/hooks-reference)。

## 设置模型和推理强度

### 在 VS Code 中选择

1. 打开 **终端 → 运行任务…**，或按 `Ctrl+Shift+P` 查找 `Tasks: Run Task`。
2. 选择 **Codex 规划 · 设置模型和推理强度**，依次点选模型和推理强度。
   只调整一项时，另一项选“保留当前”。两个选项都选默认值可恢复默认配置。
3. 第二次选择完成后自动保存，任务终端会显示 `Configured`。选择过程中按
   `Esc` 可取消。保存不会自动开启已关闭的助手。

通过 **Codex 规划 · 查看状态或开关** 可启用、关闭、查看最近一次运行或列出本机模型。
下拉选项来自 `.vscode/tasks.json`，不会自动跟随模型缓存更新，也不会按模型联动。
如果所选组合与本机缓存冲突，任务会提示可用档位并保留原配置。

### 在终端设置

从仓库根目录运行。图形入口和命令行共用本地 `workspace/codex-planner/config.json`，
下一轮自动读取。它只影响这个工作副本的规划助手，不影响 Codex 编辑器或 Copilot 执行模型。

```bash
# 查看本机 Codex 缓存中的模型和各自支持的推理档位
python3 tools/ai/codex_planner.py --list-models

# 一起设置
python3 tools/ai/codex_planner.py --model gpt-6.2-astra --effort medium

# 只调整推理强度，保留模型选择
python3 tools/ai/codex_planner.py --effort high

# 查看当前设置和最近一次运行结果
python3 tools/ai/codex_planner.py --status

# 两项都交给 Codex CLI 决定
python3 tools/ai/codex_planner.py --model default --effort default
```

也可以直接编辑 JSON。缺少的字段按 `default` 处理。

```json
{
  "model": "gpt-6.2-astra",
  "model_reasoning_effort": "medium"
}
```

`Configured` 显示下一轮使用的设置。`Last run` 显示最近一次运行结果，
成功后包含 CLI 启动时报告的 `model` 和 `effort`，无法识别的值显示为 `unknown`。
缓存可能过期，实际可用性取决于账户及 CLI。详细说明见
[Codex 配置参考](https://developers.openai.com/codex/config-reference/#model_reasoning_effort)。
较高推理强度可能增加延迟，超时限制仍为 100 秒。

## 数据与失败处理

- 每轮额外消耗一次 Codex 调用。脚本不主动转发 Copilot 展开的附件或历史记录。
  Codex 在仓库根目录启动，可只读检查项目文件。不要在提问中包含密钥。
- 使用 `codex exec --sandbox read-only --ephemeral --ignore-user-config`，
  禁用 Codex 的应用、插件和 Hook。脚本只记录最近一次时间、状态、模型名、推理强度和耗时，
  Copilot 自身的会话历史仍可能包含规划建议。
- 如果 Codex 超过 100 秒、退出异常或返回的步骤格式无效，脚本返回
  `{}`，Copilot 继续处理原请求。Hook 外层超时为 120 秒。
  `invalid-response` 表示缺少有效的步骤列表或建议超过长度限制。
- `invalid-config` 表示本地配置无法读取或格式不正确，脚本跳过本轮规划。
  可同时指定 `--model default --effort default` 恢复默认值。
- `codex-not-found` 表示未找到 CLI，`codex-exit-N` 表示 CLI 返回错误码 N。
  可以用 `--status` 显示的可执行文件运行 `login status` 检查登录状态。

运行离线测试，不会调用真实模型。

```bash
python3 -m unittest discover -s tools/ai -v
```
