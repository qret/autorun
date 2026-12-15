#!/usr/bin/env python3
"""Where the recorder of pipelines hooks in, read
from the sources: dlls/win32u/vulkan.c's wrappers of the driver's functions
and horizon-wine/source/runtime.c.

- Objects are recorded only when the driver made them: VK_SUCCESS, and for
  pipelines VK_PIPELINE_COMPILE_REQUIRED too (DXVK's probe), each made one
  by its own non-null handle; recording asks nxp_rec_active() first.
- A handle leaves the recorder's table before the driver frees it (the next
  object may get the same address), with the type it was put under.
- The recorder's wrappers are put on a device only while it records; the
  device and the instance are recorded after the driver made them.
- The runtime: pipeline-record (no-pipeline-record.txt before) on by default;
  the tag cleared first and set only with the switch on and DXVK in place,
  for the program whose settings apply; the recorder finished on the way
  out before Mesa's workers end.
Each mutant must fail."""
from pathlib import Path
import re
import sys

root = Path(__file__).resolve().parents[2]


def function(source, name):
    match = re.search(r'^[^\n;{}#]*\b' + re.escape(name) + r'\([^;{]*\)\s*\{', source, re.M)
    if not match:
        return None
    pos, depth = match.end(), 1
    while depth and pos < len(source):
        depth += (source[pos] == '{') - (source[pos] == '}')
        pos += 1
    return source[match.start():pos]


def order(body, *parts):
    """Each part found, after the one before it."""
    at = -1
    for part in parts:
        found = body.find(part, at + 1) if body else -1
        if found < 0:
            return False
        at = found
    return True


CREATES = (
    ('nx_create_shader_module', 'nx_host_create_shader_module(',
     'nxp_rec_module( NX_REC_HANDLE( device ), NX_REC_HANDLE( *module ), info->pCode, info->codeSize )'),
    ('nx_create_sampler', 'nx_host_create_sampler(',
     'nxp_rec_object( NX_REC_HANDLE( device ), NXP_REC_SAMPLER, NX_REC_HANDLE( *sampler ), info )'),
    ('nx_create_set_layout', 'nx_host_create_set_layout(',
     'nxp_rec_object( NX_REC_HANDLE( device ), NXP_REC_DSL, NX_REC_HANDLE( *layout ), info )'),
    ('nx_create_pipeline_layout', 'nx_host_create_pipeline_layout(',
     'nxp_rec_object( NX_REC_HANDLE( device ), NXP_REC_PLAYOUT, NX_REC_HANDLE( *layout ), info )'),
)
PIPELINES = (('nx_create_graphics_pipelines', 'nx_host_create_graphics_pipelines(', 'NXP_REC_GFX'),
             ('nx_create_compute_pipelines', 'nx_host_create_compute_pipelines(', 'NXP_REC_COMPUTE'))
DESTROYS = (('nx_destroy_shader_module', 'NXP_REC_MODULE', 'module', 'nx_host_destroy_shader_module('),
            ('nx_destroy_pipeline', 'NXP_REC_GFX', 'pipeline', 'nx_host_destroy_pipeline('),
            ('nx_destroy_sampler', 'NXP_REC_SAMPLER', 'sampler', 'nx_host_destroy_sampler('),
            ('nx_destroy_set_layout', 'NXP_REC_DSL', 'layout', 'nx_host_destroy_set_layout('),
            ('nx_destroy_pipeline_layout', 'NXP_REC_PLAYOUT', 'layout', 'nx_host_destroy_pipeline_layout('))
RECORDER_FUNCS = ('vkDestroyShaderModule', 'vkDestroyPipeline', 'vkCreateSampler', 'vkDestroySampler',
                  'vkCreateDescriptorSetLayout', 'vkDestroyDescriptorSetLayout', 'vkCreatePipelineLayout',
                  'vkDestroyPipelineLayout', 'vkGetShaderModuleIdentifierEXT',
                  'vkGetShaderModuleCreateInfoIdentifierEXT', 'vkDestroyDevice')


def check(vulkan, runtime):
    for name, host, record in CREATES:
        body = function(vulkan, name)
        if not order(body, host, 'if (res == VK_SUCCESS && nxp_rec_active())', record):
            return f'{name} does not record only what the driver made'
    for name, host, kind in PIPELINES:
        body = function(vulkan, name)
        if not order(body, host, 'if ((res == VK_SUCCESS || res == VK_PIPELINE_COMPILE_REQUIRED) && nxp_rec_active())',
                     'for (i = 0; i < count; i++)', 'if (pipelines[i])',
                     f'nxp_rec_pipeline( NX_REC_HANDLE( device ), {kind}, NX_REC_HANDLE( pipelines[i] )'):
            return f'{name} does not record each pipeline the driver made'
    for name, kind, handle, host in DESTROYS:
        body = function(vulkan, name)
        if not order(body, f'nxp_rec_destroy( {kind}, NX_REC_HANDLE( {handle} ) );', host):
            return f'{name} does not take the handle out before the driver frees it'
    if not order(function(vulkan, 'nx_destroy_device'), 'nxp_rec_device_destroyed( NX_REC_HANDLE( device ) );',
                 'nx_host_destroy_device('):
        return 'a device\'s handles are not taken out with it'
    if not order(function(vulkan, 'nx_get_module_identifier'), 'nx_host_get_module_identifier(',
                 'if (identifier->identifierSize && nxp_rec_active())',
                 'nxp_rec_identifier( NX_REC_HANDLE( module ), NULL, 0, identifier->identifier, '
                 'identifier->identifierSize )'):
        return 'a module\'s identifier is not recorded after the driver gave it'
    if not order(function(vulkan, 'nx_get_create_info_identifier'), 'nx_host_get_create_info_identifier(',
                 'if (identifier->identifierSize && nxp_rec_active())',
                 'nxp_rec_identifier( 0, info->pCode, info->codeSize, identifier->identifier, '
                 'identifier->identifierSize )'):
        return 'a create-info\'s identifier is not recorded with its code'
    wrap = function(vulkan, 'nx_vk_time_compiles')
    gate = wrap.find('if (nxp_rec_active())') if wrap else -1
    if gate < 0:
        return 'the recorder\'s wrappers are not put only while it records'
    for name in RECORDER_FUNCS:
        at = wrap.find(f'NX_TIME_FUNC( {name},')
        if at < gate:
            return f'{name} is not wrapped while recording, or wrapped without it'
    device = function(vulkan, 'win32u_vkCreateDevice')
    if not order(device, 'instance->p_vkCreateDevice(', 'nx_vk_time_compiles( device );',
                 'if (nxp_rec_active()) nxp_rec_device( NX_REC_HANDLE( host_device ), create_info );', 'failed:'):
        return 'the device is not recorded after the driver made it'
    instance = function(vulkan, 'win32u_vkCreateInstance')
    if not order(instance, 'init_physical_devices(', 'if (nxp_rec_active())', 'nxp_rec_instance( create_info,',
                 'failed:'):
        return 'the instance is not recorded after it was made'

    main = function(runtime, 'main')
    if 'runtime_pipeline_record = config_bool( NXP_SWITCH_RECORD, 1, NXP_SWITCH_RECORD_OFF, 1 );' not in (main or ''):
        return 'pipeline-record is not read, on by default'
    tag = function(runtime, 'runtime_pipeline_tag')
    if not order(tag, 'wine_nx_pipeline_tag[0] = wine_nx_pipeline_game[0] = 0;',
                 'if (!runtime_pipeline_record || !graphics) return;', 'pipeline_tag_make(',
                 'nxp_game_dir( game, runtime_chain_owner_or( target ) );', 'memcpy( wine_nx_pipeline_tag, tag',
                 'if (&pipeline_prebuild_note_start_once) pipeline_prebuild_note_start_once( game );'):
        return 'the tag is not cleared first and set only with the switch and DXVK in place'
    params = function(runtime, 'runtime_create_process_params')
    if not order(params, 'dxvk_resolve_version(',
                 'runtime_pipeline_tag( target, graphics_path[0] != 0, vkd3d_path[0] != 0, dxvk.version, '
                 'vkd3d.version );'):
        return 'the tag is not set from the DXVK the runtime resolved'
    back = function(runtime, 'return_to_launcher')
    if not order(back, 'if (&wine_nx_pipeline_record_finish) wine_nx_pipeline_record_finish();',
                 'release_thread_local_pages();', 'run_closing_step( stop_mesa_workers'):
        return 'the recorder is not finished before the exit takes the heap back'
    return None


def main():
    vulkan = (root / 'dlls/win32u/vulkan.c').read_text(encoding='utf-8')
    runtime = (root / 'horizon-wine/source/runtime.c').read_text(encoding='utf-8')
    error = check(vulkan, runtime)
    if error:
        print('FAIL', error)
        return 1
    mutants = {
        'a failed sampler recorded': ('v', 'if (res == VK_SUCCESS && nxp_rec_active())\n        nxp_rec_object( '
                                      'NX_REC_HANDLE( device ), NXP_REC_SAMPLER',
                                      'if (nxp_rec_active())\n        nxp_rec_object( NX_REC_HANDLE( device ), '
                                      'NXP_REC_SAMPLER'),
        'any error records pipelines': ('v', 'if ((res == VK_SUCCESS || res == VK_PIPELINE_COMPILE_REQUIRED) && '
                                        'nxp_rec_active())\n        for (i = 0; i < count; i++)\n            if '
                                        '(pipelines[i])\n                nxp_rec_pipeline( NX_REC_HANDLE( device ), '
                                        'NXP_REC_GFX',
                                        'if (nxp_rec_active())\n        for (i = 0; i < count; i++)\n            if '
                                        '(pipelines[i])\n                nxp_rec_pipeline( NX_REC_HANDLE( device ), '
                                        'NXP_REC_GFX'),
        'a null pipeline recorded': ('v', '            if (pipelines[i])\n                nxp_rec_pipeline( '
                                     'NX_REC_HANDLE( device ), NXP_REC_COMPUTE',
                                     '                nxp_rec_pipeline( NX_REC_HANDLE( device ), NXP_REC_COMPUTE'),
        'handle out after the free': ('v', '    nxp_rec_destroy( NXP_REC_DSL, NX_REC_HANDLE( layout ) );\n'
                                      '    nx_host_destroy_set_layout( device, layout, allocator );',
                                      '    nx_host_destroy_set_layout( device, layout, allocator );\n'
                                      '    nxp_rec_destroy( NXP_REC_DSL, NX_REC_HANDLE( layout ) );'),
        'pipeline out under another type': ('v', 'nxp_rec_destroy( NXP_REC_GFX, NX_REC_HANDLE( pipeline ) );',
                                            'nxp_rec_destroy( NXP_REC_COMPUTE, NX_REC_HANDLE( pipeline ) );'),
        'device purge gone': ('v', '    nxp_rec_device_destroyed( NX_REC_HANDLE( device ) );\n', ''),
        'wrappers always on': ('v', '    if (nxp_rec_active())\n    {\n        NX_TIME_FUNC( vkDestroyShaderModule',
                               '    {\n        NX_TIME_FUNC( vkDestroyShaderModule'),
        'identifier wrapper not put': ('v', '        NX_TIME_FUNC( vkGetShaderModuleIdentifierEXT, '
                                       'nx_host_get_module_identifier, nx_get_module_identifier )\n', ''),
        'device not recorded': ('v', '    if (nxp_rec_active()) nxp_rec_device( NX_REC_HANDLE( host_device ), '
                                'create_info );\n', ''),
        'record switch off by default': ('r', 'config_bool( NXP_SWITCH_RECORD, 1,', 'config_bool( NXP_SWITCH_RECORD, 0,'),
        'tag kept from before': ('r', '    wine_nx_pipeline_tag[0] = wine_nx_pipeline_game[0] = 0;\n', ''),
        'switch ignored': ('r', 'if (!runtime_pipeline_record || !graphics) return;', 'if (!graphics) return;'),
        'the child program as the game': ('r', 'nxp_game_dir( game, runtime_chain_owner_or( target ) );',
                                          'nxp_game_dir( game, target );'),
        'never finished': ('r', '        if (&wine_nx_pipeline_record_finish) wine_nx_pipeline_record_finish();\n', ''),
        'start not noted without the launcher': ('r', '    if (&pipeline_prebuild_note_start_once) '
                                                 'pipeline_prebuild_note_start_once( game );\n', ''),
    }
    for name, (which, old, new) in mutants.items():
        v, r = vulkan, runtime
        if which == 'v':
            if v.count(old) != 1:
                print('FAIL mutant did not apply:', name)
                return 1
            v = v.replace(old, new)
        else:
            if r.count(old) != 1:
                print('FAIL mutant did not apply:', name)
                return 1
            r = r.replace(old, new)
        if check(v, r) is None:
            print('FAIL mutant survived:', name)
            return 1
        print('mutant fails as it should:', name)
    print('check_pipeline_record_hooks: ok (%d mutants caught)' % len(mutants))
    return 0


if __name__ == '__main__':
    sys.exit(main())
