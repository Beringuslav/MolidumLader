#pragma once

#if !defined(_WIN64)
#error The VCS D3D9 overlay renderer is host-side and requires a 64-bit Windows process.
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <d3d9.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

#pragma comment(lib, "gdi32.lib")

#include <modloader/vcs_bridge/overlay_draw_list.hpp>
#include <modloader/vcs_x64/overlay_runtime.hpp>
#include <modloader/vcs_x64/overlay_draw_list_store.hpp>
#include <modloader/vcs_x64/overlay_texture_store.hpp>

namespace modloader { namespace vcs_x64 { namespace overlay {

class D3D9OverlayRenderer {
public:
    void Render(IDirect3DDevice9* device, const OverlayRegistry& registry,
                DrawListStore& draw_lists, OverlayTextureStore& textures) const {
        if (!device) return;
        textures.CollectDeferredReleases();
        // Overlay capacity is fixed and bounded. Snapshot into stack storage
        // so the Present path performs no per-frame heap allocation and never
        // allocates while the registry's shared lock is held.
        OverlaySnapshot overlays[kMaxRegisteredOverlays]{};
        const std::size_t overlay_count =
            registry.CopyVisibleSnapshots(overlays, kMaxRegisteredOverlays);
        if (overlay_count == 0 || overlay_count > kMaxRegisteredOverlays)
            return;
        std::sort(overlays, overlays + overlay_count,
            [](const OverlaySnapshot& left, const OverlaySnapshot& right) {
                if (left.z_order != right.z_order)
                    return left.z_order < right.z_order;
                return left.handle.token < right.handle.token;
            });

        IDirect3DStateBlock9* state = nullptr;
        if (FAILED(device->CreateStateBlock(D3DSBT_ALL, &state)) || !state)
            return;
        if (FAILED(state->Capture())) {
            state->Release();
            return;
        }

        IDirect3DSurface9* render_target = nullptr;
        IDirect3DSurface9* depth_surface = nullptr;
        D3DVIEWPORT9 viewport{};
        RECT scissor{};
        const bool have_render_target = SUCCEEDED(device->GetRenderTarget(0, &render_target));
        const bool have_depth_surface = SUCCEEDED(device->GetDepthStencilSurface(&depth_surface));
        const bool have_viewport = SUCCEEDED(device->GetViewport(&viewport));
        const bool have_scissor = SUCCEEDED(device->GetScissorRect(&scissor));
        if (!have_viewport || viewport.Width == 0 || viewport.Height == 0) {
            Restore(device, state, render_target, depth_surface,
                    have_render_target, have_depth_surface, viewport, have_viewport,
                    scissor, have_scissor);
            return;
        }

        ConfigureSolidPass(device);
        for (std::size_t overlay_index = 0; overlay_index < overlay_count; ++overlay_index) {
            const OverlaySnapshot& overlay = overlays[overlay_index];
            DrawListLease lease{};
            if (!draw_lists.Acquire(overlay.handle, lease)) continue;
            RenderDrawList(device, lease.data, lease.size, viewport,
                overlay.handle, textures);
            draw_lists.Release(lease);
        }

        Restore(device, state, render_target, depth_surface,
                have_render_target, have_depth_surface, viewport, have_viewport,
                scissor, have_scissor);
    }

private:
    struct SolidVertex {
        float x, y, z, rhw;
        D3DCOLOR color;
    };

    struct TexturedVertex {
        float x, y, z, rhw;
        D3DCOLOR color;
        float u, v;
    };

    static void Restore(IDirect3DDevice9* device,
                        IDirect3DStateBlock9* state,
                        IDirect3DSurface9* render_target,
                        IDirect3DSurface9* depth_surface,
                        bool have_render_target, bool have_depth_surface,
                        const D3DVIEWPORT9& viewport, bool have_viewport,
                        const RECT& scissor, bool have_scissor) {
        if (state) state->Apply();
        if (have_render_target && render_target)
            device->SetRenderTarget(0, render_target);
        if (have_depth_surface)
            device->SetDepthStencilSurface(depth_surface);
        if (have_viewport)
            device->SetViewport(&viewport);
        if (have_scissor)
            device->SetScissorRect(&scissor);
        if (render_target) render_target->Release();
        if (depth_surface) depth_surface->Release();
        if (state) state->Release();
    }

    static void ConfigureSolidPass(IDirect3DDevice9* device) {
        device->SetVertexShader(nullptr);
        device->SetPixelShader(nullptr);
        device->SetTexture(0, nullptr);
        device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
        device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
        device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
        device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
        device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
        device->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
        device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
        device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
        device->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
        device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        device->SetRenderState(D3DRS_LIGHTING, FALSE);
        device->SetRenderState(D3DRS_FOGENABLE, FALSE);
        device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
        device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
        device->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
        device->SetRenderState(D3DRS_COLORWRITEENABLE,
            D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN |
            D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA);
        device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
        device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
        device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
        device->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
        device->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    }

    static void DrawSolidQuad(IDirect3DDevice9* device,
                              float left, float top, float right, float bottom,
                              D3DCOLOR color) {
        if (right <= left || bottom <= top) return;
        const SolidVertex vertices[4] = {
            {left - 0.5f, top - 0.5f, 0.0f, 1.0f, color},
            {right - 0.5f, top - 0.5f, 0.0f, 1.0f, color},
            {left - 0.5f, bottom - 0.5f, 0.0f, 1.0f, color},
            {right - 0.5f, bottom - 0.5f, 0.0f, 1.0f, color}
        };
        device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, vertices, sizeof(SolidVertex));
    }

    static void DrawLine(IDirect3DDevice9* device,
                         float x1, float y1, float x2, float y2,
                         float thickness, D3DCOLOR color) {
        const float dx = x2 - x1;
        const float dy = y2 - y1;
        const float length = std::sqrt(dx * dx + dy * dy);
        if (length < 0.001f) {
            DrawSolidQuad(device, x1 - thickness * 0.5f,
                y1 - thickness * 0.5f, x1 + thickness * 0.5f,
                y1 + thickness * 0.5f, color);
            return;
        }
        const float half = thickness * 0.5f;
        const float px = -dy / length * half;
        const float py = dx / length * half;
        const SolidVertex vertices[4] = {
            {x1 + px - 0.5f, y1 + py - 0.5f, 0.0f, 1.0f, color},
            {x2 + px - 0.5f, y2 + py - 0.5f, 0.0f, 1.0f, color},
            {x1 - px - 0.5f, y1 - py - 0.5f, 0.0f, 1.0f, color},
            {x2 - px - 0.5f, y2 - py - 0.5f, 0.0f, 1.0f, color}
        };
        device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, vertices, sizeof(SolidVertex));
    }

    static bool HasText(const std::uint8_t* data, std::uint32_t size) {
        if (!vcsml_bridge::overlay::ValidateDrawList(data, size)) return false;
        vcsml_bridge::overlay::DrawListHeader list{};
        std::memcpy(&list, data, sizeof(list));
        std::uint32_t offset = static_cast<std::uint32_t>(sizeof(list));
        for (std::uint16_t i = 0; i < list.command_count; ++i) {
            vcsml_bridge::overlay::DrawCommandHeader command{};
            std::memcpy(&command, data + offset, sizeof(command));
            offset += static_cast<std::uint32_t>(sizeof(command));
            if (command.type == vcsml_bridge::overlay::DrawText) return true;
            offset += command.payload_size;
        }
        return false;
    }

    static void DrawShapes(IDirect3DDevice9* device, const std::uint8_t* data,
                           std::uint32_t size, const D3DVIEWPORT9& viewport) {
        if (!vcsml_bridge::overlay::ValidateDrawList(data, size)) return;
        ConfigureSolidPass(device);
        vcsml_bridge::overlay::DrawListHeader list{};
        std::memcpy(&list, data, sizeof(list));
        std::uint32_t offset = static_cast<std::uint32_t>(sizeof(list));
        for (std::uint16_t i = 0; i < list.command_count; ++i) {
            vcsml_bridge::overlay::DrawCommandHeader command{};
            std::memcpy(&command, data + offset, sizeof(command));
            offset += static_cast<std::uint32_t>(sizeof(command));
            const std::uint8_t* payload = data + offset;
            if (command.type == vcsml_bridge::overlay::DrawFillRect) {
                vcsml_bridge::overlay::DrawRectPayload rect{};
                std::memcpy(&rect, payload, sizeof(rect));
                DrawSolidQuad(device, viewport.X + rect.x, viewport.Y + rect.y,
                    viewport.X + rect.x + rect.width,
                    viewport.Y + rect.y + rect.height, rect.color);
            } else if (command.type == vcsml_bridge::overlay::DrawOutlineRect) {
                vcsml_bridge::overlay::DrawOutlineRectPayload rect{};
                std::memcpy(&rect, payload, sizeof(rect));
                const float left = viewport.X + rect.x;
                const float top = viewport.Y + rect.y;
                const float right = left + rect.width;
                const float bottom = top + rect.height;
                const float thickness = (std::min)(rect.thickness,
                    (std::min)(rect.width, rect.height) * 0.5f);
                DrawSolidQuad(device, left, top, right, top + thickness, rect.color);
                DrawSolidQuad(device, left, bottom - thickness, right, bottom, rect.color);
                DrawSolidQuad(device, left, top + thickness,
                    left + thickness, bottom - thickness, rect.color);
                DrawSolidQuad(device, right - thickness, top + thickness,
                    right, bottom - thickness, rect.color);
            } else if (command.type == vcsml_bridge::overlay::DrawLine) {
                vcsml_bridge::overlay::DrawLinePayload line{};
                std::memcpy(&line, payload, sizeof(line));
                DrawLine(device, viewport.X + line.x1, viewport.Y + line.y1,
                    viewport.X + line.x2, viewport.Y + line.y2,
                    line.thickness, line.color);
            }
            offset += command.payload_size;
        }
    }

    static bool DrawTextTexture(IDirect3DDevice9* device,
                                const std::uint8_t* data, std::uint32_t size,
                                const D3DVIEWPORT9& viewport) {
        if (!vcsml_bridge::overlay::ValidateDrawList(data, size) ||
            viewport.Width == 0 || viewport.Height == 0)
            return false;

        // Measure the actual glyph bounds first. Allocating a full-screen pair
        // of GDI bitmaps and a full-screen D3D texture for a short label would
        // multiply memory traffic by the number of visible overlays.
        HDC measure_dc = CreateCompatibleDC(nullptr);
        if (!measure_dc) return false;
        SetBkMode(measure_dc, TRANSPARENT);

        int minimum_x = static_cast<int>(viewport.Width);
        int minimum_y = static_cast<int>(viewport.Height);
        int maximum_x = 0;
        int maximum_y = 0;
        bool has_visible_text = false;

        vcsml_bridge::overlay::DrawListHeader list{};
        std::memcpy(&list, data, sizeof(list));
        std::uint32_t offset = static_cast<std::uint32_t>(sizeof(list));
        for (std::uint16_t i = 0; i < list.command_count; ++i) {
            vcsml_bridge::overlay::DrawCommandHeader command{};
            std::memcpy(&command, data + offset, sizeof(command));
            offset += static_cast<std::uint32_t>(sizeof(command));
            const std::uint8_t* payload = data + offset;
            if (command.type == vcsml_bridge::overlay::DrawText) {
                vcsml_bridge::overlay::DrawTextPayload text{};
                std::memcpy(&text, payload, sizeof(text));
                if (((text.color >> 24) & 0xFFu) != 0) {
                    wchar_t wide[vcsml_bridge::overlay::kMaxDrawTextBytes + 1]{};
                    const int wide_length = MultiByteToWideChar(CP_UTF8,
                        MB_ERR_INVALID_CHARS,
                        reinterpret_cast<const char*>(payload + sizeof(text)),
                        static_cast<int>(text.text_size), wide,
                        static_cast<int>(vcsml_bridge::overlay::kMaxDrawTextBytes));
                    if (wide_length > 0) {
                        HFONT font = CreateFontW(-static_cast<int>(text.font_size),
                            0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                            ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                            L"Segoe UI");
                        if (font) {
                            HGDIOBJ old_font = SelectObject(measure_dc, font);
                            SIZE extent{};
                            if (old_font && old_font != HGDI_ERROR &&
                                GetTextExtentPoint32W(measure_dc, wide,
                                    wide_length, &extent) &&
                                extent.cx > 0 && extent.cy > 0) {
                                const int x = static_cast<int>(text.x);
                                const int y = static_cast<int>(text.y);
                                const int text_width = static_cast<int>(extent.cx);
                                const int text_height = static_cast<int>(extent.cy);
                                minimum_x = (std::min)(minimum_x, x);
                                minimum_y = (std::min)(minimum_y, y);
                                maximum_x = (std::max)(maximum_x, x + text_width);
                                maximum_y = (std::max)(maximum_y, y + text_height);
                                has_visible_text = true;
                            }
                            if (old_font && old_font != HGDI_ERROR)
                                SelectObject(measure_dc, old_font);
                            DeleteObject(font);
                        }
                    }
                }
            }
            offset += command.payload_size;
        }
        DeleteDC(measure_dc);
        if (!has_visible_text) return false;

        const int left = (std::max)(0, minimum_x);
        const int top = (std::max)(0, minimum_y);
        const int right = (std::min)(static_cast<int>(viewport.Width), maximum_x);
        const int bottom = (std::min)(static_cast<int>(viewport.Height), maximum_y);
        if (right <= left || bottom <= top) return false;
        const UINT texture_width = static_cast<UINT>(right - left);
        const UINT texture_height = static_cast<UINT>(bottom - top);
        const std::uint64_t pixel_count =
            static_cast<std::uint64_t>(texture_width) * texture_height;
        if (texture_width > 8192 || texture_height > 8192 ||
            pixel_count == 0 || pixel_count > 16u * 1024u * 1024u)
            return false;

        BITMAPINFO bitmap_info{};
        bitmap_info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bitmap_info.bmiHeader.biWidth = static_cast<LONG>(texture_width);
        bitmap_info.bmiHeader.biHeight = -static_cast<LONG>(texture_height);
        bitmap_info.bmiHeader.biPlanes = 1;
        bitmap_info.bmiHeader.biBitCount = 32;
        bitmap_info.bmiHeader.biCompression = BI_RGB;

        HDC color_dc = CreateCompatibleDC(nullptr);
        HDC mask_dc = CreateCompatibleDC(nullptr);
        if (!color_dc || !mask_dc) {
            if (color_dc) DeleteDC(color_dc);
            if (mask_dc) DeleteDC(mask_dc);
            return false;
        }

        void* color_bits = nullptr;
        void* mask_bits = nullptr;
        HBITMAP color_bitmap = CreateDIBSection(color_dc, &bitmap_info,
            DIB_RGB_COLORS, &color_bits, nullptr, 0);
        HBITMAP mask_bitmap = CreateDIBSection(mask_dc, &bitmap_info,
            DIB_RGB_COLORS, &mask_bits, nullptr, 0);
        if (!color_bitmap || !mask_bitmap || !color_bits || !mask_bits) {
            if (color_bitmap) DeleteObject(color_bitmap);
            if (mask_bitmap) DeleteObject(mask_bitmap);
            DeleteDC(color_dc);
            DeleteDC(mask_dc);
            return false;
        }

        HGDIOBJ old_color_bitmap = SelectObject(color_dc, color_bitmap);
        HGDIOBJ old_mask_bitmap = SelectObject(mask_dc, mask_bitmap);
        if (!old_color_bitmap || old_color_bitmap == HGDI_ERROR ||
            !old_mask_bitmap || old_mask_bitmap == HGDI_ERROR) {
            if (old_color_bitmap && old_color_bitmap != HGDI_ERROR)
                SelectObject(color_dc, old_color_bitmap);
            if (old_mask_bitmap && old_mask_bitmap != HGDI_ERROR)
                SelectObject(mask_dc, old_mask_bitmap);
            DeleteObject(color_bitmap);
            DeleteObject(mask_bitmap);
            DeleteDC(color_dc);
            DeleteDC(mask_dc);
            return false;
        }

        const std::size_t byte_count =
            static_cast<std::size_t>(pixel_count) * sizeof(std::uint32_t);
        std::memset(color_bits, 0, byte_count);
        std::memset(mask_bits, 0, byte_count);
        SetBkMode(color_dc, TRANSPARENT);
        SetBkMode(mask_dc, TRANSPARENT);

        offset = static_cast<std::uint32_t>(sizeof(list));
        for (std::uint16_t i = 0; i < list.command_count; ++i) {
            vcsml_bridge::overlay::DrawCommandHeader command{};
            std::memcpy(&command, data + offset, sizeof(command));
            offset += static_cast<std::uint32_t>(sizeof(command));
            const std::uint8_t* payload = data + offset;
            if (command.type == vcsml_bridge::overlay::DrawText) {
                vcsml_bridge::overlay::DrawTextPayload text{};
                std::memcpy(&text, payload, sizeof(text));
                if (((text.color >> 24) & 0xFFu) != 0) {
                    wchar_t wide[vcsml_bridge::overlay::kMaxDrawTextBytes + 1]{};
                    const int wide_length = MultiByteToWideChar(CP_UTF8,
                        MB_ERR_INVALID_CHARS,
                        reinterpret_cast<const char*>(payload + sizeof(text)),
                        static_cast<int>(text.text_size), wide,
                        static_cast<int>(vcsml_bridge::overlay::kMaxDrawTextBytes));
                    if (wide_length > 0) {
                        const int alpha = static_cast<int>((text.color >> 24) & 0xFFu);
                        const int red = static_cast<int>((text.color >> 16) & 0xFFu);
                        const int green = static_cast<int>((text.color >> 8) & 0xFFu);
                        const int blue = static_cast<int>(text.color & 0xFFu);
                        SetTextColor(color_dc, RGB(
                            (red * alpha + 127) / 255,
                            (green * alpha + 127) / 255,
                            (blue * alpha + 127) / 255));
                        SetTextColor(mask_dc, RGB(alpha, alpha, alpha));

                        HFONT color_font = CreateFontW(-static_cast<int>(text.font_size),
                            0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                            ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                            L"Segoe UI");
                        HFONT mask_font = CreateFontW(-static_cast<int>(text.font_size),
                            0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                            ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                            L"Segoe UI");
                        if (color_font && mask_font) {
                            HGDIOBJ old_color_font = SelectObject(color_dc, color_font);
                            HGDIOBJ old_mask_font = SelectObject(mask_dc, mask_font);
                            if (old_color_font && old_color_font != HGDI_ERROR &&
                                old_mask_font && old_mask_font != HGDI_ERROR) {
                                const int x = static_cast<int>(text.x) - left;
                                const int y = static_cast<int>(text.y) - top;
                                TextOutW(color_dc, x, y, wide, wide_length);
                                TextOutW(mask_dc, x, y, wide, wide_length);
                            }
                            if (old_color_font && old_color_font != HGDI_ERROR)
                                SelectObject(color_dc, old_color_font);
                            if (old_mask_font && old_mask_font != HGDI_ERROR)
                                SelectObject(mask_dc, old_mask_font);
                        }
                        if (color_font) DeleteObject(color_font);
                        if (mask_font) DeleteObject(mask_font);
                    }
                }
            }
            offset += command.payload_size;
        }
        GdiFlush();

        device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
        auto* color_pixels = static_cast<std::uint32_t*>(color_bits);
        const auto* mask_pixels = static_cast<const std::uint32_t*>(mask_bits);
        for (std::uint64_t i = 0; i < pixel_count; ++i) {
            const std::uint32_t color_pixel = color_pixels[i];
            const std::uint32_t mask_pixel = mask_pixels[i];
            const std::uint32_t blue = color_pixel & 0xFFu;
            const std::uint32_t green = (color_pixel >> 8) & 0xFFu;
            const std::uint32_t red = (color_pixel >> 16) & 0xFFu;
            const std::uint32_t mask_blue = mask_pixel & 0xFFu;
            const std::uint32_t mask_green = (mask_pixel >> 8) & 0xFFu;
            const std::uint32_t mask_red = (mask_pixel >> 16) & 0xFFu;
            const std::uint32_t alpha =
                (std::max)(mask_red, (std::max)(mask_green, mask_blue));
            if (alpha == 0) {
                color_pixels[i] = 0;
                continue;
            }
            const std::uint32_t out_red =
                (std::min)(255u, (red * 255u + alpha / 2u) / alpha);
            const std::uint32_t out_green =
                (std::min)(255u, (green * 255u + alpha / 2u) / alpha);
            const std::uint32_t out_blue =
                (std::min)(255u, (blue * 255u + alpha / 2u) / alpha);
            color_pixels[i] = (alpha << 24) | (out_red << 16) |
                (out_green << 8) | out_blue;
        }

        IDirect3DTexture9* texture = nullptr;
        HRESULT result = device->CreateTexture(texture_width, texture_height,
            1, D3DUSAGE_DYNAMIC, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT,
            &texture, nullptr);
        if (SUCCEEDED(result) && texture) {
            D3DLOCKED_RECT locked{};
            result = texture->LockRect(0, &locked, nullptr, D3DLOCK_DISCARD);
            if (SUCCEEDED(result)) {
                const INT minimum_pitch =
                    static_cast<INT>(texture_width * sizeof(std::uint32_t));
                if (!locked.pBits || locked.Pitch < minimum_pitch) {
                    texture->UnlockRect(0);
                    result = D3DERR_INVALIDCALL;
                } else {
                    const auto* source =
                        reinterpret_cast<const std::uint8_t*>(color_pixels);
                    auto* destination = static_cast<std::uint8_t*>(locked.pBits);
                    const std::size_t row_bytes =
                        static_cast<std::size_t>(texture_width) * sizeof(std::uint32_t);
                    for (UINT y = 0; y < texture_height; ++y) {
                        std::memcpy(destination +
                            static_cast<std::size_t>(y) * locked.Pitch,
                            source + static_cast<std::size_t>(y) * row_bytes,
                            row_bytes);
                    }
                    result = texture->UnlockRect(0);
                    if (SUCCEEDED(result)) {
                        device->SetTexture(0, texture);
                        device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1);
                        device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
                        device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
                        device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
                        device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
                        device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
                        device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
                        device->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
                        device->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
                        device->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
                        const float draw_left =
                            static_cast<float>(viewport.X + left) - 0.5f;
                        const float draw_top =
                            static_cast<float>(viewport.Y + top) - 0.5f;
                        const float draw_right =
                            draw_left + static_cast<float>(texture_width);
                        const float draw_bottom =
                            draw_top + static_cast<float>(texture_height);
                        const TexturedVertex vertices[4] = {
                            {draw_left, draw_top, 0.0f, 1.0f, 0xFFFFFFFFu, 0.0f, 0.0f},
                            {draw_right, draw_top, 0.0f, 1.0f, 0xFFFFFFFFu, 1.0f, 0.0f},
                            {draw_left, draw_bottom, 0.0f, 1.0f, 0xFFFFFFFFu, 0.0f, 1.0f},
                            {draw_right, draw_bottom, 0.0f, 1.0f, 0xFFFFFFFFu, 1.0f, 1.0f}
                        };
                        device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2,
                            vertices, sizeof(TexturedVertex));
                        device->SetTexture(0, nullptr);
                    }
                }
            }
            texture->Release();
        }

        SelectObject(color_dc, old_color_bitmap);
        SelectObject(mask_dc, old_mask_bitmap);
        DeleteObject(color_bitmap);
        DeleteObject(mask_bitmap);
        DeleteDC(color_dc);
        DeleteDC(mask_dc);
        return SUCCEEDED(result);
    }
    static void DrawMeshCommand(
        IDirect3DDevice9* device, const std::uint8_t* payload,
        const D3DVIEWPORT9& viewport, const OverlayHandle& overlay,
        OverlayTextureStore& textures) {
        namespace draw = vcsml_bridge::overlay;
        draw::DrawMeshPayload mesh{};
        std::memcpy(&mesh, payload, sizeof(mesh));

        const int viewport_left = static_cast<int>(viewport.X);
        const int viewport_top = static_cast<int>(viewport.Y);
        const int viewport_right = viewport_left +
            static_cast<int>(viewport.Width);
        const int viewport_bottom = viewport_top +
            static_cast<int>(viewport.Height);
        const int clip_left = (std::max)(viewport_left,
            viewport_left + static_cast<int>(std::floor(mesh.clip_left)));
        const int clip_top = (std::max)(viewport_top,
            viewport_top + static_cast<int>(std::floor(mesh.clip_top)));
        const int clip_right = (std::min)(viewport_right,
            viewport_left + static_cast<int>(std::ceil(mesh.clip_right)));
        const int clip_bottom = (std::min)(viewport_bottom,
            viewport_top + static_cast<int>(std::ceil(mesh.clip_bottom)));
        if (clip_right <= clip_left || clip_bottom <= clip_top)
            return;

        ConfigureSolidPass(device);
        IDirect3DTexture9* texture = nullptr;
        if (mesh.texture.token != 0) {
            texture = textures.Resolve(device, overlay, mesh.texture);
            if (!texture) return;
        }

        const std::uint8_t* vertex_bytes = payload + sizeof(mesh);
        const std::uint8_t* index_bytes = vertex_bytes +
            static_cast<std::size_t>(mesh.vertex_count) * sizeof(draw::DrawVertex);
        draw::DrawVertex source_vertices[draw::kMaxMeshVertices]{};
        TexturedVertex vertices[draw::kMaxMeshVertices]{};
        std::uint16_t indices[draw::kMaxMeshIndices]{};
        std::memcpy(source_vertices, vertex_bytes,
            static_cast<std::size_t>(mesh.vertex_count) * sizeof(draw::DrawVertex));
        std::memcpy(indices, index_bytes,
            static_cast<std::size_t>(mesh.index_count) * sizeof(std::uint16_t));
        for (std::uint32_t i = 0; i < mesh.vertex_count; ++i) {
            const draw::DrawVertex& source = source_vertices[i];
            vertices[i] = {
                viewport_left + source.x - 0.5f,
                viewport_top + source.y - 0.5f,
                0.0f, 1.0f, source.color, source.u, source.v
            };
        }

        const RECT clip{clip_left, clip_top, clip_right, clip_bottom};
        device->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE);
        device->SetScissorRect(&clip);
        device->SetTexture(0, texture);
        device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1);
        if (texture) {
            device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
            device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
            device->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
            device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
            device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
            device->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
            device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
            device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
            device->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
            device->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
            device->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        } else {
            device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
            device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
            device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
            device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
        }
        device->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 0,
            mesh.vertex_count, mesh.index_count / 3u, indices,
            D3DFMT_INDEX16, vertices, sizeof(TexturedVertex));
        device->SetTexture(0, nullptr);
        if (texture) texture->Release();
    }

    static void RenderDrawList(IDirect3DDevice9* device,
                               const std::uint8_t* data, std::uint32_t size,
                               const D3DVIEWPORT9& viewport,
                               const OverlayHandle& overlay,
                               OverlayTextureStore& textures) {
        namespace draw = vcsml_bridge::overlay;
        if (!device || !draw::ValidateDrawList(data, size)) return;

        draw::DrawListHeader source{};
        std::memcpy(&source, data, sizeof(source));

        // Preserve the command stream's painter order. Text commands are
        // batched only while contiguous; a shape command flushes the text
        // batch before it is drawn. This keeps text and shapes composited in
        // the exact order submitted by the overlay.
        std::uint8_t text_batch[draw::kMaxDrawListBytes]{};
        draw::DrawListHeader text_header = source;
        text_header.command_count = 0;
        text_header.total_size = static_cast<std::uint32_t>(sizeof(text_header));
        std::memcpy(text_batch, &text_header, sizeof(text_header));
        std::uint32_t text_size = static_cast<std::uint32_t>(sizeof(text_header));

        const auto flush_text = [&]() {
            if (text_header.command_count == 0) return;
            text_header.total_size = text_size;
            std::memcpy(text_batch, &text_header, sizeof(text_header));
            DrawTextTexture(device, text_batch, text_size, viewport);
            text_header.command_count = 0;
            text_size = static_cast<std::uint32_t>(sizeof(text_header));
        };

        std::uint32_t offset = static_cast<std::uint32_t>(sizeof(source));
        for (std::uint16_t index = 0; index < source.command_count; ++index) {
            draw::DrawCommandHeader command{};
            std::memcpy(&command, data + offset, sizeof(command));
            const std::uint32_t command_size =
                static_cast<std::uint32_t>(sizeof(command)) + command.payload_size;

            if (command.type == draw::DrawText) {
                if (command_size > draw::kMaxDrawListBytes - text_size) {
                    flush_text();
                }
                if (command_size > draw::kMaxDrawListBytes - text_size)
                    return;
                std::memcpy(text_batch + text_size, data + offset, command_size);
                text_size += command_size;
                ++text_header.command_count;
            } else if (command.type == draw::DrawMesh) {
                flush_text();
                DrawMeshCommand(device, data + offset + sizeof(command),
                    viewport, overlay, textures);
            } else {
                flush_text();
                std::uint8_t shape_command[
                    sizeof(draw::DrawListHeader) +
                    sizeof(draw::DrawCommandHeader) +
                    sizeof(draw::DrawOutlineRectPayload)]{};
                draw::DrawListHeader shape_header = source;
                shape_header.command_count = 1;
                shape_header.total_size = static_cast<std::uint32_t>(
                    sizeof(shape_header) + command_size);
                std::memcpy(shape_command, &shape_header, sizeof(shape_header));
                std::memcpy(shape_command + sizeof(shape_header),
                    data + offset, command_size);
                DrawShapes(device, shape_command, shape_header.total_size, viewport);
            }
            offset += command_size;
        }
        flush_text();
    }
};

}}} // namespace modloader::vcs_x64::overlay