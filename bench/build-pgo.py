#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Build and train the optional GCC profile-guided Fluffy binaries."""
import argparse
from pathlib import Path
import runpy
import shlex
import subprocess
import sys
import tempfile

CASES = [
    (0, "m0plus", "mixed"),
    (0, "m0plus", "mixed_mpu_m0plus"),
    (1, "m4", "mixed_m4"),
    (1, "m4", "mixed_mpu_m4"),
    (1, "m4", "m4_kernels"),
    (2, "m33", "mixed_m33"),
    (3, "m7", "mixed_m7"),
]


def configure(source, build, flags):
    subprocess.run([
        "cmake", "-S", source, "-B", build, "-G", "Ninja",
        "-DCMAKE_BUILD_TYPE=RelWithDebInfo", "-DCMAKE_CXX_COMPILER=g++",
        "-DFLUFFY_BUILD_TESTS=OFF", "-DFLUFFY_BUILD_STATIC=OFF",
        "-DFLUFFY_WERROR=ON", f"-DCMAKE_CXX_FLAGS={flags}",
    ], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="directory for the PGO build")
    parser.add_argument("--images", type=Path, default=Path("build/gcc/tests"))
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    source = Path(__file__).resolve().parent.parent
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    profile = Path(tempfile.mkdtemp(prefix="profile-", dir=output))
    build = output / "build"
    for _, _, name in CASES:
        if not (args.images / f"{name}.elf").is_file():
            parser.error(f"Missing {name}.elf. Build the GCC test preset first.")
    profile_flag = shlex.quote(str(profile))
    configure(source, build, f"-fprofile-generate={profile_flag}")
    build_command = ["cmake", "--build", build, "--target", "fluffy", "fluffy_c",
                     "--parallel", str(args.jobs)]
    subprocess.run(build_command, check=True)

    # Use a child process for training the shared library, so its counters
    # are written when the process exits before the optimized link.
    subprocess.run([sys.executable, __file__, "--train", str(build / "libfluffy.so"),
                    str(args.images.resolve())], check=True)
    for _, core, name in CASES:
        print(f"Training CLI with {name}", flush=True)
        subprocess.run([build / "fluffy", "run", "--core", f"cortex-{core}",
                        args.images / f"{name}.elf"], check=True)
    configure(source, build, f"-fprofile-use={profile_flag} -fprofile-correction -Wno-error=missing-profile")
    subprocess.run(build_command, check=True)
    print(f"PGO CLI and shared library: {build}")


def train(library, images):
    helpers = runpy.run_path(str(Path(__file__).with_name("compare-unicorn.py")))
    for core, _, name in CASES:
        image = helpers["load_image"](images / f"{name}.elf", "main")
        _, result, instructions, cycles = helpers["Fluffy"](library, core).run(image)
        if result[0] != 0:
            raise SystemExit(f"{name}: firmware exited with {result[0]}")
        print(f"Trained shared library with {name}: {instructions} instructions, {cycles} cycles",
              flush=True)


if __name__ == "__main__":
    if len(sys.argv) == 4 and sys.argv[1] == "--train":
        train(Path(sys.argv[2]), Path(sys.argv[3]))
    else:
        main()
