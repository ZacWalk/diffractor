# Zoom

This document describes image magnification in Items, Fullscreen and on [another screen](#another-screen).
[Rendering](rendering.md) owns image budgets and [File I/O](file-io.md) owns the representations zoom draws.

## Model

Fit shows the whole picture, Fit width matches its width to the viewport, and Fill covers the viewport. These
modes follow the window size. An explicit scale and normalized source-space center carry to the next picture.
If that scale is below the new picture's Fit, it shows fitted without forgetting the explicit scale.

The zoom ladder has 19 stops from 5% to 1600%, with Fit as an additional stop and the limit when stepping out.
The Zoom menu offers presets from 25% to 400%. Pointer zoom keeps the source point under the pointer as far as
the picture's edges allow; keyboard and menu changes anchor at the center of the viewport. Panning stops at the
picture's edges and an axis that fits stays centered.

## Magnified States

- **Inspect zoom** starts on a press over a fitted photo. It shows at 100%, or twice Fit if Fit is already at
  least 100%. Drag to look around. Each edge comes into view before the pointer reaches that side of the
  window, even when the press started in a smaller preview. Release after dragging, press Escape, or lose capture to return to Fit.
  A click without dragging or Space during inspection keeps the magnification.
- **Zoom mode** keeps the magnification after the gesture. Click the magnified photo, press `Z` or Escape, or
  choose Fit to leave it. `Z` also enters zoom from Fit.

In Items and the media view both states fill the window's client area: the title bar, status bar and sidebar
give way, and the picture takes the item list's place. Normal chrome returns when zoom ends. Commands whose
target or effect is not visible are suppressed.

## Comparison

Each pane fits its own picture at Fit. When magnified, the panes share a scale and match the center in normalized
source coordinates, not in pixels. The navigator is hidden in comparisons.

In Items, a three-dot divider separates two fitted photos. Its grab area extends just beyond the gap. Hold the left button
there to fit both photos to the whole client and drag the split to compare them. Releasing the button or pressing
Escape brings back the two panes and the item list without changing the selection or zoom.

## Panorama

An equirectangular panorama can show flat or as a view from inside a sphere. The Zoom in command can enter
projection from Fit. Drag to turn; zoom in and out step the field of view from its starting 85 degrees along a
13-stop ladder between 120 and 9 degrees. Stepping out past 120 degrees returns to Fit. The navigator's globe
button switches between flat and projected; the 100% command shows the flat picture at actual size.

Partial panoramas use GPano full dimensions and crop offsets to map stored texels onto the sphere
([metadata](metadata.md#panorama)). Longitude wraps only when the declared panorama spans the full width.
For a wide flat picture recognized as a panorama, the Zoom in command from a Fit below 100% goes to 100%.
Flat pictures pan by dragging, not by moving a resting pointer.

## Navigator

The navigator sits at the top right. It shows the zoom percentage, or the field of view when projected.
The percentage button returns to actual size; there are also Fit, zoom out, zoom in and menu buttons. Buttons act
on release over the same button. The miniature shades the area outside the visible region. Press or drag on a
flat picture's miniature to move the center at the same scale. A projected or inspected picture's miniature
is read-only. Presses on a visible navigator do not reach the picture underneath.

The setting offers Auto-hide or Off. Auto-hide shows it when zoom starts or the pointer moves and fades it after
inactivity. Inspect zoom shows the readout and miniature without buttons. There is no navigator if the viewport
is too small for it.

## Another screen

The picture on [another screen](product.md#another-screen) has its own scale and center, carried to the next
picture independently of the main window. The vertical wheel zooms there without Control; tilt pans a magnified
picture. A press inspects, a click keeps or cancels magnification, and a drag pans. The navigator there has a
percentage and a miniature you can press or drag, without the buttons, and sits below Close. Panoramas show flat
there. The screens do not mark each other's visible region.

## Input

In Items and Fullscreen, Control plus the vertical wheel steps scale about the pointer, including from Fit.
The unmodified vertical wheel navigates the sequence where the view uses it for navigation, except during
inspection, where it zooms. Horizontal tilt pans a magnified picture. Small wheel deltas accumulate across
events. A pinch delivered to the viewer scales continuously about its center, or changes the field of view when
projected. With the viewer focused, `+` and `-` step zoom and the arrow keys pan.

## Quality And Memory

Zoom asks the [display phase ladder](file-io.md#reading-the-display-phase-ladder) for a display-sized decode; a
thumbnail or embedded preview stands in meanwhile, and a better representation is never replaced by a worse one.
The shared viewer point-samples at 1:1 and above 3x, uses bilinear sampling during a drag at other scales and
bicubic sampling once settled. A sharper decode arriving later does not change the scale or center, and dropping
GPU textures does not discard the zoom model.

## Where this lives

- [model_zoom.c](../src/model_zoom.c): scale modes, ladder, anchoring and pan limits.
- [model_display.c](../src/model_display.c): display zoom, comparison, the panorama session and the other
  screen's zoom; `df_item_metadata_displays_as_panorama` in [model_property.c](../src/model_property.c) recognizes
  panoramas.
- [view_items.c](../src/view_items.c)'s `df_view_sync_viewer`, `df_view_take_viewer` and `df_zoom_nav_paint`,
  [view_media.c](../src/view_media.c)'s `sync_presentation_picture`, and [ui_elements.c](../src/ui_elements.c)'s
  `df_draw_zoom_overlay` wire the viewers and draw the navigator.
- [ui_panorama.c](../src/ui_panorama.c): field-of-view stepping and camera coverage.
- libdesktop's [viewer.c](../../libdesktop/src/ui/controls/viewer.c): inspect gestures, wheel, pinch, panning,
  comparison layout and picture sampling.
- [app_commands.c](../src/app_commands.c): zoom commands, presets and navigator setting.