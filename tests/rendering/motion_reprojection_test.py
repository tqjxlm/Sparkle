"""Judge the reprojection debug view captured while only the camera moves, then while only a sphere moves.

The motion_reprojection test case screenshots debug_mode Reprojection twice. Each pixel of that
view shows, after tone mapping, how far the current frame differs from the previous frame
reprojected to it through the motion vectors (red), from the previous frame at the same pixel
(green), and, in blue, where the reprojection leaves the screen. Green is red computed with zero
motion vectors, so each capture carries its own known-bad input: every absolute criterion red must
pass is one green must fail, or the motion is too small to tell correct motion vectors from none.

* motion_reprojection_camera: the camera orbits over the static scene; judged over the frame.
* motion_reprojection_primitive: the camera rests while a sphere jumps every frame between two
  positions farther apart than it is wide; the log holds the screen boxes of both. Judged inside
  the box of the position the sphere holds, less the other box: there the previous frame showed
  the scene behind, and only motion vectors that carry the sphere's own motion find it. The
  sphere holds the position whose box red leaves darker; the other box shows what the sphere
  uncovered, which no motion vector can find.
"""

import argparse
import os
import re
import shutil
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, SCRIPT_DIR)
from render_test_support import (  # noqa: E402
    SUPPORTED_FRAMEWORKS,
    get_captures_dir,
    get_screenshot_dir,
    install_dependencies,
    load_image,
    read_latest_log,
)

CAMERA_SCREENSHOT = "motion_reprojection_camera"
PRIMITIVE_SCREENSHOT = "motion_reprojection_primitive"

# Values are display values in [0, 1]: the view scales a linear difference by 4 before tone
# mapping, so 0.5 is a difference of about 4% of the scene radiance in one channel, a ghost
# plainly visible in the frame.
GHOST_LEVEL = 0.5
# Pixels above GHOST_LEVEL that correct motion vectors still leave under the orbit: disocclusions
# along the silhouettes the orbit uncovers, bilinear resampling of high-contrast silhouettes, and
# the view-dependent reflections of the glossy spheres, which move unlike their surfaces. Correct
# motion vectors leave about 1.3%, zero motion vectors about 3.7%, so this criterion alone does not
# reject zero motion.
MAX_GHOST_FRACTION = 0.05
# The mean of red over the frame under the orbit: correct motion vectors leave about 0.026 and zero
# motion vectors about 0.071 on lavapipe. 0.045 lies 1.7x above the first and 1.6x below the second.
MAX_CAMERA_MEAN = 0.045
# Reprojection must remove at least half of the frame-to-frame difference on average. Without
# motion vectors the ratio is 1.
MAX_MEAN_RATIO = 0.5
# Pixels above GHOST_LEVEL in the sphere's box that correct motion vectors leave: the silhouette,
# where bilinear resampling mixes the sphere with the scene behind (a ring about 2 px wide, 3% of
# the box), and the sphere's shadow if it falls into the box. The sphere fills about 40% of the box
# (a disc in the box of its bounds), and its saturated color differs from the scene behind almost
# everywhere, so zero motion vectors leave ghosts on several times this fraction.
MAX_SPHERE_GHOST_FRACTION = 0.1


def ghost_fraction(channel):
    return float((channel > GHOST_LEVEL).mean())


def camera_failures(channel):
    """The absolute criteria `channel` fails over the frame under the orbit."""
    failures = []
    if ghost_fraction(channel) > MAX_GHOST_FRACTION:
        failures.append(f"{ghost_fraction(channel):.2%} of the pixels differ by more than {GHOST_LEVEL} "
                        f"> {MAX_GHOST_FRACTION:.0%}")
    if channel.mean() > MAX_CAMERA_MEAN:
        failures.append(f"mean difference {channel.mean():.4f} > {MAX_CAMERA_MEAN}")
    return failures


def sphere_failures(channel):
    """The absolute criteria `channel` fails in the box of the sphere."""
    if ghost_fraction(channel) > MAX_SPHERE_GHOST_FRACTION:
        return [f"{ghost_fraction(channel):.2%} of the pixels differ by more than {GHOST_LEVEL} "
                f"> {MAX_SPHERE_GHOST_FRACTION:.0%}"]
    return []


def describe(name, channel):
    import numpy as np

    print(f"  {name}: mean {channel.mean():.4f}, p99 {np.percentile(channel, 99):.4f}, "
          f"above {GHOST_LEVEL}: {ghost_fraction(channel):.2%}", flush=True)


def judge(name, reprojected, unprojected, absolute_failures):
    """The failures of the region `name`, whose red is `reprojected` and green `unprojected`."""
    print(f"{name}: {reprojected.size} pixels", flush=True)
    describe("with motion vectors (red)", reprojected)
    describe("without motion vectors (green)", unprojected)
    failures = [f"{name}: {failure}" for failure in absolute_failures(reprojected)]
    if reprojected.mean() > MAX_MEAN_RATIO * unprojected.mean():
        failures.append(f"{name}: mean difference {reprojected.mean():.4f} > {MAX_MEAN_RATIO} x "
                        f"{unprojected.mean():.4f}, the difference without reprojection")
    if not absolute_failures(unprojected):
        failures.append(f"{name}: zero motion vectors (green) pass the same criteria, so the motion is too small to "
                        "tell correct motion vectors from none")
    return failures


def judge_camera(image):
    on_screen = image[..., 2] < 0.5
    print(f"{on_screen.mean():.2%} of the pixels reproject onto the screen", flush=True)
    return judge("camera orbit", image[..., 0][on_screen], image[..., 1][on_screen], camera_failures)


def box_mask(shape, box):
    import numpy as np

    height, width = shape
    u0, v0, u1, v1 = box
    mask = np.zeros(shape, dtype=bool)
    mask[max(0, int(v0 * height)):min(height, int(np.ceil(v1 * height))),
         max(0, int(u0 * width)):min(width, int(np.ceil(u1 * width)))] = True
    return mask


def judge_primitive(image, boxes):
    boxes_masks = [box_mask(image.shape[:2], box) for box in boxes]
    on_screen = image[..., 2] < 0.5
    regions = [boxes_masks[0] & ~boxes_masks[1] & on_screen, boxes_masks[1] & ~boxes_masks[0] & on_screen]
    if not all(region.any() for region in regions):
        return [f"a sphere box holds no pixel of its own on the screen: {boxes}"]
    means = [float(image[..., 0][region].mean()) for region in regions]
    print(f"sphere boxes {boxes}: mean red {means[0]:.4f} and {means[1]:.4f}; the darker box holds the sphere",
          flush=True)
    region = regions[0] if means[0] <= means[1] else regions[1]
    return judge("moving sphere", image[..., 0][region], image[..., 1][region], sphere_failures)


def read_sphere_boxes(text):
    number = r"(-?[\d.]+)"
    boxes = re.findall(rf"motion_reprojection: sphere box {number} {number} {number} {number}", text)
    if len(boxes) < 2:
        raise ValueError(f"the log holds {len(boxes)} sphere boxes, not 2")
    return [tuple(float(value) for value in box) for box in boxes[-2:]]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--framework", required=True,
                        choices=SUPPORTED_FRAMEWORKS)
    parser.add_argument("--case", required=True,
                        help="registry case name; names the screenshots kept under captures")
    args = parser.parse_args()

    install_dependencies()

    images = {}
    for name in (CAMERA_SCREENSHOT, PRIMITIVE_SCREENSHOT):
        path = os.path.join(get_screenshot_dir(args.framework), f"{name}.png")
        if not os.path.isfile(path):
            print(f"FAIL: screenshot not found: {path}", flush=True)
            return 1
        shutil.copy(path, os.path.join(get_captures_dir(args.framework), f"{args.case}_{name}.png"))
        images[name] = load_image(path)

    try:
        _, text = read_latest_log(args.framework)
        boxes = read_sphere_boxes(text)
    except (FileNotFoundError, ValueError) as error:
        print(f"FAIL: {error}", flush=True)
        return 1

    failures = judge_camera(images[CAMERA_SCREENSHOT]) + judge_primitive(images[PRIMITIVE_SCREENSHOT], boxes)
    for failure in failures:
        print(f"FAIL: {failure}", flush=True)
    if failures:
        return 1

    print("PASS", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
