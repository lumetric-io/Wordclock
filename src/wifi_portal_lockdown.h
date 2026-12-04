#pragma once

#include <WiFiManager.h>

// The WiFiManager config portal is an open access point. Out of the box it
// offers far more than "pick a network": a firmware upload (/update, /u), an
// erase of the stored settings (/erase), a restart, an info page and custom
// parameters. Hiding those from the menu is not enough, because the library
// registers every route regardless of what the menu shows.
//
// The library calls the web-server callback right after creating its server
// and before registering its own routes, and the server answers a request with
// the first handler that matches. Registering a 404 for each unwanted path here
// therefore wins over the library's handler for the same path.
//
// What stays: the network list, saving credentials, exit, and the captive
// portal probes. Shared by the product firmware and bootstrap, which run
// separate WiFiManager instances.
inline void lockDownWifiPortal(WiFiManager& wm) {
  static const char* kMenu[] = {"wifi", "exit"};
  wm.setMenu(kMenu, 2);
  wm.setWebServerCallback([&wm]() {
    static const char* kBlocked[] = {
        "/update", "/u", "/erase", "/restart", "/info", "/param", "/paramsave", "/close",
    };
    for (const char* path : kBlocked) {
      wm.server->on(path, [&wm]() { wm.server->send(404, "text/plain", "Not found"); });
    }
  });
}
