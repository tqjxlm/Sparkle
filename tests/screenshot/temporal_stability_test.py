"""Judge the frames multi_frame_screenshot captured with a temporal anti-aliasing.

The scene is static while the view jitters, so a converged temporal anti-aliasing keeps every pixel
steady from frame to frame: captures on distinct jitter phases must differ by little. The last
capture must stay close to the published reference of the pipeline, which is not anti-aliased, and
must be anti-aliased: softer than the reference at its sharp steps, which a frame that only jitters
keeps. The log must name the anti-aliasing that ran: one of --raster_aa, or with --allow_fallback
also its logged fallback to TAA.
"""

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
    find_multi_frames,
    get_captures_dir,
    install_dependencies,
    load_image,
    read_latest_log,
)
from static_render_reference import DEFAULT_SCENE, download_ground_truth  # noqa: E402

# Per-pixel differences between captures, in display values [0, 1], maximum over the channels. A
# jittered frame without history changes silhouette pixels by up to their full contrast from one
# phase to the next, on 1-2% of the frame; a converged history blends each new frame in by about a
# tenth, so a pixel that still moves by a quarter of the range is shimmer.
SHIMMER_LEVEL = 0.25
MAX_SHIMMER_FRACTION = 0.002
# The mean of those differences. Converged TAA and FSR keep it between 0.0005 and 0.0014 on
# lavapipe and Metal, below a third of this limit; a history that stops converging exceeds it. A
# frame that only jitters moves it by about 0.005, close to the limit: the edge step check below,
# not this one, rejects a frame without anti-aliasing.
MAX_MEAN_DIFFERENCE = 0.004
# An anti-aliased frame differs from the aliased reference along every silhouette and is slightly
# softer within textures, about as much as the 2x bilinear upsampling that
# forward_render_static_halfres allows 0.05 for; 0.06 adds room for the ~0.006 cross-driver
# baseline. The reference threshold of static_render_reference.py judges unfiltered frames only.
# Converged TAA and FSR score 0.010 to 0.021.
TEMPORAL_AA_FLIP_THRESHOLD = 0.06

# A step between neighbouring pixels of the reference above this display value is a sharp edge:
# a silhouette, or a sharp texture or shading boundary, which a temporal anti-aliasing softens alike.
EDGE_LEVEL = 0.25
# The largest step of the capture within one pixel of each sharp step of the reference, relative to
# that step, on average. A frame that only jitters keeps every step at full contrast, moved by at
# most a pixel; the reference moved by a pixel, the known-bad control below, shows how it scores.
# A temporal anti-aliasing spreads each edge over two or three pixels. On synthetic discs and
# slanted edges in 8-bit, a point-sampled frame jittered by a fraction of a pixel scores 0.98 and
# the frame moved by a pixel 0.93, while 8x supersampling resolved by a box scores 0.71, by
# Lanczos-2 (FSR's reconstruction) 0.67, and by the box followed by the TAA's Blackman-Harris
# Gaussian 0.58. 0.85 keeps about 0.1 below the first and 0.15 above the others.
MAX_EDGE_STEP_RATIO = 0.85


def check_stability(frames):
    import numpy as np

    failures = []
    for index in range(1, len(frames)):
        difference = np.abs(frames[index] - frames[index - 1]).max(axis=2)
        shimmer = float((difference > SHIMMER_LEVEL).mean())
        print(f"  frames {index - 1}-{index}: mean difference {difference.mean():.5f}, "
              f"above {SHIMMER_LEVEL}: {shimmer:.3%}", flush=True)
        if shimmer > MAX_SHIMMER_FRACTION:
            failures.append(f"frames {index - 1} and {index}: {shimmer:.3%} of the pixels change by more than "
                            f"{SHIMMER_LEVEL} > {MAX_SHIMMER_FRACTION:.1%}")
        if difference.mean() > MAX_MEAN_DIFFERENCE:
            failures.append(f"frames {index - 1} and {index}: mean difference {difference.mean():.5f} > "
                            f"{MAX_MEAN_DIFFERENCE}")
    return failures


def edge_step_ratio(image, reference):
    """The largest step between neighbours of `image` within one pixel of each sharp step of
    `reference`, summed over those steps and divided by the sum of the reference's steps."""
    import numpy as np

    image_total = 0.0
    reference_total = 0.0
    for axis in (0, 1):
        reference_step = np.abs(np.diff(reference, axis=axis)).max(axis=2)
        image_step = np.abs(np.diff(image, axis=axis)).max(axis=2)
        near = np.maximum(image_step, np.maximum(np.roll(image_step, 1, axis=axis),
                                                 np.roll(image_step, -1, axis=axis)))
        edges = reference_step > EDGE_LEVEL
        # np.roll wraps around the image, and a moved control image wraps too: skip the border
        edges[:2, :] = edges[-2:, :] = edges[:, :2] = edges[:, -2:] = False
        image_total += float(near[edges].sum())
        reference_total += float(reference_step[edges].sum())
    return image_total / reference_total if reference_total > 0 else float("nan")


def check_anti_aliasing(image, reference):
    import numpy as np

    control = edge_step_ratio(np.roll(reference, 1, axis=1), reference)
    ratio = edge_step_ratio(image, reference)
    print(f"  edge step ratio against the reference: {ratio:.3f} (the reference moved by a pixel: {control:.3f}, "
          f"limit {MAX_EDGE_STEP_RATIO})", flush=True)
    failures = []
    if not control > MAX_EDGE_STEP_RATIO:
        failures.append(f"the reference moved by a pixel scores {control:.3f} <= {MAX_EDGE_STEP_RATIO}, so the edge "
                        "step check cannot tell a frame that only jitters from an anti-aliased one")
    if not ratio <= MAX_EDGE_STEP_RATIO:
        failures.append(f"edge step ratio {ratio:.3f} > {MAX_EDGE_STEP_RATIO}: the frame keeps the reference's "
                        "aliased steps, so no anti-aliasing took effect")
    return failures


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--framework", required=True,
                        choices=SUPPORTED_FRAMEWORKS)
    parser.add_argument("--case", required=True,
                        help="registry case name; names the frame kept under captures")
    parser.add_argument("--pipeline", required=True,
                        help="the pipeline whose reference the last frame is compared with")
    parser.add_argument("--raster_aa", required=True, action="append",
                        help="an anti-aliasing the log may name, as it names it, e.g. Taa (repeatable)")
    parser.add_argument("--allow_fallback", action="store_true",
                        help="also accept the logged fallback from --raster_aa to Taa")
    parser.add_argument("--scene", default=DEFAULT_SCENE)
    args = parser.parse_args()

    install_dependencies()

    try:
        log, text = read_latest_log(args.framework)
        print(f"log: {log}", flush=True)
        failure = check_raster_aa(text, args.raster_aa, args.allow_fallback)
        if failure:
            print(f"FAIL: {failure}", flush=True)
            return 1
        paths = find_multi_frames(args.framework, text)
    except (FileNotFoundError, ValueError) as error:
        print(f"FAIL: {error}", flush=True)
        return 1
    shutil.copy(paths[-1], os.path.join(get_captures_dir(args.framework), f"{args.case}_capture.png"))

    failures = check_stability([load_image(path) for path in paths])

    try:
        ground_truth = download_ground_truth(args.scene, args.pipeline)
        mean_flip = compare_images(ground_truth, paths[-1])
    except (FileNotFoundError, ValueError) as error:
        failures.append(str(error))
    else:
        if mean_flip > TEMPORAL_AA_FLIP_THRESHOLD:
            failures.append(f"mean FLIP error against the reference {mean_flip:.4f} > {TEMPORAL_AA_FLIP_THRESHOLD}")
        failures += check_anti_aliasing(load_image(paths[-1]), load_image(ground_truth))

    for failure in failures:
        print(f"FAIL: {failure}", flush=True)
    if failures:
        return 1

    print("PASS", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
