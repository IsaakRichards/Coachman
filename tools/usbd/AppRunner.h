// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Starts AppStream (tools/androidapp) inside Sailfish's Android support for one client of
// /run/coachman/usbd.app. The client first sends one line:
//   start <width> <height> <x> <y> <w> <h> <dpi> <fps> <package/activity>
// and from then on talks to AppStream itself over the same socket.
#pragma once

#include <string>
#include <sys/types.h>

namespace apprunner {

// The arguments for AppStream if the line is one we accept, else empty. They end up in a
// shell command, so nothing but digits and a plain component name gets through.
std::string checkedArguments(const std::string &line);

// Serves the client in a new process, which owns the socket; the caller closes its copy.
// Once the client has gone, the process waits this long, in case the car comes back, and
// then closes the app, unless it is by then in use on the phone itself.
pid_t serve(int client, const std::string &dex, const std::string &attach = "/usr/sbin/appsupport-attach",
            int closeAfterSeconds = 60);

// Tells such a process that another one takes over: it leaves the app open.
void supersede(pid_t pid);

} // namespace apprunner
