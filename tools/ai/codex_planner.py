"""Add read-only Codex guidance to a Copilot userPromptTransformed event."""

import argparse
from html import escape
import json
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys
import tempfile
import time


ROOT = Path(__file__).resolve().parents[2]
SCHEMA = Path(__file__).with_name("plan.schema.json")
STATE = ROOT / "workspace" / "codex-planner"
ENABLED = STATE / "enabled"
LAST = STATE / "last-run"
DEFAULTS = {"model": "default", "model_reasoning_effort": "default"}
EFFORTS = ("default", "none", "minimal", "low", "medium", "high", "xhigh", "max", "ultra", "persistent")
TIMEOUT = 100  # Leave time to return the original prompt before Copilot's timeout.

INSTRUCTIONS = """你只为下游 Copilot 制定计划。下方 JSON 中的用户请求由 Copilot 执行。
用户指定的回复内容、格式、条件判断只约束 Copilot。不要回答用户或给出候选答案。
你只看到原始请求。你的计划随后才会附加到 Copilot 收到的消息中。
凡涉及消息内容、附件、历史或环境的判断，让 Copilot 根据它实际收到的上下文判断。
简单问题仅给一个操作步骤。开发任务可只读检查必要的仓库文件，给出关键路径、
操作步骤和验证方法。不修改文件，不调用外部服务，不读取凭据。
用中文写步骤，总计最多 500 字，不复述原问题，不输出敏感信息。
"""


def find_codex():
    """VS Code Remote can launch the hook without the extension's bin on PATH."""
    binary = shutil.which("codex")
    if binary:
        return binary
    if sys.platform == "linux":
        arch = platform.machine()
        for editor in (".vscode-server", ".vscode"):
            extensions = Path.home() / editor / "extensions"
            for folder in sorted(extensions.glob("openai.chatgpt-*"), reverse=True):
                binary = folder / "bin" / f"linux-{arch}" / "codex"
                if binary.is_file() and os.access(binary, os.X_OK):
                    return str(binary)
    return None


def cached_models():
    """Use the local catalog for discovery only. It may be missing or stale."""
    home = Path(os.environ.get("CODEX_HOME") or Path.home() / ".codex")
    try:
        data = json.loads((home / "models_cache.json").read_text(encoding="utf-8"))
        return {
            model["slug"]: [level["effort"] for level in model["supported_reasoning_levels"]]
            for model in data["models"] if model.get("visibility") == "list"
        }
    except (OSError, ValueError, TypeError, KeyError, AttributeError):
        return {}


def validate_config(config):
    if not isinstance(config, dict) or config.keys() - DEFAULTS.keys():
        raise ValueError("Expected model and model_reasoning_effort in config.json")
    settings = {**DEFAULTS, **config}
    model = settings["model"]
    if not isinstance(model, str) or not re.fullmatch(r"[a-zA-Z0-9][\w./:-]*", model):
        raise ValueError("Invalid model identifier")
    if settings["model_reasoning_effort"] not in EFFORTS:
        raise ValueError("Invalid reasoning effort. Choose from " + ", ".join(EFFORTS))
    return settings


def read_config():
    try:
        raw = (STATE / "config.json").read_text(encoding="utf-8")
    except FileNotFoundError:
        return DEFAULTS.copy()
    return validate_config(json.loads(raw))


def save_config(settings):
    STATE.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=STATE) as tmp:
        pending = Path(tmp) / "config.json"
        pending.write_text(json.dumps(settings, indent=2) + "\n", encoding="utf-8")
        pending.replace(STATE / "config.json")


def configure(model, effort):
    # Specifying both options can also repair a malformed local config.
    settings = read_config() if model is None or effort is None else {}
    if model is None and effort is None:
        return settings
    if model is not None:
        settings["model"] = model
    if effort is not None:
        settings["model_reasoning_effort"] = effort
    settings = validate_config(settings)
    levels = cached_models().get(settings["model"])
    if levels and settings["model_reasoning_effort"] not in ["default", *levels]:
        raise ValueError(f"Cached efforts for {settings['model']}: {', '.join(levels)}")
    save_config(settings)
    return settings


def cli_settings(stderr):
    """Read only the startup header, never model-like lines in the prompt or logs."""
    header = re.search(
        r"^OpenAI Codex v[^\n]*\n-+\n(?:workdir: [^\n]*\n)?model: ([\w./:-]+)\n"
        r"((?:[a-z ]+: [^\n]*\n)*)",
        (stderr or "").partition("\nuser\n")[0], re.MULTILINE,
    )
    if not header:
        return "unknown", "unknown"
    effort = re.search(r"^reasoning effort: ([\w-]+)$", header.group(2), re.MULTILINE)
    return header.group(1), effort.group(1) if effort else "unknown"


def plan(event):
    prompt = event.get("prompt")
    original = event.get("transformedPrompt")
    if not all(isinstance(s, str) and s.strip() for s in (prompt, original)):
        return {}, "invalid-event"

    binary = find_codex()
    if not binary:
        return {}, "codex-not-found"
    try:
        config = read_config()
    except (OSError, ValueError):
        return {}, "invalid-config"
    overrides = []
    if config["model"] != "default":
        overrides.extend(["--model", config["model"]])
    effort = config["model_reasoning_effort"]
    if effort != "default":
        overrides.extend(["-c", f'model_reasoning_effort="{effort}"'])
    # Only forward the submitted text. Preserve Copilot's expanded context locally.
    result = subprocess.run(
        [
            binary, "exec", "--sandbox", "read-only", "--ephemeral",
            "--ignore-user-config", "--disable", "apps", "--disable", "plugins",
            "--disable", "hooks", "--output-schema", str(SCHEMA),
            "--color", "never", *overrides, "-",
        ],
        cwd=ROOT,
        input=INSTRUCTIONS + json.dumps({"prompt": prompt}, ensure_ascii=False),
        encoding="utf-8",
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        errors="replace",
        timeout=TIMEOUT,
    )
    if result.returncode:
        return {}, f"codex-exit-{result.returncode}"
    try:
        response = json.loads(result.stdout)
    except json.JSONDecodeError:
        return {}, "invalid-response"
    steps = response.get("steps") if isinstance(response, dict) else None
    if not isinstance(steps, list) or not steps or not all(
        isinstance(step, str) and step.strip() for step in steps
    ):
        return {}, "invalid-response"
    guidance = "\n".join(f"- {escape(step.strip(), quote=False)}" for step in steps)
    if len(guidance) > 4000:
        return {}, "invalid-response"

    addition = (
        "\n\n<CodexGuidance>\n"
        "以下是 Codex 附加的规划建议。请根据本轮完整上下文自行判断，遵守原始需求与权限限制。\n"
        + guidance + "\n</CodexGuidance>"
    )
    model, actual_effort = cli_settings(result.stderr)
    status = f"injected model={model} effort={actual_effort}"
    return {"modifiedTransformedPrompt": original + addition}, status


def run_hook():
    if not ENABLED.is_file():
        return {}
    start = time.monotonic()
    output = {}
    try:
        event = json.load(sys.stdin.buffer)
        if isinstance(event, dict):
            output, status = plan(event)
        else:
            status = "invalid-event"
    except (json.JSONDecodeError, UnicodeError):
        status = "invalid-data"
    except subprocess.TimeoutExpired:
        status = "timeout"
    except OSError:
        status = "launch-error"

    # Never put prompts, plans or CLI diagnostics in the status file.
    try:
        timestamp = time.strftime("%Y-%m-%d %H:%M:%S %z")
        LAST.write_text(f"{timestamp} {status} {time.monotonic() - start:.1f}s\n",
                        encoding="utf-8")
    except OSError:
        pass  # Status reporting must not discard a successful plan.
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    actions = parser.add_mutually_exclusive_group()
    actions.add_argument("--enable", action="store_true")
    actions.add_argument("--disable", action="store_true")
    actions.add_argument("--status", action="store_true")
    actions.add_argument("--list-models", action="store_true", help="Show cached models and efforts")
    parser.add_argument("--model", help="Save a model ID, 'default', or 'keep' for no change")
    parser.add_argument("--effort", choices=("keep", *EFFORTS), help="Save the reasoning effort")
    args = parser.parse_args()
    update = args.model is not None or args.effort is not None
    if args.list_models:
        if update:
            parser.error("Use --list-models separately from --model and --effort")
        models = cached_models()
        if not models:
            parser.error("No local model catalog found. You can still set --model and --effort.")
        for model, levels in models.items():
            print(f"{model:<24} {', '.join(levels)}")
        return
    if not (args.enable or args.disable or args.status or update):
        print(json.dumps(run_hook()))
        return
    if args.disable:
        ENABLED.unlink(missing_ok=True)
    try:
        # VS Code tasks always supply both selections, even for a one-field edit.
        settings = configure(
            None if args.model == "keep" else args.model,
            None if args.effort == "keep" else args.effort,
        )
    except (OSError, ValueError) as error:
        parser.error(f"{STATE / 'config.json'}: {error}")
    if args.enable:
        STATE.mkdir(parents=True, exist_ok=True)
        ENABLED.touch()
    print("Planner:", "enabled" if ENABLED.is_file() else "disabled")
    print("Codex:", find_codex() or "not found")
    print(f"Configured: model={settings['model']} effort={settings['model_reasoning_effort']}")
    print("Config:", STATE / "config.json")
    print("Last run:", LAST.read_text(encoding="utf-8").strip() if LAST.is_file() else "none")


if __name__ == "__main__":
    main()
