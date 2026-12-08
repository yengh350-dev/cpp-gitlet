import hashlib
import pathlib
import subprocess
import sys
import tempfile
import unittest

BIN = pathlib.Path(sys.argv.pop(1)).resolve()


class GitletTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.cwd = pathlib.Path(folder.name)
        self.run_cli("init")

    def run_cli(self, *args, failure=False):
        result = subprocess.run([BIN, *args], cwd=self.cwd, capture_output=True, text=True)
        self.assertEqual(result.returncode, int(failure), result.stderr)
        return result.stdout + result.stderr

    def write(self, name, content):
        (self.cwd / name).write_bytes(content.encode() if isinstance(content, str) else content)

    def snapshot(self, name, content, message):
        self.write(name, content)
        self.run_cli("add", name)
        self.run_cli("commit", message)
        return self.run_cli("find", message).strip()

    def test_staging_captures_binary_bytes_and_sha1(self):
        payload = b"abc\0\xff"
        self.write("with spaces.bin", payload)
        self.run_cli("add", "with spaces.bin")
        self.write("with spaces.bin", b"later")
        self.assertIn("with spaces.bin (modified)", self.run_cli("status"))
        self.run_cli("commit", "binary capture")
        blob = self.cwd / ".gitlet/blobs" / hashlib.sha1(payload).hexdigest()
        self.assertEqual(blob.read_bytes(), payload)
        self.run_cli("checkout", "--", "with spaces.bin")
        self.assertEqual((self.cwd / "with spaces.bin").read_bytes(), payload)
        self.assertIn("initial commit", self.run_cli("log"))

    def test_matching_head_unstages_and_remove_is_persistent(self):
        self.snapshot("note", "v1", "base")
        self.write("note", "v2")
        self.run_cli("add", "note")
        self.write("note", "v1")
        self.run_cli("add", "note")
        self.assertIn("No changes", self.run_cli("commit", "unchanged", failure=True))
        self.run_cli("rm", "note")
        self.assertIn("=== Removed Files ===\nnote", self.run_cli("status"))
        self.run_cli("commit", "delete")
        self.assertFalse((self.cwd / "note").exists())

    def test_switch_refuses_to_overwrite_untracked_and_dirty(self):
        self.snapshot("note", "v1", "base")
        self.run_cli("branch", "topic")
        self.run_cli("checkout", "topic")
        self.snapshot("note", "v2", "topic-mod")
        self.snapshot("new", "topic version", "topic-add")
        self.run_cli("checkout", "master")
        self.write("new", "keep me")
        self.assertIn("Untracked", self.run_cli("checkout", "topic", failure=True))
        self.assertIn("*master", self.run_cli("status"))
        self.assertEqual((self.cwd / "new").read_text(), "keep me")
        (self.cwd / "new").unlink()
        self.write("note", "uncommitted")
        self.assertIn("local changes", self.run_cli("checkout", "topic", failure=True))

    def test_three_way_conflict_creates_two_parent_commit(self):
        base = self.snapshot("note", "base\n", "base")
        self.run_cli("branch", "topic")
        self.snapshot("note", "left\n", "left")
        self.run_cli("checkout", "topic")
        self.snapshot("note", "right\n", "right")
        self.run_cli("checkout", "master")
        self.assertIn("merge conflict", self.run_cli("merge", "topic"))
        self.assertEqual((self.cwd / "note").read_text(), "<<<<<<< HEAD\nleft\n=======\nright\n>>>>>>>\n")
        self.assertIn("Merge:", self.run_cli("log"))
        self.assertIn("right", self.run_cli("global-log"))
        self.run_cli("reset", base[:10])
        self.assertEqual((self.cwd / "note").read_text(), "base\n")

    def test_clean_merge_and_fast_forward(self):
        self.snapshot("note", "base", "base")
        self.run_cli("branch", "topic")
        self.run_cli("checkout", "topic")
        self.snapshot("topic", "t", "topic")
        self.run_cli("checkout", "master")
        self.assertIn("fast-forwarded", self.run_cli("merge", "topic"))
        self.assertIn("*master", self.run_cli("status"))
        self.run_cli("branch", "parallel")
        self.snapshot("mine", "m", "mine")
        self.run_cli("checkout", "parallel")
        self.snapshot("other", "o", "other")
        self.run_cli("checkout", "master")
        self.run_cli("merge", "parallel")
        self.assertTrue(all((self.cwd / n).exists() for n in ("mine", "other", "topic")))
        self.assertIn("ancestor", self.run_cli("merge", "parallel"))

    def test_bad_input_and_tampered_object(self):
        self.run_cli("init", failure=True)
        self.run_cli("add", "../outside", failure=True)
        (self.cwd / "link").symlink_to("anything")
        self.run_cli("add", "link", failure=True)
        commit = next((self.cwd / ".gitlet/commits").iterdir())
        commit.write_text("tampered")
        self.assertIn("Corrupt object", self.run_cli("log", failure=True))


if __name__ == "__main__":
    unittest.main(verbosity=2)
