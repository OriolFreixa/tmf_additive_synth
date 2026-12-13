"""Check that Apple's JUCE entry point compiles the shared implementation."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


MODULE = Path(__file__).resolve().parents[1]


class AppleModuleEntrypointTests(unittest.TestCase):
    @unittest.skipUnless(shutil.which("clang++"), "Requires clang++ for Objective-C++")
    def test_apple_entrypoint_links_definitions_from_cpp(self) -> None:
        # Substitute a tiny implementation to test entry-point selection without
        # requiring JUCE, an SDK, or the plugin's other dependencies.
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            entrypoint = root / "tmf_additive_synth.mm"
            shutil.copyfile(MODULE / entrypoint.name, entrypoint)
            (root / "tmf_additive_synth.h").write_text("#pragma once\n")
            (root / "tmf_additive_synth.cpp").write_text("int main() { return 0; }\n")
            result = subprocess.run(
                [shutil.which("clang++"), str(entrypoint), "-o", str(root / "probe")],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
