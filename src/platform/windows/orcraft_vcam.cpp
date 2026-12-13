/**
 * @file src/platform/windows/orcraft_vcam.cpp
 * @brief Lightweight pure-C++ COM DirectShow Virtual Camera ("Orcraft Streaming Camera")
 *        supporting YUY2, NV12, I420, and RGB24 (both 64-bit and 32-bit) reading BGR24 frames
 *        from Shared Memory (Global\OrcraftVirtualCam).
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
#include <cstdint>
#include <cstring>

#include <windows.h>
#include <olectl.h>
#include <vfwmsgs.h>
#include <strmif.h>
#include <amvideo.h>
#include <uuids.h>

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
#ifndef VFW_S_CANT_CUE
  #define VFW_S_CANT_CUE ((HRESULT) 0x00040268L)
#endif
#ifndef AM_FILTER_MISC_FLAGS_IS_SOURCE
  #define AM_FILTER_MISC_FLAGS_IS_SOURCE 0x00000002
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

  static const GUID SUBTYPE_I420_GUID = {
    0x30323449,
    0x0000,
    0x0010,
    {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}
  };

  static const GUID SUBTYPE_NV12_GUID = {
    0x3231564e,
    0x0000,
    0x0010,
    {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}
  };

  static const GUID SUBTYPE_YUY2_GUID = {
    0x32595559,
    0x0000,
    0x0010,
    {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}
  };

  constexpr int kFormatCount = 4;
  enum class PixFmt : int {
    YUY2 = 0,
    NV12 = 1,
    I420 = 2,
    RGB24 = 3
  };

  HMODULE g_module = nullptr;
  std::atomic<long> g_dll_refs {0};

  static inline uint8_t clamp_u8(int v) {
    return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
  }

  static inline uint32_t make_fourcc(char a, char b, char c, char d) {
    return static_cast<uint32_t>(static_cast<uint8_t>(a)) |
           (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 8) |
           (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(d)) << 24);
  }

  static PixFmt subtype_to_pixfmt(const GUID &sub, bool *ok = nullptr) {
    if (ok) *ok = true;
    if (sub == SUBTYPE_YUY2_GUID) return PixFmt::YUY2;
    if (sub == SUBTYPE_NV12_GUID) return PixFmt::NV12;
    if (sub == SUBTYPE_I420_GUID || sub == MEDIASUBTYPE_IYUV) return PixFmt::I420;
    if (sub == MEDIASUBTYPE_RGB24) return PixFmt::RGB24;
    if (ok) *ok = false;
    return PixFmt::YUY2;
  }

  static size_t frame_bytes_for(PixFmt fmt, LONG w, LONG h) {
    const size_t pixels = static_cast<size_t>(w) * static_cast<size_t>(h);
    switch (fmt) {
      case PixFmt::YUY2:
        return pixels * 2;
      case PixFmt::NV12:
      case PixFmt::I420:
        return pixels * 3 / 2;
      case PixFmt::RGB24:
      default:
        return pixels * 3;
    }
  }

  void fill_media_type(AM_MEDIA_TYPE &mt, PixFmt fmt, LONG width, LONG height, REFERENCE_TIME avg_time_per_frame) {
    std::memset(&mt, 0, sizeof(mt));
    mt.majortype = MEDIATYPE_Video;
    mt.bFixedSizeSamples = TRUE;
    mt.bTemporalCompression = FALSE;
    mt.formattype = FORMAT_VideoInfo;
    mt.cbFormat = sizeof(VIDEOINFOHEADER);

    WORD bit_count = 16;
    DWORD compression = make_fourcc('Y', 'U', 'Y', '2');
    WORD planes = 1;
    switch (fmt) {
      case PixFmt::YUY2:
        mt.subtype = SUBTYPE_YUY2_GUID;
        bit_count = 16;
        compression = make_fourcc('Y', 'U', 'Y', '2');
        planes = 1;
        break;
      case PixFmt::NV12:
        mt.subtype = SUBTYPE_NV12_GUID;
        bit_count = 12;
        compression = make_fourcc('N', 'V', '1', '2');
        planes = 2;
        break;
      case PixFmt::I420:
        mt.subtype = SUBTYPE_I420_GUID;
        bit_count = 12;
        compression = make_fourcc('I', '4', '2', '0');
        planes = 3;
        break;
      case PixFmt::RGB24:
        mt.subtype = MEDIASUBTYPE_RGB24;
        bit_count = 24;
        compression = BI_RGB;
        planes = 1;
        break;
    }

    const DWORD img_size = static_cast<DWORD>(frame_bytes_for(fmt, width, height));
    mt.lSampleSize = img_size;

    auto *vih = static_cast<VIDEOINFOHEADER *>(CoTaskMemAlloc(sizeof(VIDEOINFOHEADER)));
    if (vih) {
      std::memset(vih, 0, sizeof(VIDEOINFOHEADER));
      vih->rcSource = {0, 0, width, height};
      vih->rcTarget = {0, 0, width, height};
      vih->dwBitRate = static_cast<DWORD>(static_cast<uint64_t>(img_size) * 8ULL * 30ULL);
      vih->AvgTimePerFrame = avg_time_per_frame;
      vih->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
      vih->bmiHeader.biWidth = width;
      vih->bmiHeader.biHeight = height;
      vih->bmiHeader.biPlanes = planes;
      vih->bmiHeader.biBitCount = bit_count;
      vih->bmiHeader.biCompression = compression;
      vih->bmiHeader.biSizeImage = img_size;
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

  static void convert_bottomup_bgr24(const uint8_t *src_bgr, bool has_frame, PixFmt fmt, uint32_t w, uint32_t h, uint8_t *dst) {
    const size_t row_bytes = static_cast<size_t>(w) * 3;
    if (fmt == PixFmt::RGB24) {
      if (has_frame) {
        std::memcpy(dst, src_bgr, row_bytes * h);
      } else {
        for (size_t i = 0; i + 2 < row_bytes * h; i += 3) {
          dst[i] = 0x13;
          dst[i + 1] = 0x14;
          dst[i + 2] = 0x14;
        }
      }
      return;
    }

    if (!has_frame) {
      if (fmt == PixFmt::YUY2) {
        for (size_t i = 0; i + 3 < static_cast<size_t>(w) * h * 2; i += 4) {
          dst[i] = 20;
          dst[i + 1] = 128;
          dst[i + 2] = 20;
          dst[i + 3] = 128;
        }
      } else {
        // NV12 & I420: Y plane = 20, UV plane(s) = 128
        const size_t y_bytes = static_cast<size_t>(w) * h;
        std::memset(dst, 20, y_bytes);
        std::memset(dst + y_bytes, 128, y_bytes / 2);
      }
      return;
    }

    if (fmt == PixFmt::YUY2) {
      uint8_t *out = dst;
      for (uint32_t y = 0; y < h; ++y) {
        const uint8_t *row = src_bgr + (h - 1 - y) * row_bytes;
        for (uint32_t x = 0; x + 1 < w; x += 2) {
          const int b0 = row[x * 3 + 0];
          const int g0 = row[x * 3 + 1];
          const int r0 = row[x * 3 + 2];
          const int b1 = row[(x + 1) * 3 + 0];
          const int g1 = row[(x + 1) * 3 + 1];
          const int r1 = row[(x + 1) * 3 + 2];

          const int y0 = ((66 * r0 + 129 * g0 + 25 * b0 + 128) >> 8) + 16;
          const int y1 = ((66 * r1 + 129 * g1 + 25 * b1 + 128) >> 8) + 16;
          const int r_avg = (r0 + r1) >> 1;
          const int g_avg = (g0 + g1) >> 1;
          const int b_avg = (b0 + b1) >> 1;
          const int u = ((-38 * r_avg - 74 * g_avg + 112 * b_avg + 128) >> 8) + 128;
          const int v = ((112 * r_avg - 94 * g_avg - 18 * b_avg + 128) >> 8) + 128;

          *out++ = clamp_u8(y0);
          *out++ = clamp_u8(u);
          *out++ = clamp_u8(y1);
          *out++ = clamp_u8(v);
        }
      }
      return;
    }

    // NV12 or I420 (4:2:0 top-down)
    uint8_t *y_plane = dst;
    uint8_t *uv_plane = dst + static_cast<size_t>(w) * h;
    uint8_t *u_plane = uv_plane;
    uint8_t *v_plane = uv_plane + (static_cast<size_t>(w) * h) / 4;

    for (uint32_t y = 0; y < h; ++y) {
      const uint8_t *row = src_bgr + (h - 1 - y) * row_bytes;
      uint8_t *y_dst = y_plane + static_cast<size_t>(y) * w;
      for (uint32_t x = 0; x < w; ++x) {
        const int b = row[x * 3 + 0];
        const int g = row[x * 3 + 1];
        const int r = row[x * 3 + 2];
        y_dst[x] = clamp_u8(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16);
      }
      if ((y & 1u) == 0) {
        const uint32_t uv_row = y >> 1;
        for (uint32_t x = 0; x + 1 < w; x += 2) {
          const int b = row[x * 3 + 0];
          const int g = row[x * 3 + 1];
          const int r = row[x * 3 + 2];
          const uint8_t u = clamp_u8(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128);
          const uint8_t v = clamp_u8(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128);
          if (fmt == PixFmt::NV12) {
            uv_plane[uv_row * w + x] = u;
            uv_plane[uv_row * w + x + 1] = v;
          } else {
            const size_t idx = static_cast<size_t>(uv_row) * (w >> 1) + (x >> 1);
            u_plane[idx] = u;
            v_plane[idx] = v;
          }
        }
      }
    }
  }

  class OrcraftCamFilter;
  class OrcraftCamPin;

  class MultiMediaTypeEnum final: public IEnumMediaTypes {
  public:
    explicit MultiMediaTypeEnum(const AM_MEDIA_TYPE mts[kFormatCount], ULONG start_idx = 0):
        ref_(1), index_(start_idx) {
      g_dll_refs.fetch_add(1);
      for (int i = 0; i < kFormatCount; ++i) {
        copy_media_type(mts_[i], mts[i]);
      }
    }

    ~MultiMediaTypeEnum() {
      for (int i = 0; i < kFormatCount; ++i) {
        free_media_type_contents(mts_[i]);
      }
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
      while (fetched < cMediaTypes && index_ < static_cast<ULONG>(kFormatCount)) {
        auto *copy = static_cast<AM_MEDIA_TYPE *>(CoTaskMemAlloc(sizeof(AM_MEDIA_TYPE)));
        if (!copy) return E_OUTOFMEMORY;
        copy_media_type(*copy, mts_[index_]);
        ppMediaTypes[fetched] = copy;
        ++index_;
        ++fetched;
      }
      if (pcFetched) *pcFetched = fetched;
      return (fetched == cMediaTypes) ? S_OK : S_FALSE;
    }

    STDMETHODIMP Skip(ULONG cMediaTypes) override {
      index_ += cMediaTypes;
      return (index_ <= static_cast<ULONG>(kFormatCount)) ? S_OK : S_FALSE;
    }

    STDMETHODIMP Reset() override {
      index_ = 0;
      return S_OK;
    }

    STDMETHODIMP Clone(IEnumMediaTypes **ppEnum) override {
      if (!ppEnum) return E_POINTER;
      *ppEnum = new MultiMediaTypeEnum(mts_, index_);
      return S_OK;
    }

  private:
    std::atomic<long> ref_;
    ULONG index_;
    AM_MEDIA_TYPE mts_[kFormatCount] {};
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

      AM_MEDIA_TYPE chosen {};
      bool ok = false;
      if (pmt && pmt->majortype == MEDIATYPE_Video) {
        PixFmt req = subtype_to_pixfmt(pmt->subtype, &ok);
        if (ok) {
          copy_media_type(chosen, supported_mts_[static_cast<int>(req)]);
          HRESULT hr = pReceivePin->ReceiveConnection(this, &chosen);
          if (SUCCEEDED(hr)) {
            return finish_connect(pReceivePin, chosen, req);
          }
          free_media_type_contents(chosen);
        }
      }

      // Try current_mt_ first, then fall through all supported formats
      {
        copy_media_type(chosen, current_mt_);
        HRESULT hr = pReceivePin->ReceiveConnection(this, &chosen);
        if (SUCCEEDED(hr)) {
          return finish_connect(pReceivePin, chosen, current_fmt_);
        }
        free_media_type_contents(chosen);
      }

      for (int i = 0; i < kFormatCount; ++i) {
        copy_media_type(chosen, supported_mts_[i]);
        HRESULT hr = pReceivePin->ReceiveConnection(this, &chosen);
        if (SUCCEEDED(hr)) {
          return finish_connect(pReceivePin, chosen, static_cast<PixFmt>(i));
        }
        free_media_type_contents(chosen);
      }
      return VFW_E_INVALIDMEDIATYPE;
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
      bool ok = false;
      if (pmt->majortype == MEDIATYPE_Video) {
        subtype_to_pixfmt(pmt->subtype, &ok);
        if (ok) return S_OK;
      }
      return S_FALSE;
    }

    STDMETHODIMP EnumMediaTypes(IEnumMediaTypes **ppEnum) override {
      if (!ppEnum) return E_POINTER;
      *ppEnum = new MultiMediaTypeEnum(supported_mts_);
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
      if (pmt->majortype != MEDIATYPE_Video) {
        return VFW_E_INVALIDMEDIATYPE;
      }
      bool ok = false;
      PixFmt fmt = subtype_to_pixfmt(pmt->subtype, &ok);
      if (!ok) {
        return VFW_E_INVALIDMEDIATYPE;
      }
      free_media_type_contents(current_mt_);
      copy_media_type(current_mt_, supported_mts_[static_cast<int>(fmt)]);
      current_fmt_ = fmt;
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
      *piCount = kFormatCount;
      *piSize = sizeof(VIDEO_STREAM_CONFIG_CAPS);
      return S_OK;
    }

    STDMETHODIMP GetStreamCaps(int iIndex, AM_MEDIA_TYPE **ppmt, BYTE *pSCC) override {
      if (iIndex < 0 || iIndex >= kFormatCount) return S_FALSE;
      if (!ppmt || !pSCC) return E_POINTER;
      auto *copy = static_cast<AM_MEDIA_TYPE *>(CoTaskMemAlloc(sizeof(AM_MEDIA_TYPE)));
      if (!copy) return E_OUTOFMEMORY;
      copy_media_type(*copy, supported_mts_[iIndex]);
      *ppmt = copy;

      auto *caps = reinterpret_cast<VIDEO_STREAM_CONFIG_CAPS *>(pSCC);
      std::memset(caps, 0, sizeof(VIDEO_STREAM_CONFIG_CAPS));
      caps->guid = FORMAT_VideoInfo;
      caps->InputSize = {static_cast<LONG>(orcraft_vcam::MAX_WIDTH), static_cast<LONG>(orcraft_vcam::MAX_HEIGHT)};
      caps->MinCroppingSize = caps->InputSize;
      caps->MaxCroppingSize = caps->InputSize;
      caps->CropGranularityX = caps->InputSize.cx;
      caps->CropGranularityY = caps->InputSize.cy;
      caps->MinOutputSize = caps->InputSize;
      caps->MaxOutputSize = caps->InputSize;
      caps->MinFrameInterval = 333333;
      caps->MaxFrameInterval = 333333;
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
    HRESULT finish_connect(IPin *pReceivePin, AM_MEDIA_TYPE &mt, PixFmt fmt) {
      connected_ = pReceivePin;
      connected_->AddRef();
      connected_->QueryInterface(IID_IMemInputPin, reinterpret_cast<void **>(&mem_input_));
      free_media_type_contents(current_mt_);
      current_mt_ = mt;
      current_fmt_ = fmt;

      if (mem_input_) {
        IMemAllocator *alloc = nullptr;
        if (FAILED(mem_input_->GetAllocator(&alloc)) || !alloc) {
          CoCreateInstance(CLSID_MemoryAllocator, nullptr, CLSCTX_INPROC_SERVER, IID_IMemAllocator, reinterpret_cast<void **>(&alloc));
        }
        if (alloc) {
          ALLOCATOR_PROPERTIES req {};
          ALLOCATOR_PROPERTIES actual {};
          req.cBuffers = 4;
          req.cbBuffer = static_cast<long>(frame_bytes_for(current_fmt_, static_cast<LONG>(orcraft_vcam::MAX_WIDTH), static_cast<LONG>(orcraft_vcam::MAX_HEIGHT)));
          req.cbAlign = 32;
          req.cbPrefix = 0;
          alloc->SetProperties(&req, &actual);
          mem_input_->NotifyAllocator(alloc, FALSE);
          allocator_ = alloc;
        }
      }
      return S_OK;
    }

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
      const size_t needed_bytes = frame_bytes_for(
        current_fmt_,
        static_cast<LONG>(orcraft_vcam::MAX_WIDTH),
        static_cast<LONG>(orcraft_vcam::MAX_HEIGHT)
      );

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
              if (static_cast<size_t>(dst_size) >= needed_bytes) {
                const bool has_frame = (shm && shm->magic == orcraft_vcam::SHM_MAGIC && shm->active != 0);
                convert_bottomup_bgr24(
                  has_frame ? shm->bgr24 : nullptr,
                  has_frame,
                  current_fmt_,
                  orcraft_vcam::MAX_WIDTH,
                  orcraft_vcam::MAX_HEIGHT,
                  dst
                );
                sample->SetActualDataLength(static_cast<long>(needed_bytes));
                REFERENCE_TIME rt_stop = rt_start + frame_dur;
                sample->SetTime(&rt_start, &rt_stop);
                sample->SetSyncPoint(TRUE);
                sample->SetDiscontinuity(FALSE);
                sample->SetPreroll(FALSE);
                rt_start = rt_stop;
                mem_input_->Receive(sample);
              }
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
    AM_MEDIA_TYPE supported_mts_[kFormatCount] {};
    AM_MEDIA_TYPE current_mt_ {};
    PixFmt current_fmt_ = PixFmt::YUY2;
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
      if (pin_) pin_->start_streaming();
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
      return S_OK;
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
    fill_media_type(supported_mts_[0], PixFmt::YUY2, static_cast<LONG>(orcraft_vcam::MAX_WIDTH), static_cast<LONG>(orcraft_vcam::MAX_HEIGHT), 333333);
    fill_media_type(supported_mts_[1], PixFmt::NV12, static_cast<LONG>(orcraft_vcam::MAX_WIDTH), static_cast<LONG>(orcraft_vcam::MAX_HEIGHT), 333333);
    fill_media_type(supported_mts_[2], PixFmt::I420, static_cast<LONG>(orcraft_vcam::MAX_WIDTH), static_cast<LONG>(orcraft_vcam::MAX_HEIGHT), 333333);
    fill_media_type(supported_mts_[3], PixFmt::RGB24, static_cast<LONG>(orcraft_vcam::MAX_WIDTH), static_cast<LONG>(orcraft_vcam::MAX_HEIGHT), 333333);
    copy_media_type(current_mt_, supported_mts_[0]);
    current_fmt_ = PixFmt::YUY2;
  }

  OrcraftCamPin::~OrcraftCamPin() {
    Disconnect();
    free_media_type_contents(current_mt_);
    for (int i = 0; i < kFormatCount; ++i) {
      free_media_type_contents(supported_mts_[i]);
    }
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
    if (connected_) {
      connected_->BeginFlush();
      connected_->EndFlush();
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

  // Register CLSID\InprocServer32 (automatically uses WOW6432Node when called from 32-bit regsvr32)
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

  // Clean up any stale legacy key name
  RegDeleteKeyW(
    HKEY_LOCAL_MACHINE,
    L"SOFTWARE\\Classes\\CLSID\\{860BB310-5D01-11d0-BD3B-00A0C911CE86}\\Instance\\Orcraft Streaming Camera"
  );

  // Register via IFilterMapper2 using OBS Virtual Camera's proven REGFILTER2 (dwVersion=1) pattern
  HRESULT com_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  bool mapper_ok = false;
  IFilterMapper2 *mapper = nullptr;
  HRESULT hr = CoCreateInstance(CLSID_FilterMapper2, nullptr, CLSCTX_INPROC_SERVER, IID_IFilterMapper2, reinterpret_cast<void **>(&mapper));
  if (SUCCEEDED(hr) && mapper) {
    static const REGPINTYPES pin_types[kFormatCount] = {
      {&MEDIATYPE_Video, &SUBTYPE_YUY2_GUID},
      {&MEDIATYPE_Video, &SUBTYPE_NV12_GUID},
      {&MEDIATYPE_Video, &SUBTYPE_I420_GUID},
      {&MEDIATYPE_Video, &MEDIASUBTYPE_RGB24}
    };
    REGFILTERPINS pin_reg {};
    pin_reg.strName = nullptr;
    pin_reg.bRendered = FALSE;
    pin_reg.bOutput = TRUE;
    pin_reg.bZero = FALSE;
    pin_reg.bMany = FALSE;
    pin_reg.clsConnectsToFilter = &CLSID_NULL;
    pin_reg.strConnectsToPin = nullptr;
    pin_reg.nMediaTypes = kFormatCount;
    pin_reg.lpMediaType = pin_types;

    REGFILTER2 rf2 {};
    rf2.dwVersion = 1;
    rf2.dwMerit = MERIT_DO_NOT_USE;
    rf2.cPins = 1;
    rf2.rgPins = &pin_reg;

    IMoniker *moniker = nullptr;
    HRESULT reg_hr = mapper->RegisterFilter(
      CLSID_OrcraftVirtualCamera,
      L"Orcraft Streaming Camera",
      &moniker,
      &CLSID_VideoInputDeviceCategory,
      nullptr,
      &rf2
    );
    if (moniker) moniker->Release();
    mapper_ok = SUCCEEDED(reg_hr);
    mapper->Release();
  }
  if (SUCCEEDED(com_hr)) {
    CoUninitialize();
  }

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
  HRESULT com_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  IFilterMapper2 *mapper = nullptr;
  if (SUCCEEDED(CoCreateInstance(CLSID_FilterMapper2, nullptr, CLSCTX_INPROC_SERVER, IID_IFilterMapper2, reinterpret_cast<void **>(&mapper))) && mapper) {
    mapper->UnregisterFilter(&CLSID_VideoInputDeviceCategory, nullptr, CLSID_OrcraftVirtualCamera);
    mapper->Release();
  }
  if (SUCCEEDED(com_hr)) {
    CoUninitialize();
  }

  wchar_t clsid_str[64] = {};
  if (StringFromGUID2(CLSID_OrcraftVirtualCamera, clsid_str, 64) > 0) {
    wchar_t key_path[256] = {};
    wsprintfW(key_path, L"SOFTWARE\\Classes\\CLSID\\%s\\InprocServer32", clsid_str);
    RegDeleteKeyW(HKEY_LOCAL_MACHINE, key_path);
    wsprintfW(key_path, L"SOFTWARE\\Classes\\CLSID\\%s", clsid_str);
    RegDeleteKeyW(HKEY_LOCAL_MACHINE, key_path);
  }
  return S_OK;
}

STDAPI DllInstall(BOOL install, LPCWSTR) {
  return install ? DllRegisterServer() : DllUnregisterServer();
}
