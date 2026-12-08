// TGMusic: connection settings of your own build.
// Copy this file to out/tgcheck_build_secrets.h (next to the CMake build folder, not committed)
// and fill in your own values. Without it the build works with no built-in proxy, tunnel or paid access.
#pragma once

#define TGC_BUILTIN_PROXY ""   // tg://proxy?server=...&port=...&secret=...  (MTProto proxy)
#define TGC_XRAY ""            // vless://... (Xray tunnel of the VPN mode)
#define TGC_XRAY_ALT ""        // vless://... (second entry)
#define TGC_XRAY_XHTTP ""      // vless://...?type=xhttp (optional)
#define TGC_XRAY_XHTTP_ALT ""  // optional
#define TGC_RESERVE_HOST ""    // optional reserve host
#define TGC_VPN_API ""         // https://... API that gives the keys of the paid access
#define TGC_VPN_PIN ""         // sha256 pin of its certificate
