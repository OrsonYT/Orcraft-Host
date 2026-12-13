/**
 * @file src/platform/windows/orcraft_vcam.cpp
 * @brief Lightweight pure-C++ COM DirectShow Virtual Camera ("Orcraft Streaming Camera")
 *        reading BGR24 frames from Shared Memory (Global\OrcraftVirtualCam).
 */

#ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
  #define NOMINMAX
#endif

#include "orcraft_vcam_shm.h"

#include <algorithm>
#include <atomic>
#include <cstring>

#include <windows.h>
#include <olectl.h>
#include <vfwmsgs.h>
#include <strmif.h>
#include <amvideo.h>
#include <uuids.h>

#ifndef VFW_S_CANT_CUE
  #define VFW_S_CANT_CUE ((HRESULT) 0x00040268L)
#endif
#ifndef AM_FILTER_MISC_FLAGS_IS_SOURCE
  #define AM_FILTER_MISC_FLAGS_IS_SOURCE 0x00000002
#endif

#ifndef VFW_E_ALREADY_CONNECTED
  #define VFW_E_ALREADY_CONNECTED ((HRESULT) 0x80040204L)
#endif
#ifndef VFW_E_NOT_CONNECTED
  #define VFW_E_NOT_CONNECTED ((HRESULT) 0x80040209L)
#endif
#ifndef VFW_E_INVALIDMEDIATYPE
  #define VFW_E_INVALIDMEDIATYPE ((HRESULT) 0x80040200L)
#endif
#ifndef E_PROP_SET_UNSUPPORTED
  #define E_PROP_SET_UNSUPPORTED ((HRESULT) 0x80070492L)
#endif

namespace {
  // {7A4B2E10-9F53-4D8C-A1E6-5C8D3B7F2041}
  static const GUID CLSID_OrcraftVirtualCamera = {
    0x7a4b2e10,
    0x9f53,
    0x4d8c,
    {0xa1, 0xe6, 0x5c, 0x8d, 0x3b, 0x7f, 0x20, 0x41}
  };

  // AMPROPSETID_Pin = {9b00f101-1567-11d1-b3f1-00aa003761c5}
  static const GUID KSCATEGORY_PIN_PROPSET = {
    0x9b00f101,
    0x1567,
    0x11d1,
    {0xb3, 0xf1, 0x00, 0xaa, 0x00, 0x37, 0x61, 0xc5}
  };

  static const GUID PIN_CATEGORY_CAPTURE_GUID = {
    0xfb6c4281,
    0x0353,
    0x11d1,
    {0x90, 0x5f, 0x00, 0x00, 0xc0, 0xcc, 0x16, 0xba}
  };

  HMODULE g_module = nullptr;
  std::atomic<long> g_dll_refs {0};

  void fill_media_type(AM_MEDIA_TYPE &mt, LONG width, LONG height, REFERENCE_TIME avg_time_per_frame) {
    std::memset(&mt, 0, sizeof(mt));
    mt.majortype = MEDIATYPE_Video;
    mt.subtype = MEDIASUBTYPE_RGB24;
    mt.bFixedSizeSamples = TRUE;
    mt.bTemporalCompression = FALSE;
    mt.lSampleSize = static_cast<ULONG>(width * height * 3);
    mt.formattype = FORMAT_VideoInfo;
    mt.cbFormat = sizeof(VIDEOINFOHEADER);
    auto *vih = static_cast<VIDEOINFOHEADER *>(CoTaskMemAlloc(sizeof(VIDEOINFOHEADER)));
    if (vih) {
      std::memset(vih, 0, sizeof(VIDEOINFOHEADER));
      vih->rcSource = {0, 0, width, height};
      vih->rcTarget = {0, 0, width, height};
      vih->dwBitRate = static_cast<DWORD>(width * height * 3 * 8 * 30);
      vih->AvgTimePerFrame = avg_time_per_frame;
      vih->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
      vih->bmiHeader.biWidth = width;
      vih->bmiHeader.biHeight = height;  // positive = bottom-up BGR24
      vih->bmiHeader.biPlanes = 1;
      vih->bmiHeader.biBitCount = 24;
      vih->bmiHeader.biCompression = BI_RGB;
      vih->bmiHeader.biSizeImage = static_cast<DWORD>(width * height * 3);
      mt.pbFormat = reinterpret_cast<BYTE *>(vih);
    }
  }

  void copy_media_type(AM_MEDIA_TYPE &dst, const AM_MEDIA_TYPE &src) {
    dst = src;
    dst.pbFormat = nullptr;
    dst.pUnk = nullptr;
    if (src.cbFormat > 0 && src.pbFormat != nullptr) {
      dst.pbFormat = static_cast<BYTE *>(CoTaskMemAlloc(src.cbFormat));
      if (dst.pbFormat) {
        std::memcpy(dst.pbFormat, src.pbFormat, src.cbFormat);
      }
    }
    if (src.pUnk) {
      src.pUnk->AddRef();
      dst.pUnk = src.pUnk;
    }
  }

  void free_media_type_contents(AM_MEDIA_TYPE &mt) {
    if (mt.pbFormat) {
      CoTaskMemFree(mt.pbFormat);
      mt.pbFormat = nullptr;
    }
    if (mt.pUnk) {
      mt.pUnk->Release();
      mt.pUnk = nullptr;
    }
    mt.cbFormat = 0;
  }

  class OrcraftCamFilter;
  class OrcraftCamPin;

  class SingleMediaTypeEnum final: public IEnumMediaTypes {
  public:
    explicit SingleMediaTypeEnum(const AM_MEDIA_TYPE &mt):
        ref_(1), index_(0) {
      g_dll_refs.fetch_add(1);
      copy_media_type(mt_, mt);
    }

    ~SingleMediaTypeEnum() {
      free_media_type_contents(mt_);
      g_dll_refs.fetch_sub(1);
    }

    STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
      if (!ppv) return E_POINTER;
      if (riid == IID_IUnknown || riid == IID_IEnumMediaTypes) {
        *ppv = static_cast<IEnumMediaTypes *>(this);
        AddRef();
        return S_OK;
      }
      *ppv = nullptr;
      return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override {
      return static_cast<ULONG>(ref_.fetch_add(1) + 1);
    }

    STDMETHODIMP_(ULONG) Release() override {
      long r = ref_.fetch_sub(1) - 1;
      if (r == 0) delete this;
      return static_cast<ULONG>(r);
    }

    STDMETHODIMP Next(ULONG cMediaTypes, AM_MEDIA_TYPE **ppMediaTypes, ULONG *pcFetched) override {
      if (!ppMediaTypes) return E_POINTER;
      ULONG fetched = 0;
      if (index_ == 0 && cMediaTypes > 0) {
        auto *copy = static_cast<AM_MEDIA_TYPE *>(CoTaskMemAlloc(sizeof(AM_MEDIA_TYPE)));
        if (!copy) return E_OUTOFMEMORY;
        copy_media_type(*copy, mt_);
        ppMediaTypes[0] = copy;
        index_ = 1;
        fetched = 1;
      }
      if (pcFetched) *pcFetched = fetched;
      return (fetched == cMediaTypes) ? S_OK : S_FALSE;
    }

    STDMETHODIMP Skip(ULONG cMediaTypes) override {
      index_ += cMediaTypes;
      return (index_ <= 1) ? S_OK : S_FALSE;
    }

    STDMETHODIMP Reset() override {
      index_ = 0;
      return S_OK;
    }

    STDMETHODIMP Clone(IEnumMediaTypes **ppEnum) override {
      if (!ppEnum) return E_POINTER;
      auto *e = new SingleMediaTypeEnum(mt_);
      e->index_ = index_;
      *ppEnum = e;
      return S_OK;
    }

  private:
    std::atomic<long> ref_;
    ULONG index_;
    AM_MEDIA_TYPE mt_;
  };

  class SinglePinEnum final: public IEnumPins {
  public:
    explicit SinglePinEnum(IPin *pin):
        ref_(1), index_(0), pin_(pin) {
      g_dll_refs.fetch_add(1);
      if (pin_) pin_->AddRef();
    }

    ~SinglePinEnum() {
      if (pin_) pin_->Release();
      g_dll_refs.fetch_sub(1);
    }

    STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
      if (!ppv) return E_POINTER;
      if (riid == IID_IUnknown || riid == IID_IEnumPins) {
        *ppv = static_cast<IEnumPins *>(this);
        AddRef();
        return S_OK;
      }
      *ppv = nullptr;
      return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override {
      return static_cast<ULONG>(ref_.fetch_add(1) + 1);
    }

    STDMETHODIMP_(ULONG) Release() override {
      long r = ref_.fetch_sub(1) - 1;
      if (r == 0) delete this;
      return static_cast<ULONG>(r);
    }

    STDMETHODIMP Next(ULONG cPins, IPin **ppPins, ULONG *pcFetched) override {
      if (!ppPins) return E_POINTER;
      ULONG fetched = 0;
      if (index_ == 0 && cPins > 0 && pin_) {
        pin_->AddRef();
        ppPins[0] = pin_;
        index_ = 1;
        fetched = 1;
      }
      if (pcFetched) *pcFetched = fetched;
      return (fetched == cPins) ? S_OK : S_FALSE;
    }

    STDMETHODIMP Skip(ULONG cPins) override {
      index_ += cPins;
      return (index_ <= 1) ? S_OK : S_FALSE;
    }

    STDMETHODIMP Reset() override {
      index_ = 0;
      return S_OK;
    }

    STDMETHODIMP Clone(IEnumPins **ppEnum) override {
      if (!ppEnum) return E_POINTER;
      auto *e = new SinglePinEnum(pin_);
      e->index_ = index_;
      *ppEnum = e;
      return S_OK;
    }

  private:
    std::atomic<long> ref_;
    ULONG index_;
    IPin *pin_;
  };

  class OrcraftCamPin final: public IPin, public IAMStreamConfig, public IKsPropertySet {
  public:
    explicit OrcraftCamPin(OrcraftCamFilter *filter);
    ~OrcraftCamPin();

    void start_streaming();
    void stop_streaming();

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
      if (!ppv) return E_POINTER;
      if (riid == IID_IUnknown || riid == IID_IPin) {
        *ppv = static_cast<IPin *>(this);
      } else if (riid == IID_IAMStreamConfig) {
        *ppv = static_cast<IAMStreamConfig *>(this);
      } else if (riid == IID_IKsPropertySet) {
        *ppv = static_cast<IKsPropertySet *>(this);
      } else {
        *ppv = nullptr;
        return E_NOINTERFACE;
      }
      AddRef();
      return S_OK;
    }

    STDMETHODIMP_(ULONG) AddRef() override {
      return static_cast<ULONG>(ref_.fetch_add(1) + 1);
    }

    STDMETHODIMP_(ULONG) Release() override {
      long r = ref_.fetch_sub(1) - 1;
      if (r == 0) delete this;
      return static_cast<ULONG>(r);
    }

    // IPin
    STDMETHODIMP Connect(IPin *pReceivePin, const AM_MEDIA_TYPE *pmt) override {
      if (!pReceivePin) return E_POINTER;
      if (connected_) return VFW_E_ALREADY_CONNECTED;

      AM_MEDIA_TYPE mt {};
      if (pmt && pmt->majortype == MEDIATYPE_Video && pmt->subtype == MEDIASUBTYPE_RGB24) {
        copy_media_type(mt, *pmt);
      } else {
        copy_media_type(mt, current_mt_);
      }

      HRESULT hr = pReceivePin->ReceiveConnection(this, &mt);
      if (FAILED(hr)) {
        free_media_type_contents(mt);
        return hr;
      }

      connected_ = pReceivePin;
      connected_->AddRef();
      connected_->QueryInterface(IID_IMemInputPin, reinterpret_cast<void **>(&mem_input_));
      free_media_type_contents(current_mt_);
      current_mt_ = mt;

      if (mem_input_) {
        IMemAllocator *alloc = nullptr;
        if (FAILED(mem_input_->GetAllocator(&alloc)) || !alloc) {
          CoCreateInstance(CLSID_MemoryAllocator, nullptr, CLSCTX_INPROC_SERVER, IID_IMemAllocator, reinterpret_cast<void **>(&alloc));
        }
        if (alloc) {
          ALLOCATOR_PROPERTIES req {};
          ALLOCATOR_PROPERTIES actual {};
          req.cBuffers = 2;
          req.cbBuffer = static_cast<long>(orcraft_vcam::FRAME_BYTES);
          req.cbAlign = 1;
          req.cbPrefix = 0;
          alloc->SetProperties(&req, &actual);
          mem_input_->NotifyAllocator(alloc, FALSE);
          allocator_ = alloc;
        }
      }
      return S_OK;
    }

    STDMETHODIMP ReceiveConnection(IPin *, const AM_MEDIA_TYPE *) override {
      return E_UNEXPECTED;
    }

    STDMETHODIMP Disconnect() override {
      stop_streaming();
      if (allocator_) {
        allocator_->Decommit();
        allocator_->Release();
        allocator_ = nullptr;
      }
      if (mem_input_) {
        mem_input_->Release();
        mem_input_ = nullptr;
      }
      if (connected_) {
        connected_->Release();
        connected_ = nullptr;
      }
      return S_OK;
    }

    STDMETHODIMP ConnectedTo(IPin **pPin) override {
      if (!pPin) return E_POINTER;
      if (!connected_) {
        *pPin = nullptr;
        return VFW_E_NOT_CONNECTED;
      }
      connected_->AddRef();
      *pPin = connected_;
      return S_OK;
    }

    STDMETHODIMP ConnectionMediaType(AM_MEDIA_TYPE *pmt) override {
      if (!pmt) return E_POINTER;
      if (!connected_) return VFW_E_NOT_CONNECTED;
      copy_media_type(*pmt, current_mt_);
      return S_OK;
    }

    STDMETHODIMP QueryPinInfo(PIN_INFO *pInfo) override;

    STDMETHODIMP QueryDirection(PIN_DIRECTION *pPinDir) override {
      if (!pPinDir) return E_POINTER;
      *pPinDir = PINDIR_OUTPUT;
      return S_OK;
    }

    STDMETHODIMP QueryId(LPWSTR *Id) override {
      if (!Id) return E_POINTER;
      const wchar_t *name = L"Capture";
      size_t bytes = (wcslen(name) + 1) * sizeof(wchar_t);
      *Id = static_cast<LPWSTR>(CoTaskMemAlloc(bytes));
      if (!*Id) return E_OUTOFMEMORY;
      std::memcpy(*Id, name, bytes);
      return S_OK;
    }

    STDMETHODIMP QueryAccept(const AM_MEDIA_TYPE *pmt) override {
      if (!pmt) return E_POINTER;
      if (pmt->majortype == MEDIATYPE_Video && pmt->subtype == MEDIASUBTYPE_RGB24) {
        return S_OK;
      }
      return S_FALSE;
    }

    STDMETHODIMP EnumMediaTypes(IEnumMediaTypes **ppEnum) override {
      if (!ppEnum) return E_POINTER;
      *ppEnum = new SingleMediaTypeEnum(current_mt_);
      return S_OK;
    }

    STDMETHODIMP QueryInternalConnections(IPin **, ULONG *) override {
      return E_NOTIMPL;
    }

    STDMETHODIMP EndOfStream() override { return S_OK; }
    STDMETHODIMP BeginFlush() override { return S_OK; }
    STDMETHODIMP EndFlush() override { return S_OK; }
    STDMETHODIMP NewSegment(REFERENCE_TIME, REFERENCE_TIME, double) override { return S_OK; }

    // IAMStreamConfig
    STDMETHODIMP SetFormat(AM_MEDIA_TYPE *pmt) override {
      if (!pmt) return E_POINTER;
      if (pmt->majortype != MEDIATYPE_Video || pmt->subtype != MEDIASUBTYPE_RGB24) {
        return VFW_E_INVALIDMEDIATYPE;
      }
      free_media_type_contents(current_mt_);
      copy_media_type(current_mt_, *pmt);
      return S_OK;
    }

    STDMETHODIMP GetFormat(AM_MEDIA_TYPE **ppmt) override {
      if (!ppmt) return E_POINTER;
      auto *copy = static_cast<AM_MEDIA_TYPE *>(CoTaskMemAlloc(sizeof(AM_MEDIA_TYPE)));
      if (!copy) return E_OUTOFMEMORY;
      copy_media_type(*copy, current_mt_);
      *ppmt = copy;
      return S_OK;
    }

    STDMETHODIMP GetNumberOfCapabilities(int *piCount, int *piSize) override {
      if (!piCount || !piSize) return E_POINTER;
      *piCount = 1;
      *piSize = sizeof(VIDEO_STREAM_CONFIG_CAPS);
      return S_OK;
    }

    STDMETHODIMP GetStreamCaps(int iIndex, AM_MEDIA_TYPE **ppmt, BYTE *pSCC) override {
      if (iIndex != 0) return S_FALSE;
      if (!ppmt || !pSCC) return E_POINTER;
      auto *copy = static_cast<AM_MEDIA_TYPE *>(CoTaskMemAlloc(sizeof(AM_MEDIA_TYPE)));
      if (!copy) return E_OUTOFMEMORY;
      copy_media_type(*copy, current_mt_);
      *ppmt = copy;

      auto *caps = reinterpret_cast<VIDEO_STREAM_CONFIG_CAPS *>(pSCC);
      std::memset(caps, 0, sizeof(VIDEO_STREAM_CONFIG_CAPS));
      caps->guid = FORMAT_VideoInfo;
      caps->InputSize = {static_cast<LONG>(orcraft_vcam::MAX_WIDTH), static_cast<LONG>(orcraft_vcam::MAX_HEIGHT)};
      caps->MinCroppingSize = caps->InputSize;
      caps->MaxCroppingSize = caps->InputSize;
      caps->MinOutputSize = caps->InputSize;
      caps->MaxOutputSize = caps->InputSize;
      caps->MinFrameInterval = 333333;
      caps->MaxFrameInterval = 1000000;
      caps->MinBitsPerSecond = 1000000;
      caps->MaxBitsPerSecond = 500000000;
      return S_OK;
    }

    // IKsPropertySet
    STDMETHODIMP Set(REFGUID, DWORD, LPVOID, DWORD, LPVOID, DWORD) override {
      return E_NOTIMPL;
    }

    STDMETHODIMP Get(REFGUID guidPropSet, DWORD dwPropID, LPVOID, DWORD, LPVOID pPropData, DWORD cbPropData, DWORD *pcbReturned) override {
      if (guidPropSet == KSCATEGORY_PIN_PROPSET && dwPropID == 0) {
        if (pcbReturned) *pcbReturned = sizeof(GUID);
        if (!pPropData) return S_OK;
        if (cbPropData < sizeof(GUID)) return E_UNEXPECTED;
        std::memcpy(pPropData, &PIN_CATEGORY_CAPTURE_GUID, sizeof(GUID));
        return S_OK;
      }
      return E_PROP_SET_UNSUPPORTED;
    }

    STDMETHODIMP QuerySupported(REFGUID guidPropSet, DWORD dwPropID, DWORD *pTypeSupport) override {
      if (guidPropSet == KSCATEGORY_PIN_PROPSET && dwPropID == 0) {
        if (pTypeSupport) *pTypeSupport = KSPROPERTY_SUPPORT_GET;
        return S_OK;
      }
      return E_PROP_SET_UNSUPPORTED;
    }

  private:
    void stream_loop() {
      HANDLE shm_handle = OpenFileMappingW(FILE_MAP_READ, FALSE, orcraft_vcam::SHM_NAME_GLOBAL);
      if (!shm_handle) {
        shm_handle = OpenFileMappingW(FILE_MAP_READ, FALSE, orcraft_vcam::SHM_NAME_LOCAL);
      }
      const orcraft_vcam::SharedCameraBuffer *shm = nullptr;
      if (shm_handle) {
        shm = static_cast<const orcraft_vcam::SharedCameraBuffer *>(
          MapViewOfFile(shm_handle, FILE_MAP_READ, 0, 0, sizeof(orcraft_vcam::SharedCameraBuffer))
        );
      }

      REFERENCE_TIME rt_start = 0;
      const REFERENCE_TIME frame_dur = 333333;  // 30 fps

      while (running_.load()) {
        if (!shm) {
          shm_handle = OpenFileMappingW(FILE_MAP_READ, FALSE, orcraft_vcam::SHM_NAME_GLOBAL);
          if (!shm_handle) {
            shm_handle = OpenFileMappingW(FILE_MAP_READ, FALSE, orcraft_vcam::SHM_NAME_LOCAL);
          }
          if (shm_handle) {
            shm = static_cast<const orcraft_vcam::SharedCameraBuffer *>(
              MapViewOfFile(shm_handle, FILE_MAP_READ, 0, 0, sizeof(orcraft_vcam::SharedCameraBuffer))
            );
          }
        }

        if (allocator_ && mem_input_) {
          IMediaSample *sample = nullptr;
          if (SUCCEEDED(allocator_->GetBuffer(&sample, nullptr, nullptr, 0)) && sample) {
            BYTE *dst = nullptr;
            if (SUCCEEDED(sample->GetPointer(&dst)) && dst) {
              long dst_size = sample->GetSize();
              size_t copy_bytes = std::min(static_cast<size_t>(dst_size), static_cast<size_t>(orcraft_vcam::FRAME_BYTES));
              if (shm && shm->magic == orcraft_vcam::SHM_MAGIC && shm->active != 0) {
                std::memcpy(dst, shm->bgr24, copy_bytes);
              } else {
                // Dark Orcraft standby frame (#141413 in BGR)
                for (size_t i = 0; i + 2 < copy_bytes; i += 3) {
                  dst[i] = 0x13;
                  dst[i + 1] = 0x14;
                  dst[i + 2] = 0x14;
                }
              }
              sample->SetActualDataLength(static_cast<long>(copy_bytes));
              REFERENCE_TIME rt_stop = rt_start + frame_dur;
              sample->SetTime(&rt_start, &rt_stop);
              sample->SetSyncPoint(TRUE);
              rt_start = rt_stop;
              mem_input_->Receive(sample);
            }
            sample->Release();
          }
        }
        Sleep(33);
      }

      if (shm) UnmapViewOfFile(shm);
      if (shm_handle) CloseHandle(shm_handle);
    }

    static DWORD WINAPI stream_thread_proc(LPVOID param) {
      static_cast<OrcraftCamPin *>(param)->stream_loop();
      return 0;
    }

    std::atomic<long> ref_;
    OrcraftCamFilter *filter_;
    IPin *connected_ = nullptr;
    IMemInputPin *mem_input_ = nullptr;
    IMemAllocator *allocator_ = nullptr;
    AM_MEDIA_TYPE current_mt_ {};
    std::atomic<bool> running_ {false};
    HANDLE thread_ = nullptr;
  };

  class OrcraftCamFilter final: public IBaseFilter, public IAMFilterMiscFlags {
  public:
    OrcraftCamFilter():
        ref_(1), state_(State_Stopped) {
      g_dll_refs.fetch_add(1);
      pin_ = new OrcraftCamPin(this);
    }

    ~OrcraftCamFilter() {
      if (pin_) {
        pin_->stop_streaming();
        pin_->Release();
      }
      if (clock_) clock_->Release();
      g_dll_refs.fetch_sub(1);
    }

    STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
      if (!ppv) return E_POINTER;
      if (riid == IID_IUnknown || riid == IID_IPersist || riid == IID_IMediaFilter || riid == IID_IBaseFilter) {
        *ppv = static_cast<IBaseFilter *>(this);
        AddRef();
        return S_OK;
      }
      if (riid == IID_IAMFilterMiscFlags) {
        *ppv = static_cast<IAMFilterMiscFlags *>(this);
        AddRef();
        return S_OK;
      }
      *ppv = nullptr;
      return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override {
      return static_cast<ULONG>(ref_.fetch_add(1) + 1);
    }

    STDMETHODIMP_(ULONG) Release() override {
      long r = ref_.fetch_sub(1) - 1;
      if (r == 0) delete this;
      return static_cast<ULONG>(r);
    }

    // IPersist
    STDMETHODIMP GetClassID(CLSID *pClassID) override {
      if (!pClassID) return E_POINTER;
      *pClassID = CLSID_OrcraftVirtualCamera;
      return S_OK;
    }

    // IMediaFilter
    STDMETHODIMP Stop() override {
      state_ = State_Stopped;
      if (pin_) pin_->stop_streaming();
      return S_OK;
    }

    STDMETHODIMP Pause() override {
      state_ = State_Paused;
      return S_OK;
    }

    STDMETHODIMP Run(REFERENCE_TIME) override {
      state_ = State_Running;
      if (pin_) pin_->start_streaming();
      return S_OK;
    }

    STDMETHODIMP GetState(DWORD, FILTER_STATE *State) override {
      if (!State) return E_POINTER;
      *State = state_;
      return (state_ == State_Paused) ? VFW_S_CANT_CUE : S_OK;
    }

    // IAMFilterMiscFlags
    STDMETHODIMP_(ULONG) GetMiscFlags() override {
      return AM_FILTER_MISC_FLAGS_IS_SOURCE;
    }

    STDMETHODIMP SetSyncSource(IReferenceClock *pClock) override {
      if (clock_) clock_->Release();
      clock_ = pClock;
      if (clock_) clock_->AddRef();
      return S_OK;
    }

    STDMETHODIMP GetSyncSource(IReferenceClock **pClock) override {
      if (!pClock) return E_POINTER;
      *pClock = clock_;
      if (clock_) clock_->AddRef();
      return S_OK;
    }

    // IBaseFilter
    STDMETHODIMP EnumPins(IEnumPins **ppEnum) override {
      if (!ppEnum) return E_POINTER;
      *ppEnum = new SinglePinEnum(pin_);
      return S_OK;
    }

    STDMETHODIMP FindPin(LPCWSTR, IPin **ppPin) override {
      if (!ppPin) return E_POINTER;
      pin_->AddRef();
      *ppPin = pin_;
      return S_OK;
    }

    STDMETHODIMP QueryFilterInfo(FILTER_INFO *pInfo) override {
      if (!pInfo) return E_POINTER;
      wcsncpy(pInfo->achName, L"Orcraft Streaming Camera", MAX_FILTER_NAME - 1);
      pInfo->achName[MAX_FILTER_NAME - 1] = L'\0';
      pInfo->pGraph = graph_;
      if (graph_) graph_->AddRef();
      return S_OK;
    }

    STDMETHODIMP JoinFilterGraph(IFilterGraph *pGraph, LPCWSTR) override {
      graph_ = pGraph;
      return S_OK;
    }

    STDMETHODIMP QueryVendorInfo(LPWSTR *pVendorInfo) override {
      if (!pVendorInfo) return E_POINTER;
      const wchar_t *v = L"Orcraft";
      size_t bytes = (wcslen(v) + 1) * sizeof(wchar_t);
      *pVendorInfo = static_cast<LPWSTR>(CoTaskMemAlloc(bytes));
      if (!*pVendorInfo) return E_OUTOFMEMORY;
      std::memcpy(*pVendorInfo, v, bytes);
      return S_OK;
    }

  private:
    std::atomic<long> ref_;
    FILTER_STATE state_;
    OrcraftCamPin *pin_ = nullptr;
    IFilterGraph *graph_ = nullptr;
    IReferenceClock *clock_ = nullptr;
  };

  OrcraftCamPin::OrcraftCamPin(OrcraftCamFilter *filter):
      ref_(1), filter_(filter) {
    g_dll_refs.fetch_add(1);
    fill_media_type(current_mt_, static_cast<LONG>(orcraft_vcam::MAX_WIDTH), static_cast<LONG>(orcraft_vcam::MAX_HEIGHT), 333333);
  }

  OrcraftCamPin::~OrcraftCamPin() {
    Disconnect();
    free_media_type_contents(current_mt_);
    g_dll_refs.fetch_sub(1);
  }

  void OrcraftCamPin::start_streaming() {
    if (running_.exchange(true)) return;
    if (allocator_) allocator_->Commit();
    thread_ = CreateThread(nullptr, 0, &OrcraftCamPin::stream_thread_proc, this, 0, nullptr);
  }

  void OrcraftCamPin::stop_streaming() {
    if (!running_.exchange(false)) return;
    if (thread_) {
      WaitForSingleObject(thread_, 3000);
      CloseHandle(thread_);
      thread_ = nullptr;
    }
    if (allocator_) allocator_->Decommit();
  }

  STDMETHODIMP OrcraftCamPin::QueryPinInfo(PIN_INFO *pInfo) {
    if (!pInfo) return E_POINTER;
    pInfo->pFilter = filter_;
    if (filter_) filter_->AddRef();
    pInfo->dir = PINDIR_OUTPUT;
    wcsncpy(pInfo->achName, L"Capture", MAX_PIN_NAME - 1);
    pInfo->achName[MAX_PIN_NAME - 1] = L'\0';
    return S_OK;
  }

  class OrcraftCamFactory final: public IClassFactory {
  public:
    OrcraftCamFactory():
        ref_(1) {
      g_dll_refs.fetch_add(1);
    }

    ~OrcraftCamFactory() {
      g_dll_refs.fetch_sub(1);
    }

    STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
      if (!ppv) return E_POINTER;
      if (riid == IID_IUnknown || riid == IID_IClassFactory) {
        *ppv = static_cast<IClassFactory *>(this);
        AddRef();
        return S_OK;
      }
      *ppv = nullptr;
      return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override {
      return static_cast<ULONG>(ref_.fetch_add(1) + 1);
    }

    STDMETHODIMP_(ULONG) Release() override {
      long r = ref_.fetch_sub(1) - 1;
      if (r == 0) delete this;
      return static_cast<ULONG>(r);
    }

    STDMETHODIMP CreateInstance(IUnknown *pUnkOuter, REFIID riid, void **ppv) override {
      if (pUnkOuter) return CLASS_E_NOAGGREGATION;
      auto *filter = new OrcraftCamFilter();
      HRESULT hr = filter->QueryInterface(riid, ppv);
      filter->Release();
      return hr;
    }

    STDMETHODIMP LockServer(BOOL fLock) override {
      if (fLock) g_dll_refs.fetch_add(1);
      else g_dll_refs.fetch_sub(1);
      return S_OK;
    }

  private:
    std::atomic<long> ref_;
  };
}  // namespace

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    g_module = hinst;
    DisableThreadLibraryCalls(hinst);
  }
  return TRUE;
}

STDAPI DllCanUnloadNow() {
  return g_dll_refs.load() == 0 ? S_OK : S_FALSE;
}

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID *ppv) {
  if (rclsid != CLSID_OrcraftVirtualCamera) {
    return CLASS_E_CLASSNOTAVAILABLE;
  }
  auto *factory = new OrcraftCamFactory();
  HRESULT hr = factory->QueryInterface(riid, ppv);
  factory->Release();
  return hr;
}

STDAPI DllRegisterServer() {
  wchar_t dll_path[MAX_PATH] = {};
  if (!GetModuleFileNameW(g_module, dll_path, MAX_PATH)) {
    return E_FAIL;
  }

  wchar_t clsid_str[64] = {};
  if (StringFromGUID2(CLSID_OrcraftVirtualCamera, clsid_str, 64) == 0) {
    return E_FAIL;
  }

  // Register CLSID\InprocServer32 in HKLM\SOFTWARE\Classes so it works reliably from Session 0 SYSTEM
  wchar_t key_path[256] = {};
  wsprintfW(key_path, L"SOFTWARE\\Classes\\CLSID\\%s", clsid_str);
  HKEY hkey = nullptr;
  if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, key_path, 0, nullptr, 0, KEY_WRITE, nullptr, &hkey, nullptr) == ERROR_SUCCESS) {
    const wchar_t *name = L"Orcraft Streaming Camera";
    RegSetValueExW(hkey, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE *>(name), static_cast<DWORD>((wcslen(name) + 1) * sizeof(wchar_t)));
    HKEY inproc = nullptr;
    if (RegCreateKeyExW(hkey, L"InprocServer32", 0, nullptr, 0, KEY_WRITE, nullptr, &inproc, nullptr) == ERROR_SUCCESS) {
      RegSetValueExW(inproc, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE *>(dll_path), static_cast<DWORD>((wcslen(dll_path) + 1) * sizeof(wchar_t)));
      const wchar_t *model = L"Both";
      RegSetValueExW(inproc, L"ThreadingModel", 0, REG_SZ, reinterpret_cast<const BYTE *>(model), static_cast<DWORD>((wcslen(model) + 1) * sizeof(wchar_t)));
      RegCloseKey(inproc);
    }
    RegCloseKey(hkey);
  }

  // Clean up any old duplicate instance key under VideoInputDeviceCategory
  RegDeleteKeyW(
    HKEY_LOCAL_MACHINE,
    L"SOFTWARE\\Classes\\CLSID\\{860BB310-5D01-11d0-BD3B-00A0C911CE86}\\Instance\\Orcraft Streaming Camera"
  );

  // Register via IFilterMapper2 using clsid_str as the instance name so there is exactly one clean entry with FilterData
  HRESULT com_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  bool mapper_ok = false;
  IFilterMapper2 *mapper = nullptr;
  HRESULT hr = CoCreateInstance(CLSID_FilterMapper2, nullptr, CLSCTX_INPROC_SERVER, IID_IFilterMapper2, reinterpret_cast<void **>(&mapper));
  if (SUCCEEDED(hr) && mapper) {
    REGPINTYPES pin_types = {&MEDIATYPE_Video, &MEDIASUBTYPE_RGB24};
    REGFILTERPINS2 pin_reg {};
    pin_reg.dwFlags = REG_PINFLAG_B_OUTPUT;
    pin_reg.cInstances = 1;
    pin_reg.nMediaTypes = 1;
    pin_reg.lpMediaType = &pin_types;
    pin_reg.nMediums = 0;
    pin_reg.lpMedium = nullptr;
    pin_reg.clsPinCategory = &PIN_CATEGORY_CAPTURE_GUID;

    REGFILTER2 rf2 {};
    rf2.dwVersion = 2;
    rf2.dwMerit = MERIT_DO_NOT_USE;
    rf2.cPins2 = 1;
    rf2.rgPins2 = &pin_reg;

    HRESULT reg_hr = mapper->RegisterFilter(
      CLSID_OrcraftVirtualCamera,
      L"Orcraft Streaming Camera",
      nullptr,
      &CLSID_VideoInputDeviceCategory,
      clsid_str,
      &rf2
    );
    mapper_ok = SUCCEEDED(reg_hr);
    mapper->Release();
  }
  if (SUCCEEDED(com_hr)) {
    CoUninitialize();
  }

  // Fallback: ensure the DirectShow Video Input Device Category Instance key exists even if IFilterMapper2 failed
  if (!mapper_ok) {
    wchar_t inst_path[320] = {};
    wsprintfW(inst_path, L"SOFTWARE\\Classes\\CLSID\\{860BB310-5D01-11d0-BD3B-00A0C911CE86}\\Instance\\%s", clsid_str);
    HKEY inst_key = nullptr;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, inst_path, 0, nullptr, 0, KEY_WRITE, nullptr, &inst_key, nullptr) == ERROR_SUCCESS) {
      const wchar_t *name = L"Orcraft Streaming Camera";
      RegSetValueExW(inst_key, L"FriendlyName", 0, REG_SZ, reinterpret_cast<const BYTE *>(name), static_cast<DWORD>((wcslen(name) + 1) * sizeof(wchar_t)));
      RegSetValueExW(inst_key, L"CLSID", 0, REG_SZ, reinterpret_cast<const BYTE *>(clsid_str), static_cast<DWORD>((wcslen(clsid_str) + 1) * sizeof(wchar_t)));
      RegCloseKey(inst_key);
    }
  }
  return S_OK;
}

STDAPI DllUnregisterServer() {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  IFilterMapper2 *mapper = nullptr;
  if (SUCCEEDED(CoCreateInstance(CLSID_FilterMapper2, nullptr, CLSCTX_INPROC_SERVER, IID_IFilterMapper2, reinterpret_cast<void **>(&mapper))) && mapper) {
    mapper->UnregisterFilter(&CLSID_VideoInputDeviceCategory, L"Orcraft Streaming Camera", CLSID_OrcraftVirtualCamera);
    mapper->Release();
  }
  CoUninitialize();

  wchar_t clsid_str[64] = {};
  if (StringFromGUID2(CLSID_OrcraftVirtualCamera, clsid_str, 64) > 0) {
    wchar_t key_path[256] = {};
    wsprintfW(key_path, L"CLSID\\%s\\InprocServer32", clsid_str);
    RegDeleteKeyW(HKEY_CLASSES_ROOT, key_path);
    wsprintfW(key_path, L"CLSID\\%s", clsid_str);
    RegDeleteKeyW(HKEY_CLASSES_ROOT, key_path);
  }
  return S_OK;
}
