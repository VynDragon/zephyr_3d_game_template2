import argparse
import json
from l3_tools import write_map

parser = argparse.ArgumentParser(
                    prog='json2map',
                    description='convert the json of a map to a header, to use with generated_objects.h')

parser.add_argument('filename_in')
parser.add_argument('filename_out')
parser.add_argument('--name', '-n', default="map", type=str)

args = parser.parse_args()

with open(args.filename_in, "rt") as map_file:
	objects = json.load(map_file)

with open(args.filename_out, "wt") as file_out:
	file_out.write("#pragma once\n#include \"generated_objects.h\"\n")
	write_map(file_out, args.name, objects)
