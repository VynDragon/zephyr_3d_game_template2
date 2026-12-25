import pywavefront
import argparse
from pathlib import Path
from l3_tools import load_texture, write_texture, write_default_transform

parser = argparse.ArgumentParser(
                    prog='texture2billboard',
                    description='convert image file to billboard header.')

parser.add_argument('filename_in')
parser.add_argument('filename_out')
parser.add_argument('width', type=int)
parser.add_argument('height', type=int)
parser.add_argument('--scale', '-s', default=512, type=int)
parser.add_argument('--name', '-n', default=None, type=str)

args = parser.parse_args()

file_out = open(args.filename_out, "xt")

data_name = Path(args.filename_in).stem
if args.name is not None:
	data_name = args.name
data_texture_name = data_name + "_texture"
data_bb_name = data_name + "_billboard"

tex = load_texture(args.filename_in, args.width, args.height)
write_texture(file_out, data_texture_name, tex, args.width, args.height)

file_out.write("static const L3_Billboard " +  data_bb_name + " = {\n")
file_out.write(".texture = &" + data_texture_name + ",\n")
file_out.write(".scale = " + str(args.scale) + ",\n")
file_out.write(".transparency.transparency = 0xff,\n")
file_out.write(".transparency.transparency_threshold = 0,\n")
file_out.write("};\n")

file_out.write("static const L3_Object " +  data_name + " = {\n")
write_default_transform(file_out)
file_out.write(".billboard = &" + data_bb_name + ",\n")
file_out.write(".config.visible = L3_VISIBLE_BILLBOARD,\n")
file_out.write("};\n")
