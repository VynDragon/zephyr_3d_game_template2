"""
Place the models and billboards of a data folder in a Blender scene, with lights and
decals, and export the scene as a map.

The models come from the .json files of the data folder and the .obj files they name,
like in generate_objects.py. The .blend files the models were made in are not used.

- Billboards always face the camera in the engine, whatever their rotation here.
- Decals are projected in their box along local Y, from the side showing the texture, on
the models with Decals on.
- Lights reach as far as their diamond, on the models with a LIGHTED_ light. The engine
only looks at the center of each triangle, or its corners with LIGHTED_PIXEL: the diamond
has to go over these to light a large triangle.

In Blender, run this script (or install it as an add-on) to get the "L3" tab in the sidebar.
Without the interface:

	blender -b SCENE.blend --python-exit-code 1 --python l3_map.py -- --data DATA --out SCENE.json
"""

bl_info = {
	"name": "L3 map",
	"blender": (5, 0, 0),
	"category": "Import-Export",
}

import argparse
import json
import re
import sys
from math import pi
from pathlib import Path

import bpy
from bpy.props import BoolProperty, EnumProperty, IntProperty, StringProperty
from bpy_extras.io_utils import ExportHelper
from mathutils import Matrix

UNITS = 512

VISUAL_MODEL = 2
VISUAL_BILLBOARD = 3
VISUAL_LIGHT = 4
VISUAL_DECAL = 5
VISIBLE_BILLBOARD = 1 << 0
VISIBLE_BILLBOARD_ZSLOW = 1 << 1
VISIBLE_TEXTURED = 1 << 1
VISIBLE_SOLID = 1 << 3
VISIBLE_DECALS = 1 << 9
LIGHTS = {
	"NONE": 0,
	"LIGHTED_PIXEL": 1 << 10,
	"LIGHTED_TRIANGLE": 1 << 11,
	"THRESLIGHT": 1 << 12,
	"NORMALDIFF": 1 << 13,
	"DISTANCELIGHT": 1 << 14,
	"NORMALLIGHT": 1 << 15,
}
# Width in meters of a billboard pixel, at scale 1
BILLBOARD_PIXEL = 1 / 16

LIGHT_ITEMS = [(light, light, "") for light in LIGHTS]

# Properties the previous export scripts set
OLD_PROPERTIES = ("visual_type", "view_range", "backfaceCulling", "visible", "solid_color", "visual_i", "collisions")

def read_models(data):
	"""Models of the data folder: {name in the generated C: its .json}"""
	models = {}
	for path in sorted(data.glob("**/*.json")):
		config = json.loads(path.read_text())
		if config.get("model_path") != None and config.get("model") != None:
			models["_".join(path.relative_to(data).with_suffix("").parts)] = config
	if not models:
		raise Exception("No model in {}".format(data))
	return models

def read_billboards(data):
	"""Billboards of the data folder: {name in the generated C: its .json}"""
	billboards = {}
	for path in sorted(data.glob("**/*.json")):
		config = json.loads(path.read_text())
		if config.get("billboard_path") != None:
			billboards["_".join(path.relative_to(data).with_suffix("").parts)] = config
	return billboards

def object_kind(obj):
	"""What an object is exported as, None if it is not"""
	if obj.type == "EMPTY" and obj.l3_light_source:
		return "LIGHT"
	if obj.type != "MESH":
		return None
	if "l3_light" in obj.data:
		return "LIGHT"
	if "l3_billboard" in obj.data:
		return "BILLBOARD"
	if "l3_decal" in obj.data:
		return "DECAL"
	return "MODEL"

def model_textures(config):
	return config.get("textures") or ([config["texture"]] if config.get("texture") else [])

def model_name(obj, models):
	"""Model an object shows, None if it is not one of the data folder"""
	if "l3_model" in obj.data:
		return obj.data["l3_model"] if obj.data["l3_model"] in models else None
	# Not placed by this script: go by the name, "rocket_0.001" is local_level/rocket_0.json
	stem = re.sub(r"\.\d+$", "", obj.name)
	found = [name for name, config in models.items() if Path(config["model"]).stem == stem]
	return found[0] if len(found) == 1 else None

def get_material(data, texture):
	name = "L3 " + (texture or "no texture")
	material = bpy.data.materials.get(name)
	if material is not None:
		return material
	material = bpy.data.materials.new(name)
	if texture:
		config = json.loads((data / Path(texture).with_suffix(".json")).read_text())
		nodes = material.node_tree.nodes
		image_node = nodes.new("ShaderNodeTexImage")
		image_node.image = bpy.data.images.load(str(data / config["texture_path"]), check_existing=True)
		shader = next(node for node in nodes if node.type == "BSDF_PRINCIPLED")
		material.node_tree.links.new(image_node.outputs["Color"], shader.inputs["Base Color"])
	return material

def load_mesh(data, name, config):
	"""Mesh made from the .obj of a model, with the textures its .json gives"""
	old_materials = set(bpy.data.materials)
	bpy.ops.wm.obj_import(filepath=str(data / config["model_path"]), forward_axis="NEGATIVE_Z", up_axis="Y")
	imported = bpy.context.selected_objects
	if len(imported) != 1:
		raise Exception("{}: {} objects in the obj file, need 1".format(name, len(imported)))
	mesh = imported[0].data
	mesh.transform(imported[0].matrix_world)
	bpy.data.objects.remove(imported[0])

	textures = model_textures(config)
	if textures:
		if len(textures) != len(mesh.materials):
			raise Exception("{}: {} textures for {} materials".format(name, len(textures), len(mesh.materials)))
		for index, texture in enumerate(textures):
			mesh.materials[index] = get_material(data, texture)
	for material in set(bpy.data.materials) - old_materials:
		if material.users == 0:
			bpy.data.materials.remove(material)

	mesh.name = name
	mesh["l3_model"] = name
	return mesh

def transparency_socket(material, prop):
	"""Value of the .json, or of the object if it has its own transparency, from 0 to 1"""
	nodes = material.node_tree.nodes
	links = material.node_tree.links
	# json value + own * (object value - json value), the json value is kept in the mesh
	mix = nodes.new("ShaderNodeMapRange")
	for attribute, input_name in (("l3_own_transparency", "Value"), (prop + "_json", "To Min"), (prop, "To Max")):
		node = nodes.new("ShaderNodeAttribute")
		node.attribute_type = "OBJECT"
		node.attribute_name = attribute
		links.new(node.outputs["Fac"], mix.inputs[input_name])
	scaled = nodes.new("ShaderNodeMath")
	scaled.operation = "DIVIDE"
	scaled.inputs[1].default_value = 255
	links.new(mix.outputs["Result"], scaled.inputs[0])
	return scaled.outputs[0]

def get_billboard_material(data, name, config):
	"""An existing material is never changed, to keep what was edited in Blender"""
	material = bpy.data.materials.get("L3 billboard " + name)
	if material is not None:
		return material
	material = bpy.data.materials.new("L3 billboard " + name)
	nodes = material.node_tree.nodes
	links = material.node_tree.links
	nodes.clear()
	image_node = nodes.new("ShaderNodeTexImage")
	image_node.image = bpy.data.images.load(str(data / config["billboard_path"]), check_existing=True)
	# Pixels over the threshold are drawn, blended by the transparency
	drawn = nodes.new("ShaderNodeMath")
	drawn.operation = "GREATER_THAN"
	alpha = nodes.new("ShaderNodeMath")
	alpha.operation = "MULTIPLY"
	shader = nodes.new("ShaderNodeBsdfPrincipled")
	output = nodes.new("ShaderNodeOutputMaterial")
	# The engine compares the values of the image file, close to a gamma of 2.2
	gamma = nodes.new("ShaderNodeGamma")
	gamma.inputs["Gamma"].default_value = 1 / 2.2
	links.new(image_node.outputs["Color"], gamma.inputs["Color"])
	links.new(gamma.outputs["Color"], drawn.inputs[0])
	links.new(transparency_socket(material, "l3_transparency_threshold"), drawn.inputs[1])
	links.new(transparency_socket(material, "l3_transparency"), alpha.inputs[1])
	links.new(drawn.outputs[0], alpha.inputs[0])
	links.new(image_node.outputs["Color"], shader.inputs["Base Color"])
	links.new(alpha.outputs[0], shader.inputs["Alpha"])
	links.new(shader.outputs[0], output.inputs["Surface"])
	return material

def update_billboard_mesh(mesh, data, name, config, is_decal):
	"""Quad with the texture facing the front view, for a decal it is a side of its box"""
	if is_decal:
		half_x = half_z = half_y = 0.5
	else:
		half_x = config["width"] * BILLBOARD_PIXEL / 2
		half_z = config["height"] * BILLBOARD_PIXEL / 2
		half_y = 0
	corners = ((-1, -1), (1, -1), (1, 1), (-1, 1))
	vertices = [(x * half_x, -half_y, z * half_z) for x, z in corners]
	edges = []
	if is_decal:
		vertices += [(x * half_x, half_y, z * half_z) for x, z in corners]
		edges = [(4, 5), (5, 6), (6, 7), (7, 4), (0, 4), (1, 5), (2, 6), (3, 7)]
		# Arrow along the projection
		vertices += [(0, -half_y, 0), (0, half_y, 0), (-0.1, 0.3, 0), (0.1, 0.3, 0), (0, 0.3, -0.1), (0, 0.3, 0.1)]
		edges += [(8, 9), (9, 10), (9, 11), (9, 12), (9, 13)]
	mesh.clear_geometry()
	mesh.from_pydata(vertices, edges, [(0, 1, 2, 3)])
	uv_layer = mesh.uv_layers.new(name="UVMap")
	for index, (x, z) in enumerate(corners):
		uv_layer.data[index].uv = ((x + 1) / 2, (z + 1) / 2)
	if not any(mesh.materials):
		mesh.materials.clear()
		mesh.materials.append(get_billboard_material(data, name, config))
	mesh["l3_transparency_json"] = config.get("transparency", 255)
	mesh["l3_transparency_threshold_json"] = config.get("transparency_threshold", 0)
	mesh["l3_decal" if is_decal else "l3_billboard"] = name

def get_billboard_mesh(data, name, config, is_decal):
	key = "l3_decal" if is_decal else "l3_billboard"
	mesh = next((mesh for mesh in bpy.data.meshes if mesh.get(key) == name), None)
	if mesh is None:
		mesh = bpy.data.meshes.new(name + ("_decal" if is_decal else ""))
		update_billboard_mesh(mesh, data, name, config, is_decal)
	return mesh

def add_billboard(scene, data, name, is_decal):
	mesh = get_billboard_mesh(data, name, read_billboards(data)[name], is_decal)
	obj = add_object(scene, mesh.name, mesh)
	obj.show_wire = is_decal

def add_light(scene, data):
	mesh = next((mesh for mesh in bpy.data.meshes if "l3_light" in mesh), None)
	if mesh is None:
		# The engine adds the distances on the three axes: the limit is a diamond
		mesh = bpy.data.meshes.new("L3 light")
		vertices = [(1, 0, 0), (0, 1, 0), (-1, 0, 0), (0, -1, 0), (0, 0, 1), (0, 0, -1)]
		edges = [(side, (side + 1) % 4) for side in range(4)] + [(side, end) for side in range(4) for end in (4, 5)]
		mesh.from_pydata(vertices, edges, [])
		mesh["l3_light"] = True
	obj = add_object(scene, mesh.name, mesh)
	obj.lock_rotation = (True, True, True)
	obj.l3_solid_color = 255

def take_old_properties(obj):
	if "visual_i" in obj:
		obj.l3_solid_color = obj.get("solid_color", obj.l3_solid_color)
		obj.l3_view_range = obj.get("view_range", obj.l3_view_range)
		for name in OLD_PROPERTIES:
			if name in obj:
				del obj[name]

def update_models(scene, data):
	"""Reload the models and billboards of the scene from the data folder, also replaces appended copies"""
	models = read_models(data)
	meshes = {}
	selected = bpy.context.selected_objects
	for obj in [obj for obj in scene.objects if object_kind(obj) == "MODEL"]:
		name = model_name(obj, models)
		if name is None:
			continue
		if name not in meshes:
			meshes[name] = load_mesh(data, name, models[name])
		old_mesh = obj.data
		obj.data = meshes[name]
		# Already applied in the .obj
		obj.modifiers.clear()
		take_old_properties(obj)
		if old_mesh.users == 0:
			bpy.data.meshes.remove(old_mesh)
	for name, mesh in meshes.items():
		mesh.name = name
	billboards = read_billboards(data)
	for mesh in bpy.data.meshes:
		name = mesh.get("l3_billboard") or mesh.get("l3_decal")
		if name in billboards:
			update_billboard_mesh(mesh, data, name, billboards[name], "l3_decal" in mesh)
	for obj in selected:
		obj.select_set(True)
	return len(meshes)

def get_mesh(data, name, config):
	mesh = next((mesh for mesh in bpy.data.meshes if mesh.get("l3_model") == name), None)
	return mesh or load_mesh(data, name, config)

def add_object(scene, name, mesh):
	"""Add and select an object at the 3D cursor"""
	bpy.ops.object.select_all(action="DESELECT")
	obj = bpy.data.objects.new(name, mesh)
	bpy.context.collection.objects.link(obj)
	obj.location = scene.cursor.location
	obj.select_set(True)
	bpy.context.view_layer.objects.active = obj
	return obj

def add_model(scene, data, name):
	add_object(scene, name, get_mesh(data, name, read_models(data)[name]))

def add_all(scene, data):
	"""Lay out everything from the 3D cursor in a collection of its own: one row for each
	folder of models, one for the billboards and one for the decals"""
	rows = {}
	for name, config in read_models(data).items():
		rows.setdefault(Path(config["model"]).parent, []).append(get_mesh(data, name, config))
	for is_decal in (False, True):
		for name, config in read_billboards(data).items():
			rows.setdefault(is_decal, []).append(get_billboard_mesh(data, name, config, is_decal))
	collection = bpy.data.collections.new("L3 data")
	scene.collection.children.link(collection)
	y = scene.cursor.location.y
	for meshes in rows.values():
		x = scene.cursor.location.x
		corners = {mesh: [vertex.co for vertex in mesh.vertices] for mesh in meshes}
		y -= min(corner.y for mesh in meshes for corner in corners[mesh])
		for mesh in meshes:
			obj = bpy.data.objects.new(mesh.name, mesh)
			obj.show_wire = "l3_decal" in mesh
			collection.objects.link(obj)
			left = min(corner.x for corner in corners[mesh])
			right = max(corner.x for corner in corners[mesh])
			obj.location = (x - left, y, scene.cursor.location.z)
			x += right - left + 1
		y += max(corner.y for mesh in meshes for corner in corners[mesh]) + 1
	return len(collection.objects)

def export_transform(matrix):
	"""L3 swaps Y and Z, and rotates by Z, X then Y: this is the YXZ order of Blender"""
	location, rotation, scale = matrix.decompose()
	rebuilt = Matrix.LocRotScale(location, rotation, scale)
	if max(abs(rebuilt[row][column] - matrix[row][column]) for row in range(3) for column in range(3)) > 0.001:
		raise Exception("sheared by its parents, apply their scale")
	if min(scale) <= 0:
		raise Exception("mirrored, apply its scale")
	euler = rotation.to_euler("YXZ")
	turn = UNITS / (2 * pi)
	return {
		"translation": {"x": round(location.x * UNITS), "y": round(location.z * UNITS), "z": round(location.y * UNITS), "w": UNITS},
		"rotation": {"x": round(euler.x * turn), "y": round(euler.z * turn), "z": round(euler.y * turn), "w": UNITS},
		"scale": {"x": round(scale.x * UNITS), "y": round(scale.z * UNITS), "z": round(scale.y * UNITS), "w": 0},
	}

def export_visual(scene, obj, models, billboards):
	"""What depends on the kind of object"""
	kind = object_kind(obj)
	if kind == "LIGHT":
		return {"visual_type": VISUAL_LIGHT, "visible": 0, "visual_i": "", "collisions": ""}
	if kind in ("BILLBOARD", "DECAL"):
		name = obj.data.get("l3_billboard") or obj.data.get("l3_decal")
		if name not in billboards:
			raise Exception("not in the data folder")
		visible = VISIBLE_BILLBOARD
		if kind == "BILLBOARD" and obj.l3_pixel_depth:
			visible |= VISIBLE_BILLBOARD_ZSLOW
		visual = {"visual_type": VISUAL_DECAL if kind == "DECAL" else VISUAL_BILLBOARD,
			  "visible": visible, "visual_i": name, "collisions": ""}
		if obj.l3_own_transparency:
			visual["transparency"] = obj.l3_transparency
			visual["transparency_threshold"] = obj.l3_transparency_threshold
		return visual
	name = model_name(obj, models)
	if name is None:
		raise Exception("not in the data folder")
	visible = VISIBLE_TEXTURED if model_textures(models[name]) else VISIBLE_SOLID
	visible |= LIGHTS[scene.l3_light if obj.l3_light == "SCENE" else obj.l3_light]
	if obj.l3_decals:
		visible |= VISIBLE_DECALS
	return {"visual_type": VISUAL_MODEL, "visible": visible, "visual_i": name,
		"collisions": name + "_object_collisions" if models[name].get("col") != None else ""}

def export_map(scene, data, out_path):
	models = read_models(data)
	billboards = read_billboards(data)
	entries = []
	problems = []
	for obj in scene.objects:
		take_old_properties(obj)
	# Instances of collections included
	for instance in bpy.context.evaluated_depsgraph_get().object_instances:
		obj = instance.object.original
		if object_kind(obj) is None or not obj.l3_export:
			continue
		try:
			visual = export_visual(scene, obj, models, billboards)
			transform = export_transform(instance.matrix_world)
		except Exception as error:
			problems.append("{}: {}".format(obj.name, error))
			continue
		entries.append((obj.name, {
			**visual,
			"view_range": obj.l3_view_range,
			"backfaceCulling": int(obj.l3_culling),
			"solid_color": obj.l3_solid_color,
			"transform": transform,
		}))
	if problems:
		raise Exception("Fix these or untick their Export:\n" + "\n".join(sorted(set(problems))))
	entries.sort(key=lambda entry: entry[0])
	Path(out_path).write_text(json.dumps([entry[1] for entry in entries], indent=4) + "\n")
	return len(entries)

def data_folder(scene):
	return Path(bpy.path.abspath(scene.l3_data_path)).resolve()

# Blender needs a reference to the strings of a dynamic enum
model_items = []
billboard_items = []

def list_models(self, context):
	model_items[:] = [(name, name, "") for name in read_models(data_folder(context.scene))]
	return model_items

def list_billboards(self, context):
	billboard_items[:] = [(name, name, "") for name in read_billboards(data_folder(context.scene))]
	return billboard_items

class L3Operator(bpy.types.Operator):
	bl_options = {"REGISTER", "UNDO"}

	def execute(self, context):
		if context.mode != "OBJECT":
			bpy.ops.object.mode_set(mode="OBJECT")
		try:
			self.report({"INFO"}, self.run(context.scene, data_folder(context.scene)))
		except Exception as error:
			self.report({"ERROR"}, str(error))
			return {"CANCELLED"}
		return {"FINISHED"}

class L3_OT_add_model(L3Operator):
	bl_idname = "l3.add_model"
	bl_label = "Add model"
	bl_description = "Add a model of the data folder at the 3D cursor"
	bl_property = "model"

	model: EnumProperty(name="Model", items=list_models)

	def invoke(self, context, event):
		context.window_manager.invoke_search_popup(self)
		return {"RUNNING_MODAL"}

	def run(self, scene, data):
		add_model(scene, data, self.model)
		return "Added " + self.model

class L3_OT_add_all(L3Operator):
	bl_idname = "l3.add_all"
	bl_label = "Add all"
	bl_description = "Add all the models, billboards and decals of the data folder from the 3D cursor, in a new collection"

	def run(self, scene, data):
		return "Added {} objects".format(add_all(scene, data))

class L3_OT_add_billboard(L3Operator):
	bl_idname = "l3.add_billboard"
	bl_label = "Add billboard"
	bl_description = "Add a billboard of the data folder at the 3D cursor"
	bl_property = "billboard"

	billboard: EnumProperty(name="Billboard", items=list_billboards)

	def invoke(self, context, event):
		context.window_manager.invoke_search_popup(self)
		return {"RUNNING_MODAL"}

	def run(self, scene, data):
		add_billboard(scene, data, self.billboard, False)
		return "Added " + self.billboard

class L3_OT_add_decal(L3Operator):
	bl_idname = "l3.add_decal"
	bl_label = "Add decal"
	bl_description = "Add a decal at the 3D cursor, with the texture of a billboard of the data folder"
	bl_property = "billboard"

	billboard: EnumProperty(name="Billboard", items=list_billboards)

	def invoke(self, context, event):
		context.window_manager.invoke_search_popup(self)
		return {"RUNNING_MODAL"}

	def run(self, scene, data):
		add_billboard(scene, data, self.billboard, True)
		return "Added " + self.billboard

class L3_OT_add_light(L3Operator):
	bl_idname = "l3.add_light"
	bl_label = "Add light"
	bl_description = "Add a light at the 3D cursor. Scale it to set how far it reaches"

	def run(self, scene, data):
		add_light(scene, data)
		return "Added a light"

class L3_OT_update_models(L3Operator):
	bl_idname = "l3.update_models"
	bl_label = "Update models"
	bl_description = "Reload the models and billboards from the data folder. Objects appended from another file are replaced by the model with their name"

	def run(self, scene, data):
		return "{} models updated".format(update_models(scene, data))

class L3_OT_export_map(L3Operator, ExportHelper):
	bl_idname = "l3.export_map"
	bl_label = "Export map"
	bl_description = "Write the map to a .json file"

	filename_ext = ".json"
	filter_glob: StringProperty(default="*.json", options={"HIDDEN"})

	def run(self, scene, data):
		return "{} objects in {}".format(export_map(scene, data, self.filepath), self.filepath)

class L3_PT_map(bpy.types.Panel):
	bl_label = "L3 map"
	bl_space_type = "VIEW_3D"
	bl_region_type = "UI"
	bl_category = "L3"

	def draw(self, context):
		layout = self.layout
		layout.prop(context.scene, "l3_data_path")
		layout.prop(context.scene, "l3_light")
		layout.operator(L3_OT_add_model.bl_idname)
		layout.operator(L3_OT_add_billboard.bl_idname)
		layout.operator(L3_OT_add_decal.bl_idname)
		layout.operator(L3_OT_add_light.bl_idname)
		layout.operator(L3_OT_add_all.bl_idname)
		layout.operator(L3_OT_update_models.bl_idname)
		layout.operator(L3_OT_export_map.bl_idname)
		obj = context.object
		kind = object_kind(obj) if obj is not None else None
		if kind is not None:
			box = layout.box()
			box.label(text=obj.name + ": " + kind.lower())
			for name in KIND_PROPERTIES[kind]:
				box.prop(obj, name)

OBJECT_PROPERTIES = {
	"l3_export": BoolProperty(name="Export", default=True),
	"l3_light": EnumProperty(name="Light", items=[("SCENE", "Same as scene", "")] + LIGHT_ITEMS),
	"l3_decals": BoolProperty(name="Decals"),
	"l3_solid_color": IntProperty(name="Solid color", default=128, min=0, max=255),
	"l3_culling": EnumProperty(name="Culling", items=[("0", "None", ""), ("1", "Clockwise", ""), ("2", "Counter clockwise", "")], default="2"),
	"l3_view_range": IntProperty(name="View range", default=131072, min=0),
	"l3_pixel_depth": BoolProperty(name="Depth test each pixel", description="Slower. If off, only the center is tested"),
	"l3_own_transparency": BoolProperty(name="Own transparency", description="Use the values below and not the ones of the billboard's .json"),
	"l3_transparency": IntProperty(name="Transparency", description="0 (invisible) to 255 (opaque)", default=255, min=0, max=255),
	"l3_transparency_threshold": IntProperty(name="Threshold", description="Pixels of this color or darker are not drawn", default=0, min=0, max=255),
	"l3_light_source": BoolProperty(name="Light source"),
}
# Shown for each kind of object
KIND_PROPERTIES = {
	"MODEL": ("l3_export", "l3_light", "l3_decals", "l3_solid_color", "l3_culling", "l3_view_range"),
	"BILLBOARD": ("l3_export", "l3_own_transparency", "l3_transparency", "l3_transparency_threshold", "l3_pixel_depth", "l3_view_range"),
	"DECAL": ("l3_export", "l3_own_transparency", "l3_transparency", "l3_transparency_threshold", "l3_view_range"),
	"LIGHT": ("l3_export", "l3_solid_color", "l3_view_range"),
}
SCENE_PROPERTIES = {
	"l3_data_path": StringProperty(name="Data", subtype="DIR_PATH", default="//../../../data"),
	"l3_light": EnumProperty(name="Light", items=LIGHT_ITEMS),
}
CLASSES = (L3_OT_add_model, L3_OT_add_billboard, L3_OT_add_decal, L3_OT_add_light, L3_OT_add_all,
	   L3_OT_update_models, L3_OT_export_map, L3_PT_map)

def register():
	for name, prop in OBJECT_PROPERTIES.items():
		setattr(bpy.types.Object, name, prop)
	for name, prop in SCENE_PROPERTIES.items():
		setattr(bpy.types.Scene, name, prop)
	for cls in CLASSES:
		bpy.utils.register_class(cls)

def unregister():
	for cls in reversed(CLASSES):
		bpy.utils.unregister_class(cls)
	for name in OBJECT_PROPERTIES:
		delattr(bpy.types.Object, name)
	for name in SCENE_PROPERTIES:
		delattr(bpy.types.Scene, name)

if __name__ == "__main__":
	register()
	if "--" in sys.argv:
		parser = argparse.ArgumentParser(prog="l3_map")
		parser.add_argument("--data", required=True, type=Path)
		parser.add_argument("--out", required=True, type=Path)
		args = parser.parse_args(sys.argv[sys.argv.index("--") + 1:])
		print("{} objects in {}".format(export_map(bpy.context.scene, args.data.resolve(), args.out), args.out))
