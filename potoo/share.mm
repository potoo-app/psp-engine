#include "potoo/share.h"

#import <CoreVideo/CoreVideo.h>
#import <Metal/Metal.h>
#import <MetalPerformanceShaders/MetalPerformanceShaders.h>

#include <algorithm>
#include <mutex>
#include <time.h>

#include "Common/GPU/Metal/MetalRenderManager.h"

// The render manager drops what it was given to release once the GPU is done with the frame.
@interface PotooFrameDone : NSObject
@property(nonatomic, copy) dispatch_block_t then;
@end

@implementation PotooFrameDone
- (void)dealloc {
	_then();
}
@end

namespace {

constexpr int COPIES = 3;
constexpr int HELD_BUFFERS = 6;
constexpr size_t ROW_ALIGNMENT = 256;

std::mutex g_lock;
PotooPictureCallback g_picture;
void *g_context;
int g_side;
uint64_t g_interval;
uint64_t g_next;
int g_copies;
CVPixelBufferPoolRef g_pool;
int g_poolWidth, g_poolHeight;

dispatch_group_t Copies() {
	static dispatch_group_t group = dispatch_group_create();
	return group;
}

CVPixelBufferRef NewBuffer(int width, int height) {
	if (width != g_poolWidth || height != g_poolHeight || !g_pool) {
		CVPixelBufferPoolRelease(g_pool);
		g_pool = nullptr;
		NSDictionary *kind = @{
			(id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA),
			(id)kCVPixelBufferWidthKey : @(width),
			(id)kCVPixelBufferHeightKey : @(height),
			(id)kCVPixelBufferIOSurfacePropertiesKey : @{},
			(id)kCVPixelBufferMetalCompatibilityKey : @YES,
		};
		if (CVPixelBufferPoolCreate(nullptr, nullptr, (__bridge CFDictionaryRef)kind, &g_pool) != kCVReturnSuccess) {
			return nullptr;
		}
		g_poolWidth = width;
		g_poolHeight = height;
	}
	CVPixelBufferRef buffer = nullptr;
	NSDictionary *limit = @{(id)kCVPixelBufferPoolAllocationThresholdKey : @(HELD_BUFFERS)};
	CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(nullptr, g_pool, (__bridge CFDictionaryRef)limit, &buffer);
	return buffer;
}

void Finish(CVPixelBufferRef buffer, uint64_t time) {
	{
		std::lock_guard<std::mutex> guard(g_lock);
		g_copies--;
		if (g_picture && buffer) {
			g_picture(g_context, buffer, time);
		}
	}
	CVPixelBufferRelease(buffer);
	dispatch_group_leave(Copies());
}

// The copy is as large as the layer. What is handed over is as large as it was asked for.
void Shrink(id<MTLCommandQueue> queue, id<MTLBuffer> copy, int width, int height, size_t stride, uint64_t time) {
	CVPixelBufferRef buffer = nullptr;
	{
		std::lock_guard<std::mutex> guard(g_lock);
		if (g_picture) {
			const double scale = std::min(1.0, (double)g_side / std::min(width, height));
			buffer = NewBuffer(std::max(2, (int)(width * scale / 2 + 0.5) * 2), std::max(2, (int)(height * scale / 2 + 0.5) * 2));
		}
	}
	if (!buffer) {
		Finish(nullptr, time);
		return;
	}
	MTLTextureDescriptor *from = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:width height:height mipmapped:NO];
	from.storageMode = copy.storageMode;
	from.usage = MTLTextureUsageShaderRead;
	id<MTLTexture> source = [copy newTextureWithDescriptor:from offset:0 bytesPerRow:stride];
	MTLTextureDescriptor *to = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:CVPixelBufferGetWidth(buffer) height:CVPixelBufferGetHeight(buffer) mipmapped:NO];
	to.storageMode = MTLStorageModeShared;
	to.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
	id<MTLTexture> target = [queue.device newTextureWithDescriptor:to iosurface:CVPixelBufferGetIOSurface(buffer) plane:0];
	id<MTLCommandBuffer> commands = [queue commandBuffer];
	if (!source || !target || !commands) {
		CVPixelBufferRelease(buffer);
		Finish(nullptr, time);
		return;
	}
	[[[MPSImageBilinearScale alloc] initWithDevice:queue.device] encodeToCommandBuffer:commands sourceTexture:source destinationTexture:target];
	[commands addCompletedHandler:^(id<MTLCommandBuffer> done) {
		const bool drawn = done.status == MTLCommandBufferStatusCompleted;
		if (!drawn) {
			CVPixelBufferRelease(buffer);
		}
		Finish(drawn ? buffer : nullptr, time);
	}];
	[commands commit];
}

}  // namespace

void PotooShareFrame(void *data) {
	MetalRenderManager *manager = (MetalRenderManager *)data;
	const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
	{
		std::lock_guard<std::mutex> guard(g_lock);
		// A picture a little early is in time, or every second one would be left out at the game's own rate.
		if (!g_picture || now + g_interval / 4 < g_next || g_copies >= COPIES) {
			return;
		}
		g_next = std::max(g_next + g_interval, now);
		g_copies++;
	}
	dispatch_group_enter(Copies());
	const int width = manager->BackbufferWidth(), height = manager->BackbufferHeight();
	const size_t stride = ((size_t)width * 4 + ROW_ALIGNMENT - 1) / ROW_ALIGNMENT * ROW_ALIGNMENT;
	id<MTLCommandQueue> queue = manager->Queue();
	id<MTLBuffer> copy = [manager->Device() newBufferWithLength:stride * height options:MTLResourceStorageModePrivate];
	if (!copy) {
		Finish(nullptr, now);
		return;
	}
	manager->CopyTextureToBuffer(nil, 0, 0, MTLOriginMake(0, 0, 0), MTLSizeMake(width, height, 1), copy, 0, (uint32_t)stride, (uint32_t)(stride * height), MTLBlitOptionNone, manager->Backbuffer());
	PotooFrameDone *done = [PotooFrameDone new];
	done.then = ^{
		Shrink(queue, copy, width, height, stride, now);
	};
	manager->DeferRelease(done);
}

void PotooShareEnd() {
	dispatch_group_wait(Copies(), DISPATCH_TIME_FOREVER);
	std::lock_guard<std::mutex> guard(g_lock);
	CVPixelBufferPoolRelease(g_pool);
	g_pool = nullptr;
}

bool potoo_engine_share(int32_t side, int32_t rate, PotooPictureCallback picture, void *context) {
	std::lock_guard<std::mutex> guard(g_lock);
	g_picture = side > 0 && rate > 0 ? picture : nullptr;
	g_context = context;
	g_side = side;
	g_interval = rate > 0 ? 1000000000ull / rate : 0;
	g_next = 0;
	return true;
}
