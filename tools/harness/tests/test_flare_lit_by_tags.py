"""A lens-flare-only light whose lamp the tags light with a dynamic light on the same function (the Warthog's
headlights) is not lit again by the enhanced dynamic lights; one on no function, or beside flares alone, is
(source/objects/object_lights.c's light_port_flare_lit_by_tags, #1856)."""
import sys
from pathlib import Path
import pytest
sys.path.insert(0,str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED,build,constant,enum_with,function,mutated,read,run,structure

CONTROLS={
    'any-flare':(('if (light->function_index == NONE)\n\t\treturn FALSE;',''),'no-function'),
    'not-dynamic':(('&&\n\t\t\tTEST_FLAG(light_definition_get(attachment->type.index)->flags, _light_definition_dynamic_bit)',''),
                   'flare-only'),
    'any-group':(('attachment->type.group_tag == LIGHT_DEFINITION_TAG &&',''),'other-group'),
    'any-function':(('attachment->primary_scale_function_reference - 1 == light->function_index &&',''),'taillights'),
    'every-attachment':(('MIN(definition->object.attachments.count, MAXIMUM_NUMBER_OF_ATTACHMENTS_PER_OBJECT)',
                         'definition->object.attachments.count'),'past-the-attachments'),
}

def generated(control=None):
    lights=read('source/objects/object_lights.c')
    definitions=read('source/objects/object_definitions.h')
    types='\n'.join((
        '#define MAXIMUM_NUMBER_OF_ATTACHMENTS_PER_OBJECT %d'%constant(definitions,'MAXIMUM_NUMBER_OF_ATTACHMENTS_PER_OBJECT'),
        enum_with(lights,'_light_definition_dynamic_bit'),
        structure(read('source/tag_files/tag_groups.h'),'tag_reference'),
        structure(definitions,'object_attachment_definition')))
    code=function(lights,'light_port_flare_lit_by_tags')
    if control:
        before,after=CONTROLS[control][0]
        code=mutated(code,before,after)
    return (('under_test_types.inc',types),('under_test.inc',code))

@pytest.mark.parametrize('case',['headlights','taillights','no-function','flare-only','other-group','past-the-attachments'])
def test_flare_lit_by_tags(case):
    status,output=run(build('flare_lit_by_tags',generated()),case)
    assert status==0,output

@pytest.mark.parametrize('control',sorted(CONTROLS))
def test_negative_control(control):
    status,output=run(build('flare_lit_by_tags',generated(control)),CONTROLS[control][1])
    assert status==CHECK_FAILED,output
