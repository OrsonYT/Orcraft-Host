/**
 * @file src/platform/windows/orcraft_media.cpp
 * @brief Windows Virtual Microphone (VB-Cable -> "Orcraft Streaming Microphone")
 *        and Virtual Camera ("Orcraft Streaming Camera" via Shared Memory + orcraft_vcam.dll).
 */

#ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
#endif

#include "orcraft_vcam_shm.h"
#include "src/logging.h"
#include "src/platform/common.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <audioclient.h>
#include <dxgi.h>
#include <mmdeviceapi.h>
#include "PolicyConfig.h"
#include <functiondiscoverykeys_devpkey.h>
#include <propsys.h>
#include <wincodec.h>

namespace platf {
  using namespace std::literals;

  namespace {
    // --- Virtual Microphone State ---
    struct mic_receiver_t {
      std::mutex mutex;
      std::atomic<bool> running {false};
      SOCKET sock = INVALID_SOCKET;
      uint16_t port = 0;
      uint32_t token = 0;
      std::thread worker;
    };

    mic_receiver_t &mic_state() {
      static mic_receiver_t s;
      return s;
    }

    // --- Virtual Camera State ---
    struct cam_receiver_t {
      std::mutex mutex;
      std::atomic<bool> running {false};
      SOCKET listen_sock = INVALID_SOCKET;
      uint16_t port = 0;
      uint32_t token = 0;
      HANDLE shm_handle = nullptr;
      orcraft_vcam::SharedCameraBuffer *shm = nullptr;
      std::thread worker;
    };

    cam_receiver_t &cam_state() {
      static cam_receiver_t s;
      return s;
    }

    uint32_t generate_token() {
      std::random_device rd;
      uint32_t t = rd();
      return t == 0 ? 0x5A3C91E7u : t;
    }

    std::wstring to_lower_w(std::wstring s) {
      for (auto &c : s) {
        c = static_cast<wchar_t>(towlower(c));
      }
      return s;
    }

    std::wstring get_endpoint_friendly_name(IMMDevice *dev) {
      IPropertyStore *props = nullptr;
      if (FAILED(dev->OpenPropertyStore(STGM_READ, &props)) || !props) {
        return {};
      }
      PROPVARIANT pv;
      PropVariantInit(&pv);
      std::wstring name;
      if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) {
        name = pv.pwszVal;
      }
      PropVariantClear(&pv);
      props->Release();
      return name;
    }

    void set_endpoint_visibility(const wchar_t *device_id, BOOL visible) {
      IPolicyConfig *policy = nullptr;
      if (SUCCEEDED(CoCreateInstance(CLSID_CPolicyConfigClient, nullptr, CLSCTX_ALL, IID_IPolicyConfig, reinterpret_cast<void **>(&policy))) && policy) {
        policy->SetEndpointVisibility(device_id, visible);
        policy->Release();
      }
    }

    IMMDevice *find_vbcable_render_device(bool enable_if_disabled = false) {
      IMMDeviceEnumerator *enumerator = nullptr;
      if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), reinterpret_cast<void **>(&enumerator))) || !enumerator) {
        return nullptr;
      }

      IMMDeviceCollection *collection = nullptr;
      IMMDevice *found = nullptr;
      if (SUCCEEDED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE | DEVICE_STATE_DISABLED, &collection)) && collection) {
        UINT count = 0;
        collection->GetCount(&count);
        for (UINT i = 0; i < count; ++i) {
          IMMDevice *dev = nullptr;
          if (SUCCEEDED(collection->Item(i, &dev)) && dev) {
            std::wstring name = to_lower_w(get_endpoint_friendly_name(dev));
            if (name.find(L"16ch") == std::wstring::npos &&
                (name.find(L"cable input") != std::wstring::npos ||
                 name.find(L"vb-audio virtual cable") != std::wstring::npos ||
                 name.find(L"orcraft streaming microphone") != std::wstring::npos)) {
              DWORD state = 0;
              dev->GetState(&state);
              if (state != DEVICE_STATE_ACTIVE && enable_if_disabled) {
                LPWSTR dev_id = nullptr;
                if (SUCCEEDED(dev->GetId(&dev_id)) && dev_id) {
                  set_endpoint_visibility(dev_id, TRUE);
                  CoTaskMemFree(dev_id);
                  for (int w = 0; w < 15; ++w) {
                    Sleep(100);
                    DWORD cur_state = 0;
                    if (SUCCEEDED(dev->GetState(&cur_state)) && cur_state == DEVICE_STATE_ACTIVE) {
                      break;
                    }
                  }
                }
              }
              found = dev;
              break;
            }
            dev->Release();
          }
        }
        collection->Release();
      }
      enumerator->Release();
      return found;
    }

    void hide_vbcable_input_endpoint() {
      HRESULT com_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
      IMMDeviceEnumerator *enumerator = nullptr;
      if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), reinterpret_cast<void **>(&enumerator))) && enumerator) {
        IMMDeviceCollection *col = nullptr;
        if (SUCCEEDED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col)) && col) {
          UINT count = 0;
          col->GetCount(&count);
          for (UINT i = 0; i < count; ++i) {
            IMMDevice *dev = nullptr;
            if (SUCCEEDED(col->Item(i, &dev)) && dev) {
              std::wstring name = to_lower_w(get_endpoint_friendly_name(dev));
              if (name.find(L"cable input") != std::wstring::npos ||
                  name.find(L"cable in 16ch") != std::wstring::npos ||
                  name.find(L"orcraft streaming microphone") != std::wstring::npos) {
                LPWSTR dev_id = nullptr;
                if (SUCCEEDED(dev->GetId(&dev_id)) && dev_id) {
                  set_endpoint_visibility(dev_id, FALSE);
                  CoTaskMemFree(dev_id);
                }
              }
              dev->Release();
            }
          }
          col->Release();
        }
        enumerator->Release();
      }
      if (SUCCEEDED(com_hr)) CoUninitialize();
    }

    void rename_pnp_audio_adapters() {
      // Update PnP FriendlyName under HKLM\SYSTEM\CurrentControlSet\Enum\ROOT\MEDIA (writable by SYSTEM)
      // so Discord & Windows display:
      //  - Microphone: "Orcraft Streaming Microphone" (adapter) / "Microphone" (desc)
      //  - Speakers:   "Haut-parleurs (Orcraft Streaming)" (desc = "Haut-parleurs", adapter = "Orcraft Streaming")
      const wchar_t *ps_cmd =
        L"powershell.exe -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -Command \""
        L"Get-ChildItem 'HKLM:\\SYSTEM\\CurrentControlSet\\Enum\\ROOT\\MEDIA' -Recurse -ErrorAction SilentlyContinue | ForEach-Object { "
        L"  $p = $_.PSPath; $d = (Get-ItemProperty $p -ErrorAction SilentlyContinue).DeviceDesc; $f = (Get-ItemProperty $p -ErrorAction SilentlyContinue).FriendlyName; "
        L"  if (($d -like '*VB-Audio Virtual Cable*') -or ($f -like '*VB-Audio Virtual Cable*')) { "
        L"    Set-ItemProperty -Path $p -Name 'FriendlyName' -Value 'Orcraft Streaming Microphone' -ErrorAction SilentlyContinue; "
        L"  } elseif (($d -like '*Steam Streaming Speakers*') -or ($f -like '*Steam Streaming Speakers*') -or ($f -like '*Orcraft Streaming Speakers*')) { "
        L"    Set-ItemProperty -Path $p -Name 'FriendlyName' -Value 'Orcraft Streaming' -ErrorAction SilentlyContinue; "
        L"  } "
        L"}\"";
      std::wstring cmd = ps_cmd;
      STARTUPINFOW si {};
      si.cb = sizeof(si);
      PROCESS_INFORMATION pi {};
      if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 4000);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
      }
    }

    void rename_vbcable_capture_to_orcraft(bool hide_cable_input = true) {
      // Rename VB-Cable capture & Steam Streaming Speakers via Core Audio IPropertyStore + PnP adapter FriendlyName
      rename_pnp_audio_adapters();

      HRESULT com_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
      IMMDeviceEnumerator *enumerator = nullptr;
      if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), reinterpret_cast<void **>(&enumerator))) || !enumerator) {
        if (SUCCEEDED(com_hr)) CoUninitialize();
        return;
      }

      static const PROPERTYKEY PKEY_AudioEndpoint_AdapterName = {
        {0xb3f8fa53, 0x0004, 0x438e, {0x90, 0x03, 0x51, 0xa4, 0x6e, 0x13, 0x9b, 0xfc}},
        6
      };

      // 1. Capture endpoints: rename VB-Cable Output -> "Orcraft Streaming Microphone" (adapter) / "Microphone" (desc)
      IMMDeviceCollection *collection = nullptr;
      if (SUCCEEDED(enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &collection)) && collection) {
        UINT count = 0;
        collection->GetCount(&count);
        for (UINT i = 0; i < count; ++i) {
          IMMDevice *dev = nullptr;
          if (SUCCEEDED(collection->Item(i, &dev)) && dev) {
            std::wstring name = to_lower_w(get_endpoint_friendly_name(dev));
            if (name.find(L"cable output") != std::wstring::npos ||
                name.find(L"vb-audio virtual cable") != std::wstring::npos ||
                name.find(L"orcraft streaming microphone") != std::wstring::npos) {
              IPropertyStore *props = nullptr;
              if (SUCCEEDED(dev->OpenPropertyStore(STGM_READWRITE, &props)) && props) {
                PROPVARIANT pv_desc;
                PropVariantInit(&pv_desc);
                pv_desc.vt = VT_LPWSTR;
                pv_desc.pwszVal = const_cast<LPWSTR>(L"Microphone");
                props->SetValue(PKEY_Device_DeviceDesc, pv_desc);

                PROPVARIANT pv_adapter;
                PropVariantInit(&pv_adapter);
                pv_adapter.vt = VT_LPWSTR;
                pv_adapter.pwszVal = const_cast<LPWSTR>(L"Orcraft Streaming Microphone");
                props->SetValue(PKEY_AudioEndpoint_AdapterName, pv_adapter);

                props->Commit();
                props->Release();
                BOOST_LOG(info) << "Branded VB-Cable capture endpoint as Microphone (Orcraft Streaming Microphone)"sv;
              }
            }
            dev->Release();
          }
        }
        collection->Release();
      }

      // 2. Render endpoints:
      //    - Rename Steam Streaming Speakers -> "Haut-parleurs (Orcraft Streaming)"
      //    - Always hide CABLE In 16ch
      //    - Hide CABLE Input when virtual microphone is not actively streaming
      IMMDeviceCollection *render_col = nullptr;
      if (SUCCEEDED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &render_col)) && render_col) {
        UINT count = 0;
        render_col->GetCount(&count);
        for (UINT i = 0; i < count; ++i) {
          IMMDevice *dev = nullptr;
          if (SUCCEEDED(render_col->Item(i, &dev)) && dev) {
            std::wstring name = to_lower_w(get_endpoint_friendly_name(dev));
            if (name.find(L"steam streaming speakers") != std::wstring::npos ||
                name.find(L"orcraft streaming speakers") != std::wstring::npos) {
              IPropertyStore *props = nullptr;
              if (SUCCEEDED(dev->OpenPropertyStore(STGM_READWRITE, &props)) && props) {
                PROPVARIANT pv_desc;
                PropVariantInit(&pv_desc);
                pv_desc.vt = VT_LPWSTR;
                pv_desc.pwszVal = const_cast<LPWSTR>(L"Haut-parleurs");
                props->SetValue(PKEY_Device_DeviceDesc, pv_desc);

                PROPVARIANT pv_adapter;
                PropVariantInit(&pv_adapter);
                pv_adapter.vt = VT_LPWSTR;
                pv_adapter.pwszVal = const_cast<LPWSTR>(L"Orcraft Streaming");
                props->SetValue(PKEY_AudioEndpoint_AdapterName, pv_adapter);

                props->Commit();
                props->Release();
                BOOST_LOG(info) << "Branded Steam Streaming Speakers as Haut-parleurs (Orcraft Streaming)"sv;
              }
            } else if (name.find(L"cable in 16ch") != std::wstring::npos) {
              LPWSTR dev_id = nullptr;
              if (SUCCEEDED(dev->GetId(&dev_id)) && dev_id) {
                set_endpoint_visibility(dev_id, FALSE);
                CoTaskMemFree(dev_id);
                BOOST_LOG(info) << "Hidden unused CABLE In 16ch render endpoint"sv;
              }
            } else if (hide_cable_input && !mic_state().running.load() &&
                       (name.find(L"cable input") != std::wstring::npos ||
                        name.find(L"orcraft streaming microphone") != std::wstring::npos)) {
              LPWSTR dev_id = nullptr;
              if (SUCCEEDED(dev->GetId(&dev_id)) && dev_id) {
                set_endpoint_visibility(dev_id, FALSE);
                CoTaskMemFree(dev_id);
                BOOST_LOG(info) << "Hidden CABLE Input render endpoint while virtual mic is idle"sv;
              }
            }
            dev->Release();
          }
        }
        render_col->Release();
      }

      enumerator->Release();
      if (SUCCEEDED(com_hr)) CoUninitialize();
    }

    void ensure_firewall_port_allowed(const wchar_t *rule_name, const wchar_t *proto, uint16_t port) {
      std::wstring cmd =
        L"netsh.exe advfirewall firewall add rule name=\"" + std::wstring(rule_name) +
        L"\" dir=in action=allow protocol=" + std::wstring(proto) +
        L" localport=" + std::to_wstring(port);
      STARTUPINFOW si {};
      si.cb = sizeof(si);
      PROCESS_INFORMATION pi {};
      if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 2000);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
      }
    }

    bool install_vbcable_silently() {
      BOOST_LOG(info) << "VB-Cable not detected; attempting automatic silent installation for Orcraft Streaming Microphone..."sv;
      const wchar_t *ps_cmd =
        L"powershell.exe -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -Command \""
        L"$dir = Join-Path $env:TEMP 'orcraft_vbcable'; "
        L"New-Item -ItemType Directory -Force -Path $dir | Out-Null; "
        L"$zip = Join-Path $dir 'vbcable.zip'; "
        L"[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12; "
        L"try { Invoke-WebRequest -Uri 'https://download.vb-audio.com/Download_CABLE/VBCABLE_Driver_Pack45.zip' -OutFile $zip -UseBasicParsing -TimeoutSec 25 } "
        L"catch { Invoke-WebRequest -Uri 'https://download.vb-audio.com/Download_CABLE/VBCABLE_Driver_Pack43.zip' -OutFile $zip -UseBasicParsing -TimeoutSec 25 }; "
        L"Expand-Archive -Path $zip -DestinationPath $dir -Force; "
        L"$setup = Join-Path $dir 'VBCABLE_Setup_x64.exe'; "
        L"if (Test-Path $setup) { Start-Process -FilePath $setup -ArgumentList '-i','-h' -Wait -WindowStyle Hidden }\"";

      std::wstring cmd = ps_cmd;
      STARTUPINFOW si {};
      si.cb = sizeof(si);
      PROCESS_INFORMATION pi {};
      if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        BOOST_LOG(warning) << "Failed to launch VB-Cable installer process: "sv << GetLastError();
        return false;
      }
      WaitForSingleObject(pi.hProcess, 45000);
      CloseHandle(pi.hProcess);
      CloseHandle(pi.hThread);

      // Give Windows audio subsystem time to enumerate the new driver
      for (int i = 0; i < 16; ++i) {
        Sleep(500);
        IMMDevice *dev = find_vbcable_render_device();
        if (dev) {
          dev->Release();
          rename_vbcable_capture_to_orcraft();
          return true;
        }
      }
      return false;
    }

    void mic_worker_loop(SOCKET sock, uint32_t token) {
      CoInitializeEx(nullptr, COINIT_MULTITHREADED);

      IMMDevice *device = find_vbcable_render_device(true);
      if (!device) {
        BOOST_LOG(warning) << "Orcraft Virtual Microphone: VB-Cable render endpoint not available."sv;
        CoUninitialize();
        return;
      }

      IAudioClient *audio_client = nullptr;
      IAudioRenderClient *render_client = nullptr;
      WAVEFORMATEX *mix_fmt = nullptr;

      HRESULT hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void **>(&audio_client));
      if (SUCCEEDED(hr) && audio_client) {
        hr = audio_client->GetMixFormat(&mix_fmt);
      }
      if (SUCCEEDED(hr) && mix_fmt) {
        // 40ms shared-mode buffer for low latency
        REFERENCE_TIME buf_dur = 400000;
        hr = audio_client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, buf_dur, 0, mix_fmt, nullptr);
      }
      UINT32 buffer_frames = 0;
      if (SUCCEEDED(hr) && audio_client) {
        hr = audio_client->GetBufferSize(&buffer_frames);
      }
      if (SUCCEEDED(hr) && audio_client) {
        hr = audio_client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void **>(&render_client));
      }
      if (SUCCEEDED(hr) && audio_client) {
        hr = audio_client->Start();
      }

      if (FAILED(hr) || !render_client || !mix_fmt) {
        BOOST_LOG(warning) << "Orcraft Virtual Microphone: WASAPI init failed (hr=0x"sv << std::hex << hr << std::dec << ")"sv;
        if (render_client) render_client->Release();
        if (mix_fmt) CoTaskMemFree(mix_fmt);
        if (audio_client) audio_client->Release();
        device->Release();
        CoUninitialize();
        return;
      }

      bool is_float = (mix_fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT);
      if (mix_fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && mix_fmt->cbSize >= 22) {
        const auto *ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE *>(mix_fmt);
        static const GUID KSDATAFORMAT_SUBTYPE_IEEE_FLOAT_GUID = {
          0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}
        };
        if (std::memcmp(&ext->SubFormat, &KSDATAFORMAT_SUBTYPE_IEEE_FLOAT_GUID, sizeof(GUID)) == 0) {
          is_float = true;
        }
      }

      const UINT32 dst_channels = mix_fmt->nChannels;
      const UINT32 dst_rate = mix_fmt->nSamplesPerSec;
      std::vector<uint8_t> pkt(8192);

      while (mic_state().running.load()) {
        int n = recv(sock, reinterpret_cast<char *>(pkt.data()), static_cast<int>(pkt.size()), 0);
        if (n <= 14) {
          continue;
        }
        // Header: [4-byte "OCMC"][4-byte token][2-byte seq][2-byte rateDiv100][1-byte ch][1-byte res]
        if (std::memcmp(pkt.data(), "OCMC", 4) != 0) {
          continue;
        }
        uint32_t pkt_token = 0;
        std::memcpy(&pkt_token, pkt.data() + 4, 4);
        if (pkt_token != token) {
          continue;
        }
        uint16_t rate_div100 = 0;
        std::memcpy(&rate_div100, pkt.data() + 10, 2);
        uint32_t src_rate = static_cast<uint32_t>(rate_div100) * 100u;
        if (src_rate < 8000 || src_rate > 192000) src_rate = 48000;
        uint8_t src_channels = pkt[12];
        if (src_channels < 1 || src_channels > 2) src_channels = 1;

        const int16_t *pcm = reinterpret_cast<const int16_t *>(pkt.data() + 14);
        size_t pcm_samples = static_cast<size_t>(n - 14) / sizeof(int16_t);
        size_t src_frames = pcm_samples / src_channels;
        if (src_frames == 0) continue;

        size_t out_frames = (src_rate == dst_rate)
                              ? src_frames
                              : static_cast<size_t>((static_cast<uint64_t>(src_frames) * dst_rate) / src_rate);
        if (out_frames == 0) continue;

        UINT32 padding = 0;
        if (FAILED(audio_client->GetCurrentPadding(&padding))) {
          continue;
        }
        UINT32 avail = (buffer_frames > padding) ? (buffer_frames - padding) : 0;
        UINT32 to_write = static_cast<UINT32>(std::min<size_t>(out_frames, avail));
        if (to_write == 0) {
          continue;
        }

        BYTE *dst_buf = nullptr;
        if (SUCCEEDED(render_client->GetBuffer(to_write, &dst_buf)) && dst_buf) {
          for (UINT32 f = 0; f < to_write; ++f) {
            size_t sf = (src_rate == dst_rate)
                          ? f
                          : std::min<size_t>(src_frames - 1, static_cast<size_t>((static_cast<uint64_t>(f) * src_rate) / dst_rate));
            float left = static_cast<float>(pcm[sf * src_channels]) / 32768.0f;
            float right = (src_channels >= 2) ? (static_cast<float>(pcm[sf * src_channels + 1]) / 32768.0f) : left;

            if (is_float) {
              auto *out_f = reinterpret_cast<float *>(dst_buf) + f * dst_channels;
              for (UINT32 c = 0; c < dst_channels; ++c) {
                out_f[c] = (c == 0) ? left : right;
              }
            } else {
              auto *out_i = reinterpret_cast<int16_t *>(dst_buf) + f * dst_channels;
              for (UINT32 c = 0; c < dst_channels; ++c) {
                float v = (c == 0) ? left : right;
                int32_t s = static_cast<int32_t>(v * 32767.0f);
                out_i[c] = static_cast<int16_t>(std::clamp(s, -32768, 32767));
              }
            }
          }
          render_client->ReleaseBuffer(to_write, 0);
        }
      }

      audio_client->Stop();
      render_client->Release();
      CoTaskMemFree(mix_fmt);
      audio_client->Release();
      device->Release();
      CoUninitialize();
    }

    void register_orcraft_vcam_dll() {
      wchar_t exe_path[MAX_PATH] = {};
      DWORD len = GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
      if (len == 0 || len >= MAX_PATH) return;
      const auto base_dir = std::filesystem::path(exe_path).parent_path();
      std::filesystem::path dll64_path = base_dir / L"orcraft_vcam.dll";
      std::filesystem::path dll32_path = base_dir / L"orcraft_vcam32.dll";
      std::error_code ec;

      // 1. Register 64-bit virtual camera filter (in-process + fallback regsvr32)
      if (std::filesystem::exists(dll64_path, ec)) {
        bool ok64 = false;
        HMODULE mod = LoadLibraryW(dll64_path.c_str());
        if (mod) {
          using DllRegisterServerFn = HRESULT(STDAPICALLTYPE *)();
          auto fn = reinterpret_cast<DllRegisterServerFn>(GetProcAddress(mod, "DllRegisterServer"));
          if (fn) {
            HRESULT hr = fn();
            if (SUCCEEDED(hr)) {
              BOOST_LOG(info) << "Registered 64-bit Orcraft Streaming Camera DirectShow filter in-process"sv;
              ok64 = true;
            } else {
              BOOST_LOG(warning) << "orcraft_vcam.dll DllRegisterServer failed: 0x"sv << std::hex << hr << std::dec;
            }
          }
          FreeLibrary(mod);
        } else {
          BOOST_LOG(warning) << "LoadLibraryW(orcraft_vcam.dll) failed with error "sv << GetLastError();
        }
        if (!ok64) {
          std::wstring cmd = L"regsvr32.exe /s \"" + dll64_path.wstring() + L"\"";
          STARTUPINFOW si {};
          si.cb = sizeof(si);
          PROCESS_INFORMATION pi {};
          if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            WaitForSingleObject(pi.hProcess, 4000);
            DWORD exit_code = 0;
            GetExitCodeProcess(pi.hProcess, &exit_code);
            BOOST_LOG(info) << "regsvr32 orcraft_vcam.dll exit code: "sv << exit_code;
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
          }
        }
      } else {
        BOOST_LOG(warning) << "orcraft_vcam.dll not found next to sunshine.exe"sv;
      }

      // 2. Register 32-bit virtual camera filter via SysWOW64\regsvr32.exe (for 32-bit apps like older Discord installs)
      if (std::filesystem::exists(dll32_path, ec)) {
        std::wstring cmd = L"C:\\Windows\\SysWOW64\\regsvr32.exe /s \"" + dll32_path.wstring() + L"\"";
        STARTUPINFOW si {};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi {};
        if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
          WaitForSingleObject(pi.hProcess, 4000);
          DWORD exit_code = 0;
          GetExitCodeProcess(pi.hProcess, &exit_code);
          BOOST_LOG(info) << "SysWOW64 regsvr32 orcraft_vcam32.dll exit code: "sv << exit_code;
          CloseHandle(pi.hProcess);
          CloseHandle(pi.hThread);
        }
      }
    }

    bool recv_exact(SOCKET s, void *buf, size_t len) {
      auto *p = static_cast<char *>(buf);
      size_t got = 0;
      while (got < len && cam_state().running.load()) {
        int r = recv(s, p + got, static_cast<int>(len - got), 0);
        if (r <= 0) return false;
        got += static_cast<size_t>(r);
      }
      return got == len;
    }

    bool decode_jpeg_to_shm_wic(const uint8_t *jpeg_data, size_t jpeg_len, orcraft_vcam::SharedCameraBuffer *shm) {
      if (!jpeg_data || jpeg_len == 0 || jpeg_len > 4 * 1024 * 1024 || !shm) {
        return false;
      }

      static std::mutex wic_mutex;
      std::lock_guard lg {wic_mutex};

      HRESULT com_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

      static IWICImagingFactory *factory = nullptr;
      if (!factory) {
        CoCreateInstance(
          CLSID_WICImagingFactory,
          nullptr,
          CLSCTX_INPROC_SERVER,
          IID_IWICImagingFactory,
          reinterpret_cast<void **>(&factory)
        );
      }
      if (!factory) {
        if (SUCCEEDED(com_hr)) CoUninitialize();
        return false;
      }

      IWICStream *stream = nullptr;
      IWICBitmapDecoder *decoder = nullptr;
      IWICBitmapFrameDecode *frame = nullptr;
      IWICBitmapScaler *scaler = nullptr;
      IWICFormatConverter *conv = nullptr;
      bool ok = false;

      if (SUCCEEDED(factory->CreateStream(&stream)) && stream) {
        if (SUCCEEDED(stream->InitializeFromMemory(const_cast<BYTE *>(jpeg_data), static_cast<DWORD>(jpeg_len)))) {
          if (SUCCEEDED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, &decoder)) && decoder) {
            if (SUCCEEDED(decoder->GetFrame(0, &frame)) && frame) {
              if (SUCCEEDED(factory->CreateBitmapScaler(&scaler)) && scaler) {
                if (SUCCEEDED(scaler->Initialize(frame, orcraft_vcam::MAX_WIDTH, orcraft_vcam::MAX_HEIGHT, WICBitmapInterpolationModeLinear))) {
                  if (SUCCEEDED(factory->CreateFormatConverter(&conv)) && conv) {
                    if (SUCCEEDED(conv->Initialize(
                          scaler,
                          GUID_WICPixelFormat24bppBGR,
                          WICBitmapDitherTypeNone,
                          nullptr,
                          0.0,
                          WICBitmapPaletteTypeCustom
                        ))) {
                      static std::vector<uint8_t> topdown_bgr(orcraft_vcam::FRAME_BYTES);
                      const UINT stride = orcraft_vcam::MAX_WIDTH * 3;
                      if (SUCCEEDED(conv->CopyPixels(nullptr, stride, static_cast<UINT>(topdown_bgr.size()), topdown_bgr.data()))) {
                        const size_t row_bytes = orcraft_vcam::MAX_WIDTH * 3;
                        for (uint32_t y = 0; y < orcraft_vcam::MAX_HEIGHT; ++y) {
                          std::memcpy(
                            shm->bgr24 + y * row_bytes,
                            topdown_bgr.data() + (orcraft_vcam::MAX_HEIGHT - 1 - y) * row_bytes,
                            row_bytes
                          );
                        }
                        shm->width = orcraft_vcam::MAX_WIDTH;
                        shm->height = orcraft_vcam::MAX_HEIGHT;
                        shm->active = 1;
                        InterlockedIncrement(&shm->seq);
                        ok = true;
                      }
                    }
                  }
                }
              }
            }
          }
        }
      }

      if (conv) conv->Release();
      if (scaler) scaler->Release();
      if (frame) frame->Release();
      if (decoder) decoder->Release();
      if (stream) stream->Release();
      if (SUCCEEDED(com_hr)) CoUninitialize();
      return ok;
    }

    void cam_worker_loop(SOCKET listen_sock, uint32_t token, orcraft_vcam::SharedCameraBuffer *shm) {
      std::vector<uint8_t> jpeg_buf;

      while (cam_state().running.load()) {
        SOCKET client = accept(listen_sock, nullptr, nullptr);
        if (client == INVALID_SOCKET) {
          continue;
        }
        DWORD timeout_ms = 2000;
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&timeout_ms), sizeof(timeout_ms));

        while (cam_state().running.load()) {
          uint8_t hdr[12] = {};
          if (!recv_exact(client, hdr, sizeof(hdr))) {
            break;
          }
          if (std::memcmp(hdr, "OCCM", 4) != 0) {
            break;
          }
          uint32_t pkt_token = 0;
          uint32_t jpeg_len = 0;
          std::memcpy(&pkt_token, hdr + 4, 4);
          std::memcpy(&jpeg_len, hdr + 8, 4);
          if (pkt_token != token || jpeg_len == 0 || jpeg_len > 4 * 1024 * 1024) {
            break;
          }

          jpeg_buf.resize(jpeg_len);
          if (!recv_exact(client, jpeg_buf.data(), jpeg_len)) {
            break;
          }

          decode_jpeg_to_shm_wic(jpeg_buf.data(), jpeg_len, shm);
        }
        closesocket(client);
      }

      if (shm) {
        shm->active = 0;
      }
    }

    std::string clean_hw_name(std::string s) {
      auto erase_all = [&](const std::string &needle) {
        size_t pos = 0;
        while ((pos = s.find(needle, pos)) != std::string::npos) {
          s.erase(pos, needle.size());
        }
      };
      erase_all("(R)");
      erase_all("(TM)");
      erase_all("(tm)");
      erase_all("CPU ");
      erase_all(" Processor");
      erase_all(" 12-Core");
      erase_all(" 16-Core");
      erase_all(" 8-Core");
      erase_all(" 6-Core");
      erase_all(" 24-Core");
      erase_all("GeForce ");
      // Trim trailing "@ 3.40GHz"
      if (size_t at_pos = s.find(" @"); at_pos != std::string::npos) {
        s.erase(at_pos);
      }
      // Collapse multiple spaces
      std::string out;
      out.reserve(s.size());
      bool prev_space = true;
      for (char c : s) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
          if (!prev_space) {
            out.push_back(' ');
            prev_space = true;
          }
        } else {
          out.push_back(c);
          prev_space = false;
        }
      }
      while (!out.empty() && out.back() == ' ') {
        out.pop_back();
      }
      return out;
    }

    std::string read_cpu_name() {
      HKEY hkey = nullptr;
      if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", 0, KEY_READ, &hkey) != ERROR_SUCCESS) {
        return {};
      }
      char buf[256] = {};
      DWORD sz = sizeof(buf) - 1;
      DWORD type = 0;
      std::string result;
      if (RegQueryValueExA(hkey, "ProcessorNameString", nullptr, &type, reinterpret_cast<LPBYTE>(buf), &sz) == ERROR_SUCCESS &&
          (type == REG_SZ || type == REG_EXPAND_SZ)) {
        result = clean_hw_name(buf);
      }
      RegCloseKey(hkey);
      return result;
    }

    std::string read_dedicated_gpu_name() {
      IDXGIFactory1 *factory = nullptr;
      if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void **>(&factory))) || !factory) {
        return {};
      }

      std::string best_discrete;
      SIZE_T best_discrete_vram = 0;
      std::string best_fallback;
      SIZE_T best_fallback_vram = 0;

      for (UINT i = 0;; ++i) {
        IDXGIAdapter1 *adapter = nullptr;
        if (factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND) {
          break;
        }
        if (!adapter) continue;

        DXGI_ADAPTER_DESC1 desc {};
        if (SUCCEEDED(adapter->GetDesc1(&desc))) {
          if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) {
            int utf8_len = WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, nullptr, 0, nullptr, nullptr);
            std::string name;
            if (utf8_len > 1) {
              name.resize(static_cast<size_t>(utf8_len - 1));
              WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name.data(), utf8_len, nullptr, nullptr);
            }
            std::string lower = name;
            for (char &c : lower) {
              c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
            }

            bool is_microsoft = (lower.find("microsoft basic") != std::string::npos || lower.find("virtual") != std::string::npos);
            if (!is_microsoft && !name.empty()) {
              bool is_integrated =
                (lower.find("intel") != std::string::npos && lower.find("arc") == std::string::npos) ||
                (lower.find("amd radeon(tm) graphics") != std::string::npos) ||
                (lower.find("radeon graphics") != std::string::npos && lower.find("rx ") == std::string::npos && lower.find("pro ") == std::string::npos);

              if (!is_integrated) {
                if (best_discrete.empty() || desc.DedicatedVideoMemory > best_discrete_vram) {
                  best_discrete = name;
                  best_discrete_vram = desc.DedicatedVideoMemory;
                }
              } else {
                if (best_fallback.empty() || desc.DedicatedVideoMemory > best_fallback_vram) {
                  best_fallback = name;
                  best_fallback_vram = desc.DedicatedVideoMemory;
                }
              }
            }
          }
        }
        adapter->Release();
      }
      factory->Release();

      return clean_hw_name(!best_discrete.empty() ? best_discrete : best_fallback);
    }
  }  // namespace

  void brand_orcraft_audio_devices() {
    rename_vbcable_capture_to_orcraft();
    register_orcraft_vcam_dll();
  }

  bool start_orcraft_microphone(uint16_t &out_port, uint32_t &out_token, std::string &out_status) {
    auto &st = mic_state();
    std::lock_guard lg {st.mutex};
    if (st.running.load()) {
      out_port = st.port;
      out_token = st.token;
      out_status = "active";
      return true;
    }

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IMMDevice *dev = find_vbcable_render_device(true);
    bool has_vbcable = (dev != nullptr);
    if (dev) {
      dev->Release();
      rename_vbcable_capture_to_orcraft(false);
    }
    CoUninitialize();

    if (!has_vbcable) {
      has_vbcable = install_vbcable_silently();
    }
    if (!has_vbcable) {
      out_status = "vbcable_missing";
      BOOST_LOG(warning) << "Orcraft Streaming Microphone: VB-Cable driver could not be found or installed."sv;
      return false;
    }

    SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) {
      out_status = "socket_error";
      return false;
    }

    DWORD timeout_ms = 250;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&timeout_ms), sizeof(timeout_ms));

    sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(48020);
    if (bind(sock, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
      addr.sin_port = 0;
      if (bind(sock, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        closesocket(sock);
        out_status = "bind_error";
        return false;
      }
    }

    int addr_len = sizeof(addr);
    getsockname(sock, reinterpret_cast<sockaddr *>(&addr), &addr_len);
    st.sock = sock;
    st.port = ntohs(addr.sin_port);
    st.token = generate_token();
    st.running.store(true);
    st.worker = std::thread(mic_worker_loop, st.sock, st.token);

    out_port = st.port;
    out_token = st.token;
    out_status = "active";
    BOOST_LOG(info) << "Started Orcraft Streaming Microphone UDP receiver on port "sv << st.port;
    return true;
  }

  void stop_orcraft_microphone() {
    auto &st = mic_state();
    std::lock_guard lg {st.mutex};
    if (!st.running.exchange(false)) {
      return;
    }
    if (st.sock != INVALID_SOCKET) {
      closesocket(st.sock);
      st.sock = INVALID_SOCKET;
    }
    if (st.worker.joinable()) {
      st.worker.join();
    }
    st.port = 0;
    st.token = 0;
    hide_vbcable_input_endpoint();
    BOOST_LOG(info) << "Stopped Orcraft Streaming Microphone receiver"sv;
  }

  bool start_orcraft_camera(uint16_t &out_port, uint32_t &out_token, std::string &out_status) {
    auto &st = cam_state();
    std::lock_guard lg {st.mutex};
    if (st.running.load()) {
      out_port = st.port;
      out_token = st.token;
      out_status = "active";
      return true;
    }

    register_orcraft_vcam_dll();

    if (!st.shm_handle) {
      SECURITY_DESCRIPTOR sd {};
      SECURITY_ATTRIBUTES sa {};
      SECURITY_ATTRIBUTES *sa_ptr = nullptr;
      if (InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION) &&
          SetSecurityDescriptorDacl(&sd, TRUE, nullptr, FALSE)) {
        sa.nLength = sizeof(sa);
        sa.lpSecurityDescriptor = &sd;
        sa.bInheritHandle = FALSE;
        sa_ptr = &sa;
      }

      st.shm_handle = CreateFileMappingW(
        INVALID_HANDLE_VALUE,
        sa_ptr,
        PAGE_READWRITE,
        0,
        static_cast<DWORD>(sizeof(orcraft_vcam::SharedCameraBuffer)),
        orcraft_vcam::SHM_NAME_GLOBAL
      );
      if (!st.shm_handle) {
        st.shm_handle = CreateFileMappingW(
          INVALID_HANDLE_VALUE,
          sa_ptr,
          PAGE_READWRITE,
          0,
          static_cast<DWORD>(sizeof(orcraft_vcam::SharedCameraBuffer)),
          orcraft_vcam::SHM_NAME_LOCAL
        );
      }
      if (st.shm_handle) {
        st.shm = static_cast<orcraft_vcam::SharedCameraBuffer *>(
          MapViewOfFile(st.shm_handle, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(orcraft_vcam::SharedCameraBuffer))
        );
        if (st.shm) {
          std::memset(st.shm, 0, sizeof(orcraft_vcam::SharedCameraBuffer));
          st.shm->magic = orcraft_vcam::SHM_MAGIC;
          st.shm->width = orcraft_vcam::MAX_WIDTH;
          st.shm->height = orcraft_vcam::MAX_HEIGHT;
        }
      }
    }

    SOCKET lsock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (lsock == INVALID_SOCKET) {
      out_status = "socket_error";
      return false;
    }

    int opt = 1;
    setsockopt(lsock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&opt), sizeof(opt));

    sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(48021);
    if (bind(lsock, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
      addr.sin_port = 0;
      if (bind(lsock, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        closesocket(lsock);
        out_status = "bind_error";
        return false;
      }
    }

    if (listen(lsock, 2) != 0) {
      closesocket(lsock);
      out_status = "listen_error";
      return false;
    }

    int addr_len = sizeof(addr);
    getsockname(lsock, reinterpret_cast<sockaddr *>(&addr), &addr_len);
    st.listen_sock = lsock;
    st.port = ntohs(addr.sin_port);
    ensure_firewall_port_allowed(L"Orcraft Streaming Camera", L"TCP", st.port);
    st.token = generate_token();
    st.running.store(true);
    st.worker = std::thread(cam_worker_loop, st.listen_sock, st.token, st.shm);

    out_port = st.port;
    out_token = st.token;
    out_status = "active";
    BOOST_LOG(info) << "Started Orcraft Streaming Camera receiver on port "sv << st.port;
    return true;
  }

  bool push_orcraft_camera_frame(const std::string &jpeg_bytes) {
    if (jpeg_bytes.empty() || jpeg_bytes.size() > 4 * 1024 * 1024) {
      return false;
    }
    auto &st = cam_state();
    if (!st.running.load() || !st.shm) {
      return false;
    }
    return decode_jpeg_to_shm_wic(
      reinterpret_cast<const uint8_t *>(jpeg_bytes.data()),
      jpeg_bytes.size(),
      st.shm
    );
  }

  std::string get_orcraft_hardware_specs() {
    static std::string cached = []() {
      const std::string cpu = read_cpu_name();
      const std::string gpu = read_dedicated_gpu_name();
      if (!cpu.empty() && !gpu.empty()) {
        return cpu + " / " + gpu;
      }
      return !gpu.empty() ? gpu : cpu;
    }();
    return cached;
  }

  void stop_orcraft_camera() {
    auto &st = cam_state();
    std::lock_guard lg {st.mutex};
    if (!st.running.exchange(false)) {
      return;
    }
    if (st.listen_sock != INVALID_SOCKET) {
      closesocket(st.listen_sock);
      st.listen_sock = INVALID_SOCKET;
    }
    if (st.worker.joinable()) {
      st.worker.join();
    }
    if (st.shm) {
      st.shm->active = 0;
    }
    st.port = 0;
    st.token = 0;
    BOOST_LOG(info) << "Stopped Orcraft Streaming Camera receiver"sv;
  }
}  // namespace platf
