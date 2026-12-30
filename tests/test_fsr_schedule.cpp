// Exercise the actual FSR 3.1 scheduler without a Vulkan device or game assets.
#include <cassert>
#include <cwchar>
#include "fsr3upscaler/ffx_fsr3upscaler.cpp"

static int clears, passes;
static bool overlay;

static FfxErrorCode record(FfxInterface*, const FfxGpuJobDescription* job) {
    constexpr int locks = 731;
    if (job->jobType == FFX_GPU_JOB_CLEAR_FLOAT && job->clearJobDescriptor.target.internalIndex == locks) {
        assert(!passes);
        for (float value : job->clearJobDescriptor.color) assert(value == 0);
        ++clears;
    }
    if (job->jobType == FFX_GPU_JOB_DISCARD)
        assert(job->discardJobDescriptor.target.internalIndex != locks);
    if (job->jobType == FFX_GPU_JOB_COMPUTE) {
        assert(clears == 1 && !overlay);
        overlay = !std::wcscmp(job->jobLabel, L"Overlay");
        ++passes;
    }
    return FFX_OK;
}

int main() {
    static FfxFsr3UpscalerContext_Private ctx{};
    ctx.firstExecution = true;
    ctx.uavResources[FFX_FSR3UPSCALER_RESOURCE_IDENTIFIER_NEW_LOCKS].internalIndex = 731;
    std::wcscpy(ctx.pipelineDebugView.name, L"Overlay");
    auto& backend = ctx.contextDescription.backendInterface;
    backend.fpScheduleGpuJob = record;
    backend.fpRegisterResource = [](auto*, auto*, auto, auto*) -> FfxErrorCode { return FFX_OK; };
    backend.fpStageConstantBufferDataFunc = [](auto*, auto*, auto, auto*) -> FfxErrorCode { return FFX_OK; };
    backend.fpExecuteGpuJobs = backend.fpUnregisterResources = [](auto*, auto, auto) -> FfxErrorCode { return FFX_OK; };
    backend.fpGetResourceDescription = [](auto*, auto) {
        FfxResourceDescription r{};
        r.type = FFX_RESOURCE_TYPE_TEXTURE2D;
        r.width = 1280;
        r.height = 800;
        return r;
    };
    FfxFsr3UpscalerDispatchDescription d{};
    d.renderSize = ctx.contextDescription.maxRenderSize = {1280, 800};
    d.upscaleSize = ctx.contextDescription.maxUpscaleSize = {2560, 1600};
    d.cameraNear = 1;
    d.cameraFar = 1000;
    d.cameraFovAngleVertical = d.preExposure = 1;
    for (int frame = 0; frame < 4; ++frame) {
        passes = 0;
        overlay = false;
        d.reset = frame == 2;
        d.enableSharpening = frame & 1;
        d.flags = frame >= 2 ? FFX_FSR3UPSCALER_DISPATCH_DRAW_DEBUG_VIEW : 0;
        assert(fsr3upscalerDispatch(&ctx, &d) == FFX_OK);
        assert(overlay == (frame >= 2));
        assert(passes == 7 + int(d.enableSharpening) + int(overlay));
    }
}
