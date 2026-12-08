"""Verify the JSON subprocess contract and its separation from patch application."""

import json
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path


AIPA = Path(sys.argv[1]).resolve()


def invoke(root, *args, payload=None, code=0):
    completed = subprocess.run(
        [str(AIPA), *args], cwd=root, input=payload if payload is not None else "", text=True,
        encoding="utf-8", capture_output=True, timeout=15, check=False,
    )
    assert completed.returncode == code, (args, completed.stdout, completed.stderr)
    return completed.stdout


def executor(root, *args, body=None, payload=None, code=0):
    if body is not None:
        payload = json.dumps(body, ensure_ascii=False)
    reply = json.loads(invoke(root, "executor", *args, payload=payload, code=code))
    assert reply["schema_version"] == 1
    assert reply["ok"] == (code == 0), reply
    return reply


def load_artifact(root, path):
    assert not Path(path).is_absolute(), path
    return json.loads((root / path).read_text(encoding="utf-8"))


def test_contract(workspace):
    project = workspace / "项目 source"
    project.mkdir()
    source = project / "sample.txt"
    source.write_text("one\n第二行\nthree\n", encoding="utf-8")
    outside = workspace / "outside.txt"
    outside.write_text("outside\n", encoding="utf-8")
    (project / "link.txt").symlink_to(outside)

    described = executor(workspace, "describe")
    assert described["request_protocol"] == "AIPA/1"
    assert described["operations"] == ["context", "search", "read", "preview"]
    assert described["version"] == invoke(workspace, "--version").strip()
    assert executor(workspace, "context", code=1)["error"]["code"] == "PROJECT_NOT_FOUND"
    assert executor(workspace, "apply", code=2)["error"]["code"] == "INVALID_ARGUMENT"
    invoke(project, "init", "--no-exchange")

    context = executor(workspace, "context", "--root", str(project))
    assert load_artifact(project, context["manifest"])["project_id"] == context["project_id"]
    assert context["project_id"] in (project / context["instructions"]).read_text(encoding="utf-8")
    assert not (project / ".aipa" / "chat-exchange").exists()

    search = executor(project, "search", body={"query": "第二行"})
    assert search["project_id"] == context["project_id"]
    assert search["matches"] == [{"path": "sample.txt", "line": 2, "text": "第二行", "excerpt_truncated": False}]
    assert not search["truncated"]
    assert executor(project, "search", body={"query": ""}, code=1)["error"]["code"] == "INVALID_ARGUMENT"
    assert executor(project, "search", body={"query": "x", "extra": True}, code=1)["error"]["code"] == "INVALID_ARGUMENT"
    (project / "many.txt").write_text("find me\n" * 101, encoding="utf-8")
    limited = executor(project, "search", body={"query": "find me"})
    assert len(limited["matches"]) == 100 and limited["truncated"]

    read = {
        "protocol": "AIPA/1", "kind": "read", "request_id": "adapter-read",
        "project_id": context["project_id"],
        "files": [{"path": "sample.txt", "ranges": [{"start_line": 2, "end_line": 2}]}],
    }
    # Simultaneous delivery can publish only one immutable bundle.
    with ThreadPoolExecutor(max_workers=2) as pool:
        replies = list(pool.map(lambda _: executor(project, "read", body=read), range(2)))
    assert {reply["status"] for reply in replies} == {"SUCCESS", "ALREADY_EXECUTED"}, replies
    assert len({reply["directory"] for reply in replies}) == 1
    read_manifest = load_artifact(project, replies[0]["manifest"])
    assert read_manifest["status"] == "SUCCESS"
    assert read_manifest["files"][0]["path"] == "sample.txt"
    assert "第二行" in (project / replies[0]["directory"] / "response-001.md").read_text(encoding="utf-8")

    duplicate = executor(project, "read", body={**read, "budget": {"max_output_bytes": 10000}}, code=1)
    assert duplicate["error"]["code"] == "DUPLICATE_REQUEST_ID"
    bad_id = executor(project, "read", body={**read, "request_id": "."}, code=1)
    assert bad_id["error"]["code"] == "INVALID_REQUEST_ID"
    wrong_project = executor(
        project, "read", body={**read, "request_id": "wrong-project", "project_id": "wrong"}, code=1,
    )
    assert wrong_project["error"]["code"] == "PROJECT_ID_MISMATCH"
    link = executor(
        project, "read", body={
            **read, "request_id": "link", "files": [{**read["files"][0], "path": "link.txt"}],
        },
    )
    assert link["status"] == "FAILED"
    assert "outside\n" not in (project / link["directory"] / "summary.md").read_text(encoding="utf-8")
    oversized = executor(project, "read", payload=" " * (1024 * 1024), code=1)
    assert oversized["error"]["code"] == "REQUEST_TOO_LARGE"
    assert executor(project, "read", payload="{}", code=1)["error"]["code"] == "INVALID_PROTOCOL"

    patch = {
        "protocol": "AIPA/1", "kind": "patch", "patch_id": "adapter-patch",
        "project_id": context["project_id"], "summary": 'Create "new.txt"',
        "operations": [{"op": "create_file", "path": "new.txt", "expected_absent": True,
                        "content": "ready\n"}],
    }
    preview = executor(project, "preview", body=patch)
    assert preview["status"] == "PREVIEWED"
    assert "+ready" in (project / preview["diff"]).read_text(encoding="utf-8")
    assert load_artifact(project, preview["manifest"])["summary"] == patch["summary"]
    assert not (project / "new.txt").exists()
    assert executor(project, "preview", body=patch)["request"] == preview["request"]
    changed = executor(project, "preview", body={**patch, "summary": "Different"}, code=1)
    assert changed["error"]["code"] == "DUPLICATE_REQUEST_ID"
    assert executor(project, "preview", "--yes", body=patch, code=2)["error"]["code"] == "INVALID_ARGUMENT"
    invoke(project, "patch", "apply", preview["request"], code=1)
    assert not (project / "new.txt").exists()
    invoke(project, "patch", "apply", preview["request"], "--yes")
    assert (project / "new.txt").read_text(encoding="utf-8") == "ready\n"


with tempfile.TemporaryDirectory(prefix="aipa-executor-") as temporary:
    test_contract(Path(temporary))
