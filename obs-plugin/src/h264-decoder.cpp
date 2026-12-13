#include "h264-decoder.h"

#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>
#include <wmcodecdsp.h>
#include <codecapi.h>
#include <comdef.h>
#include <cstring>

struct H264Decoder::Impl {
    IMFTransform* mft = nullptr;
    bool mfStarted = false;
    bool comInitialized = false;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;
    MFT_OUTPUT_STREAM_INFO outStreamInfo{};
    bool hasOutStreamInfo = false;

    bool ConfigureOutputType() {
        if (!mft) return false;
        for (DWORD idx = 0;; ++idx) {
            IMFMediaType* outType = nullptr;
            HRESULT hr = mft->GetOutputAvailableType(0, idx, &outType);
            if (FAILED(hr)) break;

            GUID subType = GUID_NULL;
            outType->GetGUID(MF_MT_SUBTYPE, &subType);
            if (subType == MFVideoFormat_NV12) {
                hr = mft->SetOutputType(0, outType, 0);
                if (SUCCEEDED(hr)) {
                    UINT64 frameSize = 0;
                    if (SUCCEEDED(outType->GetUINT64(MF_MT_FRAME_SIZE, &frameSize))) {
                        width = static_cast<uint32_t>(frameSize >> 32);
                        height = static_cast<uint32_t>(frameSize & 0xFFFFFFFF);
                    }
                    UINT32 defStride = 0;
                    if (SUCCEEDED(outType->GetUINT32(MF_MT_DEFAULT_STRIDE, &defStride))) {
                        stride = defStride;
                    } else {
                        stride = width;
                    }
                    mft->GetOutputStreamInfo(0, &outStreamInfo);
                    hasOutStreamInfo = true;
                    outType->Release();
                    return true;
                }
            }
            outType->Release();
        }
        return false;
    }
};

H264Decoder::H264Decoder() : impl_(new Impl()) {}

H264Decoder::~H264Decoder() {
    Shutdown();
    delete impl_;
    impl_ = nullptr;
}

bool H264Decoder::Init() {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (SUCCEEDED(hr)) {
        impl_->comInitialized = true;
    }

    hr = MFStartup(MF_VERSION);
    if (FAILED(hr)) return false;
    impl_->mfStarted = true;

    MFT_REGISTER_TYPE_INFO inInfo{ MFMediaType_Video, MFVideoFormat_H264 };
    MFT_REGISTER_TYPE_INFO outInfo{ MFMediaType_Video, MFVideoFormat_NV12 };
    IMFActivate** activates = nullptr;
    UINT32 count = 0;

    hr = MFTEnumEx(
        MFT_CATEGORY_VIDEO_DECODER,
        MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER,
        &inInfo,
        &outInfo,
        &activates,
        &count
    );

    if (FAILED(hr) || count == 0) {
        if (activates) CoTaskMemFree(activates);
        return false;
    }

    hr = activates[0]->ActivateObject(IID_PPV_ARGS(&impl_->mft));
    for (UINT32 i = 0; i < count; ++i) activates[i]->Release();
    CoTaskMemFree(activates);

    if (FAILED(hr) || !impl_->mft) return false;

    // Enable low-latency decoding via both ICodecAPI and IMFAttributes
    ICodecAPI* codecApi = nullptr;
    if (SUCCEEDED(impl_->mft->QueryInterface(IID_PPV_ARGS(&codecApi))) && codecApi) {
        VARIANT var{};
        var.vt = VT_UI4;
        var.ulVal = 1;
        codecApi->SetValue(&CODECAPI_AVLowLatencyMode, &var);
        codecApi->Release();
    }

    IMFAttributes* attrs = nullptr;
    if (SUCCEEDED(impl_->mft->GetAttributes(&attrs)) && attrs) {
        attrs->SetUINT32(CODECAPI_AVLowLatencyMode, TRUE);
        attrs->Release();
    }

    IMFMediaType* inType = nullptr;
    MFCreateMediaType(&inType);
    inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    inType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(inType, MF_MT_FRAME_SIZE, 1280, 720);

    hr = impl_->mft->SetInputType(0, inType, 0);
    inType->Release();
    if (FAILED(hr)) return false;

    impl_->ConfigureOutputType();
    impl_->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    impl_->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);

    return true;
}

void H264Decoder::Shutdown() {
    if (!impl_) return;
    if (impl_->mft) {
        impl_->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        impl_->mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        impl_->mft->Release();
        impl_->mft = nullptr;
    }
    if (impl_->mfStarted) {
        MFShutdown();
        impl_->mfStarted = false;
    }
    if (impl_->comInitialized) {
        CoUninitialize();
        impl_->comInitialized = false;
    }
}

bool H264Decoder::Decode(const uint8_t* data, size_t size, uint64_t timestampUs, const FrameCallback& onFrame) {
    if (!impl_->mft || !data || size == 0) return false;

    IMFSample* inSample = nullptr;
    IMFMediaBuffer* inBuffer = nullptr;
    if (FAILED(MFCreateMemoryBuffer(static_cast<DWORD>(size), &inBuffer))) return false;

    BYTE* dst = nullptr;
    if (SUCCEEDED(inBuffer->Lock(&dst, nullptr, nullptr))) {
        std::memcpy(dst, data, size);
        inBuffer->Unlock();
        inBuffer->SetCurrentLength(static_cast<DWORD>(size));
    }

    MFCreateSample(&inSample);
    inSample->AddBuffer(inBuffer);
    inSample->SetSampleTime(static_cast<LONGLONG>(timestampUs * 10)); // 100-ns units
    inBuffer->Release();

    HRESULT hr = impl_->mft->ProcessInput(0, inSample, 0);
    inSample->Release();
    if (FAILED(hr) && hr != MF_E_NOTACCEPTING) {
        return false;
    }

    // Drain available decoded output frames
    for (;;) {
        MFT_OUTPUT_DATA_BUFFER outBuffer{};
        outBuffer.dwStreamID = 0;

        bool mftAllocates = impl_->hasOutStreamInfo &&
            ((impl_->outStreamInfo.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) ||
             (impl_->outStreamInfo.dwFlags & MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES));

        IMFSample* allocatedSample = nullptr;
        if (!mftAllocates) {
            DWORD minNv12 = (impl_->width > 0 && impl_->height > 0)
                ? (impl_->width * impl_->height * 3 / 2)
                : (1920 * 1080 * 3 / 2);
            DWORD bufSize = impl_->outStreamInfo.cbSize > minNv12 ? impl_->outStreamInfo.cbSize : minNv12;
            IMFMediaBuffer* outBuf = nullptr;
            if (FAILED(MFCreateMemoryBuffer(bufSize, &outBuf))) break;
            MFCreateSample(&allocatedSample);
            allocatedSample->AddBuffer(outBuf);
            outBuf->Release();
            outBuffer.pSample = allocatedSample;
        }

        DWORD status = 0;
        hr = impl_->mft->ProcessOutput(0, 1, &outBuffer, &status);

        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            if (allocatedSample) allocatedSample->Release();
            if (outBuffer.pEvents) outBuffer.pEvents->Release();
            impl_->ConfigureOutputType();
            continue;
        }

        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT || FAILED(hr)) {
            if (allocatedSample) allocatedSample->Release();
            if (outBuffer.pEvents) outBuffer.pEvents->Release();
            break;
        }

        IMFSample* outSample = outBuffer.pSample;
        if (outSample && impl_->width > 0 && impl_->height > 0) {
            IMFMediaBuffer* buf = nullptr;
            if (SUCCEEDED(outSample->ConvertToContiguousBuffer(&buf)) && buf) {
                BYTE* raw = nullptr;
                DWORD rawLen = 0;
                if (SUCCEEDED(buf->Lock(&raw, nullptr, &rawLen)) && raw) {
                    uint32_t s = impl_->stride > 0 ? impl_->stride : impl_->width;
                    size_t yBytes = static_cast<size_t>(s) * impl_->height;
                    if (rawLen >= yBytes + (static_cast<size_t>(s) * impl_->height / 2)) {
                        DecodedFrame frame;
                        frame.width = impl_->width;
                        frame.height = impl_->height;
                        frame.stride = s;
                        frame.timestampUs = timestampUs;
                        frame.yPlane = raw;
                        frame.uvPlane = raw + yBytes;
                        onFrame(frame);
                    }
                    buf->Unlock();
                }
                buf->Release();
            }
        }

        if (outBuffer.pEvents) outBuffer.pEvents->Release();
        if (outSample) outSample->Release();
    }

    return true;
}
