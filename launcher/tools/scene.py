"""Builds the room in Blender and renders it with Cycles.

    blender -b --factory-startup --python tools/scene.py -- <assets dir> <out dir> [preview]

Writes into <out dir>:
  room-back.png    everything: the wall at night lit by a lamp off to the left, the
                   TV (its screen left black), the TV stand and the props
  room-front.png   the same picture below the shelf's front edge, clear above it,
                   drawn over the bottom of the game cases
  layout.js        where the TV screen and the shelf floor land in the
                   1920x1080 stage, for the QML to place the live parts

Units are metres; X runs right, Y away from the camera, Z up. A real Switch 2
case (17 cm tall) is the yardstick the room is built around. The furniture,
TV and plants come from the Stylized Home Interior Kit (Cratial 3D, bought
from Superhive; path in SCENE_KIT); wall, floor, daylight and the picture
frames are CC0 from Poly Haven (tools/fetch-assets.py).
"""

import math
import os
import sys

import bpy
from bpy_extras.object_utils import world_to_camera_view
from mathutils import Euler, Vector

argv = sys.argv[sys.argv.index("--") + 1:]
ASSETS, OUT = argv[0], argv[1]
PREVIEW = len(argv) > 2 and argv[2] in ("preview", "hd")
HD = len(argv) > 2 and argv[2] == "hd"     # 1920x1080 check of the final look
STAGE_W, STAGE_H = 1920, 1080

# ------------------------------------------------------------- dimensions

KIT = os.environ.get("SCENE_KIT", os.path.join(   # default: the art folder beside this repository
    os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))),
    "gameshelf-art", "stylized-kit", "Stylized_Interior_Kit.blend"))

# The kit's furniture is shrunk so its open shelf is a snug home for the
# 17 cm cases (its upper compartment becomes ~21.5 cm tall).
KIT_SCALE = 0.78
STAND_FRONT = -0.03       # front of the TV stand (kit Shelving_Unit_02)
CASE_SET_BACK = 0.030     # cases stand this far behind the shelf's front edge
CASE_H = 0.17
WALL_Y = 0.40
CASES_X = 0.0             # middle of the row of cases

# Camera: 50 mm lens, aimed level; framed so the front of the stand spans
# STAND_FILL of the 1920x1080 stage's width and the shelf floor lands at
# y = FLOOR_PX. The TV (the kit's 16:9 shape) is then sized to fill the height
# left above the stand, up to y = TOP_PX, then stretched TV_STRETCH wider.
LENS, SENSOR = 50.0, 36.0
STAND_FILL = 0.75
TV_STRETCH = 1.35         # the TV is this much wider than the kit's 16:9 set
FLOOR_PX, TOP_PX = 1040, 30

# Filled in by build() from the kit's actual geometry.
G = {}


# ------------------------------------------------------------- helpers

def clear():
    bpy.ops.wm.read_factory_settings(use_empty=True)


def link(obj, collection=None):
    (collection or bpy.context.scene.collection).objects.link(obj)
    return obj


def box(name, x0, x1, y0, y1, z0, z1, mat, bevel=0.0025, collection=None):
    mesh = bpy.data.meshes.new(name)
    sx, sy, sz = (x1 - x0) / 2, (y1 - y0) / 2, (z1 - z0) / 2
    verts = [(-sx, -sy, -sz), (sx, -sy, -sz), (sx, sy, -sz), (-sx, sy, -sz),
             (-sx, -sy, sz), (sx, -sy, sz), (sx, sy, sz), (-sx, sy, sz)]
    faces = [(0, 1, 2, 3), (4, 7, 6, 5), (0, 4, 5, 1), (1, 5, 6, 2), (2, 6, 7, 3), (3, 7, 4, 0)]
    mesh.from_pydata(verts, [], faces)
    mesh.materials.append(mat)
    obj = bpy.data.objects.new(name, mesh)
    obj.location = ((x0 + x1) / 2, (y0 + y1) / 2, (z0 + z1) / 2)
    if bevel > 0:
        mod = obj.modifiers.new("bevel", "BEVEL")
        mod.width = min(bevel, sx * 0.9, sy * 0.9, sz * 0.9)
        mod.segments = 3
        mod.limit_method = "NONE"
    for p in mesh.polygons:
        p.use_smooth = True
    return link(obj, collection)


def image(path, colour=True):
    img = bpy.data.images.load(path, check_existing=True)
    if not colour:
        img.colorspace_settings.name = "Non-Color"
    return img


def tex_path(asset, suffix):
    d = os.path.join(ASSETS, asset, "textures")
    for f in sorted(os.listdir(d)):
        if f.startswith(asset + "_" + suffix):
            return os.path.join(d, f)
    raise FileNotFoundError(asset + " " + suffix)


def pbr(name, asset, scale, tint=None, rotate=False, rough_mul=1.0, bump=0.08, colour_override=None, rough_override=None,
        soften=0.45, coat=0.35):
    """A material from a Poly Haven texture set, box-projected in object space
    so plain boxes need no UVs. rotate turns the grain 90 degrees.

    For the cartoon-realism look the texture is softened toward its tint
    (soften), the relief is kept faint, and wood gets a clear varnish coat."""
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    n, l = nt.nodes, nt.links
    bsdf = n["Principled BSDF"]
    coord = n.new("ShaderNodeTexCoord")
    mapping = n.new("ShaderNodeMapping")
    mapping.inputs["Scale"].default_value = (scale, scale, scale)
    if rotate:
        mapping.inputs["Rotation"].default_value = (0, math.radians(90), 0)
    l.new(coord.outputs["Object"], mapping.inputs["Vector"])

    def tex(path, colour):
        t = n.new("ShaderNodeTexImage")
        t.image = image(path, colour)
        t.projection = "BOX"
        t.projection_blend = 0.15
        l.new(mapping.outputs["Vector"], t.inputs["Vector"])
        return t

    if colour_override is None:
        diff = tex(tex_path(asset, "diff"), True)
        col = diff.outputs["Color"]
        if tint:
            mix = n.new("ShaderNodeMix")
            mix.data_type = "RGBA"
            mix.blend_type = "MULTIPLY"
            mix.inputs["Factor"].default_value = 1.0
            mix.inputs["B"].default_value = tint
            l.new(col, mix.inputs["A"])
            col = mix.outputs["Result"]
            # Calm the photographic detail: pull the texture toward one
            # flat colour, so the grain reads as a gentle pattern.
            flat = n.new("ShaderNodeMix")
            flat.data_type = "RGBA"
            flat.blend_type = "MIX"
            flat.inputs["Factor"].default_value = soften
            flat.inputs["B"].default_value = (tint[0] * 0.55, tint[1] * 0.40, tint[2] * 0.26, 1)
            l.new(col, flat.inputs["A"])
            col = flat.outputs["Result"]
        l.new(col, bsdf.inputs["Base Color"])
    else:
        bsdf.inputs["Base Color"].default_value = colour_override
    if rough_override is None:
        rough = tex(tex_path(asset, "rough"), False)
        mul = n.new("ShaderNodeMath")
        mul.operation = "MULTIPLY"
        mul.inputs[1].default_value = rough_mul
        l.new(rough.outputs["Color"], mul.inputs[0])
        l.new(mul.outputs[0], bsdf.inputs["Roughness"])
    else:
        bsdf.inputs["Roughness"].default_value = rough_override
    bsdf.inputs["Coat Weight"].default_value = coat
    bsdf.inputs["Coat Roughness"].default_value = 0.22
    # Relief from the displacement map as bump (cheaper and safe on boxes).
    try:
        disp = tex(tex_path(asset, "disp"), False)
        b = n.new("ShaderNodeBump")
        b.inputs["Strength"].default_value = bump
        b.inputs["Distance"].default_value = 0.002
        l.new(disp.outputs["Color"], b.inputs["Height"])
        l.new(b.outputs["Normal"], bsdf.inputs["Normal"])
    except FileNotFoundError:
        pass
    return m


def plain(name, colour, rough, metallic=0.0, coat=0.0):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    b = m.node_tree.nodes["Principled BSDF"]
    b.inputs["Base Color"].default_value = colour
    b.inputs["Roughness"].default_value = rough
    b.inputs["Metallic"].default_value = metallic
    b.inputs["Coat Weight"].default_value = coat
    return m


def append_objects(asset, collection=None, names=None):
    """Appends the mesh objects of a Poly Haven model, parented to one empty."""
    path = os.path.join(ASSETS, asset, asset + ".blend")
    with bpy.data.libraries.load(path, link=False) as (src, dst):
        dst.objects = [o for o in src.objects if names is None or o in names]
    root = bpy.data.objects.new(asset, None)
    link(root, collection)
    for o in dst.objects:
        if o is None or o.type != "MESH":
            continue
        link(o, collection)
        if o.parent is None:
            o.parent = root
    # Texture paths in the library are relative to its own folder.
    base = os.path.dirname(path)
    for img in bpy.data.images:
        if img.filepath.startswith("//textures"):
            img.filepath = os.path.join(base, img.filepath[2:])
    return root


def world_box(o):
    pts = [o.matrix_world @ Vector(c) for c in o.bound_box]
    lo = Vector((min(p.x for p in pts), min(p.y for p in pts), min(p.z for p in pts)))
    hi = Vector((max(p.x for p in pts), max(p.y for p in pts), max(p.z for p in pts)))
    return lo, hi


def place(root, x, y, z, scale=1.0, rot_z=0.0):
    root.location = (x, y, z)
    root.scale = (scale, scale, scale)
    root.rotation_euler = Euler((0, 0, math.radians(rot_z)))


# ------------------------------------------------------------- scene

def kit_object(name, collection):
    """Appends one object from the kit; its packed textures come along."""
    with bpy.data.libraries.load(KIT, link=False) as (src, dst):
        dst.objects = [name]
    o = dst.objects[0]
    link(o, collection)
    o.parent = None
    o.location = (0, 0, 0)
    return o


def fit(o, mult, cx=None, front=None, base=None, back=None, left=None, right=None):
    """Scales a kit object by mult and moves its bounding box into place."""
    o.scale = o.scale * mult
    bpy.context.view_layer.update()
    lo, hi = world_box(o)
    d = Vector((0, 0, 0))
    if cx is not None:
        d.x = cx - (lo.x + hi.x) / 2
    if left is not None:
        d.x = left - lo.x
    if right is not None:
        d.x = right - hi.x
    if front is not None:
        d.y = front - lo.y
    if back is not None:
        d.y = back - hi.y
    if base is not None:
        d.z = base - lo.z
    o.location = o.location + d
    bpy.context.view_layer.update()
    return o


def world_faces(o):
    """(centre, normal, verts) of every face, in world space."""
    m, r = o.matrix_world, o.matrix_world.to_3x3()
    me = o.data
    for p in me.polygons:
        vs = [m @ me.vertices[i].co for i in p.vertices]
        yield m @ p.center, (r @ p.normal).normalized(), vs, p.index


def shelf_levels(o):
    """Heights of the stand's upward faces of real size (floor, shelf, top)."""
    area = {}
    for c, n, vs, _ in world_faces(o):
        if n.z > 0.95:
            z = round(c.z, 3)
            xs = [v.x for v in vs]
            area[z] = area.get(z, 0) + (max(xs) - min(xs))
    wide = sorted(z for z, a in area.items() if a > 0.3 * (world_box(o)[1].x - world_box(o)[0].x))
    # Merge faces within 2 cm (bevels) to the highest of each group.
    levels = []
    for z in wide:
        if levels and z - levels[-1] < 0.02:
            levels[-1] = z
        else:
            levels.append(z)
    return levels


def screen_rect(tv):
    """The TV's visible screen (it sits recessed inside the bezel), found by
    casting rays at the front of the set: x0, x1, z0, z1 and its depth y."""
    from mathutils.bvhtree import BVHTree
    deps = bpy.context.evaluated_depsgraph_get()
    tree = BVHTree.FromObject(tv, deps)
    mw, inv = tv.matrix_world, tv.matrix_world.inverted()
    lo, hi = world_box(tv)
    N = 200
    grid = {}
    for i in range(N + 1):
        for j in range(N + 1):
            x = lo.x + (hi.x - lo.x) * i / N
            z = lo.z + (hi.z - lo.z) * j / N
            o = inv @ Vector((x, lo.y - 0.5, z))
            d = (inv.to_3x3() @ Vector((0, 1, 0))).normalized()
            loc, _, _, _ = tree.ray_cast(o, d)
            if loc is not None:
                grid[i, j] = (mw @ loc).y
    # Grow the flat region around the middle of the picture (the screen is
    # one plane, recessed behind the bezel; the stand is below it).
    seed = (N // 2, int(N * 0.62))
    ys = grid[seed]
    region, todo = set(), [seed]
    while todo:
        c = todo.pop()
        if c in region or c not in grid or abs(grid[c] - ys) > 0.0015:
            continue
        region.add(c)
        i, j = c
        todo += [(i + 1, j), (i - 1, j), (i, j + 1), (i, j - 1)]
    sx, sz = (hi.x - lo.x) / N, (hi.z - lo.z) / N
    x0 = lo.x + min(c[0] for c in region) * sx
    x1 = lo.x + max(c[0] for c in region) * sx
    z0 = lo.z + min(c[1] for c in region) * sz
    z1 = lo.z + max(c[1] for c in region) * sz
    y = ys
    return x0, x1, z0, z1, y


def soften_wood(obj, flatten=0.5, relief=0.25):
    """Calms the kit's carved wood: the grain is pulled toward the texture's
    average colour, the normal map is turned down, and the finish becomes an
    even satin varnish, so the stand reads soft and smooth."""
    import numpy as np
    for slot in obj.material_slots:
        m = slot.material
        if m is None or not m.use_nodes or m.get("_softened"):
            continue
        nt = m.node_tree
        bsdf = next(n for n in nt.nodes if n.type == "BSDF_PRINCIPLED")
        for n in nt.nodes:
            if n.type == "NORMAL_MAP":
                n.inputs["Strength"].default_value = relief
        base = bsdf.inputs["Base Color"]
        if base.is_linked and base.links[0].from_node.type == "TEX_IMAGE":
            src = base.links[0].from_socket
            img = base.links[0].from_node.image
            px = np.empty(img.size[0] * img.size[1] * img.channels, dtype=np.float32)
            img.pixels.foreach_get(px)
            mean = px.reshape(-1, img.channels)[:, :3].mean(axis=0)
            lin = np.where(mean <= 0.04045, mean / 12.92, ((mean + 0.055) / 1.055) ** 2.4)
            mix = nt.nodes.new("ShaderNodeMix")
            mix.data_type = "RGBA"
            mix.inputs["Factor"].default_value = flatten
            mix.inputs["B"].default_value = (*lin, 1)
            nt.links.new(src, mix.inputs["A"])
            nt.links.new(mix.outputs["Result"], base)
        rough = bsdf.inputs["Roughness"]
        if rough.is_linked:
            nt.links.remove(rough.links[0])
        rough.default_value = 0.5
        bsdf.inputs["Coat Weight"].default_value = 0.3
        bsdf.inputs["Coat Roughness"].default_value = 0.25
        m["_softened"] = True


def build():
    clear()
    scene = bpy.context.scene
    back = bpy.data.collections.new("back")
    scene.collection.children.link(back)

    paint = pbr("wall", "white_plaster_02", 0.7, colour_override=(0.86, 0.77, 0.64, 1), rough_override=0.85, bump=0.05, coat=0.0)

    # Wall and floor.
    box("wall", -4, 4, WALL_Y, WALL_Y + 0.05, -0.1, 3.0, paint, bevel=0, collection=back)
    floor_mat = pbr("floor", "oak_veneer_01", 0.6, tint=(0.55, 0.42, 0.32, 1), rotate=True, rough_mul=0.8)
    box("floor", -4, 4, -3, WALL_Y, -0.05, 0.0, floor_mat, bevel=0, collection=back)
    skirting = plain("skirting", (0.82, 0.78, 0.70, 1), 0.45)
    box("skirting", -4, 4, WALL_Y - 0.015, WALL_Y, 0, 0.09, skirting, bevel=0.003, collection=back)

    # ---- TV stand: the kit's low two-shelf unit ----
    stand = fit(kit_object("Shelving_Unit_02", back), KIT_SCALE, cx=0.0, front=STAND_FRONT, base=0.0)
    soften_wood(stand)
    levels = shelf_levels(stand)
    floor_z, top_z = levels[-2], levels[-1]
    lo, hi = world_box(stand)
    # Front edge of the shelf the cases stand on.
    shelf_front = min(c.y for c, n, vs, _ in world_faces(stand)
                      if n.y < -0.9 and abs(max(v.z for v in vs) - floor_z) < 0.01)
    case_y = shelf_front + CASE_SET_BACK
    G.update(floor_z=floor_z, top_z=top_z, case_y=case_y, stand=stand,
             stand_w=hi.x - lo.x, stand_front=lo.y)
    G["shelf_front"] = shelf_front

    frame_camera()

    # ---- TV: the kit's flat-screen, on the stand, near the wall, as tall
    # as the room left above the stand ----
    tv = kit_object("Television", back)
    bpy.context.view_layer.update()
    tv_lo, tv_hi = world_box(tv)
    w0, h0 = tv_hi.x - tv_lo.x, tv_hi.z - tv_lo.z
    f_px = (STAGE_W / 2) / ((SENSOR / 2) / LENS)
    s0 = tv.scale.x       # the kit's own (uniform) scale on the TV
    height = h0
    for _ in range(4):    # the TV's depth (and so its size on screen) moves a little
        k = s0 * height / h0
        tv.scale = (k * TV_STRETCH, k, k)
        fit(tv, 1.0, cx=0.0, base=top_z, back=WALL_Y - 0.06)
        depth = world_box(tv)[0].y - G["cam_y"]
        top = G["cam_z"] + (STAGE_H / 2 - TOP_PX) * depth / f_px
        height = top - top_z
    G["tv"] = tv
    G["screen"] = screen_rect(tv)
    G["tv_top"] = world_box(tv)[1].z

    # ---- on the shelf, either side of the cases ----
    inner_l, inner_r = lo.x + 0.035, hi.x - 0.035
    z = floor_z
    for i, (thick, colour) in enumerate(((0.030, (0.62, 0.20, 0.16, 1)), (0.026, (0.16, 0.38, 0.52, 1)),
                                         (0.028, (0.86, 0.62, 0.22, 1)))):
        book("book%d" % i, inner_l + 0.085 + (i - 1) * 0.006, case_y + 0.09, z, 0.165, 0.12, thick, colour, 180 + (i - 1) * 4, back)
        z += thick

    camera(scene)
    lights(scene)


def book(name, x, y, z, length, depth, thick, colour, rot_z, collection):
    """A hardback lying flat: a rounded cover with the cream page block set
    in on the three open sides, its spine toward the camera."""
    cover = plain(name + "_cover", colour, 0.45, coat=0.15)
    pages = plain(name + "_pages", (0.86, 0.80, 0.66, 1), 0.7)
    root = bpy.data.objects.new(name, None)
    link(root, collection)
    c = box(name + "_c", -length / 2, length / 2, -depth / 2, depth / 2, 0, thick, cover, bevel=0.004, collection=collection)
    p = box(name + "_p", -length / 2 + 0.004, length / 2 - 0.004, -depth / 2 + 0.006, depth / 2 + 0.002,
            0.003, thick - 0.003, pages, bevel=0.001, collection=collection)
    # The page block shows at the back and sides, the cover wraps the front (spine).
    p.location.y += 0.0
    for o in (c, p):
        o.parent = root
    root.location = (x, y, z)
    root.rotation_euler = Euler((0, 0, math.radians(rot_z)))
    return root


def lights(scene):
    """Night: the room is dark and a little blue, lit by a warm floor lamp
    standing off the picture to the left."""
    world = bpy.data.worlds.new("world")
    scene.world = world
    world.use_nodes = True
    nt = world.node_tree
    env = nt.nodes.new("ShaderNodeTexEnvironment")
    env.image = image(os.path.join(ASSETS, "small_empty_room_1.hdr"))
    tint = nt.nodes.new("ShaderNodeMix")
    tint.data_type = "RGBA"
    tint.blend_type = "MULTIPLY"
    tint.inputs["Factor"].default_value = 1.0
    tint.inputs["B"].default_value = (0.35, 0.45, 0.80, 1)    # moonlit blue
    nt.links.new(env.outputs["Color"], tint.inputs["A"])
    bg = nt.nodes["Background"]
    bg.inputs["Strength"].default_value = float(os.environ.get("SCENE_NIGHT_SKY", "0.06"))
    nt.links.new(tint.outputs["Result"], bg.inputs["Color"])

    # The lamp: a warm, soft bulb under a shade, left of the stand and a bit
    # in front of it, about head height. Its light falls off across the wall.
    lo, hi = world_box(G["stand"])
    bulb_data = bpy.data.lights.new("lamp", "POINT")
    bulb_data.energy = float(os.environ.get("SCENE_LAMP", "110"))
    bulb_data.color = (1.0, 0.66, 0.36)
    bulb_data.shadow_soft_size = 0.10
    bulb = bpy.data.objects.new("lamp", bulb_data)
    link(bulb)
    bulb.location = (lo.x - 0.30, lo.y - 0.05, G["tv_top"] + 0.10)
    # The shade: an open cone around the bulb, so the light spills down and up
    # in a soft cone instead of evenly; hidden from the camera.
    shade = bpy.data.meshes.new("shade")
    ring = 24
    r_top, r_bot, h = 0.11, 0.17, 0.20
    verts = []
    for z, r in ((h / 2, r_top), (-h / 2, r_bot)):
        for i in range(ring):
            t = 2 * math.pi * i / ring
            verts.append((r * math.cos(t), r * math.sin(t), z))
    faces = [(i, (i + 1) % ring, ring + (i + 1) % ring, ring + i) for i in range(ring)]
    shade.from_pydata(verts, [], faces)
    shade_mat = plain("shade", (0.95, 0.80, 0.55, 1), 0.8)
    shade_mat.node_tree.nodes["Principled BSDF"].inputs["Transmission Weight"].default_value = 0.35
    shade.materials.append(shade_mat)
    so = link(bpy.data.objects.new("shade", shade))
    so.location = bulb.location
    so.visible_camera = False
    so.visible_glossy = False

    # A faint cool fill from the room in front (moonlight through a far
    # window), so the shadows and the inside of the shelf aren't black.
    fill_data = bpy.data.lights.new("fill", "AREA")
    fill_data.energy = float(os.environ.get("SCENE_FILL", "40"))
    fill_data.size = 2.4
    fill_data.color = (0.62, 0.74, 1.0)
    fill = bpy.data.objects.new("fill", fill_data)
    link(fill)
    fill.location = (0.6, G["cam_y"] + 0.3, 1.9)
    fill.rotation_euler = (Vector((0, 0.15, G["top_z"] - 0.1)) - fill.location).to_track_quat("-Z", "Y").to_euler()


def frame_camera():
    """Distance so the front of the stand spans the stage's width, and height
    so the shelf floor (at the cases' front) lands on FLOOR_PX."""
    f_px = (STAGE_W / 2) / ((SENSOR / 2) / LENS)      # focal length in pixels
    d_front = f_px * G["stand_w"] / (STAGE_W * STAND_FILL)
    cam_y = G["stand_front"] - d_front
    d_case = G["case_y"] - cam_y
    G["cam_y"] = cam_y
    G["cam_z"] = G["floor_z"] + (FLOOR_PX - STAGE_H / 2) * d_case / f_px


def camera(scene):
    cam_data = bpy.data.cameras.new("camera")
    cam_data.lens = LENS
    cam_data.sensor_width = SENSOR
    cam_data.sensor_fit = "HORIZONTAL"
    cam = bpy.data.objects.new("camera", cam_data)
    link(cam)
    cam.location = (CASES_X, G["cam_y"], G["cam_z"])
    cam.rotation_euler = (math.radians(90), 0, 0)
    cam_data.dof.use_dof = True
    cam_data.dof.focus_distance = G["case_y"] - G["cam_y"]
    cam_data.dof.aperture_fstop = 2.2
    scene.camera = cam


def setup_render(scene):
    scene.render.engine = "CYCLES"
    prefs = bpy.context.preferences.addons["cycles"].preferences
    prefs.compute_device_type = "OPTIX"
    prefs.get_devices()
    for dev in prefs.devices:
        dev.use = dev.type == "OPTIX"
    scene.cycles.device = "GPU"
    scene.cycles.samples = 48 if PREVIEW else 512
    scene.cycles.use_denoising = True
    scene.cycles.max_bounces = 8
    scene.render.resolution_x = 1920 if HD else 960 if PREVIEW else 3840
    scene.render.resolution_y = 1080 if HD else 540 if PREVIEW else 2160
    scene.render.resolution_percentage = 100
    scene.render.image_settings.file_format = "PNG"
    scene.render.image_settings.color_mode = "RGBA"
    scene.view_settings.view_transform = "AgX"
    scene.view_settings.look = "AgX - Punchy"
    scene.view_settings.exposure = 0.45


def grade(scene):
    """The animated-film finish: a soft bloom on bright highlights and richer
    colour. No outlines and no painterly filter; the look comes from the
    materials, rounded edges and light."""
    tree = bpy.data.node_groups.new("grade", "CompositorNodeTree")
    tree.interface.new_socket("Image", in_out="OUTPUT", socket_type="NodeSocketColor")
    scene.compositing_node_group = tree
    scene.render.use_compositing = True
    n, l = tree.nodes, tree.links
    rl = n.new("CompositorNodeRLayers")
    bloom = n.new("CompositorNodeGlare")
    bloom.inputs["Type"].default_value = "Bloom"
    bloom.inputs["Quality"].default_value = "High"
    bloom.inputs["Threshold"].default_value = 0.75
    bloom.inputs["Strength"].default_value = 0.35
    bloom.inputs["Size"].default_value = 0.7
    l.new(rl.outputs["Image"], bloom.inputs["Image"])
    colour = n.new("CompositorNodeHueSat")
    colour.inputs["Saturation"].default_value = 1.3
    l.new(bloom.outputs["Image"], colour.inputs["Image"])
    alpha = n.new("CompositorNodeSetAlpha")
    l.new(colour.outputs["Image"], alpha.inputs["Image"])
    l.new(rl.outputs["Alpha"], alpha.inputs["Alpha"])
    out = n.new("NodeGroupOutput")
    l.new(alpha.outputs["Image"], out.inputs["Image"])


def stage_point(scene, p):
    v = world_to_camera_view(scene, scene.camera, Vector(p))
    return v.x * STAGE_W, (1 - v.y) * STAGE_H


def write_layout(scene):
    bpy.context.view_layer.update()
    x0w, x1w, z0w, z1w, yw = G["screen"]
    x0, y0 = stage_point(scene, (x0w, yw, z1w))
    x1, y1 = stage_point(scene, (x1w, yw, z0w))
    cx, floor_y = stage_point(scene, (CASES_X, G["case_y"], G["floor_z"]))
    _, top_y = stage_point(scene, (CASES_X, G["case_y"], G["floor_z"] + CASE_H))
    with open(os.path.join(OUT, "layout.js"), "w") as f:
        f.write(".pragma library\n"
                "// Written by tools/scene.py: where the rendered room puts things, in stage pixels.\n"
                "var screen = { x: %.1f, y: %.1f, width: %.1f, height: %.1f }\n"
                "var shelfFloorY = %.1f\n"
                "var shelfCentreX = %.1f\n"
                "var caseHeight = %.1f\n"
                % (x0, y0, x1 - x0, y1 - y0, floor_y, cx, floor_y - top_y))


def main():
    os.makedirs(OUT, exist_ok=True)
    build()
    scene = bpy.context.scene
    setup_render(scene)
    if not os.environ.get("SCENE_PHOTO"):
        grade(scene)
    write_layout(scene)

    scene.render.film_transparent = False
    scene.render.filepath = os.path.join(OUT, "room-back.png")
    bpy.ops.render.render(write_still=True)
    write_front(scene)


def write_front(scene):
    """room-front.png: the back render below the shelf's front edge, clear
    above it. The camera is level and the edge runs straight across, so on
    screen it is a horizontal line; the cases are drawn between the two
    layers and so stand behind the edge."""
    import numpy as np
    _, edge_y = stage_point(scene, (CASES_X, G["shelf_front"], G["floor_z"]))
    src = bpy.data.images.load(os.path.join(OUT, "room-back.png"))
    w, h = src.size
    px = np.empty(w * h * 4, dtype=np.float32)
    src.pixels.foreach_get(px)
    px = px.reshape(h, w, 4)                                  # rows run bottom to top
    row_y = (h - 1 - np.arange(h) + 0.5) * STAGE_H / h        # stage y of each row
    alpha = np.clip((row_y - edge_y) / 1.5 + 0.5, 0, 1)
    px[:, :, 3] = alpha[:, None]
    out = bpy.data.images.new("front", w, h, alpha=True)
    out.pixels.foreach_set(px.ravel())
    out.filepath_raw = os.path.join(OUT, "room-front.png")
    out.file_format = "PNG"
    out.save()


main()
