// EXPERIMENT - not part of the plugin. Asks Windows which H.264 and HEVC encoders it
// has (hardware and software) and asks each one which encoder properties it supports,
// their ranges and their defaults.
#include <windows.h>

#include <codecapi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <strmif.h>

#include <cstdio>
#include <string>

namespace {

std::string narrow(const wchar_t* text) {
  if (text == nullptr) {
    return "";
  }
  const int length = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
  std::string result(static_cast<size_t>(length > 0 ? length - 1 : 0), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), length, nullptr, nullptr);
  return result;
}

std::string text_of(const VARIANT& value) {
  switch (value.vt) {
    case VT_UI4:
      return std::to_string(value.ulVal);
    case VT_I4:
      return std::to_string(value.lVal);
    case VT_BOOL:
      return value.boolVal != VARIANT_FALSE ? "on" : "off";
    case VT_UI8:
      return std::to_string(value.ullVal);
    case VT_EMPTY:
      return "(empty)";
    default:
      return "(type " + std::to_string(value.vt) + ")";
  }
}

struct Property {
  const GUID* id;
  const char* name;
};

void describe(ICodecAPI& api, const Property& property) {
  const bool supported = api.IsSupported(property.id) == S_OK;
  if (!supported) {
    std::printf("      %-34s not supported\n", property.name);
    return;
  }
  std::string line;
  VARIANT now;
  VariantInit(&now);
  if (SUCCEEDED(api.GetValue(property.id, &now))) {
    line += "now " + text_of(now);
  }
  VARIANT initial;
  VariantInit(&initial);
  if (SUCCEEDED(api.GetDefaultValue(property.id, &initial))) {
    line += (line.empty() ? "" : ", ") + std::string("default ") + text_of(initial);
  }
  VARIANT low;
  VARIANT high;
  VARIANT step;
  VariantInit(&low);
  VariantInit(&high);
  VariantInit(&step);
  if (SUCCEEDED(api.GetParameterRange(property.id, &low, &high, &step))) {
    line += (line.empty() ? "" : ", ") + std::string("range ") + text_of(low) + ".." + text_of(high);
  }
  VARIANT* values = nullptr;
  ULONG count = 0;
  if (SUCCEEDED(api.GetParameterValues(property.id, &values, &count)) && values != nullptr) {
    line += (line.empty() ? "" : ", ") + std::string("allowed {");
    for (ULONG index = 0; index < count; ++index) {
      line += (index != 0 ? "," : "") + text_of(values[index]);
    }
    line += "}";
    CoTaskMemFree(values);
  }
  std::printf("      %-34s supported  %s\n", property.name, line.c_str());
}

void list(const GUID& subtype, const char* codec, UINT32 flags, const char* kind) {
  const MFT_REGISTER_TYPE_INFO output = {MFMediaType_Video, subtype};
  IMFActivate** found = nullptr;
  UINT32 count = 0;
  const HRESULT result = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, flags | MFT_ENUM_FLAG_SORTANDFILTER, nullptr,
                                   &output, &found, &count);
  std::printf("\n%s, %s encoders: %u%s\n", codec, kind, count, FAILED(result) ? " (enumeration failed)" : "");
  static const Property properties[] = {
      {&CODECAPI_AVEncCommonRateControlMode, "rate control mode"},
      {&CODECAPI_AVEncCommonQuality, "quality (0-100)"},
      {&CODECAPI_AVEncCommonQualityVsSpeed, "quality vs speed"},
      {&CODECAPI_AVEncCommonMeanBitRate, "mean bitrate"},
      {&CODECAPI_AVEncCommonMaxBitRate, "peak bitrate"},
      {&CODECAPI_AVEncCommonBufferSize, "buffer size"},
      {&CODECAPI_AVEncMPVGOPSize, "keyframe interval"},
      {&CODECAPI_AVEncMPVDefaultBPictureCount, "B-frames"},
      {&CODECAPI_AVEncVideoMaxNumRefFrame, "max reference frames"},
      {&CODECAPI_AVLowLatencyMode, "low-latency mode"},
      {&CODECAPI_AVEncH264CABACEnable, "CABAC"},
      {&CODECAPI_AVEncVideoEncodeQP, "fixed QP"},
      {&CODECAPI_AVEncVideoMinQP, "minimum QP"},
      {&CODECAPI_AVEncVideoMaxQP, "maximum QP"},
      {&CODECAPI_AVEncVideoContentType, "content type"},
      {&CODECAPI_VideoEncoderDisplayContentType, "display (screen) content type"},
      {&CODECAPI_AVScenarioInfo, "scenario"},
      {&CODECAPI_AVEncAdaptiveMode, "adaptive mode"},
      {&CODECAPI_AVEncVideoLTRBufferControl, "long-term reference frames"},
      {&CODECAPI_AVEncVideoTemporalLayerCount, "temporal layers"},
      {&CODECAPI_AVEncVideoEncodeFrameTypeQP, "QP per frame type"},
      {&CODECAPI_AVEncNumWorkerThreads, "worker threads"},
      {&CODECAPI_AVEncVideoForceKeyFrame, "force keyframe"},
  };
  for (UINT32 index = 0; index < count; ++index) {
    wchar_t* name = nullptr;
    UINT32 length = 0;
    found[index]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &name, &length);
    wchar_t* vendor = nullptr;
    found[index]->GetAllocatedString(MFT_ENUM_HARDWARE_VENDOR_ID_Attribute, &vendor, &length);
    wchar_t* url = nullptr;
    found[index]->GetAllocatedString(MFT_ENUM_HARDWARE_URL_Attribute, &url, &length);
    std::printf("  [%u] %s%s%s%s\n", index, narrow(name).c_str(), vendor != nullptr ? "   vendor " : "",
                narrow(vendor).c_str(), url != nullptr ? "   (hardware device)" : "");
    CoTaskMemFree(name);
    CoTaskMemFree(vendor);
    CoTaskMemFree(url);
    IMFTransform* transform = nullptr;
    const HRESULT activated =
        found[index]->ActivateObject(__uuidof(IMFTransform), reinterpret_cast<void**>(&transform));
    if (FAILED(activated) || transform == nullptr) {
      std::printf("      cannot be created (0x%08lX)\n", static_cast<unsigned long>(activated));
      found[index]->Release();
      continue;
    }
    IMFAttributes* attributes = nullptr;
    if (SUCCEEDED(transform->GetAttributes(&attributes)) && attributes != nullptr) {
      UINT32 asynchronous = 0;
      attributes->GetUINT32(MF_TRANSFORM_ASYNC, &asynchronous);
      if (asynchronous != 0) {
        attributes->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, 1);
      }
      UINT32 direct3d = 0;
      attributes->GetUINT32(MF_SA_D3D11_AWARE, &direct3d);
      std::printf("      asynchronous: %s, takes Direct3D 11 textures: %s\n",
                  asynchronous != 0 ? "yes" : "no", direct3d != 0 ? "yes" : "no");
      attributes->Release();
    }
    ICodecAPI* api = nullptr;
    if (SUCCEEDED(transform->QueryInterface(__uuidof(ICodecAPI), reinterpret_cast<void**>(&api))) &&
        api != nullptr) {
      for (const Property& property : properties) {
        describe(*api, property);
      }
      api->Release();
    } else {
      std::printf("      offers no settings interface\n");
    }
    transform->Release();
    found[index]->ShutdownObject();
    found[index]->Release();
  }
  CoTaskMemFree(found);
}

}  // namespace

int main() {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  MFStartup(MF_VERSION);
  list(MFVideoFormat_H264, "H.264", MFT_ENUM_FLAG_HARDWARE, "hardware");
  list(MFVideoFormat_HEVC, "HEVC", MFT_ENUM_FLAG_HARDWARE, "hardware");
  list(MFVideoFormat_H264, "H.264", MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT, "software");
  list(MFVideoFormat_HEVC, "HEVC", MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT, "software");
  MFShutdown();
  CoUninitialize();
  return 0;
}
