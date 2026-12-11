"""Judge the Velocity view of a static scene while a temporal anti-aliasing jitters the view.

multi_frame_screenshot captures render_graph_view Velocity on distinct jitter phases. The camera and
the scene rest, so every motion vector is zero, and the jitter must stay out of them: the temporal
anti-aliasing and the upscalers take the jitter separately and reproject through the motion alone.

The view writes the raw motion, in uv units, into the 8-bit sRGB screen, which clamps negative
values to black. At 320x180 a jitter of 0.06 px or more in either axis encodes to at least one
8-bit level, and every jitter phase has a component that large. A leak of the jitter, or of its
change since the previous frame, offsets every pixel of a frame alike, and over five distinct
phases at least two frames carry a positive component, whichever way the leak points: of the 8
phases of the Halton(2, 3) jitter, at most 3 have no positive component of a level or more in
either axis, for the jitter and for its change since the previous phase, either way round.
"""

import argparse
import os
import shutil
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, SCRIPT_DIR)
from render_test_support import (  # noqa: E402
    SUPPORTED_FRAMEWORKS,
    check_raster_aa,
    find_multi_frames,
    get_captures_dir,
    install_dependencies,
    load_image,
    read_latest_log,
)

# A channel at one 8-bit level or more: zero motion writes exactly 0.
MOTION_LEVEL = 0.5 / 255
# Pixels of a frame with any motion. Zero motion vectors leave none; a leaked jitter moves every
# pixel of at least two of the frames.
MAX_MOVING_FRACTION = 0.01


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--framework", required=True,
                        choices=SUPPORTED_FRAMEWORKS)
    parser.add_argument("--case", required=True,
                        help="registry case name; names the frame kept under captures")
    args = parser.parse_args()

    install_dependencies()

    try:
        log, text = read_latest_log(args.framework)
        print(f"log: {log}", flush=True)
        failure = check_raster_aa(text, ["Taa"])
        if failure:
            print(f"FAIL: {failure}", flush=True)
            return 1
        paths = find_multi_frames(args.framework, text)
    except (FileNotFoundError, ValueError) as error:
        print(f"FAIL: {error}", flush=True)
        return 1
    shutil.copy(paths[-1], os.path.join(get_captures_dir(args.framework), f"{args.case}_capture.png"))

    failures = []
    for index, path in enumerate(paths):
        # Velocity has two channels; the view shows them in red and green
        motion = load_image(path)[..., :2]
        moving = float((motion.max(axis=2) > MOTION_LEVEL).mean())
        print(f"  frame {index}: largest motion {motion[..., 0].max() * 255:.0f} and {motion[..., 1].max() * 255:.0f} "
              f"levels in x and y, {moving:.2%} of the pixels move", flush=True)
        if moving > MAX_MOVING_FRACTION:
            failures.append(f"frame {index}: {moving:.2%} of the pixels of a static scene move "
                            f"> {MAX_MOVING_FRACTION:.0%}: the jitter leaks into the motion vectors")

    for failure in failures:
        print(f"FAIL: {failure}", flush=True)
    if failures:
        return 1

    print("PASS", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
