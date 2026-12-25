import pywavefront
import argparse
from pathlib import Path
from l3_tools import (
	OBJ, get_mesh, load_texture, write_texture_data, write_vertices,
	write_indexes, write_model_textures, write_texture_indexes, write_uvs, has_normals,
	write_normals, write_model, write_model_object,
)

parser = argparse.ArgumentParser(
                    prog='obj2c',
                    description='convert obj file to PL3D-KC object structure')

parser.add_argument('filename_in')
parser.add_argument('filename_out')
parser.add_argument('--scale', '-s', default=512, type=int)
parser.add_argument('--name', '-n', default=None, type=str)
parser.add_argument('--backface', '-bf', default=1, type=int, help="Set backface culling (0,1,2)")
parser.add_argument('--texture_width', '-tw', default=32, type=int, help="Texture width")
parser.add_argument('--texture_height', '-th', default=32, type=int, help="Texture height")
parser.add_argument('--texture_name', '-tn', default=None, type=str, help="Override Textures names")

args = parser.parse_args()

object_in = pywavefront.Wavefront(args.filename_in, collect_faces=True)
file_out = open(args.filename_out, "xt")

data_name = Path(args.filename_in).stem
if args.name is not None:
	data_name = args.name
data_vertices_name = data_name + "_vertices"
#data_polys_name = data_name + "_polys"
data_index_name = data_name + "_indexes"
data_texture_name = data_name + "_textures"
data_texture_name_width = data_name + "_textures_width"
data_texture_name_height = data_name + "_textures_height"
data_uv_name = data_name + "_UVs"
data_texindex_name = data_name + "texindex"
data_model_name = data_name + "_model"

mesh = get_mesh(object_in)

textures = {}
for name, mat in enumerate(mesh.materials):
	if mat.texture:
		tex = load_texture(mat.texture.find(), args.texture_width, args.texture_height)
		write_texture_data(file_out, data_name + name + "texturedata", tex, args.texture_width, args.texture_height)
		textures[data_name + name + "texturedata"] = index

obj = OBJ(object_in)

if len(textures) != len(mesh.materials):
	raise Exception("Texture count {} doesn't match object's material count {}".format(len(textures), len(mesh.materials)))

file_out = open(out_path, "xt")

file_out.write("#pragma once\n")
write_vertices(file_out, data_vertices_name, obj.vertices, MODEL_SCALE)
write_indexes(file_out, data_index_name, obj.faces)
write_model_textures(file_out, data_texture_name, textures)
write_texture_indexes(file_out, data_texindex_name, obj.faces)
write_uvs(file_out, data_uv_name, obj.faces, [(args.texture_width, args.textures_height)] * len(mesh.materials))

if has_normals(obj.faces):
	write_normals(file_out, data_normals_name, [face.normals[0] for face in obj.faces])
else:
	data_normals_name = "NULL"

write_model(file_out, data_model_name, data_vertices_name, data_index_name, len(mesh.faces), len(object_in.vertices),
	    None, data_texture_name, data_uv_name, data_texindex_name, data_normals_name)
write_model_object(file_out, data_name, data_model_name, args.backface, "L3_VISIBLE_MODEL_TEXTURED", "0xFF")
