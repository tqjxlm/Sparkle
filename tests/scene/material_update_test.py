"""Material update evaluator.

The material_update and material_emission_update test cases screenshot the scene, change the
material of its largest primitive at runtime, and screenshot it again once the renderer picked
the change up. material_update turns the base color red; material_emission_update turns the
surface black and lets it emit green. The image's mean dominance of that color over the other two
channels must grow: a pipeline that keeps the old parameters, or a path tracer that keeps its
accumulation, leaves it where it was.
"""

import argparse
import os
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
PROJECT_ROOT = os.path.dirname(os.path.dirname(SCRIPT_DIR))

sys.path.insert(0, os.path.join(PROJECT_ROOT, "tests", "rendering"))
import render_test_support  # noqa: E402

BEFORE_NAME = "material_update_before.png"
AFTER_NAME = "material_update_after.png"

CHANNELS = {"red": 0, "green": 1}

# far below the gain of a primitive in view turning that color, far above the noise of a few path traced samples
MIN_DOMINANCE_GAIN = 0.03


def dominance(image, channel):
    """The mean of a channel minus the mean of the other two, over the whole image."""
    others = [index for index in range(3) if index != channel]
    return float((image[..., channel] - image[..., others].mean(axis=-1)).mean())


def main():
    render_test_support.install_dependencies()
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--framework", required=True, choices=render_test_support.SUPPORTED_FRAMEWORKS)
    parser.add_argument("--channel", required=True, choices=sorted(CHANNELS),
                        help="the color the changed material shows")
    args = parser.parse_args()

    screenshot_dir = render_test_support.get_screenshot_dir(args.framework)
    images = []
    for name in (BEFORE_NAME, AFTER_NAME):
        path = os.path.join(screenshot_dir, name)
        if not os.path.isfile(path):
            print(f"FAIL: screenshot not found: {path}", flush=True)
            return 1
        print(f"Found screenshot: {path}", flush=True)
        images.append(render_test_support.load_image(path))

    channel = CHANNELS[args.channel]
    before, after = (dominance(image, channel) for image in images)
    gain = after - before
    print(f"{args.channel} dominance: before {before:.4f}, after {after:.4f}, gain {gain:.4f} "
          f"(min {MIN_DOMINANCE_GAIN})", flush=True)
    if gain >= MIN_DOMINANCE_GAIN:
        print("PASS", flush=True)
        return 0

    print(f"FAIL: the render did not turn {args.channel} after the material changed", flush=True)
    return 1


if __name__ == "__main__":
    sys.exit(main())
