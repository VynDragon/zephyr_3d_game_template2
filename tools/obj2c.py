import pywavefront
import argparse
from pathlib import Path
from l3_tools import (
	OBJ, get_mesh, write_bounds, write_vertices, write_indexes,
	has_normals, write_normals, write_model, write_model_object,
)

parser = argparse.ArgumentParser(
                    prog='obj2c',
                    description='convert obj file to PL3D-KC object structure')

parser.add_argument('filename_in')
parser.add_argument('filename_out')
parser.add_argument('--scale', '-s', default=512, type=int)
parser.add_argument('--name', '-n', default=None, type=str)
parser.add_argument('--backface', '-bf', default=1, type=int, help="Set backface culling (0,1,2)")

args = parser.parse_args()

object_in = pywavefront.Wavefront(args.filename_in, collect_faces=True)
file_out = open(args.filename_out, "xt")

data_name = Path(args.filename_in).stem
if args.name is not None:
	data_name = args.name
data_vertices_name = data_name + "_vertices"
#data_polys_name = data_name + "_polys"
data_index_name = data_name + "_indexes"
data_model_name = data_name + "_model"
data_normals_name = data_name + "_normals"

mesh = get_mesh(object_in)

obj = OBJ(object_in)

file_out.write("#pragma once\n")
write_vertices(file_out, data_vertices_name, obj.vertices, args.scale)
write_bounds(file_out, data_vertices_name, obj.vertices, args.scale)
write_indexes(file_out, data_index_name, obj.faces)

if has_normals(obj.faces):
	write_normals(file_out, data_normals_name, [face.normals[0] for face in obj.faces])
else:
	data_normals_name = "NULL"

write_model(file_out, data_model_name, data_vertices_name, data_index_name, len(mesh.faces), len(object_in.vertices),
	    data_vertices_name + "_bounds", normals_name=data_normals_name)
write_model_object(file_out, data_name, data_model_name, args.backface, "L3_VISIBLE_MODEL_WIREFRAME", "0xFF")

file_out.close()
