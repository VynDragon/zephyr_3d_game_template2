import pywavefront
import argparse
from pathlib import Path
from l3_tools import load_texture, write_texture

parser = argparse.ArgumentParser(
                    prog='obj2c',
                    description='convert obj file to PL3D-KC object structure')

parser.add_argument('filename_in')
parser.add_argument('filename_out')
parser.add_argument('--name', '-n', default=None, type=str)
parser.add_argument('--width', '-wi', default=32, type=int, help="Texture width")
parser.add_argument('--height', '-he', default=32, type=int, help="Texture height")

args = parser.parse_args()

file_out = open(args.filename_out, "xt")

data_name = Path(args.filename_in).stem
if args.name is not None:
	data_name = args.name
data_texture_name = data_name

tex = load_texture(args.filename_in, args.width, args.height)
write_texture(file_out, data_texture_name, tex, args.width, args.height)
