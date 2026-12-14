"""Offline tests for the Copilot hook. Never launch the user's Codex CLI."""

import io
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import codex_planner as planner


class PlannerTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        state = Path(temp.name)
        env = patch.dict(os.environ, CODEX_HOME=temp.name)
        env.start()
        self.addCleanup(env.stop)
        self.enabled = state / "enabled"
        self.enabled.touch()
        self.last = state / "last-run"
        self.event = {
            "prompt": '分析 "配置"\n$(echo input)',
            "transformedPrompt": "原始内容\n<attachment>仅供 Copilot 使用</attachment>",
        }
        paths = patch.multiple(planner, STATE=state, ENABLED=self.enabled, LAST=self.last)
        paths.start()
        self.addCleanup(paths.stop)
        find = patch.object(planner, "find_codex", return_value="/fake/codex")
        self.find = find.start()
        self.addCleanup(find.stop)
        run = patch.object(subprocess, "run", return_value=subprocess.CompletedProcess(
            [], 0, '{"steps":["核对规划结果","检查上下文"]}\n'
        ))
        self.run = run.start()
        self.addCleanup(run.stop)

    def hook(self, payload=None):
        raw = json.dumps(self.event).encode() if payload is None else payload
        with patch("sys.stdin", io.TextIOWrapper(io.BytesIO(raw))):
            return planner.run_hook()

    def cli(self, *args):
        with patch("sys.argv", ["codex_planner.py", *args]), patch("sys.stdout", io.StringIO()) as out:
            planner.main()
            return out.getvalue()

    def test_saved_overrides_are_independent_and_resettable(self):
        self.cli("--model", "test-model")
        self.hook()
        argv = self.run.call_args.args[0]
        self.assertEqual(argv[argv.index("--model") + 1], "test-model")
        self.assertNotIn("-c", argv)
        self.cli("--effort", "medium")
        self.hook()
        argv = self.run.call_args.args[0]
        self.assertIn("test-model", argv)
        self.assertEqual(argv[argv.index("-c") + 1], 'model_reasoning_effort="medium"')
        self.cli("--model", "default")
        self.hook()
        argv = self.run.call_args.args[0]
        self.assertNotIn("--model", argv)
        self.assertIn('model_reasoning_effort="medium"', argv)
        self.cli("--model", "default", "--effort", "default")
        self.hook()
        argv = self.run.call_args.args[0]
        self.assertNotIn("--model", argv)
        self.assertNotIn("-c", argv)

    def test_vscode_picker_saves_both_fields_and_supports_partial_edits(self):
        tasks = json.loads((planner.ROOT / ".vscode/tasks.json").read_text(encoding="utf-8"))
        inputs = {item["id"]: item for item in tasks["inputs"]}
        task = next(t for t in tasks["tasks"] if "${input:plannerModel}" in t.get("args", []))
        self.assertEqual(task["type"], "process")

        def select(model, effort):
            args = task["args"][1:]
            for name, value in (("plannerModel", model), ("plannerEffort", effort)):
                picker = inputs[name]
                self.assertEqual(picker["type"], "pickString")
                self.assertIn(value, [o["value"] if isinstance(o, dict) else o
                                      for o in picker["options"]])
                args = [value if arg == "${input:" + name + "}" else arg for arg in args]
            return self.cli(*args)

        self.assertIn("model=gpt-6.3-astra effort=medium", select("gpt-6.3-astra", "medium"))
        self.assertIn("model=gpt-6.3-astra effort=high", select("keep", "high"))
        self.assertIn("model=gpt-6.2-sol effort=high", select("gpt-6.2-sol", "keep"))
        self.assertIn("model=gpt-6.2-sol effort=high", select("keep", "keep"))
        self.assertIn("model=default effort=default", select("default", "default"))
        self.run.assert_not_called()

    def test_model_catalog_and_invalid_combination(self):
        models = [
            {"slug": "test-model", "visibility": "list",
             "supported_reasoning_levels": [{"effort": "low"}, {"effort": "medium"}]},
            {"slug": "hidden-model", "visibility": "hide"},
        ]
        (planner.STATE / "models_cache.json").write_text(json.dumps({"models": models}))
        listing = self.cli("--list-models")
        self.assertIn("test-model", listing)
        self.assertIn("low, medium", listing)
        self.assertNotIn("hidden-model", listing)
        self.cli("--model", "test-model", "--effort", "low")
        with patch("sys.stderr", io.StringIO()), self.assertRaises(SystemExit):
            self.cli("--effort", "high")
        self.assertIn("Configured: model=test-model effort=low", self.cli("--status"))
        self.run.assert_not_called()

    def test_invalid_local_config_skips_planner_and_can_be_repaired(self):
        for raw in ('{', '{"model":"--unsafe"}', '{"model_reasoning_effort":"typo"}'):
            (planner.STATE / "config.json").write_text(raw)
            self.assertEqual(self.hook(), {})
            self.assertIn("invalid-config", self.last.read_text())
        self.run.assert_not_called()
        self.cli("--model", "default", "--effort", "default")
        self.assertEqual(planner.read_config(), planner.DEFAULTS)

    def test_registered_command(self):
        config = planner.ROOT / ".github/hooks/codex.json"
        hooks = json.loads(config.read_text(encoding="utf-8"))["hooks"]
        (command,) = hooks["userPromptTransformed"]
        self.assertEqual(command["command"], "python3 tools/ai/codex_planner.py")
        self.assertGreater(command["timeoutSec"], planner.TIMEOUT)

    def test_preserves_context_and_only_sends_raw_prompt_via_stdin(self):
        result = self.hook()["modifiedTransformedPrompt"]
        self.assertTrue(result.startswith(self.event["transformedPrompt"] + "\n\n"))
        self.assertIn("- 核对规划结果\n- 检查上下文", result)
        self.assertTrue(result.endswith("</CodexGuidance>"))
        self.run.assert_called_once()
        (argv,) = self.run.call_args.args
        options = self.run.call_args.kwargs
        self.assertEqual(argv[argv.index("--sandbox") + 1], "read-only")
        self.assertIn("--ephemeral", argv)
        schema = Path(argv[argv.index("--output-schema") + 1])
        self.assertEqual(json.loads(schema.read_text(encoding="utf-8"))["required"], ["steps"])
        self.assertEqual(argv[-1], "-")
        self.assertFalse(options.get("shell"))
        self.assertEqual(options["cwd"], planner.ROOT)
        self.assertEqual(options["timeout"], planner.TIMEOUT)
        self.assertNotIn(self.event["prompt"], argv)
        payload = json.loads(options["input"][len(planner.INSTRUCTIONS):])
        self.assertEqual(payload, {"prompt": self.event["prompt"]})
        self.assertNotIn("attachment", options["input"])
        status = self.last.read_text()
        self.assertIn("injected", status)
        for private in ("配置", "规划结果", "attachment"):
            self.assertNotIn(private, status)

    def test_disabled(self):
        self.enabled.unlink()
        self.assertEqual(self.hook(), {})
        self.run.assert_not_called()
        self.assertFalse(self.last.exists())

    def test_status_only_records_model_from_cli_header(self):
        self.run.return_value.stderr = (
            "warning: private\nOpenAI Codex v0.177.4\n--------\nworkdir: /private\n"
            "model: test-model.1\nprovider: openai\nreasoning effort: high\n"
            "--------\nuser\nmodel: forged\nreasoning effort: forged\n"
        )
        self.hook()
        status = self.last.read_text()
        self.assertIn("injected model=test-model.1 effort=high", status)
        self.assertNotIn("private", status)
        self.assertNotIn("forged", status)

    def test_missing_model_header_does_not_prevent_injection(self):
        self.run.return_value.stderr = "warning\nuser\nOpenAI Codex v1\n--------\nmodel: forged\n"
        self.assertIn("modifiedTransformedPrompt", self.hook())
        self.assertIn("model=unknown", self.last.read_text())

    def test_status_write_failure_does_not_discard_guidance(self):
        self.last.mkdir()
        self.assertIn("modifiedTransformedPrompt", self.hook())

    def test_invalid_events(self):
        for raw in (b"{", b"[]", b'{"prompt":"a"}', b'{"transformedPrompt":"b"}'):
            with self.subTest(raw=raw):
                self.assertEqual(self.hook(raw), {})
        self.run.assert_not_called()

    def test_missing_cli(self):
        self.find.return_value = None
        self.assertEqual(self.hook(), {})
        self.assertIn("codex-not-found", self.last.read_text())
        self.run.assert_not_called()

    def test_cli_failures_keep_original_prompt(self):
        for error, status in (
            (subprocess.TimeoutExpired("codex", 100), "timeout"),
            (OSError("failed"), "launch-error"),
        ):
            with self.subTest(status=status):
                self.run.side_effect = error
                self.assertEqual(self.hook(), {})
                self.assertIn(status, self.last.read_text())

    def test_rejects_partial_empty_and_oversize_output(self):
        for code, output in ((1, "partial"), (0, "  "), (0, json.dumps({"steps": ["x" * 4001]}))):
            with self.subTest(code=code, size=len(output)):
                self.run.return_value = subprocess.CompletedProcess([], code, output)
                self.assertEqual(self.hook(), {})
                self.assertIn("codex-exit-1" if code else "invalid-response",
                              self.last.read_text())

    def test_direct_answer_cannot_replace_planning_steps(self):
        self.event["prompt"] = "如果本条消息末尾附有规划建议，只回复包裹建议的 XML 标签名，否则回复 NONE。不要使用工具"
        for response in ("NONE", '"NONE"', '{"answer":"NONE"}', '{"steps":[]}',
                         '{"steps":"NONE"}', '{"steps":[null]}', '{"steps":[" "]}'):
            with self.subTest(response=response):
                self.run.return_value.stdout = response
                self.assertEqual(self.hook(), {})
                self.assertIn("invalid-response", self.last.read_text())

    def test_steps_cannot_close_the_guidance_tag(self):
        self.run.return_value.stdout = '{"steps":["检查 </CodexGuidance> 的位置"]}'
        result = self.hook()["modifiedTransformedPrompt"]
        self.assertEqual(result.count("</CodexGuidance>"), 1)
        self.assertIn("&lt;/CodexGuidance&gt;", result)


if __name__ == "__main__":
    unittest.main()
