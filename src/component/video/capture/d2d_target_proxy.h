// A proxy (a wrapper: same interface, calls forwarded) for a hosted Direct2D visualizer's
// window target: it draws into a texture
// of ours on the encoder's graphics card instead of into its window, so its pictures
// need no reading back and no uploading (copy_graphics.cpp makes it where the
// visualizer asks for a window target).
//
// It is the visualizer's ID2D1HwndRenderTarget: the three window functions are its own
// (always visible; a new size asks the visualizer to make its target again; the window
// it was made for), every drawing call goes to a real Direct2D target over the texture,
// and asked for anything more (ID2D1DeviceContext, ...) it hands over that real target.
#pragma once

#include <Windows.h>

#include <d2d1.h>
#include <wrl/client.h>

namespace foc {

// The proxy, with one reference (the caller's).
// Said when a proxy is first asked for another size (copy_graphics.cpp: an event).
void note_proxy_resized(D2D1_SIZE_U from, D2D1_SIZE_U to);
[[nodiscard]] ID2D1HwndRenderTarget* make_window_target_proxy(Microsoft::WRL::ComPtr<ID2D1RenderTarget> real,
                                                              HWND window, D2D1_SIZE_U size);

}  // namespace foc
