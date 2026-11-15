#!/usr/bin/env python3
"""Run dlls/win32u/vulkan.c's sRGB swapchain pieces on the host: the Switch
surface's two UNORM formats get their sRGB twins after them, the counts and
VK_INCOMPLETE of vkGetPhysicalDeviceSurfaceFormatsKHR hold, and an sRGB
swapchain is made as a UNORM one with mutable format and both view formats.
The copy of DXVK 2.4.1 and DXVK-Sarek (format picked from the list, back
buffer sampled through its sRGB view, written through the swap image's view)
then keeps a pixel's value, which it did not on the surface's own list; the
pick of DXVK 2.7.1 stays the same. Each of a few mutants must fail."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/win32u/vulkan.c').read_text()


def block(text, marker):
    """The definition that starts with marker, not a declaration of it."""
    start = text.index(marker)
    while text.index(';', start) < text.index('{', start):
        start = text.index(marker, start + 1)
    end = text.index('{', start) + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end] + '\n'


fixture = r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windef.h>
#include <winbase.h>
#include <wine/vulkan.h>

#define H(type, value) ((type)(uintptr_t)(value))

struct vulkan_instance { PFN_vkGetPhysicalDeviceSurfaceFormatsKHR p_vkGetPhysicalDeviceSurfaceFormatsKHR; };
struct vulkan_physical_device {
    struct vulkan_instance *instance;
    struct { VkPhysicalDevice physical_device; } host;
    struct { unsigned has_VK_KHR_swapchain_mutable_format : 1; } extensions;
};
struct surface { struct { struct { VkSurfaceKHR surface; } host; } obj; };

static VkSurfaceFormatKHR host_formats[8];
static uint32_t host_count;
static struct surface the_surface = { { { H(VkSurfaceKHR, 0x20) } } };
static struct vulkan_physical_device the_physical;

static struct vulkan_physical_device *vulkan_physical_device_from_handle(VkPhysicalDevice handle)
{ assert(handle == H(VkPhysicalDevice, 0x10)); return &the_physical; }
static struct surface *surface_from_handle(VkSurfaceKHR handle)
{ assert(handle == H(VkSurfaceKHR, 0x30)); return &the_surface; }

static VkResult VKAPI_PTR host_get_formats(VkPhysicalDevice p, VkSurfaceKHR s, uint32_t *count, VkSurfaceFormatKHR *formats)
{
    assert(p == H(VkPhysicalDevice, 0x11) && s == H(VkSurfaceKHR, 0x20));
    if (!formats) { *count = host_count; return VK_SUCCESS; }
    if (*count > host_count) *count = host_count;
    memcpy(formats, host_formats, *count * sizeof(*formats));
    return *count < host_count ? VK_INCOMPLETE : VK_SUCCESS;
}

@CODE@

static struct vulkan_instance the_instance = { host_get_formats };

static uint32_t query(VkSurfaceFormatKHR *formats, uint32_t room, VkResult *res)
{
    uint32_t count = room;
    *res = win32u_vkGetPhysicalDeviceSurfaceFormatsKHR(H(VkPhysicalDevice, 0x10), H(VkSurfaceKHR, 0x30),
                                                       &count, formats);
    return count;
}

/* DXVK 2.4.1 and DXVK-Sarek: D3D11SwapChain::PickFormats and Presenter::pickFormat. */
static VkFormat pick_old(const VkSurfaceFormatKHR *supported, uint32_t n, BOOL srgb_back_buffer)
{
    const VkFormat desired[2][2] = {{ VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM },
                                    { VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_B8G8R8A8_SRGB }};
    uint32_t i, j;

    for (i = 0; i < 2; i++)
        for (j = 0; j < n; j++)
            if (supported[j].format == desired[srgb_back_buffer][i] &&
                supported[j].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) return supported[j].format;
    for (j = 0; j < n; j++)
        if ((nx_unorm_twin(supported[j].format) != VK_FORMAT_UNDEFINED) == srgb_back_buffer) return supported[j].format;
    return supported[0].format;
}

/* DXVK 2.7.1: GetSurfaceFormat, then pickFormat asks for the UNORM twin. */
static VkFormat pick_new(const VkSurfaceFormatKHR *supported, uint32_t n)
{
    uint32_t j;
    for (j = 0; j < n; j++) if (supported[j].format == VK_FORMAT_R8G8B8A8_UNORM) return supported[j].format;
    return supported[0].format;
}

static double decode(double v) { return v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4); }
static double encode(double v) { return v <= 0.0031308 ? v * 12.92 : 1.055 * pow(v, 1.0 / 2.4) - 0.055; }

/* The byte the screen gets for a back buffer byte in the old copy: read through
 * the sRGB back buffer's view, written through a view of the swapchain format. */
static int old_copy(int byte, VkFormat swap_view)
{
    double linear = decode(byte / 255.0);
    double out = nx_unorm_twin(swap_view) ? encode(linear) : linear;
    return (int)lround(out * 255.0);
}

int main(void)
{
    static const VkSurfaceFormatKHR nvk[2] = {{ VK_FORMAT_R8G8B8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR },
                                              { VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR }};
    VkSurfaceFormatKHR got[8];
    VkResult res;
    uint32_t n;

    the_physical.instance = &the_instance;
    the_physical.host.physical_device = H(VkPhysicalDevice, 0x11);
    memcpy(host_formats, nvk, sizeof(nvk));
    host_count = 2;

    /* Without mutable format the host's list is given as it is. */
    assert(query(NULL, 0, &res) == 2 && res == VK_SUCCESS);
    n = query(got, 8, &res);
    assert(n == 2 && res == VK_SUCCESS && got[0].format == VK_FORMAT_R8G8B8A8_UNORM);
    /* Old DXVK with an sRGB back buffer: a UNORM swapchain, a darker pixel. */
    assert(pick_old(got, n, TRUE) == VK_FORMAT_R8G8B8A8_UNORM);
    assert(old_copy(128, pick_old(got, n, TRUE)) == 55);

    the_physical.extensions.has_VK_KHR_swapchain_mutable_format = 1;
    assert(query(NULL, 0, &res) == 4 && res == VK_SUCCESS);
    n = query(got, 8, &res);
    assert(n == 4 && res == VK_SUCCESS);
    assert(got[0].format == VK_FORMAT_R8G8B8A8_UNORM && got[1].format == VK_FORMAT_B8G8R8A8_UNORM);
    assert(got[2].format == VK_FORMAT_R8G8B8A8_SRGB && got[3].format == VK_FORMAT_B8G8R8A8_SRGB);
    for (int i = 0; i < 4; i++) assert(got[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR);
    n = query(got, 3, &res);
    assert(n == 3 && res == VK_INCOMPLETE && got[2].format == VK_FORMAT_R8G8B8A8_SRGB);
    n = query(got, 8, &res);

    /* Old DXVK now gets an sRGB swapchain and every byte comes through. */
    assert(pick_old(got, n, TRUE) == VK_FORMAT_R8G8B8A8_SRGB);
    for (int byte = 0; byte < 256; byte++) assert(old_copy(byte, pick_old(got, n, TRUE)) == byte);
    /* A UNORM back buffer and DXVK 2.7.1 pick what they picked before. */
    assert(pick_old(got, n, FALSE) == VK_FORMAT_R8G8B8A8_UNORM);
    assert(pick_new(got, n) == VK_FORMAT_R8G8B8A8_UNORM);

    /* A twin the surface has, and other color spaces, are not added. */
    host_formats[1].format = VK_FORMAT_R8G8B8A8_SRGB;
    host_formats[2].format = VK_FORMAT_B8G8R8A8_UNORM;
    host_formats[2].colorSpace = VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT;
    host_count = 3;
    n = query(got, 8, &res);
    assert(n == 3 && res == VK_SUCCESS && got[1].format == VK_FORMAT_R8G8B8A8_SRGB);

    {
        VkSwapchainCreateInfoKHR info = { .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
        VkSwapchainPresentScalingCreateInfoEXT scaling = { .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_SCALING_CREATE_INFO_EXT };
        VkImageFormatListCreateInfo list, own = { .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO };
        VkFormat views[2], own_views[2] = { VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_B8G8R8A8_UNORM };

        /* A UNORM swapchain stays as asked. */
        info.imageFormat = VK_FORMAT_R8G8B8A8_UNORM;
        assert(!nx_srgb_swapchain(&info, &list, views));
        assert(info.imageFormat == VK_FORMAT_R8G8B8A8_UNORM && !info.flags && !info.pNext);

        /* An sRGB one becomes UNORM with both view formats, ahead of the chain. */
        info.imageFormat = VK_FORMAT_R8G8B8A8_SRGB;
        info.pNext = &scaling;
        assert(nx_srgb_swapchain(&info, &list, views));
        assert(info.imageFormat == VK_FORMAT_R8G8B8A8_UNORM);
        assert(info.flags == VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR);
        assert(info.pNext == &list && list.pNext == &scaling);
        assert(list.sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO && list.viewFormatCount == 2);
        assert(list.pViewFormats == views && views[0] == VK_FORMAT_R8G8B8A8_UNORM && views[1] == VK_FORMAT_R8G8B8A8_SRGB);

        /* A program's own list that holds the UNORM format is kept. */
        info.imageFormat = VK_FORMAT_B8G8R8A8_SRGB;
        info.flags = VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR;
        info.pNext = &scaling;
        scaling.pNext = &own;
        own.viewFormatCount = 2;
        own.pViewFormats = own_views;
        assert(nx_srgb_swapchain(&info, &list, views));
        assert(info.imageFormat == VK_FORMAT_B8G8R8A8_UNORM && info.pNext == &scaling && scaling.pNext == &own);

        /* One without it leaves the swapchain as asked. */
        info.imageFormat = VK_FORMAT_B8G8R8A8_SRGB;
        own.viewFormatCount = 1;
        assert(!nx_srgb_swapchain(&info, &list, views) && info.imageFormat == VK_FORMAT_B8G8R8A8_SRGB);
    }
    puts("Vulkan sRGB: twins after the surface's formats, counts, mutable UNORM swapchain, old DXVK's copy passed");
    return 0;
}
'''

markers = ('static VkFormat nx_srgb_twin(', 'static VkFormat nx_unorm_twin(', 'static uint32_t nx_add_srgb_twins(',
           'static BOOL nx_srgb_swapchain(', 'static VkResult win32u_vkGetPhysicalDeviceSurfaceFormatsKHR(')

# The parts this test does not run, read from the source.
create = block(source, 'static VkResult win32u_vkCreateSwapchainKHR(')
assert 'nx_srgb = nx_srgb_swapchain( &create_info_host, &nx_view_list, nx_view_formats );' in create
assert '!swapchain->fshack_dpi && device->extensions.has_VK_KHR_swapchain_mutable_format' in create
assert create.index('nx_srgb_swapchain( &create_info_host') < create.index('swapchain->nx_format = create_info_host.imageFormat;')
assert create.index('nx_srgb_swapchain( &create_info_host') < create.index('p_vkCreateSwapchainKHR( device->host.device')
assert 'device->extensions.has_VK_KHR_swapchain_mutable_format = 1;' in block(source, 'static VkResult convert_device_create_info(')
assert 'srgb_views ? " views=unorm+srgb" : ""' in source


def run(text, directory, name):
    code = ''.join(block(text, marker) for marker in markers)
    path = directory / f'{name}.c'
    path.write_text(fixture.replace('@CODE@', code))
    subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-D__SWITCH__', '-D_WIN64', '-DWINE_UNIX_LIB',
                    '-D__WINESRC__', '-I', str(root / 'include'), str(path), '-o', str(directory / name),
                    '-lm'], check=True)
    return subprocess.run([str(directory / name)], stdout=subprocess.DEVNULL,
                          stderr=subprocess.DEVNULL).returncode == 0


mutants = [
    ('formats[total++].colorSpace = formats[i].colorSpace;', 'formats[total].colorSpace = formats[i].colorSpace;',
     'no twins added'),
    ('if (j < total) continue;', '', 'a twin the surface has added again'),
    ('formats[i].colorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) continue;', 'FALSE) continue;',
     'a linear color space twinned'),
    ('if (*format_count < total) res = VK_INCOMPLETE;', 'if (*format_count < total) res = VK_SUCCESS;',
     'a short array without VK_INCOMPLETE'),
    ('    info->flags |= VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR;\n    return TRUE;\n}',
     '    return TRUE;\n}', 'no mutable format'),
    ('view_formats[0] = unorm;', 'view_formats[0] = info->imageFormat;', 'no UNORM view format'),
    ('if (i == own->viewFormatCount) return FALSE;', '', "a program's list without the UNORM format"),
]

with tempfile.TemporaryDirectory(prefix='vulkan-srgb-') as directory:
    directory = Path(directory)
    if not run(source, directory, 'test'):
        sys.exit('FAIL: sRGB swapchain test')
    for i, (old, new, what) in enumerate(mutants):
        assert source.count(old) == 1, old
        if run(source.replace(old, new), directory, f'mutant{i}'):
            sys.exit(f'FAIL: mutant "{what}" passed the test')
        print(f'mutant caught: {what}')
print('PASS: Vulkan sRGB swapchain')
