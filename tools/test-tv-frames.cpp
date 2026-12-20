// SPDX-License-Identifier: MIT
// Standalone interoperability check for the Vulkan renderer and the Helios
// D3D11 frame consumer. Run explicitly on Windows, outside the game.
#include "frame_channel.h"
#include <volk.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { std::printf("Failed line %d: %s\n", __LINE__, #expr); return 1; } } while (0)
#define VK_OK(expr) do { auto rc = (expr); if (rc != VK_SUCCESS) { std::printf("Vulkan %d at line %d\n", int(rc), __LINE__); return 1; } } while (0)

int main()
{
	using namespace arcadia_frames;
	ComPtr<ID3D11Device> gpu;
	CHECK(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
		D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, gpu.GetAddressOf(), nullptr, nullptr)));
	producer surface;
	CHECK(surface.create(gpu.Get(), {1, 1280, 720, DXGI_FORMAT_R8G8B8A8_UNORM, 60000, 1001}) == S_OK);
	const auto &desc = surface.info;

	VK_OK(volkInitialize());
	VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
	app.apiVersion = VK_API_VERSION_1_2;
	VkInstanceCreateInfo setup{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
	setup.pApplicationInfo = &app;
	VkInstance instance{};
	VK_OK(vkCreateInstance(&setup, nullptr, &instance));
	volkLoadInstance(instance);
	uint32_t count = 0;
	VK_OK(vkEnumeratePhysicalDevices(instance, &count, nullptr));
	std::vector<VkPhysicalDevice> devices(count);
	VK_OK(vkEnumeratePhysicalDevices(instance, &count, devices.data()));
	VkPhysicalDevice physical{};
	for (auto device : devices) {
		VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
		VkPhysicalDeviceProperties2 prop{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
		vkGetPhysicalDeviceProperties2(device, &prop);
		if (id.deviceLUIDValid && std::memcmp(&desc.adapter, id.deviceLUID, VK_LUID_SIZE) == 0) {
			physical = device;
			std::printf("Matched %s\n", prop.properties.deviceName);
			break;
		}
	}
	CHECK(physical);
	vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
	std::vector<VkQueueFamilyProperties> queues(count);
	vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, queues.data());
	uint32_t family = 0;
	while (family < count && !(queues[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;
	CHECK(family < count);
	const float priority = 1.f;
	VkDeviceQueueCreateInfo queueInfo{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
	queueInfo.queueFamilyIndex = family;
	queueInfo.queueCount = 1;
	queueInfo.pQueuePriorities = &priority;
	const char *extensions[]{VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME, VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME};
	VkPhysicalDeviceTimelineSemaphoreFeatures timeline{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
	timeline.timelineSemaphore = VK_TRUE;
	VkDeviceCreateInfo create{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &timeline};
	create.pQueueCreateInfos = &queueInfo;
	create.queueCreateInfoCount = 1;
	create.enabledExtensionCount = 2;
	create.ppEnabledExtensionNames = extensions;
	VkDevice device{};
	VK_OK(vkCreateDevice(physical, &create, nullptr, &device));
	volkLoadDevice(device);
	VkQueue queue{};
	vkGetDeviceQueue(device, family, 0, &queue);
	CHECK(vkGetMemoryWin32HandlePropertiesKHR && vkImportSemaphoreWin32HandleKHR);

	constexpr auto type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
	VkExternalMemoryImageCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
	external.handleTypes = type;
	VkImageCreateInfo imageInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &external};
	imageInfo.imageType = VK_IMAGE_TYPE_2D;
	imageInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
	imageInfo.extent = {desc.width, desc.height, 1};
	imageInfo.mipLevels = imageInfo.arrayLayers = 1;
	imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
	imageInfo.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
	VkImage image{};
	VK_OK(vkCreateImage(device, &imageInfo, nullptr, &image));
	VkMemoryRequirements req{};
	vkGetImageMemoryRequirements(device, image, &req);
	VkMemoryWin32HandlePropertiesKHR properties{VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
	VK_OK(vkGetMemoryWin32HandlePropertiesKHR(device, type, surface.image_handle.get(), &properties));
	VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
	dedicated.image = image;
	VkImportMemoryWin32HandleInfoKHR import{VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR, &dedicated};
	import.handleType = type;
	import.handle = surface.image_handle.get();
	VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &import};
	alloc.allocationSize = req.size;
	const auto mask = req.memoryTypeBits & properties.memoryTypeBits;
	CHECK(mask);
	while (!(mask & (1u << alloc.memoryTypeIndex))) ++alloc.memoryTypeIndex;
	VkDeviceMemory memory{};
	VK_OK(vkAllocateMemory(device, &alloc, nullptr, &memory));
	VK_OK(vkBindImageMemory(device, image, memory, 0));

	VkSemaphoreTypeCreateInfo semType{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
	semType.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
	VkSemaphoreCreateInfo semaphoreInfo{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &semType};
	VkSemaphore semaphore{};
	VK_OK(vkCreateSemaphore(device, &semaphoreInfo, nullptr, &semaphore));
	VkImportSemaphoreWin32HandleInfoKHR semImport{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR};
	semImport.semaphore = semaphore;
	semImport.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT;
	semImport.handle = surface.fence_handle.get();
	VK_OK(vkImportSemaphoreWin32HandleKHR(device, &semImport));
	VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
	poolInfo.queueFamilyIndex = family;
	poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	VkCommandPool pool{};
	VK_OK(vkCreateCommandPool(device, &poolInfo, nullptr, &pool));
	VkCommandBufferAllocateInfo cmdInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
	cmdInfo.commandPool = pool;
	cmdInfo.commandBufferCount = 1;
	VkCommandBuffer cmd{};
	VK_OK(vkAllocateCommandBuffers(device, &cmdInfo, &cmd));
	consumer reader;
	CHECK(reader.open(gpu.Get(), desc, surface.image_handle.get(), surface.fence_handle.get()) == S_OK);
	D3D11_TEXTURE2D_DESC pixel{};
	pixel.Width = pixel.Height = pixel.MipLevels = pixel.ArraySize = pixel.SampleDesc.Count = 1;
	pixel.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	pixel.Usage = D3D11_USAGE_STAGING;
	pixel.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	ComPtr<ID3D11Texture2D> test;
	CHECK(SUCCEEDED(gpu->CreateTexture2D(&pixel, nullptr, test.GetAddressOf())));
	owned_handle event(CreateEventW(nullptr, FALSE, FALSE, nullptr), CloseHandle);
	CHECK(event);
	for (unsigned i = 0; i < 60; ++i) {
		const uint64_t ready = i * 2 + 1, consumed = ready + 1;
		VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
		VK_OK(vkBeginCommandBuffer(cmd, &begin));
		VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
		barrier.image = image;
		barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
		barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
		barrier.dstQueueFamilyIndex = family;
		barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; // overwrite the entire image
		barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
		                     0, 0, nullptr, 0, nullptr, 1, &barrier);
		VkClearColorValue color{};
		color.float32[i % 2] = color.float32[3] = 1.f;
		vkCmdClearColorImage(cmd, image, barrier.newLayout, &color, 1, &barrier.subresourceRange);
		std::swap(barrier.srcQueueFamilyIndex, barrier.dstQueueFamilyIndex);
		barrier.oldLayout = barrier.newLayout;
		barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
		barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		barrier.dstAccessMask = 0;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
		                     0, 0, nullptr, 0, nullptr, 1, &barrier);
		VK_OK(vkEndCommandBuffer(cmd));
		VkTimelineSemaphoreSubmitInfo values{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
		values.signalSemaphoreValueCount = 1;
		values.pSignalSemaphoreValues = &ready;
		VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, &values};
		submit.commandBufferCount = submit.signalSemaphoreCount = 1;
		submit.pCommandBuffers = &cmd;
		submit.pSignalSemaphores = &semaphore;
		VK_OK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
		CHECK(SUCCEEDED(reader.fence->SetEventOnCompletion(ready, event.get())));
		CHECK(WaitForSingleObject(event.get(), 2000) == WAIT_OBJECT_0);
		CHECK(reader.receive([&](auto *context, auto *source) {
			D3D11_BOX region{640, 360, 0, 641, 361, 1};
			context->CopySubresourceRegion(test.Get(), 0, 0, 0, 0, source, 0, &region);
			return S_OK;
		}) == S_OK);
		VkSemaphoreWaitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
		wait.semaphoreCount = 1;
		wait.pSemaphores = &semaphore;
		wait.pValues = &consumed;
		VK_OK(vkWaitSemaphores(device, &wait, 2000000000ULL));
		D3D11_MAPPED_SUBRESOURCE data{};
		CHECK(SUCCEEDED(reader.queue->Map(test.Get(), 0, D3D11_MAP_READ, 0, &data)));
		uint32_t actual = *static_cast<const uint32_t *>(data.pData);
		reader.queue->Unmap(test.Get(), 0);
		CHECK(actual == (i % 2 ? 0xff00ff00u : 0xff0000ffu));
	}
	vkDestroyCommandPool(device, pool, nullptr);
	vkDestroySemaphore(device, semaphore, nullptr);
	vkDestroyImage(device, image, nullptr);
	vkFreeMemory(device, memory, nullptr);
	vkDestroyDevice(device, nullptr);
	vkDestroyInstance(instance, nullptr);
	std::puts("Vulkan -> D3D11 60 frames, pixels and bidirectional fence passed");
}
