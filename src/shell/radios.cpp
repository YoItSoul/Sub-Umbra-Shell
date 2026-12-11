#include "shell.h"
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Devices.Radios.h>
#include <winrt/Windows.Media.Control.h>
#pragma comment(lib, "windowsapp.lib")

using namespace winrt::Windows::Devices::Radios;

namespace {
struct Apartment {
  bool ok = false;
  Apartment() {
    try {
      winrt::init_apartment(winrt::apartment_type::multi_threaded);
      ok = true;
    } catch (...) {
    }
  }
  ~Apartment() {
    if (ok) winrt::uninit_apartment();
  }
};
}

RadiosInfo RadiosQuery() {
  RadiosInfo r;
  Apartment a;
  try {
    Radio::RequestAccessAsync().get();
    for (const Radio& radio : Radio::GetRadiosAsync().get()) {
      bool on = radio.State() == RadioState::On;
      if (radio.Kind() == RadioKind::WiFi) {
        r.wifi = true;
        r.wifiOn = r.wifiOn || on;
      } else if (radio.Kind() == RadioKind::Bluetooth) {
        r.bluetooth = true;
        r.bluetoothOn = r.bluetoothOn || on;
      }
    }
  } catch (...) {
  }
  return r;
}

bool MediaCommand(int appCommand) {
  Apartment a;
  try {
    using namespace winrt::Windows::Media::Control;
    auto session = GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get().GetCurrentSession();
    if (!session) return false;
    switch (appCommand) {
      case APPCOMMAND_MEDIA_PLAY_PAUSE: return session.TryTogglePlayPauseAsync().get();
      case APPCOMMAND_MEDIA_PLAY: return session.TryPlayAsync().get();
      case APPCOMMAND_MEDIA_PAUSE: return session.TryPauseAsync().get();
      case APPCOMMAND_MEDIA_NEXTTRACK: return session.TrySkipNextAsync().get();
      case APPCOMMAND_MEDIA_PREVIOUSTRACK: return session.TrySkipPreviousAsync().get();
      case APPCOMMAND_MEDIA_STOP: return session.TryStopAsync().get();
    }
  } catch (...) {
  }
  return false;
}

void RadioSet(bool wifi, bool on) {
  Apartment a;
  try {
    for (const Radio& radio : Radio::GetRadiosAsync().get())
      if (radio.Kind() == (wifi ? RadioKind::WiFi : RadioKind::Bluetooth)) radio.SetStateAsync(on ? RadioState::On : RadioState::Off).get();
  } catch (...) {
  }
}
