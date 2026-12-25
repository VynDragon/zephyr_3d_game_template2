import argparse
from pathlib import Path
import shutil
import glob
import os
import json
import sys

# resolve() because the projects using this script symlink it
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
from l3_tools import write_map

parser = argparse.ArgumentParser(
                    prog='generate objects',
                    description='use tools and configuration to generate data')

parser.add_argument('generated_folder', help="typically build/generated")
parser.add_argument('input_json')
parser.add_argument('output_folder')
parser.add_argument('--name', '-n', default="map.h", type=str)

args = parser.parse_args()

if not Path(args.output_folder).exists() :
	Path(args.output_folder).mkdir()

for header in glob.glob(os.path.join(glob.escape(args.generated_folder), "**/*.h"), recursive=True):
	header_path = Path(header).relative_to(Path(args.generated_folder))
	if header_path.stem != "generated_objects" and header_path.stem != "objects":
		out_path = Path(args.output_folder).joinpath(header_path)
		if not out_path.parent.exists() :
			out_path.parent.mkdir(parents=True)
		shutil.copyfile(header, out_path)

with open(Path(args.output_folder).joinpath(args.name), "wt") as static_file:
	with open(Path(args.generated_folder).joinpath(Path("objects.h")), "rt") as objects_header:
		static_file.write(objects_header.read())
	with open(args.input_json, "rt") as conf_file:
		write_map(static_file, Path(args.name).stem, json.load(conf_file))
