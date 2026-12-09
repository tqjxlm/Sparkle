"""Validate an existing static render against the published ground truth."""

import argparse
import os
import shutil
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
PROJECT_ROOT = os.path.dirname(os.path.dirname(SCRIPT_DIR))
sys.path.insert(0, os.path.join(PROJECT_ROOT, "tests", "rendering"))
from render_test_support import (  # noqa: E402
    SUPPORTED_FRAMEWORKS,
    check_raster_aa,
    compare_images,
    find_screenshot,
    get_captures_dir,
    install_dependencies,
    read_latest_log,
)
from static_render_reference import (  # noqa: E402
    DEFAULT_SCENE,
    FLIP_THRESHOLD,
    download_ground_truth,
)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--framework", required=True,
                        choices=SUPPORTED_FRAMEWORKS)
    parser.add_argument("--case", required=True,
                        help="registry case name; names the screenshot kept under captures")
    parser.add_argument("--pipeline", default="forward")
    parser.add_argument("--scene", default=DEFAULT_SCENE)
    parser.add_argument("--flip_threshold", type=float, default=FLIP_THRESHOLD,
                        help="Override the default FLIP threshold "
                             "(e.g. sub-resolution renders tolerate upsampling softness)")
    parser.add_argument("--raster_aa",
                        help="the anti-aliasing the app log must name last, as it names it, e.g. Taa")
    args = parser.parse_args()

    install_dependencies()

    try:
        if args.raster_aa:
            failure = check_raster_aa(read_latest_log(args.framework)[1], [args.raster_aa])
            if failure:
                print(f"FAIL: {failure}", flush=True)
                return 1
        screenshot = find_screenshot(args.framework)
        shutil.copy(screenshot, os.path.join(
            get_captures_dir(args.framework), f"{args.case}_capture.png"))
        print("Downloading ground truth...", flush=True)
        ground_truth = download_ground_truth(args.scene, args.pipeline)
        print(f"Ground truth downloaded to: {ground_truth}", flush=True)
        mean_flip = compare_images(ground_truth, screenshot)
    except (FileNotFoundError, ValueError) as error:
        print(f"FAIL: {error}", flush=True)
        return 1

    if mean_flip <= args.flip_threshold:
        print("PASS", flush=True)
        return 0

    print(f"FAIL: mean FLIP error {mean_flip:.4f} > {args.flip_threshold}")
    return 1


if __name__ == "__main__":
    sys.exit(main())
