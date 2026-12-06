"""Tests for --config parsing, forwarding, and device-safe staging in tests/denoiser/."""

import contextlib
import io
import os
import sys
import tempfile
import types
import unittest
from unittest.mock import MagicMock, patch

PROJECT_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DENOISER_DIR = os.path.join(PROJECT_ROOT, "tests", "denoiser")
if DENOISER_DIR not in sys.path:
    sys.path.insert(0, DENOISER_DIR)

import denoiser_common  # noqa: E402
import denoiser_compare  # noqa: E402
import denoiser_motion_fidelity  # noqa: E402
import denoiser_motion_test  # noqa: E402
import denoiser_static_stability_test  # noqa: E402
import nrd_inputs_test  # noqa: E402
import run_denoiser_gates  # noqa: E402

RUN_PY = os.path.join(PROJECT_ROOT, "run.py")


def _flag_value(cmd, flag):
    index = cmd.index(flag)
    return cmd[index + 1]


class DenoiserCommonTest(unittest.TestCase):

    def test_defaults_to_release(self):
        self.assertEqual(denoiser_common.DEFAULT_CONFIG, "Release")
        self.assertEqual(denoiser_common.SUPPORTED_CONFIGS, ("Release", "Debug"))

    def test_run_test_case_forwards_config_to_run_py(self):
        for config in ("Release", "Debug"):
            with patch.object(denoiser_common.subprocess, "run", return_value=MagicMock(returncode=0)) as mock_run:
                with contextlib.redirect_stdout(io.StringIO()):
                    denoiser_common.run_test_case(
                        "android", "screenshot", ["--pipeline", "gpu"],
                        skip_build=True, headless=True, config=config,
                    )
            cmd = mock_run.call_args.args[0]
            self.assertEqual(cmd[:6], [
                sys.executable, RUN_PY, "--framework", "android", "--config", config,
            ])
            self.assertIn("--skip_build", cmd)
            self.assertEqual(cmd[-2:], ["--headless", "true"])

    def test_run_sweep_defaults_to_release_and_forwards_debug(self):
        for kwargs, expected_config in [({}, "Release"), ({"config": "Debug"}, "Debug")]:
            with patch.object(denoiser_common.subprocess, "run", return_value=MagicMock(returncode=0)) as mock_run:
                with contextlib.redirect_stdout(io.StringIO()):
                    denoiser_common.run_sweep(
                        "android", ["--denoiser", "nrd"], skip_build=True, headless=True, **kwargs)
            cmd = mock_run.call_args.args[0]
            self.assertEqual(cmd[:6], [
                sys.executable, RUN_PY, "--framework", "android", "--config", expected_config,
            ])
            self.assertEqual(_flag_value(cmd, "--test_case"), "denoiser_sweep")
            self.assertEqual(_flag_value(cmd, "--clear_screenshots"), "true")
            self.assertEqual(_flag_value(cmd, "--pipeline"), "gpu")
            self.assertIn("--skip_build", cmd)
            self.assertEqual(cmd[-2:], ["--headless", "true"])

    def test_work_dir_is_outside_screenshots_dir_on_every_framework(self):
        for framework in denoiser_common.render_test_support.SUPPORTED_FRAMEWORKS:
            shot_dir = os.path.abspath(denoiser_common.render_test_support.get_screenshot_dir(framework))
            work_dir = os.path.abspath(denoiser_common.get_work_dir(framework, "static_stability"))
            self.assertNotEqual(os.path.commonpath([shot_dir, work_dir]), shot_dir)


class DenoiserArgParsingTest(unittest.TestCase):

    def _parse(self, module, argv):
        parsed = module.parse_args(argv)
        return parsed[0] if isinstance(parsed, tuple) else parsed

    def test_all_scripts_default_to_release_and_accept_debug(self):
        modules = [
            run_denoiser_gates,
            nrd_inputs_test,
            denoiser_static_stability_test,
            denoiser_motion_test,
            denoiser_compare,
            denoiser_motion_fidelity,
        ]
        for module in modules:
            with self.subTest(module=module.__name__):
                self.assertEqual(self._parse(module, []).config, "Release")
                self.assertEqual(
                    self._parse(module, ["--framework", "android", "--config", "Release"]).config, "Release")
                self.assertEqual(
                    self._parse(module, ["--framework", "android", "--config", "Debug"]).config, "Debug")
                with self.assertRaises(SystemExit):
                    with contextlib.redirect_stderr(io.StringIO()):
                        self._parse(module, ["--config", "RelWithDebInfo"])


class RunDenoiserGatesTest(unittest.TestCase):

    def test_forwards_config_to_probe_and_sub_gates(self):
        for config in ("Release", "Debug"):
            recorded = []

            def fake_run(cmd, capture=False):
                recorded.append((cmd, capture))
                if capture:
                    return 0, "I/sparkle ( 1234): effective pipeline: Gpu\n"
                return 0, ""

            with tempfile.TemporaryDirectory() as tmpdir:
                fake_shot = os.path.join(tmpdir, "screenshots", "screenshot.png")
                os.makedirs(os.path.dirname(fake_shot), exist_ok=True)
                with open(fake_shot, "wb") as shot_file:
                    shot_file.write(b"png")

                with patch.object(run_denoiser_gates, "run", side_effect=fake_run), \
                        patch.object(run_denoiser_gates.render_test_support, "get_screenshot_dir",
                                     return_value=os.path.dirname(fake_shot)), \
                        patch.object(run_denoiser_gates.render_test_support, "find_screenshot",
                                     return_value=fake_shot), \
                        contextlib.redirect_stdout(io.StringIO()):
                    run_denoiser_gates.main([
                        "--framework", "android", "--config", config, "--denoiser", "nrd", "--skip_build",
                    ])

                gt_copy = os.path.join(tmpdir, "denoiser", "static_stability", "gt.png")
                self.assertTrue(os.path.isfile(gt_copy))

            probe_cmd, probe_captured = recorded[0]
            self.assertTrue(probe_captured)
            self.assertEqual(probe_cmd[:6], [
                sys.executable, RUN_PY, "--framework", "android", "--config", config,
            ])
            self.assertIn("--skip_build", probe_cmd)
            self.assertEqual(_flag_value(probe_cmd, "--test_case"), "screenshot")

            gate_cmds = [cmd for cmd, _ in recorded[1:]]
            self.assertEqual(len(gate_cmds), 5)
            for cmd in gate_cmds:
                self.assertEqual(_flag_value(cmd, "--framework"), "android")
                if not cmd[1].endswith("denoiser_preconv_quality.py"):
                    self.assertEqual(_flag_value(cmd, "--config"), config)


class NrdInputsForwardingTest(unittest.TestCase):

    def test_forwards_config_and_stages_outside_screenshots(self):
        for config in ("Release", "Debug"):
            launched = []

            def fake_subprocess(cmd, cwd=None):
                launched.append(cmd)
                return MagicMock(returncode=0)

            with tempfile.TemporaryDirectory() as tmpdir:
                shot_dir = os.path.join(tmpdir, "screenshots")
                os.makedirs(shot_dir, exist_ok=True)
                shot_path = os.path.join(shot_dir, "screenshot.png")
                with open(shot_path, "wb") as shot_file:
                    shot_file.write(b"png")

                fake_stats = {"mean": 0.5, "std": 0.2, "near_black": 0.99, "bright": 0.2, "chroma_dev": 0.0}
                with patch.object(denoiser_common.subprocess, "run", side_effect=fake_subprocess), \
                        patch.object(nrd_inputs_test.render_test_support, "get_screenshot_dir",
                                     return_value=shot_dir), \
                        patch.object(nrd_inputs_test.render_test_support, "find_screenshot",
                                     return_value=shot_path), \
                        patch.object(nrd_inputs_test, "stats_of", return_value=fake_stats), \
                        contextlib.redirect_stdout(io.StringIO()):
                    with self.assertRaises(SystemExit) as exited:
                        nrd_inputs_test.main([
                            "--framework", "android", "--config", config,
                            "--headless", "--skip_build", "--views", "ViewZ,MotionVector",
                        ])

                self.assertEqual(exited.exception.code, 0)
                out_dir = os.path.join(tmpdir, "denoiser", "nrd_inputs")
                self.assertTrue(os.path.isfile(os.path.join(out_dir, "ViewZ.png")))
                self.assertTrue(os.path.isfile(os.path.join(out_dir, "MotionVector.png")))

            self.assertEqual(len(launched), 2)
            for cmd in launched:
                self.assertEqual(cmd[:6], [
                    sys.executable, RUN_PY, "--framework", "android", "--config", config,
                ])
                self.assertIn("--skip_build", cmd)
                self.assertEqual(cmd[-2:], ["--headless", "true"])


class StaticStabilityForwardingTest(unittest.TestCase):

    def test_run_static_forwards_config_to_run_py(self):
        args, passthrough = denoiser_static_stability_test.parse_args([
            "--framework", "android", "--config", "Debug", "--settle", "150", "--headless", "--width", "640",
        ])
        with patch.object(denoiser_common.subprocess, "run", return_value=MagicMock(returncode=0)) as mock_run:
            with contextlib.redirect_stdout(io.StringIO()):
                denoiser_static_stability_test.run_static(
                    args, ["--denoiser", "nrd"], skip_build=True, passthrough=passthrough)

        cmd = mock_run.call_args.args[0]
        self.assertEqual(cmd[:6], [
            sys.executable, RUN_PY, "--framework", "android", "--config", "Debug",
        ])
        self.assertEqual(_flag_value(cmd, "--sweep_settle_frames"), "150")
        self.assertEqual(_flag_value(cmd, "--width"), "640")
        self.assertIn("--skip_build", cmd)
        self.assertEqual(cmd[-2:], ["--headless", "true"])


class MotionTestForwardingTest(unittest.TestCase):

    def test_forwards_config_to_run_sweep(self):
        class _StopAfterSweep(Exception):
            pass

        captured = []

        def fake_sweep(*args, **kwargs):
            captured.append((args, kwargs))
            raise _StopAfterSweep()

        with patch.object(denoiser_motion_test, "run_sweep", side_effect=fake_sweep):
            with self.assertRaises(_StopAfterSweep):
                denoiser_motion_test.main([
                    "--framework", "android", "--config", "Debug",
                    "--headless", "--skip_build", "--axis", "pitch",
                ])

        self.assertEqual(len(captured), 1)
        pos, kw = captured[0]
        self.assertEqual(pos[0], "android")
        self.assertEqual(kw, {"skip_build": True, "headless": True, "config": "Debug"})


class CompareForwardingTest(unittest.TestCase):

    def test_forwards_config_to_reference_and_all_sweeps(self):
        test_case_calls = []
        sweep_calls = []

        class _FakeArray:
            def astype(self, _dtype):
                return self

            def __getitem__(self, _idx):
                return self

        fake_numpy = types.SimpleNamespace(float32="float32")

        with tempfile.TemporaryDirectory() as tmpdir:
            shot_dir = os.path.join(tmpdir, "screenshots")
            os.makedirs(shot_dir, exist_ok=True)
            for name in ("screenshot.png", "denoiser_sweep_8.png"):
                with open(os.path.join(shot_dir, name), "wb") as img_file:
                    img_file.write(b"png")

            with patch.dict(sys.modules, {"numpy": fake_numpy}), \
                    patch.object(denoiser_compare.render_test_support, "install_dependencies"), \
                    patch.object(denoiser_compare.render_test_support, "get_screenshot_dir",
                                 return_value=shot_dir), \
                    patch.object(denoiser_compare.render_test_support, "find_screenshot",
                                 return_value=os.path.join(shot_dir, "screenshot.png")), \
                    patch.object(denoiser_compare, "run_test_case",
                                 side_effect=lambda *a, **kw: test_case_calls.append((a, kw))), \
                    patch.object(denoiser_compare, "run_sweep",
                                 side_effect=lambda *a, **kw: sweep_calls.append((a, kw))), \
                    patch.object(denoiser_compare, "load_image", return_value=_FakeArray()), \
                    patch.object(denoiser_compare, "load_sweep_frames", return_value=_FakeArray()), \
                    patch.object(denoiser_compare, "spatial_noise", return_value=0.01), \
                    patch.object(denoiser_compare, "flicker", return_value=0.001), \
                    patch.object(denoiser_compare, "mean_flip", return_value=0.02), \
                    contextlib.redirect_stdout(io.StringIO()):
                denoiser_compare.main([
                    "--framework", "android", "--config", "Debug",
                    "--denoisers", "nrd", "--skip_build", "--headless", "--perf_frames", "10",
                ])

            work_dir = os.path.join(tmpdir, "denoiser", "denoiser_compare")
            self.assertTrue(os.path.isfile(os.path.join(work_dir, "reference.png")))
            self.assertTrue(os.path.isfile(os.path.join(work_dir, "static_nrd.png")))

        self.assertEqual(len(test_case_calls), 1)
        self.assertEqual(test_case_calls[0][1]["config"], "Debug")
        # 2 arms (raw, nrd) x 4 sweeps each (static, yaw, pitch, perf)
        self.assertEqual(len(sweep_calls), 8)
        for _, kw in sweep_calls:
            self.assertEqual(kw["config"], "Debug")


class MotionFidelityForwardingTest(unittest.TestCase):

    def test_forwards_config_to_converged_and_realization_sweeps(self):
        sweep_calls = []

        class _StopAfterCollect(Exception):
            pass

        with tempfile.TemporaryDirectory() as tmpdir:
            shot_dir = os.path.join(tmpdir, "screenshots")
            os.makedirs(shot_dir, exist_ok=True)
            for name in ("denoiser_sweep_converged.png", "denoiser_sweep_15.png"):
                with open(os.path.join(shot_dir, name), "wb") as img_file:
                    img_file.write(b"png")

            fake_pil = types.SimpleNamespace(Image=types.SimpleNamespace())
            with patch.dict(sys.modules, {"numpy": types.SimpleNamespace(), "PIL": fake_pil}), \
                    patch.object(denoiser_motion_fidelity.render_test_support, "get_screenshot_dir",
                                 return_value=shot_dir), \
                    patch.object(denoiser_motion_fidelity, "run_sweep",
                                 side_effect=lambda *a, **kw: sweep_calls.append((a, kw))), \
                    patch.object(denoiser_motion_fidelity, "load_image", side_effect=_StopAfterCollect):
                with self.assertRaises(_StopAfterCollect):
                    denoiser_motion_fidelity.main([
                        "--framework", "android", "--config", "Debug",
                        "--realizations", "2", "--skip_build", "--headless",
                    ])

            work_dir = os.path.join(tmpdir, "denoiser", "motion_fidelity")
            self.assertTrue(os.path.isfile(os.path.join(work_dir, "gt.png")))
            self.assertTrue(os.path.isfile(os.path.join(work_dir, "nrd_motion_0.png")))
            self.assertTrue(os.path.isfile(os.path.join(work_dir, "raw_motion_1.png")))

        # 1 converged GT run + 2 arms x 2 realizations = 5 runs
        self.assertEqual(len(sweep_calls), 5)
        for _, kw in sweep_calls:
            self.assertEqual(kw["config"], "Debug")
        self.assertEqual(sweep_calls[0][1]["skip_build"], True)
        self.assertEqual(sweep_calls[0][1]["headless"], True)


if __name__ == "__main__":
    unittest.main()
