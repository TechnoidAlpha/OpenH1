/*
HOST_DISPLAY_WIN.C

display.hdr (#1122): what Windows says of the display a window is on that
SDL does not (its headroom and SDR white are SDL's: host_vulkan.c), its
black and its full-frame peak in nits, as DXGI's IDXGIOutput6::GetDesc1
reports them (the Windows HDR Calibration app's values where it has run).
The output is the one whose monitor the window is on, found on the adapter
whose LUID is the Vulkan device's, else on any adapter (a laptop's display
on its integrated GPU while another draws). dxgi.dll is loaded as it is
asked, so that nothing links it.
*/

#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dxgi1_6.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* (their own, so that dxguid.lib is not needed) */
static const GUID factory_iid = { 0x770aae78, 0xf26f, 0x4dba, { 0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87 } };
static const GUID output6_iid = { 0x068346e8, 0xaaec, 0x4b84, { 0xad, 0xd7, 0x13, 0x7f, 0x51, 0x3f, 0x77, 0xa1 } };

/* the output of an adapter that shows a monitor, its description read
into description; 0 if none does */
static int adapter_output(IDXGIAdapter1 *adapter, HMONITOR monitor, DXGI_OUTPUT_DESC1 *description)
{
	IDXGIOutput *output;
	UINT index;

	for (index = 0; IDXGIAdapter1_EnumOutputs(adapter, index, &output) == S_OK; index++)
	{
		DXGI_OUTPUT_DESC plain;
		IDXGIOutput6 *output6 = NULL;
		int found = 0;

		if (IDXGIOutput_GetDesc(output, &plain) == S_OK && plain.Monitor == monitor &&
			IDXGIOutput_QueryInterface(output, &output6_iid, (void **)&output6) == S_OK)
		{
			found = IDXGIOutput6_GetDesc1(output6, description) == S_OK;
			IDXGIOutput6_Release(output6);
		}
		IDXGIOutput_Release(output);
		if (found)
			return 1;
	}
	return 0;
}

static IDXGIFactory1 *factory_make(void)
{
	typedef HRESULT (WINAPI *create_factory_function)(REFIID, void **);
	static HMODULE dxgi;
	static create_factory_function create_factory;
	IDXGIFactory1 *factory = NULL;

	if (!dxgi)
	{
		dxgi = LoadLibraryW(L"dxgi.dll");
		if (dxgi)
			create_factory = (create_factory_function)(void *)GetProcAddress(dxgi, "CreateDXGIFactory1");
	}
	if (!create_factory || create_factory(&factory_iid, (void **)&factory) != S_OK)
		return NULL;
	return factory;
}

/* #1283: each adapter DXGI lists, told to each (its description in UTF-8,
vendor ID, dedicated video memory, LUID, and whether it is a software one,
like the Basic Render Driver); the count told */
int host_display_adapters(void (*each)(void *context, const char *name, unsigned vendor, unsigned device,
	unsigned long long dedicated_memory, const unsigned char luid[8], int software), void *context)
{
	IDXGIFactory1 *factory = factory_make();
	IDXGIAdapter1 *adapter;
	UINT index;
	int count = 0;

	if (!factory)
		return 0;
	for (index = 0; IDXGIFactory1_EnumAdapters1(factory, index, &adapter) == S_OK; index++)
	{
		DXGI_ADAPTER_DESC1 description;
		char name[128];

		if (IDXGIAdapter1_GetDesc1(adapter, &description) == S_OK)
		{
			if (!WideCharToMultiByte(CP_UTF8, 0, description.Description, -1, name, (int)sizeof(name), NULL, NULL))
				strcpy(name, "an adapter");
			each(context, name, description.VendorId, description.DeviceId, (unsigned long long)description.DedicatedVideoMemory,
				(const unsigned char *)&description.AdapterLuid, (description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0);
			count++;
		}
		IDXGIAdapter1_Release(adapter);
	}
	IDXGIFactory1_Release(factory);
	return count;
}

/* #1269: the LUID of the adapter whose output shows the window's monitor
(physical_choose prefers the Vulkan device of that LUID among its equals);
0 if none is found */
int host_display_adapter_luid(void *window, unsigned char luid[8])
{
	IDXGIFactory1 *factory;
	IDXGIAdapter1 *adapter;
	HMONITOR monitor;
	UINT index;
	int found = 0;

	if (!window || !(monitor = MonitorFromWindow((HWND)window, MONITOR_DEFAULTTONEAREST)) || !(factory = factory_make()))
		return 0;
	for (index = 0; !found && IDXGIFactory1_EnumAdapters1(factory, index, &adapter) == S_OK; index++)
	{
		IDXGIOutput *output;
		UINT output_index;

		for (output_index = 0; !found && IDXGIAdapter1_EnumOutputs(adapter, output_index, &output) == S_OK;
			output_index++)
		{
			DXGI_OUTPUT_DESC description;
			DXGI_ADAPTER_DESC1 adapter_description;

			if (IDXGIOutput_GetDesc(output, &description) == S_OK && description.Monitor == monitor &&
				IDXGIAdapter1_GetDesc1(adapter, &adapter_description) == S_OK)
			{
				memcpy(luid, &adapter_description.AdapterLuid, 8);
				found = 1;
			}
			IDXGIOutput_Release(output);
		}
		IDXGIAdapter1_Release(adapter);
	}
	IDXGIFactory1_Release(factory);
	return found;
}

/* Windows's SDR content brightness slider for monitor, in 80-nit units
(SDRWhiteLevel / 1000, same scale as SDL_PROP_WINDOW_SDR_WHITE_LEVEL_FLOAT);
0 if unavailable */
static float monitor_sdr_white_level(HMONITOR monitor)
{
	typedef LONG (WINAPI *get_sizes_fn)(UINT32, UINT32 *, UINT32 *);
	typedef LONG (WINAPI *query_config_fn)(UINT32, UINT32 *, DISPLAYCONFIG_PATH_INFO *, UINT32 *,
		DISPLAYCONFIG_MODE_INFO *, DISPLAYCONFIG_TOPOLOGY_ID *);
	typedef LONG (WINAPI *get_info_fn)(DISPLAYCONFIG_DEVICE_INFO_HEADER *);
	static int loaded;
	static get_sizes_fn get_sizes;
	static query_config_fn query_config;
	static get_info_fn get_info;
	MONITORINFOEXW info;
	UINT32 path_count = 0, mode_count = 0, i;
	DISPLAYCONFIG_PATH_INFO *paths = NULL;
	DISPLAYCONFIG_MODE_INFO *modes = NULL;
	LONG status;
	float sdr_white = 0.0f;

	if (!loaded)
	{
		HMODULE user32 = GetModuleHandleW(L"user32.dll");

		if (user32)
		{
			get_sizes = (get_sizes_fn)(void *)GetProcAddress(user32, "GetDisplayConfigBufferSizes");
			query_config = (query_config_fn)(void *)GetProcAddress(user32, "QueryDisplayConfig");
			get_info = (get_info_fn)(void *)GetProcAddress(user32, "DisplayConfigGetDeviceInfo");
		}
		loaded = 1;
	}
	if (!get_sizes || !query_config || !get_info)
		return 0.0f;
	memset(&info, 0, sizeof(info));
	info.cbSize = sizeof(info);
	if (!GetMonitorInfoW(monitor, (MONITORINFO *)&info))
		return 0.0f;
	do
	{
		DISPLAYCONFIG_PATH_INFO *new_paths;
		DISPLAYCONFIG_MODE_INFO *new_modes;

		if (get_sizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) != ERROR_SUCCESS || !path_count)
			goto done;
		new_paths = (DISPLAYCONFIG_PATH_INFO *)realloc(paths, path_count * sizeof(*paths));
		if (!new_paths)
			goto done;
		paths = new_paths;
		new_modes = (DISPLAYCONFIG_MODE_INFO *)realloc(modes, (mode_count ? mode_count : 1) * sizeof(*modes));
		if (!new_modes)
			goto done;
		modes = new_modes;
		status = query_config(QDC_ONLY_ACTIVE_PATHS, &path_count, paths, &mode_count, modes, NULL);
	} while (status == ERROR_INSUFFICIENT_BUFFER);
	if (status == ERROR_SUCCESS)
	{
		for (i = 0; i < path_count; i++)
		{
			DISPLAYCONFIG_SOURCE_DEVICE_NAME source;

			memset(&source, 0, sizeof(source));
			source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
			source.header.size = sizeof(source);
			source.header.adapterId = paths[i].sourceInfo.adapterId;
			source.header.id = paths[i].sourceInfo.id;
			if (get_info(&source.header) == ERROR_SUCCESS &&
				wcscmp(info.szDevice, source.viewGdiDeviceName) == 0)
			{
				struct
				{
					DISPLAYCONFIG_DEVICE_INFO_HEADER header;
					ULONG sdr_white_level;
				} white;

				memset(&white, 0, sizeof(white));
				white.header.type = (DISPLAYCONFIG_DEVICE_INFO_TYPE)11;
				white.header.size = sizeof(white);
				white.header.adapterId = paths[i].targetInfo.adapterId;
				white.header.id = paths[i].targetInfo.id;
				if (get_info(&white.header) == ERROR_SUCCESS && white.sdr_white_level > 0)
					sdr_white = (float)white.sdr_white_level / 1000.0f;
				break;
			}
		}
	}
done:
	free(paths);
	free(modes);
	return sdr_white;
}

int host_display_luminance(const unsigned char luid[8], void *window, int *hdr_enabled, float *sdr_white_level,
	float *black_nits, float *peak_nits, float *full_frame_nits, float primaries[8])
{
	DXGI_OUTPUT_DESC1 description;
	IDXGIFactory1 *factory;
	IDXGIAdapter1 *adapter;
	HMONITOR monitor;
	UINT index;
	int pass, found = 0;

	if (hdr_enabled)
		*hdr_enabled = 0;
	if (sdr_white_level)
		*sdr_white_level = 0.0f;
	*black_nits = *peak_nits = *full_frame_nits = 0.0f;
	if (!window)
		return 0;
	monitor = MonitorFromWindow((HWND)window, MONITOR_DEFAULTTONEAREST);
	if (!monitor)
		return 0;
	/* (a factory of its own each time: one's outputs keep the descriptions
	they had when it was made) */
	if (!(factory = factory_make()))
		return 0;
	/* (the Vulkan device's adapter first; then any) */
	for (pass = luid ? 0 : 1; pass < 2 && !found; pass++)
	{
		for (index = 0; !found && IDXGIFactory1_EnumAdapters1(factory, index, &adapter) == S_OK; index++)
		{
			DXGI_ADAPTER_DESC1 adapter_description;
			int ours = luid && IDXGIAdapter1_GetDesc1(adapter, &adapter_description) == S_OK &&
				!memcmp(&adapter_description.AdapterLuid, luid, 8);

			if (pass == 1 || ours)
				found = adapter_output(adapter, monitor, &description);
			IDXGIAdapter1_Release(adapter);
		}
	}
	IDXGIFactory1_Release(factory);
	if (!found)
		return 0;
	if (hdr_enabled)
		*hdr_enabled = description.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ? 1 : 0;
	if (sdr_white_level && description.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)
		*sdr_white_level = monitor_sdr_white_level(monitor);
	*black_nits = description.MinLuminance > 0.0f ? description.MinLuminance : 0.0f;
	*peak_nits = description.MaxLuminance > 0.0f ? description.MaxLuminance : 0.0f;
	*full_frame_nits = description.MaxFullFrameLuminance > 0.0f ? description.MaxFullFrameLuminance : 0.0f;
	if (primaries)
	{
		primaries[0] = description.RedPrimary[0];
		primaries[1] = description.RedPrimary[1];
		primaries[2] = description.GreenPrimary[0];
		primaries[3] = description.GreenPrimary[1];
		primaries[4] = description.BluePrimary[0];
		primaries[5] = description.BluePrimary[1];
		primaries[6] = description.WhitePoint[0];
		primaries[7] = description.WhitePoint[1];
	}
	return 1;
}
