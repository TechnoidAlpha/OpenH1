"""display.ambient_occlusion "ray_traced"'s scene (port/linux/include/world_rt.h, port/linux/game/world_rt.c,
docs/world-ao.md "Hardware ray queries"): a mesh's triangles turned to face out, the box, the instances' transforms
and owners; a fake world's frames: the meshes made once a map as they are first needed, the instances on the objects'
nodes, the static scenery as the structure is, everything let go of at the map's end; debug.rt_render_geometry's render mesh
in the collision mesh's place from the frame after (its opaque triangles, then its alpha-tested ones, with their
materials and textures' slots), the collision mesh let go of then; each BSP's meshes kept by index; the material
pass's evaluations (and their textures' slots) in the stream before the draws naming them, from the first frame."""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, mutated, read, run  # noqa: E402

CASES = ["arithmetic", "frame", "render", "model", "skin", "permutation", "order", "named", "toggle", "casings"]
GAME = "port/linux/game/world_rt.c"
CONTROLS = [
    # a material a draw makes sent with the next frame's, after the draw naming it (a stream's first frame composed
    # with surfaces the renderer has no material for)
    ("\tif (material)\n\t\tworld_rt_material_evals_send();\n", "", "order"),
    # a record's draw named by its shader's tag as another shader's material (an environment shader on a model's
    # as the shader's own)
    ("\treturn address ? world_rt_material_find(address, permutation, as_model) : 0;",
     "\treturn address ? world_rt_material_find(address, permutation, 0) : 0;", "named"),
    # ... or its tag a stale one, the slot's first shader's
    ("\t\t\tif (found[slot].shader == shader)\n\t\t\t\treturn found[slot].tag;",
     "\t\t\treturn found[slot].tag;", "named"),
    # ... or its textures' slots after it
    ("\tworld_rt_textures_frame();\n\thalo_world_rt_material_evals(", "\thalo_world_rt_material_evals(", "order"),
    # every node's collision mesh its first permutation's, whatever the object has (a dead Jackal's shield, #1311)
    ("\t\t\tint permutation = node_index < permutation_count ? world_rt.permutations[node_index] : 0;\n",
     "\t\t\tint permutation = 0;\n", "permutation"),
    # a mesh wound inward kept so (the backend's front faces then the inside)
    ("\tif (volume < -(double)least)\n", "\tif (volume > (double)least)\n", "arithmetic"),
    # an owner that is the datum index itself (object 0's the structure's 0)
    ("(unsigned long)(object_index & 0xFFFF) + 1;", "(unsigned long)(object_index & 0xFFFF);", "arithmetic"),
    # the box's centre left at the node's origin
    ("\t\t\tposition += frame->axes[column][row] * sphere[column];\n", "", "arithmetic"),
    # the static scenery the field and its pages hold traced as an object (its occlusion twice)
    ("unsigned long owner = structure ? 0 : world_rt_owner(object->held ? object->holder : object->id);",
     "unsigned long owner = world_rt_owner(object->held ? object->holder : object->id);", "frame"),
    # ... or left out (rays through the trees and rocks)
    ("\t\t\tdefinition = world_rt_definition(object->definition, code);\n",
     "\t\t\tif (object->baked)\n\t\t\t\tcontinue;\n\t\t\tdefinition = world_rt_definition(object->definition, code);\n",
     "frame"),
    # a definition's meshes made again each time it is drawn
    ("\t\t\tif (entry->definition == definition && entry->detail == detail && entry->render_geometry == mode)\n\t\t\t\treturn entry;\n", "", "frame"),
    # live Classic -> PT toggle returning stale collision-only definition at detail 0 (F8 14.20.08)
    ("\t\tunsigned char mode = world_rt.render_geometry ? 1u : 0u;\n",
     "\t\tunsigned char mode = 0u;\n", "toggle"),
    # the structure's mesh not made again for another BSP
    ("\tif (bsp_index == world_rt.bsp_index)\n\t{", "\tif (world_rt.structure)\n\t{", "frame"),
    # a box for anything with no collision geometry (an emitter's, the sky's ring's sphere)
    ("\tif (!any && item && entry->node_count > 0 && entry->sphere[3]", "\tif (!any && entry->node_count > 0 && entry->sphere[3]", "frame"),
    # the instances handed again in the same frame
    ("\tif (world_rt.framed && world_rt.frame == frame)\n\t\treturn;", "", "frame"),
    # the meshes kept past the map's end
    ("\tif (world_rt.sent || world_rt.slot_count)\n\t\thalo_world_ao_mesh(0, 0, NULL);", "", "frame"),
    # debug.rt_render_geometry's render mesh made with the switch off
    ("\tif (world_rt.render_geometry)\n\t{\n\t\tif (world_rt.bsps[bsp_index].render)",
     "\tif (1)\n\t{\n\t\tif (world_rt.bsps[bsp_index].render)", "frame"),
    # ... or not at the map's load (its first frame), the collision mesh made first
    ("\t\tworld_rt_structure_render();\n\t\tif (world_rt.structure)\n\t\t\treturn;\n", "", "render"),
    # ... or its collision mesh made beside it
    ("\t\tif (world_rt.structure)\n\t\t\treturn;\n", "", "render"),
    # ... or its materials carried again by another BSP's mesh (the renderer has them)
    ("\t\tif (!memcmp(&world_rt.materials[index], &key, sizeof(key)))", "\t\tif (0)", "render"),
    # ... or its textures sent every frame, or not again as one loads
    ("\t\tif (slot->sent && header == slot->header && serial == slot->serial)", "\t\tif (slot->sent)", "render"),
    ("\t\tif (slot->sent && header == slot->header && serial == slot->serial)",
     "\t\tif (header == slot->header && serial == slot->serial)", "render"),
    # ... or the alpha-tested material's alpha map not its slot
    ("\t\tworld_rt_slot_ex(&source->maps[source->alpha_map], 0, 1) : 0;", "\t\t0 : 0;", "render"),
    # a model's triangles left in its model's space (not each node's), or not turned to face out
    ("world_rt_transformed(inverses[node_index], mesh.vertices[vertex].position, 1, out->position);", "", "model"),
    ("\tif (facing < 0.0f)\n", "\tif (0)\n", "model"),
    # its collision meshes made beside them
    ("\tif (!any)\n\t\ttriangles = world_rt_collision_meshes(",
     "\tif (1)\n\t\ttriangles += world_rt_collision_meshes(", "model"),
    # a skinned model split by node (its joints torn), or its mesh without its nodes' default inverses, or its pose
    # not its nodes' own frames, or its instance not naming its pose (the backend refits nothing), or a still pose
    # handed again
    ("\tif (world_rt_blended(mesh.vertices, mesh.vertex_count))", "\tif (0)", "skin"),
    ("\tmemcpy(world_rt.blob + size + (unsigned long)mesh->vertex_count * 8 + 4, inverses,",
     "\tmemset(world_rt.blob + size + (unsigned long)mesh->vertex_count * 8 + 4, 0,", "skin"),
    ("\t\tworld_rt_transform(&world_rt.frames[node_index], pose->transforms[node_index]);",
     "\t\tworld_rt_transform(&world_rt.frames[0], pose->transforms[node_index]);", "skin"),
    ("\t\t\tinstance->pad = (unsigned int)object->id;\n", "", "skin"),
    ("\t\t\tcontinue;\n\t\tmemcpy(&world_rt.pose_changes[changes]", "\t\t\t;\n\t\tmemcpy(&world_rt.pose_changes[changes]",
     "skin"),
    # the whole list handed again where nothing changed but a move, or a move left out
    ("\t\twhole = now->mesh != was->mesh", "\t\twhole = 1 || now->mesh != was->mesh", "frame"),
    ("\t\t\tworld_rt.moves[moves].index = (unsigned int)index;\n", "\t\t\tworld_rt.moves[moves].index = 0;\n", "frame"),
    # the octahedral map's lower half not folded
    ("\tif (vector[2] < 0.0f)\n", "\tif (0)\n", "arithmetic"),
    # a BSP switched back to made again (a10's start: 0, 7, 0)
    ("\tif (world_rt.bsps[bsp_index].collision)\n\t{", "\tif (0)\n\t{", "frame"),
    ("\t\tif (world_rt.bsps[bsp_index].render)\n\t\t{", "\t\tif (0)\n\t\t{", "render"),
]


def generated(fault=None):
    game = read(GAME)
    if fault:
        game = mutated(game, *fault)
    headers = [(name, read(f"port/linux/include/{name}"))
               for name in ("world_ao.h", "world_proxies_source.h", "world_rt.h")]
    headers.append(("lt_light_colour.h", read("port/linux/game/lt_light_colour.h")))
    return tuple(headers) + (("under_test.inc", game),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("world_rt", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("before,after,case", CONTROLS)
def test_negative_control(before, after, case):
    status, output = run(build("world_rt", generated((before, after))), case)
    assert status == CHECK_FAILED, output
