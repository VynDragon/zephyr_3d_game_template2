import pywavefront
import argparse
from pathlib import Path
import os
import glob
import json
import sys

# resolve() because the projects using this script symlink it
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
from l3_tools import (
	OBJ, get_mesh, load_texture, write_texture, write_bounds,
	write_vertices, write_indexes, write_model_textures, write_texture_indexes, write_uvs,
	has_normals, write_normals, write_model, write_model_object,
)

MODEL_SCALE = 512
# For legacy
DO_FLIP_Z = True


Z_MUL = 1.0
if DO_FLIP_Z:
	Z_MUL = -1.0

def generate_model_header_textured(name, model_path, textures, out_path):
	data_vertices_name = name + "_vertices"
	data_index_name = name + "_indexes"
	data_texture_name = name + "_textures"
	data_uv_name = name + "_UVs"
	data_normals_name = name + "_Normals"
	data_texindex_name = name + "_indexes_texture"
	data_model_name = name

	object_in = pywavefront.Wavefront(model_path, collect_faces=True)
	mesh = get_mesh(object_in)

	obj = OBJ(object_in)

	if len(textures) != len(mesh.materials):
		raise Exception("Texture count {} doesn't match object's material count {}".format(len(textures), len(mesh.materials)))

	file_out = open(out_path, "xt")

	file_out.write("#pragma once\n")
	write_vertices(file_out, data_vertices_name, obj.vertices, MODEL_SCALE, Z_MUL)
	write_bounds(file_out, data_vertices_name, obj.vertices, MODEL_SCALE, Z_MUL)
	write_indexes(file_out, data_index_name, obj.faces)
	write_model_textures(file_out, data_texture_name, [tex[0] for tex in textures])
	write_texture_indexes(file_out, data_texindex_name, obj.faces)
	write_uvs(file_out, data_uv_name, obj.faces, [(tex[1], tex[2]) for tex in textures])

	if has_normals(obj.faces):
		write_normals(file_out, data_normals_name, [face.normals[0] for face in obj.faces], Z_MUL)
	else:
		data_normals_name = "NULL"

	write_model(file_out, data_model_name, data_vertices_name, data_index_name, len(mesh.faces), len(object_in.vertices),
		    data_vertices_name + "_bounds", data_texture_name, data_uv_name, data_texindex_name, data_normals_name)
	file_out.close()

def generate_model_header_notex(name, model_path, out_path):
	data_vertices_name = name + "_vertices"
	data_index_name = name + "_indexes"
	data_normals_name = name + "_Normals"
	data_model_name = name

	object_in = pywavefront.Wavefront(model_path, collect_faces=True)

	mesh = get_mesh(object_in)

	obj = OBJ(object_in)

	file_out = open(out_path, "xt")

	file_out.write("#pragma once\n")
	write_vertices(file_out, data_vertices_name, obj.vertices, MODEL_SCALE, Z_MUL)
	write_bounds(file_out, data_vertices_name, obj.vertices, MODEL_SCALE, Z_MUL)
	write_indexes(file_out, data_index_name, obj.faces)

	if has_normals(obj.faces):
		normals = []
		for face in obj.faces:
			normalx = (face.normals[0][0] + face.normals[1][0] + face.normals[2][0]) / 3
			normaly = (face.normals[0][1] + face.normals[1][1] + face.normals[2][1]) / 3
			normalz = (face.normals[0][2] + face.normals[1][2] + face.normals[2][2]) / 3
			normals.append((normalx, normaly, normalz))
		write_normals(file_out, data_normals_name, normals, Z_MUL)
	else:
		data_normals_name = "NULL"

	write_model(file_out, data_model_name, data_vertices_name, data_index_name, len(mesh.faces), len(object_in.vertices),
		    data_vertices_name + "_bounds", normals_name=data_normals_name)
	file_out.close()

def generate_billboard_header(tool_path, name, bill_path, out_path, width: int, height: int, transparency: int, transparency_threshold: int):
	return os.system("python3 " + tool_path + " " + str(bill_path) + " " + str(out_path) + ".h" + " -n " + name + " " + str(width) + " " + str(height) + " -t " + str(transparency) + " -tt " + str(transparency_threshold))

def generate_billboard(name, output_path, obj_name):
	with open(output_path, "ta+") as file_out:
		file_out.write("#pragma once\n")
		file_out.write("#ifndef ARRAY_SIZE\n#define ARRAY_SIZE(array) (sizeof(array) / sizeof(*array))\n#endif\n")

		file_out.write("static const Engine_Object " +  obj_name + " = {\n")
		file_out.write(".visual = " + name + ",\n")
		file_out.write(".collisions = NULL,\n")
		file_out.write(".visual_type = ENGINE_VISUAL_BILLBOARD,\n")
		file_out.write(".view_range = 65536,\n")
		file_out.write("};\n")

def generate_object_header(name, model_name, output_path, textured = False, col_file=None):
	with open(output_path, "ta+") as file_out:
		file_out.write("#pragma once\n")
		file_out.write("#ifndef ARRAY_SIZE\n#define ARRAY_SIZE(array) (sizeof(array) / sizeof(*array))\n#endif\n")

		if col_file != None:
			file_out.write("static const E_Collider " + name + "_colliders[] = {\n")
			file_out.write(col_file.read())
			file_out.write("};\n")

			file_out.write("static const Engine_Collisions " + name + "_collisions = {\n")
			file_out.write(".colliders = " + name + "_colliders,\n")
			file_out.write(".colliderCount = ARRAY_SIZE(" + name + "_colliders),\n")
			file_out.write("};\n")

		if textured:
			visible = "L3_VISIBLE_MODEL_TEXTURED | L3_VISIBLE_NORMALDIFF"
		else:
			visible = "L3_VISIBLE_MODEL_SOLID | L3_VISIBLE_NORMALDIFF"
		write_model_object(file_out, name + "_object", model_name, 2, visible, "0x80")

		file_out.write("static const Engine_Object " +  name + " = {\n")
		file_out.write(".visual = " + name + "_object,\n")
		if col_file != None:
			file_out.write(".collisions = &" + name + "_collisions,\n")
		else:
			file_out.write(".collisions = NULL,\n")
		file_out.write(".visual_type = ENGINE_VISUAL_MODEL,\n")
		file_out.write(".view_range = 65536,\n")
		file_out.write("};\n")

parser = argparse.ArgumentParser(
                    prog='generate objects',
                    description='use tools and configuration to generate data')

parser.add_argument('tools_path')
parser.add_argument('data_folder')
parser.add_argument('output_folder')

args = parser.parse_args()

index_header = open(os.path.join(args.output_folder, "generated_objects.h"), "wt")
index_header.write("#pragma once\n")
list_header = open(os.path.join(args.output_folder, "objects.h"), "wt")
list_header.write("#pragma once\n")
obj_names = []
collision_names = []
visual_names = []
includes = []
textures = []
models = []

print("Processing Textures...")

for conf_path in glob.glob(os.path.join(glob.escape(args.data_folder), "**/*.json"), recursive=True):
	conf_rel_path = Path(conf_path).relative_to(Path(args.data_folder))
	conf_rel_out_path = Path(conf_rel_path.parent.joinpath(conf_rel_path.stem))
	conf_out_path = Path(os.path.join(args.output_folder, conf_rel_out_path))
	conf_out_path_h = str(conf_out_path) + ".h"
	conf_name = str(conf_rel_out_path).replace('/','_')
	if not conf_out_path.parent.exists() :
		conf_out_path.parent.mkdir(parents=True)
	with open(conf_path, "rt") as conf_file:
		conf = json.load(conf_file)
		if conf.get("texture_path") != None:
			print(conf_path)
			image_path = os.path.join(glob.escape(args.data_folder), conf["texture_path"])
			image_rel_path = Path(image_path).relative_to(Path(args.data_folder))
			image_out_path = str(image_rel_path.parent.joinpath(image_rel_path.stem))
			tex = load_texture(image_path, conf["width"], conf["height"])
			with open(conf_out_path_h, "tx") as file_out:
				write_texture(file_out, conf_name, tex, conf["width"], conf["height"], conf.get("far_shift", 2))
			textures.append((conf_name, conf["width"], conf["height"]))
			includes.append("#include \"" + str(conf_rel_out_path) + ".h\"\n")

print("Processing Models...")

for conf_path in glob.glob(os.path.join(glob.escape(args.data_folder), "**/*.json"), recursive=True):
	conf_rel_path = Path(conf_path).relative_to(Path(args.data_folder))
	conf_rel_out_path = Path(conf_rel_path.parent.joinpath(conf_rel_path.stem))
	conf_out_path = Path(os.path.join(args.output_folder, conf_rel_out_path))
	conf_out_path_h = str(conf_out_path) + ".h"
	conf_name = str(conf_rel_out_path).replace('/','_')
	with open(conf_path, "rt") as conf_file:
		conf = json.load(conf_file)
		if conf.get("model_path") != None:
			print(conf_path)
			model_path = Path(os.path.join(args.data_folder, conf["model_path"]))
			if conf.get("texture"):
				found = False
				for i in textures:
					tex_path = Path(conf["texture"])
					tex_path_stemmed = Path(tex_path.parent.joinpath(tex_path.stem))
					if conf["texture"] == i[0] or str(tex_path_stemmed).replace('/','_') == i[0]:
						generate_model_header_textured(conf_name, model_path, [i], conf_out_path_h)
						includes.append("#include \"" + str(conf_rel_out_path) + ".h\"\n")
						models.append((conf_name, True))
						found = True
						break
				if not found:
					raise Exception("Texture {} not found".format(conf["texture"]))
			elif conf.get("textures"):
				local_model_textures = []
				for model_tex in conf["textures"]:
					found = False
					for tex in textures:
						tex_path = Path(model_tex)
						tex_path_stemmed = Path(tex_path.parent.joinpath(tex_path.stem))
						if model_tex == tex[0] or str(tex_path_stemmed).replace('/','_') == tex[0]:
							local_model_textures.append(tex)
							found = True
							break
						if model_tex == "":
							local_model_textures.append(( None, 1, 1))
							found = True
							break
					if not found:
						raise Exception("Texture {} not found".format(model_tex))
				generate_model_header_textured(conf_name, model_path, local_model_textures, conf_out_path_h)
				includes.append("#include \"" + str(conf_rel_out_path) + ".h\"\n")
				models.append((conf_name, True))
			else:
				generate_model_header_notex(conf_name, model_path, conf_out_path_h)
				includes.append("#include \"" + str(conf_rel_out_path) + ".h\"\n")
				models.append((conf_name, False))

print("Processing Objects...")

for conf_path in glob.glob(os.path.join(glob.escape(args.data_folder), "**/*.json"), recursive=True):
	conf_rel_path = Path(conf_path).relative_to(Path(args.data_folder))
	conf_rel_out_path = Path(conf_rel_path.parent.joinpath(conf_rel_path.stem))
	conf_out_path = Path(os.path.join(args.output_folder, conf_rel_out_path))
	conf_out_path_h = str(conf_out_path) + ".h"
	conf_name = str(conf_rel_out_path).replace('/','_') + "_object"
	with open(conf_path, "rt") as conf_file:
		conf = json.load(conf_file)
		if conf.get("model") != None:
			print(conf_path)
			found = False
			for i in models:
				model_path = Path(conf["model"])
				model_path_stemmed = Path(model_path.parent.joinpath(model_path.stem))
				if conf["model"] == i[0] or str(model_path_stemmed).replace('/','_') == i[0]:
					if conf.get("col") != None:
						with open(os.path.join(glob.escape(args.data_folder), conf["col"]), "rt") as col_file:
							generate_object_header(conf_name, i[0], conf_out_path_h, i[1], col_file)
					else:
						generate_object_header(conf_name, i[0], conf_out_path_h, i[1])
					if not ("#include \"" + str(conf_rel_out_path) + ".h\"\n" in includes):
						includes.append("#include \"" + str(conf_rel_out_path) + ".h\"\n")
					found = True
					break
			if not found:
				raise Exception("Model not found")

			obj_names.append(conf_name)
			visual_names.append(str(conf_rel_out_path).replace('/','_'))
			if conf.get("col") != None:
				collision_names.append(conf_name + "_collisions")
			else:
				collision_names.append("")

print("Processing Billboards...")

for conf_path in glob.glob(os.path.join(glob.escape(args.data_folder), "**/*.json"), recursive=True):
	conf_rel_path = Path(conf_path).relative_to(Path(args.data_folder))
	conf_rel_out_path = Path(conf_rel_path.parent.joinpath(conf_rel_path.stem))
	conf_out_path = Path(os.path.join(args.output_folder, conf_rel_out_path))
	conf_out_path_h = str(conf_out_path) + ".h"
	conf_name = str(conf_rel_out_path).replace('/','_')
	conf_name_b = conf_name + "_b"
	with open(conf_path, "rt") as conf_file:
		conf = json.load(conf_file)
		if conf.get("billboard_path") != None:
			print(conf_path)
			bill_path = os.path.join(glob.escape(args.data_folder), conf["billboard_path"])
			generate_billboard_header(os.path.join(args.tools_path, "texture2billboard.py"), conf_name_b, bill_path, conf_out_path, conf["width"], conf["height"],
						  conf.get("transparency", 0xff), conf.get("transparency_threshold", 0))
			includes.append("#include \"" + str(conf_rel_out_path) + ".h\"\n")
			generate_billboard(conf_name_b, conf_out_path_h, conf_name)
			obj_names.append(conf_name)
			visual_names.append(conf_name)
			collision_names.append("")

for i in includes:
	index_header.write(i)
	list_header.write(i)

index_header.write("static const Engine_Object generated_object_list[] = {\n")
for name in obj_names:
	index_header.write(name + ",\n")
index_header.write("};\n")

index_header.write("static const char *generated_object_list_names[] = {\n")
for name in obj_names:
	index_header.write("\"" + name + "\",\n")
index_header.write("};\n")

index_header.write("static const char *generated_object_visual_names[] = {\n")
for name in visual_names:
	index_header.write("\"" + name + "\",\n")
index_header.write("};\n")

index_header.write("static const char *generated_object_collisions_names[] = {\n")
for name in collision_names:
	index_header.write("\"" + name + "\",\n")
index_header.write("};\n")
