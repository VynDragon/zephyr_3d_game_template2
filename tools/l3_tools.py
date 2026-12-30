"""Operations shared by the L3 asset tools"""

from PIL import Image

MUL_UV = 1
L3_VISIBLE_BILLBOARD = 1

class FACE:
	def __init__(self, vertice_indexes: tuple, uv: tuple, normals: tuple, material_index: int):
		self.vertice_indexes = vertice_indexes
		self.uv = uv
		self.material_index = material_index
		self.normals = normals

class OBJ:
	def __init__(self, object_in):
		self.vertices = []
		self.faces = []
		for vertex in object_in.vertices:
			self.vertices.append((vertex[0], vertex[1], vertex[2]))

		for mesh in object_in.mesh_list:
			face_total = 0
			for matid, mat in enumerate(mesh.materials):
				face_data_len = 5
				if mat.vertex_format == "T2F_N3F_V3F":
					face_data_len = 8
				elif mat.vertex_format == "T2F_V3F":
					face_data_len = 5
				elif mat.vertex_format == "N3F_V3F":
					face_data_len = 6
				elif mat.vertex_format == "V3F":
					face_data_len = 3
				else:
					raise Exception("Unsupported face format")
				face_cnt = len(mat.vertices) / (face_data_len * 3)
				if float(int(face_cnt)) != face_cnt:
					raise Exception("Invalid face count")
				face_cnt = int(face_cnt)
				for fi in range(face_cnt):
					face = mesh.faces[face_total + fi]
					face0uv = None
					face1uv = None
					face2uv = None
					if face_data_len == 8 or face_data_len == 5:
						face0uv = (mat.vertices[fi * face_data_len * 3], mat.vertices[fi * face_data_len * 3 + 1])
						face1uv = (mat.vertices[fi * face_data_len * 3 + face_data_len], mat.vertices[fi * face_data_len * 3 + face_data_len + 1])
						face2uv = (mat.vertices[fi * face_data_len * 3 + face_data_len * 2], mat.vertices[fi * face_data_len * 3 + face_data_len * 2 + 1])

					face0n = None
					face1n = None
					face2n = None
					if face_data_len == 8:
						face0n = (mat.vertices[fi * face_data_len * 3 + 2], mat.vertices[fi * face_data_len * 3 + 3], mat.vertices[fi * face_data_len * 3 + 4])
						face1n = (mat.vertices[fi * face_data_len * 3 + face_data_len + 2], mat.vertices[fi * face_data_len * 3 + face_data_len + 3], mat.vertices[fi * face_data_len * 3 + face_data_len + 4])
						face2n = (mat.vertices[fi * face_data_len * 3 + face_data_len * 2 + 2], mat.vertices[fi * face_data_len * 3 + face_data_len * 2 + 3], mat.vertices[fi * face_data_len * 3 + face_data_len * 2 + 4])
					self.faces.append(FACE((face[0], face[1], face[2]), (face0uv, face1uv, face2uv), (face0n, face1n, face2n), matid))
				face_total += face_cnt

def get_mesh(object_in):
	if len(object_in.mesh_list) > 1:
		raise Exception("More than 1 mesh in obj file")
	return object_in.mesh_list[0]

def load_texture(image_path, width, height):
	tex = Image.open(image_path)
	tex = tex.resize((width, height))
	return tex.convert("L")

def write_texture_data(file_out, data_name, tex, width, height):
	file_out.write("static const L3_COLORTYPE " + data_name + "[" + str(width * height) + "] = {\n")
	for p in list(tex.getdata()):
		file_out.write(str(p) + ",")
	file_out.write("};\n")

def write_texture(file_out, name, tex, width, height, far_shift=None):
	"""far_shift: halvings of the copy used for far pixels, 0 to use the full one, None for no far data"""
	write_texture_data(file_out, name + "_data", tex, width, height)
	if far_shift:
		while width % (1 << far_shift) or height % (1 << far_shift):
			far_shift -= 1
	if far_shift:
		write_texture_data(file_out, name + "_far_data", tex.reduce(1 << far_shift), width >> far_shift, height >> far_shift)
	file_out.write("static const L3_Texture " + name + "= {\n")
	file_out.write(".width = " + str(width) + ",\n")
	file_out.write(".height = " + str(height) + ",\n")
	file_out.write(".data = " + name + "_data,\n")
	if far_shift is not None:
		pixels = list(tex.getdata())
		file_out.write(".far_data = " + name + ("_far_data" if far_shift else "_data") + ",\n")
		file_out.write(".far_shift = " + str(far_shift) + ",\n")
		file_out.write(".far_color = " + str(round(sum(pixels) / len(pixels))) + ",\n")
	file_out.write("};\n")

def write_bounds(file_out, vertices_name, vertices, scale, z_mul=1):
	"""Bounding box of the model, same values as L3_computeModelBounds gives"""
	if len(vertices) == 0:
		lo = [0, 0, 0]
		hi = [0, 0, 0]
	else:
		lo = [min(int(v[k] * scale) for v in vertices) for k in range(3)]
		hi = [max(int(v[k] * scale) for v in vertices) for k in range(3)]
	if z_mul < 0:
		lo[2], hi[2] = -hi[2], -lo[2]
	center = [lo[k] + (hi[k] - lo[k]) // 2 for k in range(3)]
	half = [(hi[k] - lo[k]) // 2 + 1 for k in range(3)]
	file_out.write("static const L3_Bounds " + vertices_name + "_bounds = {\n")
	file_out.write(".center = {.x = " + str(center[0]) + ", .y = " + str(center[1]) + ", .z = " + str(center[2]) + "},\n")
	file_out.write(".half = {.x = " + str(half[0]) + ", .y = " + str(half[1]) + ", .z = " + str(half[2]) + "},\n")
	file_out.write("};\n")

def write_vertices(file_out, vertices_name, vertices, scale, z_mul=1):
	file_out.write("static const L3_Unit " + vertices_name + "[] = {\n")
	for vertex in vertices:
		x = int(vertex[0] * scale)
		y = int(vertex[1] * scale)
		z = z_mul * int(vertex[2] * scale)
		file_out.write(str(x) + "," + str(y) + "," + str(z) + ",\n")
	file_out.write("};\n")

def write_indexes(file_out, index_name, faces):
	file_out.write("static const L3_Index " + index_name + "[] = {\n")
	for face in faces:
		file_out.write(str(face.vertice_indexes[0]) + ", " + str(face.vertice_indexes[1]) + ", " + str(face.vertice_indexes[2]) + ",\n")
	file_out.write("};\n")

def write_model_textures(file_out, textures_name, texture_names):
	"""Textures of a model, None for a material without one"""
	file_out.write("static const L3_Texture *" + textures_name + "[] = {\n")
	for name in texture_names:
		if name is None:
			file_out.write("0,\n")
		else:
			file_out.write("&" + name + ",\n")
	file_out.write("};\n")

def write_texture_indexes(file_out, texindex_name, faces):
	file_out.write("static const L3_Index " + texindex_name + "[] = {\n")
	for face in faces:
		if face.material_index is None:
			file_out.write(str(-1) + ",")
		else:
			file_out.write(str(face.material_index) + ",")
	file_out.write("};\n")

def write_uvs(file_out, uv_name, faces, texture_sizes):
	"""texture_sizes: (width, height) for each material"""
	file_out.write("static const L3_Unit " + uv_name + "[] = {\n")
	for face in faces:
		if face.material_index is None:
			file_out.write(str(0) + ", " + str(0) + ",\n")
			file_out.write(str(0) + ", " + str(0) + ",\n")
			file_out.write(str(0) + ", " + str(0) + ",\n")
		else:
			texture_width, texture_height = texture_sizes[face.material_index]
			# with fix for UV being the wrong way for some reason
			for uv in face.uv:
				file_out.write(str(int(uv[0] * texture_width * MUL_UV)) + ", " + str(int(texture_height * MUL_UV - uv[1] * texture_height * MUL_UV)) + ",\n")
	file_out.write("};\n")

def has_normals(faces):
	return faces[-1].normals[0] is not None

def write_normals(file_out, normals_name, normals, z_mul=1):
	"""normals: one for each face"""
	file_out.write("static const L3_Unit " + normals_name + "[] = {\n")
	for normal in normals:
		file_out.write(str(normal[0]) + " * L3_F, " + str(normal[1]) + " * L3_F, " + str(z_mul * normal[2]) + " * L3_F,\n")
	file_out.write("};\n")

def write_model(file_out, model_name, vertices_name, index_name, triangle_count, vertex_count,
		bounds_name=None, textures_name="NULL", uv_name="NULL", texindex_name="NULL", normals_name="NULL"):
	file_out.write("static const L3_Model3D " + model_name + " = {\n")
	file_out.write(".vertices = " + vertices_name + ",\n")
	if bounds_name is not None:
		file_out.write(".bounds = &" + bounds_name + ",\n")
	file_out.write(".triangleCount = " + str(triangle_count) + ",\n")
	file_out.write(".vertexCount = " + str(vertex_count) + ",\n")
	file_out.write(".triangles = " + index_name + ",\n")
	file_out.write(".triangleTextures = " + textures_name + ",\n")
	file_out.write(".triangleUVs = " + uv_name + ",\n")
	file_out.write(".triangleTextureIndex = " + texindex_name + ",\n")
	file_out.write(".triangleNormals = " + normals_name + ",\n")
	file_out.write("};\n")

def write_default_transform(file_out, translation_y="0"):
	file_out.write(".transform.scale.x = L3_F,\n")
	file_out.write(".transform.scale.y = L3_F,\n")
	file_out.write(".transform.scale.z = L3_F,\n")
	file_out.write(".transform.scale.w = 0,\n")
	file_out.write(".transform.translation.x = 0,\n")
	file_out.write(".transform.translation.y = " + translation_y + ",\n")
	file_out.write(".transform.translation.z = 0,\n")
	file_out.write(".transform.translation.w = L3_F,\n")
	file_out.write(".transform.rotation.x = 0,\n")
	file_out.write(".transform.rotation.y = 0,\n")
	file_out.write(".transform.rotation.z = 0,\n")
	file_out.write(".transform.rotation.w = L3_F,\n")

def write_model_object(file_out, name, model_name, backface, visible, solid_color):
	file_out.write("static const L3_Object " + name + " = {\n")
	write_default_transform(file_out)
	file_out.write(".config.backfaceCulling = " + str(backface) + ",\n")
	file_out.write(".config.visible = " + visible + ",\n")
	file_out.write(".solid_color = " + solid_color + ",\n")
	file_out.write(".model = &" + model_name + ",\n")
	file_out.write("};\n")

def write_map(file_out, name, objects):
	"""objects: content of the .json of the map"""
	for index, obj in enumerate(objects):
		if "transparency" in obj:
			file_out.write("static const L3_Billboard " + name + "_billboard_" + str(index) + " = {\n")
			file_out.write("\t.texture = &" + obj["visual_i"] + "_b_texture,\n")
			file_out.write("\t.scale = 512,\n")
			file_out.write("\t.transparency.transparency = " + str(obj["transparency"]) + ",\n")
			file_out.write("\t.transparency.transparency_threshold = " + str(obj["transparency_threshold"]) + ",\n")
			file_out.write("};\n")
	file_out.write("static const Engine_Object " + name + "[] = {\n")
	for index, obj in enumerate(objects):
		file_out.write("\t{\n")
		file_out.write("\t\t.visual.transform.scale.x = " + str(obj["transform"]["scale"]["x"]) + ",\n")
		file_out.write("\t\t.visual.transform.scale.y = " + str(obj["transform"]["scale"]["y"]) + ",\n")
		file_out.write("\t\t.visual.transform.scale.z = " + str(obj["transform"]["scale"]["z"]) + ",\n")
		file_out.write("\t\t.visual.transform.scale.w = " + str(obj["transform"]["scale"]["w"]) + ",\n")
		file_out.write("\t\t.visual.transform.translation.x = " + str(obj["transform"]["translation"]["x"]) + ",\n")
		file_out.write("\t\t.visual.transform.translation.y = " + str(obj["transform"]["translation"]["y"]) + ",\n")
		file_out.write("\t\t.visual.transform.translation.z = " + str(obj["transform"]["translation"]["z"]) + ",\n")
		file_out.write("\t\t.visual.transform.translation.w = " + str(obj["transform"]["translation"]["w"]) + ",\n")
		file_out.write("\t\t.visual.transform.rotation.x = " + str(obj["transform"]["rotation"]["x"]) + ",\n")
		file_out.write("\t\t.visual.transform.rotation.y = " + str(obj["transform"]["rotation"]["y"]) + ",\n")
		file_out.write("\t\t.visual.transform.rotation.z = " + str(obj["transform"]["rotation"]["z"]) + ",\n")
		file_out.write("\t\t.visual.transform.rotation.w = " + str(obj["transform"]["rotation"]["w"]) + ",\n")
		file_out.write("\t\t.visual.config.backfaceCulling = " + str(obj["backfaceCulling"]) + ",\n")
		file_out.write("\t\t.visual.solid_color = " + str(obj["solid_color"]) + ",\n")
		file_out.write("\t\t.visual.config.visible = " + str(obj["visible"]) + ",\n")
		if "transparency" in obj:
			file_out.write("\t\t.visual.billboard = &" + name + "_billboard_" + str(index) + ",\n")
		elif obj["visible"] & L3_VISIBLE_BILLBOARD:
			file_out.write("\t\t.visual.billboard = &" + str(obj["visual_i"]) + "_b_billboard,\n")
		elif obj["visual_i"]:
			file_out.write("\t\t.visual.model = &" + str(obj["visual_i"]) + ",\n")
		file_out.write("\t\t.visual_type = " + str(obj["visual_type"]) + ",\n")
		file_out.write("\t\t.view_range = " + str(obj["view_range"]) + ",\n")
		if len(obj["collisions"]) > 0:
			file_out.write("\t\t.collisions = &" + str(obj["collisions"]) + ",\n")
		else:
			file_out.write("\t\t.collisions = 0,\n")
		file_out.write("\t\t.process = 0,\n")
		file_out.write("\t\t.data = 0,\n")
		file_out.write("\t},\n")
	file_out.write("};\n")
