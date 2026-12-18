"""Renders the plastic of the game cases, so they match the rendered room.

    blender -b --factory-startup --python tools/case-skin.py -- <assets dir> <out dir> [preview]

The QML draws everything that changes per game (names, cover art, the
insert, the Play card) on top of these. Writes into <out dir>, each at twice
the size the QML builds the case at (cover 507x820, spine 144x820):
  case-spine.png    the spine, facing us
  case-cover.png    the front: the rim of the case around a clear window
                    where the QML shows the cover art
  case-tray.png     the inside of the right half: moulded rim, hinge ridge
                    and the recess the game card clips into
  case-inside.png   the inside of the front cover (hinge on the left; the
                    QML mirrors it)

A real Switch 2 case is 17 cm tall; everything is sized from that.
"""

import math
import os
import sys

import bpy

argv = sys.argv[sys.argv.index("--") + 1:]
ASSETS, OUT = argv[0], argv[1]
PREVIEW = len(argv) > 2 and argv[2] == "preview"
ONLY = os.environ.get("CASE_ONLY", "")   # "inside": just case-tray.png and case-inside.png

H = 0.17
UNIT = H / 820                # one QML unit in metres
W = 507 * UNIT                # cover width
D = 144 * UNIT                # spine depth
PX = 2                        # image pixels per QML unit
SHELL = 0.0016                # wall thickness of the plastic


def q(v):
    """QML units to metres."""
    return v * UNIT


def link(o):
    bpy.context.scene.collection.objects.link(o)
    return o


def rounded_box(name, sx, sy, sz, mat, bevel, segments=6, centre=(0, 0, 0)):
    mesh = bpy.data.meshes.new(name)
    x, y, z = sx / 2, sy / 2, sz / 2
    verts = [(-x, -y, -z), (x, -y, -z), (x, y, -z), (-x, y, -z),
             (-x, -y, z), (x, -y, z), (x, y, z), (-x, y, z)]
    # wound so every normal points outwards (the other way round, booleans leave the front face uncut)
    faces = [(3, 2, 1, 0), (5, 6, 7, 4), (1, 5, 4, 0), (2, 6, 5, 1), (3, 7, 6, 2), (0, 4, 7, 3)]
    mesh.from_pydata(verts, [], faces)
    mesh.materials.append(mat)
    for p in mesh.polygons:
        p.use_smooth = True
    o = link(bpy.data.objects.new(name, mesh))
    o.location = centre
    if bevel > 0:
        m = o.modifiers.new("bevel", "BEVEL")
        m.width = min(bevel, x * 0.95, y * 0.95, z * 0.95)
        m.segments = segments
        m.limit_method = "NONE"
        m.harden_normals = False
    return o


def plastic(name, colour, coat=0.55, rough=0.38, grain=0.0):
    """Moulded red plastic with a soft clear-coat sheen, like the furniture. grain > 0 gives it the fine matte stipple
    of the inside of a real case (a noise bump about 0.3 mm across, and a faint unevenness in the colour)."""
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    b = nt.nodes["Principled BSDF"]
    if grain > 0:
        tc = nt.nodes.new("ShaderNodeTexCoord")
        fine = nt.nodes.new("ShaderNodeTexNoise")
        fine.inputs["Scale"].default_value = 1800
        fine.inputs["Detail"].default_value = 4
        fine.inputs["Roughness"].default_value = 0.65
        nt.links.new(tc.outputs["Object"], fine.inputs["Vector"])
        bump = nt.nodes.new("ShaderNodeBump")
        bump.inputs["Strength"].default_value = grain
        bump.inputs["Distance"].default_value = 0.0004
        nt.links.new(fine.outputs["Fac"], bump.inputs["Height"])
        nt.links.new(bump.outputs["Normal"], b.inputs["Normal"])
        # broad, faint unevenness, so the plastic isn't one flat colour
        broad = nt.nodes.new("ShaderNodeTexNoise")
        broad.inputs["Scale"].default_value = 60
        broad.inputs["Detail"].default_value = 2
        nt.links.new(tc.outputs["Object"], broad.inputs["Vector"])
        ramp = nt.nodes.new("ShaderNodeValToRGB")
        ramp.color_ramp.elements[0].color = tuple(c * 0.90 for c in colour[:3]) + (1,)
        ramp.color_ramp.elements[1].color = tuple(min(1, c * 1.06) for c in colour[:3]) + (1,)
        nt.links.new(broad.outputs["Fac"], ramp.inputs["Fac"])
        nt.links.new(ramp.outputs["Color"], b.inputs["Base Color"])
    b = nt.nodes["Principled BSDF"]
    b.inputs["Base Color"].default_value = colour
    b.inputs["Roughness"].default_value = rough
    b.inputs["Coat Weight"].default_value = coat
    b.inputs["Coat Roughness"].default_value = 0.12
    b.inputs["Subsurface Weight"].default_value = 0.08
    b.inputs["Subsurface Radius"].default_value = (0.004, 0.001, 0.001)
    return m


RED = (0.62, 0.0, 0.012, 1)
RED_DEEP = (0.30, 0.0, 0.008, 1)
GRAPHITE = (0.030, 0.030, 0.034, 1)        # the inside: dark, matte, finely grained
GRAPHITE_DEEP = (0.012, 0.012, 0.014, 1)   # the card recess


def setup():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.engine = "CYCLES"
    prefs = bpy.context.preferences.addons["cycles"].preferences
    prefs.compute_device_type = "OPTIX"
    prefs.get_devices()
    for dev in prefs.devices:
        dev.use = dev.type == "OPTIX"
    scene.cycles.device = "GPU"
    scene.cycles.samples = 32 if PREVIEW else 256
    scene.cycles.use_denoising = True
    scene.render.film_transparent = True
    scene.render.image_settings.file_format = "PNG"
    scene.render.image_settings.color_mode = "RGBA"
    # Standard, not the room's AgX: AgX turns this saturated red orange.
    scene.view_settings.view_transform = "Standard"
    scene.view_settings.look = "None"
    scene.view_settings.exposure = -1.3

    # The room's light: the same interior HDRI for reflections, and warm
    # daylight from the upper left (the window side), a cool fill from the right.
    world = bpy.data.worlds.new("world")
    scene.world = world
    world.use_nodes = True
    env = world.node_tree.nodes.new("ShaderNodeTexEnvironment")
    env.image = bpy.data.images.load(os.path.join(ASSETS, "small_empty_room_1.hdr"), check_existing=True)
    bg = world.node_tree.nodes["Background"]
    bg.inputs["Strength"].default_value = 0.7
    world.node_tree.links.new(env.outputs["Color"], bg.inputs["Color"])

    def area(name, energy, size, colour, loc):
        d = bpy.data.lights.new(name, "AREA")
        d.energy, d.size, d.color = energy, size, colour
        o = link(bpy.data.objects.new(name, d))
        o.location = loc
        o.rotation_euler = (-__import__("mathutils").Vector(loc)).to_track_quat("-Z", "Y").to_euler()

    area("key", 6.0, 0.25, (1.0, 0.88, 0.72), (-0.30, -0.35, 0.30))
    area("fill", 1.6, 0.4, (0.80, 0.88, 1.0), (0.35, -0.40, 0.0))

    cam_data = bpy.data.cameras.new("cam")
    cam_data.type = "ORTHO"
    cam_data.sensor_fit = "VERTICAL"
    cam_data.ortho_scale = H
    cam = link(bpy.data.objects.new("cam", cam_data))
    cam.location = (0, -1, 0)
    cam.rotation_euler = (math.radians(90), 0, 0)
    scene.camera = cam

    # A little richer colour, as in the room's grade.
    tree = bpy.data.node_groups.new("grade", "CompositorNodeTree")
    tree.interface.new_socket("Image", in_out="OUTPUT", socket_type="NodeSocketColor")
    scene.compositing_node_group = tree
    scene.render.use_compositing = True
    n, l = tree.nodes, tree.links
    rl = n.new("CompositorNodeRLayers")
    hs = n.new("CompositorNodeHueSat")
    hs.inputs["Saturation"].default_value = 1.15
    l.new(rl.outputs["Image"], hs.inputs["Image"])
    sa = n.new("CompositorNodeSetAlpha")
    l.new(hs.outputs["Image"], sa.inputs["Image"])
    l.new(rl.outputs["Alpha"], sa.inputs["Alpha"])
    out = n.new("NodeGroupOutput")
    l.new(sa.outputs["Image"], out.inputs["Image"])
    return scene


def render(scene, name, width_units):
    scene.render.resolution_x = int(width_units * PX)
    scene.render.resolution_y = 820 * PX
    scene.render.resolution_percentage = 50 if PREVIEW else 100
    scene.render.filepath = os.path.join(OUT, name)
    bpy.ops.render.render(write_still=True)


def holdout_panel(name, sx, sz, y, bevel):
    """A rounded panel that renders as a clear hole."""
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    nt.nodes.remove(nt.nodes["Principled BSDF"])
    h = nt.nodes.new("ShaderNodeHoldout")
    nt.links.new(h.outputs[0], nt.nodes["Material Output"].inputs["Surface"])
    o = rounded_box(name, sx, 0.0004, sz, m, bevel, centre=(0, y, 0))
    o.visible_shadow = False
    return o


def spine():
    scene = setup()
    rounded_box("case", D, W, H, plastic("red", RED), bevel=q(14), centre=(0, W / 2, 0))
    render(scene, "case-spine.png", 144)


def cover():
    scene = setup()
    rounded_box("case", W, D, H, plastic("red", RED), bevel=q(14), centre=(0, D / 2, 0))
    # The clear window over the cover art, set a few units in from the edge.
    holdout_panel("window", W - q(8), H - q(8), -0.0003, q(9))
    render(scene, "case-cover.png", 507)


def inside(tray):
    """The inside face of one half: a shallow shell with a moulded rim, a
    ridge along the hinge (left) and, in the tray, the card recess."""
    scene = setup()
    # Matte, finely grained plastic inside (a real case is glossy outside, textured inside).
    # A thin red rim (the shell, as outside), and inside it dark graphite plastic: the cut faces take the cutter's
    # material (TRANSFER), so the floor and the recess are graphite and only the rim's top stays red.
    red = plastic("red", RED, coat=0.12, rough=0.5, grain=0.4)
    floor = plastic("floor", GRAPHITE, coat=0.15, rough=0.55, grain=0.7)
    deep = plastic("deep", GRAPHITE_DEEP, coat=0.08, rough=0.6, grain=0.6)
    t = 0.02         # thick, so its rounded front and back edges stay apart
    plate = rounded_box("plate", W, t, H, red, bevel=q(14), centre=(0, t / 2, 0))

    def cut(name, sx, sz, cx, cz, depth, bevel, mat=None):
        # The cutter reaches well out in front of the plate, so only its back
        # edges (the bottom of the hollow) are rounded.
        reach = 0.01
        c = rounded_box(name, sx, reach + depth, sz, mat or red, bevel, centre=(cx, (depth - reach) / 2, cz))
        c.hide_render = True
        mod = plate.modifiers.new(name, "BOOLEAN")
        mod.operation = "DIFFERENCE"
        mod.object = c
        mod.solver = "MANIFOLD"   # EXACT silently drops the second cut here
        mod.material_mode = "TRANSFER"
        return c

    # Inside the rim the shell floor is set back a little.
    inset = q(19)
    cut("floor", W - 2 * inset, H - 2 * inset, 0, 0, SHELL, q(10), floor)
    if tray:
        # The recess (QML: 340x450 at y=120, radius 26), deeper and darker.
        rz = H / 2 - q(120) - q(450) / 2
        cut("recess", q(340), q(450), 0, rz, 0.0034, q(26), deep)
        # Two teeth that hold the card, top and bottom of the recess.
        for zc in (rz + q(450) / 2 - q(3), rz - q(450) / 2 + q(3)):
            rounded_box("tooth", q(70), 0.004, q(18), floor, q(6), centre=(0, 0.0012, zc))
    # A soft bevel on every edge the cuts made.
    b = plate.modifiers.new("soften", "BEVEL")
    b.width = 0.0004
    b.segments = 3
    b.limit_method = "ANGLE"
    # Colour the finished shape by depth: the boolean's material transfer doesn't take with the MANIFOLD solver.
    # The rim's front (and its outer edge) stays red, the floor is graphite, the recess darker graphite.
    dg = bpy.context.evaluated_depsgraph_get()
    mesh = bpy.data.meshes.new_from_object(plate.evaluated_get(dg))
    mesh.materials.clear()
    for m in (red, floor, deep):
        mesh.materials.append(m)
    mw = plate.matrix_world.copy()
    for p in mesh.polygons:
        y = (mw @ p.center).y
        p.material_index = 2 if (tray and y > SHELL + 0.0006) else 1 if y > SHELL * 0.45 else 0
    shaped = link(bpy.data.objects.new("shell", mesh))
    shaped.matrix_world = mw
    bpy.data.objects.remove(plate)
    # The hinge ridge down the left edge.
    ridge = rounded_box("ridge", q(12), 0.0024, H - q(40), floor, q(6), centre=(-W / 2 + q(9), -0.0006, 0))
    render(scene, "case-tray.png" if tray else "case-inside.png", 507)


def main():
    os.makedirs(OUT, exist_ok=True)
    if ONLY != "inside":
        spine()
        cover()
    inside(True)
    inside(False)


main()
